#include "stream/audio_output.h"
#include "base/log.h"
#include "base/spsc_queue.h"

#include <QDebug>
#include <QThread>

#include <atomic>
#include <vector>

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

namespace
{

constexpr int kSampleRate = 48000;                                                              // Opus 固定 48kHz
constexpr int kChannels = 2;
constexpr int kBytesPerSample = static_cast<int>(sizeof(float));
constexpr int kFramesPerMs = kSampleRate / 1000;
constexpr int kTargetBufferMs = 50;                                                             // 缓冲目标水位：60~90ms 是"够抗抖动 + 不拖声画偏差"的折中
constexpr int kSlackMs = 40;                                                                    // 超过目标这么多才裁剪
constexpr std::size_t kRingFloats = 1u << 16;                                                   // 65536 个 float = 32768 帧 = 682ms（立体声）

// 把 HRESULT 翻成能看懂的文字
QString HResultText(HRESULT hr)
{
    return QStringLiteral("0x%1").arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
}

} // namespace

namespace qsc::stream
{

struct AudioOutput::Impl
{
    QThread *thread = nullptr;                                                                  // 播放线程
    std::atomic<bool> stop{false};
    std::atomic<int> underruns{0};
    std::atomic<int> trimmed{0};                                                                // 这一秒因为水位过高被裁掉的帧数

    // 无锁双端：生产端只写、消费端只读，样本按帧连续存放（交错）
    qsc::base::SpscRingBuffer<float, kRingFloats> ring;
    std::atomic<qint64> playing_pts_us{0};                                                       // 最近一次消费到的时间戳

    // 包边界：每写进一包记一条，消费端按帧数扣，用来算"现在播到哪个时间戳"。
    // 也是单生产单消费，用同一个无锁队列；容量 256 包 ≈ 5 秒，够用
    struct PacketMark
    {
        qint64 pts_us = 0;                                                                      // 这一包起始帧的设备端时间戳
        std::size_t frames = 0;                                                                 // 还剩下的帧数（被部分消费时递减）
    };
    qsc::base::SpscQueue<PacketMark, 256> marks;
};

namespace
{

// 播放线程：等声卡事件 → 看看能写多少 → 从环形缓冲取（不够就补静音）
class RenderLoop : public QThread
{
public:
    RenderLoop(IAudioClient *client, IAudioRenderClient *render, HANDLE event, AudioOutput::Impl *impl)
        : client_(client), render_(render), event_(event), impl_(impl)
    {
    }

protected:
    void run() override
    {
        // WASAPI 要求调用线程初始化过 COM；shared 模式用 MTA 就够
        const HRESULT com = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool com_owned = SUCCEEDED(com);

        UINT32 buffer_frames = 0;
        client_->GetBufferSize(&buffer_frames);

        std::vector<float> staging(static_cast<std::size_t>(buffer_frames) * kChannels);

        while (!impl_->stop.load())
        {
            if (::WaitForSingleObject(event_, 200) != WAIT_OBJECT_0)
            {
                continue;
            }

            UINT32 padding = 0;
            if (FAILED(client_->GetCurrentPadding(&padding)))
            {
                continue;
            }
            const UINT32 available = buffer_frames - padding;
            if (available == 0)
            {
                continue;
            }

            BYTE *buffer = nullptr;
            if (FAILED(render_->GetBuffer(available, &buffer)) || buffer == nullptr)
            {
                continue;
            }

            const UINT32 wanted_frames = available;

            // 水位高于「目标 + slack」就先裁掉最旧的：消费端自己动读指针，不需要锁。
            // 声卡消费速度和收包速度不会严格相等，只靠"满了才丢"会把延迟永久顶在最大值
            const std::size_t target_frames = static_cast<std::size_t>(kTargetBufferMs * kFramesPerMs);
            const std::size_t high_frames = static_cast<std::size_t>((kTargetBufferMs + kSlackMs) * kFramesPerMs);
            const std::size_t buffered = impl_->ring.Size() / kChannels;
            std::size_t trimmed_frames = 0;
            if (buffered > high_frames && target_frames < buffered)
            {
                trimmed_frames = impl_->ring.Skip((buffered - target_frames) * kChannels) / kChannels;
                impl_->trimmed.fetch_add(static_cast<int>(trimmed_frames));
            }

            // 裁掉的帧同样要吃进包边界，否则时间戳会整体偏后
            AdvanceMarks(trimmed_frames);

            // 再从环形缓冲取这一轮要的量；不够就补静音，并记一次欠载
            UINT32 got_frames = 0;
            {
                const std::size_t want_floats = static_cast<std::size_t>(wanted_frames) * kChannels;
                const std::size_t got_floats = impl_->ring.Read(staging.data(), want_floats);
                got_frames = static_cast<UINT32>(got_floats / kChannels);
            }
            AdvanceMarks(got_frames);

            auto *out = reinterpret_cast<float *>(buffer);
            if (got_frames > 0)
            {
                std::copy_n(staging.data(), static_cast<std::size_t>(got_frames) * kChannels, out);
            }
            if (got_frames < wanted_frames)
            {
                std::fill_n(out + static_cast<std::size_t>(got_frames) * kChannels,
                            static_cast<std::size_t>(wanted_frames - got_frames) * kChannels, 0.0f);
                if (got_frames == 0)
                {
                    impl_->underruns.fetch_add(1);
                }
            }

            render_->ReleaseBuffer(wanted_frames, 0);
        }

        if (com_owned)
        {
            ::CoUninitialize();
        }
    }

private:
    // 把消费掉（或裁掉）的帧数记进包边界，顺带推进"正在播到哪个时间戳"。
    // 半包没吃完就留在 front_mark_ 里（消费者自己的变量，不需要放回队列）
    void AdvanceMarks(std::size_t frames)
    {
        while (frames > 0)
        {
            if (!has_front_mark_)
            {
                AudioOutput::Impl::PacketMark mark;
                if (!impl_->marks.Pop(&mark))
                {
                    return;                                                                     // 生产者还没把包边界放进来，这一轮先不推进
                }
                front_mark_ = mark;
                has_front_mark_ = true;
                impl_->playing_pts_us.store(mark.pts_us);
            }

            if (front_mark_.frames <= frames)
            {
                frames -= front_mark_.frames;
                has_front_mark_ = false;
            }
            else
            {
                front_mark_.frames -= frames;
                frames = 0;
            }
        }
    }

