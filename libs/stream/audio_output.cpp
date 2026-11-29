#include "stream/audio_output.h"
#include "base/log.h"

#include <QDebug>
#include <QThread>

#include <atomic>
#include <deque>
#include <mutex>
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
constexpr int kMaxBufferMs = 400;                                                               // 超过这个就丢最旧的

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

    std::mutex mutex;                                                                           // 保护 ring
    std::vector<float> ring;                                                                    // 交错 float32
    std::size_t head = 0;                                                                       // 读位置
    std::size_t size = 0;                                                                       // 已有帧数

    // 包边界：每写进一包记一条，声卡消费时从队头扣，用来算"现在播到哪个时间戳"。
    // ring 里存活的数据始终等于所有包帧数之和 —— 丢弃也按整包丢，保持这个不变量
    struct PacketMark
    {
        qint64 pts_us = 0;                                                                      // 这一包起始帧的设备端时间戳
        std::size_t frames = 0;                                                                 // 还剩下的帧数（被部分消费时递减）
    };
    std::deque<PacketMark> marks;
    std::atomic<qint64> playing_pts_us{0};                                                       // 最近一次消费到的时间戳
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

            // 从环形缓冲取数据；不够就补静音，并记一次欠载
            UINT32 got_frames = 0;
            {
                std::lock_guard<std::mutex> lock(impl_->mutex);
                got_frames = static_cast<UINT32>(std::min<std::size_t>(impl_->size, wanted_frames));
                if (got_frames > 0)
                {
                    const std::size_t first_part =
                        std::min<std::size_t>(got_frames, impl_->ring.size() / kChannels - impl_->head);
                    std::copy_n(impl_->ring.data() + impl_->head * kChannels, first_part * kChannels,
                                staging.data());
                    if (got_frames > first_part)
                    {
                        std::copy_n(impl_->ring.data(), (got_frames - first_part) * kChannels,
                                    staging.data() + first_part * kChannels);
                    }
                    impl_->head = (impl_->head + got_frames) % (impl_->ring.size() / kChannels);
                    impl_->size -= got_frames;

                    // 推进"正在播到哪个时间戳"：按包粒度从队头扣消费掉的帧数。
                    // 部分消费时保留队头（时间戳仍是这包起点，最多差一包 20ms），够同步判断用
                    std::size_t left = got_frames;
                    while (left > 0 && !impl_->marks.empty())
                    {
                        auto &mark = impl_->marks.front();
                        impl_->playing_pts_us.store(mark.pts_us);
                        if (mark.frames <= left)
                        {
                            left -= mark.frames;
                            impl_->marks.pop_front();
                        }
                        else
                        {
                            mark.frames -= left;
                            left = 0;
                        }
                    }
                }
            }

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
    IAudioClient *client_ = nullptr;
    IAudioRenderClient *render_ = nullptr;
    HANDLE event_ = nullptr;
    AudioOutput::Impl *impl_ = nullptr;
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

    // 环形缓冲：按最大水位预分配
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->ring.assign(static_cast<std::size_t>(kMaxBufferMs * kFramesPerMs) * kChannels, 0.0f);
        impl_->head = 0;
        impl_->size = 0;
    }
    impl_->stop.store(false);
    impl_->underruns.store(0);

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

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->size = 0;
    impl_->head = 0;
    impl_->marks.clear();
}

// 写一段交错 float32：缓冲满了先按 3 倍水位循环丢最旧的，保证永远是"最新听到的"
void AudioOutput::Write(const float *interleaved, int frames, qint64 pts_us)
{
    if (interleaved == nullptr || frames <= 0 || impl_->ring.empty())
    {
        return;
    }

    const std::size_t capacity = impl_->ring.size() / kChannels;
    const std::size_t target_frames = static_cast<std::size_t>(kTargetBufferMs * kFramesPerMs);
    const std::size_t slack_frames = static_cast<std::size_t>(40 * kFramesPerMs);               // 超过目标 40ms 才动手：留给突发不挤、也不让水位堆高
    const std::size_t add = static_cast<std::size_t>(frames);

    std::lock_guard<std::mutex> lock(impl_->mutex);

    // 水位超过「目标 + 100ms」就整包丢掉最旧的、拉回目标：
    // 声卡消费速度和收包速度不会严格相等，只靠"满了才扔"会把延迟永久顶在最大值
    const std::size_t want = target_frames + slack_frames;
    while (impl_->size + add > want && !impl_->marks.empty())
    {
        const std::size_t drop = impl_->marks.front().frames;
        impl_->head = (impl_->head + drop) % capacity;
        impl_->size -= std::min(drop, impl_->size);
        impl_->marks.pop_front();
    }

    const std::size_t write_at = (impl_->head + impl_->size) % capacity;
    for (std::size_t i = 0; i < add; ++i)
    {
        const std::size_t index = (write_at + i) % capacity;
        impl_->ring[index * kChannels + 0] = interleaved[i * kChannels + 0];
        impl_->ring[index * kChannels + 1] = interleaved[i * kChannels + 1];
    }
    impl_->size += add;
    impl_->marks.push_back({pts_us, add});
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

// 当前缓冲水位，毫秒
int AudioOutput::BufferedMs() const
{
    std::lock_guard<std::mutex> lock(const_cast<std::mutex &>(impl_->mutex));
    return static_cast<int>(impl_->size / kFramesPerMs);
}

} // namespace qsc::stream