    IAudioClient *client_ = nullptr;
    IAudioRenderClient *render_ = nullptr;
    HANDLE event_ = nullptr;
    AudioOutput::Impl *impl_ = nullptr;
    AudioOutput::Impl::PacketMark front_mark_;                                                               // 半包剩下的部分（消费端私有）
    bool has_front_mark_ = false;
};

} // namespace

AudioOutput::AudioOutput() : impl_(std::make_unique<Impl>())
{
}

AudioOutput::~AudioOutput()
{
    Stop();
}

// 打开默认播放设备并以事件回调模式跑起来
bool AudioOutput::Start(QString *error)
{
    if (impl_->thread != nullptr)
    {
        return true;
    }

    // 主线程（GUI）已经初始化过 COM，这里直接用；失败也不致命，WASAPI 调用会给明确错误码
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator *enumerator = nullptr;
    HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator));
    if (FAILED(hr))
    {
        *error = QStringLiteral("创建音频设备枚举器失败：%1").arg(HResultText(hr));
        return false;
    }

    IMMDevice *device = nullptr;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    enumerator->Release();
    if (FAILED(hr))
    {
        *error = QStringLiteral("找不到默认扬声器：%1").arg(HResultText(hr));
        return false;
    }

    IAudioClient *client = nullptr;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&client));
    device->Release();
    if (FAILED(hr))
    {
        *error = QStringLiteral("激活音频客户端失败：%1").arg(HResultText(hr));
        return false;
    }

    WAVEFORMATEX format = {};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = kChannels;
    format.nSamplesPerSec = kSampleRate;
    format.wBitsPerSample = static_cast<WORD>(kBytesPerSample * 8);
    format.nBlockAlign = static_cast<WORD>(kChannels * kBytesPerSample);
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    format.cbSize = 0;

    // 缓冲给 300ms：比目标水位大一点，避免驱动端先欠载
    const REFERENCE_TIME duration = 300 * 10000;                                                // 单位 100ns
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, duration, 0,
                            &format, nullptr);
    if (FAILED(hr))
    {
        client->Release();
        *error = QStringLiteral("初始化音频客户端失败：%1（设备不支持 48kHz float32 立体声？）")
                     .arg(HResultText(hr));
        return false;
    }

    HANDLE event = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event == nullptr || FAILED(client->SetEventHandle(event)))
    {
        if (event != nullptr)
        {
            ::CloseHandle(event);
        }
        client->Release();
        *error = QStringLiteral("设置音频事件失败");
        return false;
    }

    IAudioRenderClient *render = nullptr;
    hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void **>(&render));
    if (FAILED(hr))
    {
        ::CloseHandle(event);
        client->Release();
        *error = QStringLiteral("取音频渲染接口失败：%1").arg(HResultText(hr));
        return false;
    }

    impl_->ring.Clear();                                                                        // 无锁环形缓冲是定长数组，不用分配
    impl_->stop.store(false);
    impl_->underruns.store(0);
    impl_->trimmed.store(0);

    if (FAILED(client->Start()))
    {
        render->Release();
        ::CloseHandle(event);
        client->Release();
        *error = QStringLiteral("启动音频客户端失败");
        return false;
    }

    auto *loop = new RenderLoop(client, render, event, impl_.get());
    loop->setObjectName(QStringLiteral("qsc-audio-out"));
    impl_->thread = loop;
    loop->start();

    qCInfo(qsc::base::lcStream) << "[audio] WASAPI 已启动：" << kSampleRate << "Hz" << kChannels << "ch float32，缓冲目标"
            << kTargetBufferMs << "ms";
    return true;
}

// 停线程并释放设备；对象可以重复 Start/Stop
void AudioOutput::Stop()
{
    if (impl_->thread != nullptr)
    {
        impl_->stop.store(true);
        impl_->thread->quit();
        if (!impl_->thread->wait(1500))
        {
            impl_->thread->terminate();
            impl_->thread->wait(500);
        }
        delete impl_->thread;
        impl_->thread = nullptr;
    }

    impl_->ring.Clear();
    AudioOutput::Impl::PacketMark discarded;
    while (impl_->marks.Pop(&discarded))
    {
    }
}

// 写一段交错 float32：整包写进去，并记一条包边界；写不下的部分直接丢（不覆盖旧数据）
void AudioOutput::Write(const float *interleaved, int frames, qint64 pts_us)
{
    if (interleaved == nullptr || frames <= 0)
    {
        return;
    }

    const std::size_t want_floats = static_cast<std::size_t>(frames) * kChannels;
    const std::size_t got_floats = impl_->ring.Write(interleaved, want_floats);
    const std::size_t got_frames = got_floats / kChannels;
    if (got_frames == 0)
    {
        return;                                                                                 // 缓冲满了：这一包直接放弃，消费端会按水位裁剪
    }

    AudioOutput::Impl::PacketMark mark;
    mark.pts_us = pts_us;
    mark.frames = got_frames;
    if (!impl_->marks.Push(mark))
    {
        // 包边界队列满了（正常不会，256 包 ≈ 5 秒）：这次不记，时间戳会短暂停住
        impl_->playing_pts_us.store(pts_us);
    }
}

// 声卡此刻正在播的时间戳；没播过返回 0
qint64 AudioOutput::PlayingPtsUs() const
{
    return impl_->playing_pts_us.load();
}

// 取走这一秒的欠载计数（读后清零）
int AudioOutput::TakeUnderruns()
{
    return impl_->underruns.exchange(0);
}

// 取走这一秒被裁掉的帧数（水位过高时丢的最旧数据）
int AudioOutput::TakeTrimmedFrames()
{
    return impl_->trimmed.exchange(0);
}

// 当前缓冲水位，毫秒
int AudioOutput::BufferedMs() const
{
    return static_cast<int>(impl_->ring.Size() / kChannels / kFramesPerMs);
}

} // namespace qsc::stream
