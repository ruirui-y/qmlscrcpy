#include "stream/h264_decoder.h"
#include "stream/video_pipeline_probe.h"
#include "base/log.h"

#include <QElapsedTimer>
#include <QThread>

#include <QDebug>
#include <QMutex>
#include <QMutexLocker>

#include <cstring>

// d3d12va 用画布给的设备（QQuickRhiItem 的 D3D12 后端），不再自己建
#include <windows.h>

#include <d3d12.h>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d12va.h>
#include <libavutil/pixfmt.h>
}

namespace qsc::stream
{

namespace
{

QString AvErrorText(int code)
{
    char buffer[256] = {0};
    av_strerror(code, buffer, sizeof(buffer) - 1);
    return QString::fromUtf8(buffer);
}

// 选像素格式：只认 d3d12va 的 D3D12；给不出就交给 FFmpeg 自己挑（会退回软解）
enum AVPixelFormat PickPixelFormat(AVCodecContext *, const enum AVPixelFormat *formats)
{
    for (const enum AVPixelFormat *format = formats; *format != AV_PIX_FMT_NONE; ++format)
    {
        if (*format == AV_PIX_FMT_D3D12)
        {
            return *format;
        }
    }
    return formats[0];
}

// 把 AVFrame 包成 Frame。平面指针和行跨度直接拷出来，AVFrame 交给 shared_ptr 持有。
Frame WrapFrame(AVFrame *av_frame)
{
    std::shared_ptr<const void> owner(av_frame, [](const void *ptr)
    {
        // 必须用 FFmpeg 自己的释放函数：内存是它用 /MD 的 CRT 分配的
        auto *frame = const_cast<AVFrame *>(static_cast<const AVFrame *>(ptr));
        av_frame_free(&frame);
    });

    const PixelFormat format = av_frame->format == AV_PIX_FMT_NV12 ? PixelFormat::Nv12 : PixelFormat::Yuv420P;
    // av_frame->pts 是送包时写进去的设备端时间戳（微秒），音视频同步靠它对齐
    return Frame(QSize(av_frame->width, av_frame->height), format, av_frame->data[0], av_frame->data[1],
                 av_frame->data[2], av_frame->linesize[0], av_frame->linesize[1], av_frame->linesize[2],
                 std::move(owner), av_frame->pts);
}

} // namespace

H264Decoder::H264Decoder()
{
    hw_trace_ = qEnvironmentVariableIntValue("QS_TRACE_DECODE") == 1;
    if (hw_trace_)
    {
        hw_trace_timer_.start();
    }
}

H264Decoder::~H264Decoder()
{
    // 兜底：没走 CloseDecoder 时，context/packet/hw_device 也不能漏
    Close();
    if (fence_event_ != nullptr)
    {
        ::CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }
}

// 打开 H.264 解码器：先试 d3d12va 硬解，失败就退回软解
// 【架构】线程：解码线程（VideoReader::run）｜输入：画布给的 ID3D12Device（第 1 步交出）
// 输出：AVCodecContext，硬解时 hw_device_ctx 指向 d3d12va｜同步：无，Open 之前要 SetExternalDevice
bool H264Decoder::Open(QString *error)
{
    if (context_ != nullptr)
    {
        return true;
    }

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (codec == nullptr)
    {
        *error = QStringLiteral("找不到 H.264 解码器");
        return false;
    }

    context_ = avcodec_alloc_context3(codec);
    if (context_ == nullptr)
    {
        *error = QStringLiteral("分配解码器上下文失败");
        return false;
    }

    // 硬件设备建不起来不算失败：软解还能用，只是慢

    QString hardware_error;
    if (!hardware_allowed_)
    {
        hardware_error = QStringLiteral("配置里 [decode] hardware=0");
    }
    if (hardware_allowed_ && OpenHardware(&hardware_error))
    {
        hardware_ = true;
        qCInfo(qsc::base::lcStream) << "[decode] 硬解设备已就绪 d3d12va（画布的 D3D12 设备）";
    }
    else
    {
        qCInfo(qsc::base::lcStream) << "[decode] 硬件解码不可用，改用软解：" << hardware_error;
        // 帧级多线程：解一帧能快两倍上下，代价是解码器内部要攒几帧才出第一个结果，
        // 实际端到端会多出约 (thread_count - 1) 帧的延迟，用延迟换吞吐
        context_->thread_count = soft_threads_ > 0 ? soft_threads_ : 4;                                 // 软解线程数由配置决定
    }

    const int ret = avcodec_open2(context_, codec, nullptr);
    if (ret < 0)
    {
        *error = QStringLiteral("打开 H.264 解码器失败：%1").arg(AvErrorText(ret));
        Close();
        return false;
    }

    packet_ = av_packet_alloc();
    if (packet_ == nullptr)
    {
        *error = QStringLiteral("分配 AVPacket 失败");
        Close();
        return false;
    }

    return true;
}

// 把画布给的 D3D12 设备挂到上下文上。FFmpeg 销毁硬件上下文时会 Release 这个设备，
// 所以交出去之前要自己 AddRef，否则 Qt 的设备会被提前释放
// 【架构】线程：解码线程｜输入：VideoItem::D3dDevice() 取到的同一个 ID3D12Device
// 输出：AV_HWDEVICE_TYPE_D3D12VA 上下文｜同步：AddRef 交接，谁持有谁释放
bool H264Decoder::OpenD3d12(QString *error)
{
    AVBufferRef *device_ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D12VA);
    if (device_ref == nullptr)
    {
        *error = QStringLiteral("分配 d3d12va 设备上下文失败");
        return false;
    }

    auto *hw_context = reinterpret_cast<AVHWDeviceContext *>(device_ref->data);
    auto *d3d12 = static_cast<AVD3D12VADeviceContext *>(hw_context->hwctx);
    d3d12->device = static_cast<ID3D12Device *>(external_device_);
    reinterpret_cast<IUnknown *>(d3d12->device)->AddRef();                                          // 引用交给 FFmpeg 持有

    if (av_hwdevice_ctx_init(device_ref) < 0)
    {
        av_buffer_unref(&device_ref);
        *error = QStringLiteral("初始化 d3d12va 设备上下文失败");
        return false;
    }

    hw_device_ = device_ref;
    context_->hw_device_ctx = av_buffer_ref(hw_device_);
    if (context_->hw_device_ctx == nullptr)
    {
        *error = QStringLiteral("引用 d3d12va 设备失败");
        return false;
    }

    context_->get_format = PickPixelFormat;
    return true;
}

// 硬解只走 d3d12va（跟 Qt 同一个设备），起不来就退软解
bool H264Decoder::OpenHardware(QString *error)
{
    if (external_device_ != nullptr)
    {
        QString d3d12_error;
        if (OpenD3d12(&d3d12_error))
        {
            return true;
        }
        qCWarning(qsc::base::lcStream) << "[decode] d3d12va 起不来，退回软解：" << d3d12_error;
    }
    *error = QStringLiteral("没有可用的 D3D12 设备，退回软解");
    return false;
}

// 关掉解码器并释放所有缓冲
void H264Decoder::Close()
{
    // 先把还活着的硬件帧等掉，再放设备。顺序反了就是 use-after-free：
    // Frame 的 deleter 会 av_frame_free 一个引用着 hw_frames_ctx 的 AVFrame，
    // 那个 ctx 里的 D3D12 设备一旦先被释放，free 就会踩到已释放内存（2026-12-01 的崩）
    QElapsedTimer wait;
    wait.start();
    while (live_hw_frames_->load() > 0 && wait.elapsed() < 800)
    {
        QThread::msleep(5);
    }
    if (live_hw_frames_->load() > 0)
    {
        qCWarning(qsc::base::lcStream) << "[decode] 关闭解码器时还有" << live_hw_frames_->load()
                                            << "帧没释放，等了" << wait.elapsed() << "ms，继续往下走";
    }
    if (packet_ != nullptr)
    {
        av_packet_free(&packet_);
        packet_ = nullptr;
    }
    if (context_ != nullptr)
    {
        avcodec_free_context(&context_);
        context_ = nullptr;
    }
    if (hw_device_ != nullptr)
    {
        av_buffer_unref(&hw_device_);
        hw_device_ = nullptr;
    }
    hardware_ = false;

    probe_ = VideoDecodeProbe();                                                                    // 重连后从零开始算
}

// 送一个包进去，把解出来的帧追加到 frames（解码链路的总入口）
// 【架构】线程：解码线程｜输入：裸 Annex-B 字节（含 SPS/PPS 的配置包）
// 输出：Frame 列表，硬解时是「NV12 纹理 + 围栏」、软解时是三个 CPU 平面｜同步：见 WrapHardwareFrame
bool H264Decoder::Push(const char *data, int size, bool is_config, qint64 pts_us,
                       QVector<Frame> &frames, QString *error)
{
    if (context_ == nullptr || packet_ == nullptr)
    {
        *error = QStringLiteral("解码器还没打开");
        return false;
    }
    if (data == nullptr || size <= 0)
    {
        return true;
    }

    // 参数集先收着，等下一帧一起送
    if (is_config)
    {
        pending_config_ = QByteArray(data, size);
        return true;
    }

    probe_.BeginPush();

    // 配置包攒着没送出时，把它和这一帧拼进同一个 AVPacket：两段各拷一次，不额外造 QByteArray
    const int config_size = static_cast<int>(pending_config_.size());
    const int total = config_size + size;

    av_packet_unref(packet_);
    if (av_new_packet(packet_, total) < 0)
    {
        *error = QStringLiteral("分配 %1 字节的包失败").arg(total);
        return false;
    }
    if (config_size > 0)
    {
        std::memcpy(packet_->data, pending_config_.constData(), static_cast<std::size_t>(config_size));
        pending_config_.clear();
    }
    std::memcpy(packet_->data + config_size, data, static_cast<std::size_t>(size));
    packet_->pts = pts_us;
    packet_->dts = pts_us;

    probe_.MarkPack();

    int ret = avcodec_send_packet(context_, packet_);
    if (ret == AVERROR(EAGAIN))
    {
        // 解码器内部队列满了，这个包没被收下：先把已经解好的帧取走腾出位置，再重送一次
        if (!DrainFrames(frames, error))
        {
            return false;
        }
        ret = avcodec_send_packet(context_, packet_);
    }
    if (ret < 0)
    {
        *error = QStringLiteral("送包失败：%1（码 %2，%3 字节）")
                     .arg(AvErrorText(ret))
                     .arg(ret)
                     .arg(total);
        return false;
    }

    probe_.MarkSend();

    if (!DrainFrames(frames, error))
    {
        return false;
    }

    probe_.EndFrame(hardware_);

    // 每秒报一次"硬件帧在飞几帧"：正常 0~3，一直往上涨说明有帧没被释放
    if (hw_trace_ && hw_trace_timer_.elapsed() >= 1000)
    {
        hw_trace_timer_.restart();
        qCInfo(qsc::base::lcStream) << "[hw] 在飞" << live_hw_frames_->load() << "帧";
    }
    return true;
}

// 硬解帧的包装：和软解的 WrapFrame 对称，只是这次交出去的是显存里的纹理而不是 CPU 平面
// owner 持有 AVFrame 的一份引用，保证渲染期间这张纹理不会被解码器拿去解下一帧
// 【架构】线程：解码线程｜输入：AV_PIX_FMT_D3D12 的 AVFrame（NV12 纹理，ID3D12Resource*）
// 输出：Frame{ texture + subresource + fence + fence_value + owner }，像素不出显存
// 同步：交出去之前 CPU 等一次 sync_ctx.fence（约 1.1ms），渲染线程拿到就是写完的
bool H264Decoder::WrapHardwareFrame(AVFrame *hardware_frame, Frame &frame, QString *error)
{
    // AV_PIX_FMT_D3D12 的约定：data[0] 指向 AVD3D12VAFrame
    auto *native = static_cast<AVD3D12VAFrame *>(reinterpret_cast<void *>(hardware_frame->data[0]));
    if (native == nullptr || native->texture == nullptr)
    {
        *error = QStringLiteral("d3d12va 帧没有纹理");
        return false;
    }

    AVFrame *keep = av_frame_alloc();
    if (keep == nullptr || av_frame_ref(keep, hardware_frame) < 0)
    {
        if (keep != nullptr)
        {
            av_frame_free(&keep);
        }
        *error = QStringLiteral("引用 d3d12va 帧失败");
        return false;
    }
    // 计数器共享出去：帧析构时减一，Close() 靠它判断"设备还有没有人用"
    const int live_now = live_hw_frames_->fetch_add(1) + 1;
    const bool trace = hw_trace_;
    if (trace)
    {
        qCInfo(qsc::base::lcStream) << "[hw] make" << static_cast<const void *>(keep) << "在飞" << live_now;
    }
    const auto live = live_hw_frames_;
    std::shared_ptr<const void> owner(keep, [live, trace](const void *raw)
    {
        if (trace)
        {
            // 打在 free 之前：万一这次 free 就是崩点，日志里已经留下是哪个指针
            qCInfo(qsc::base::lcStream) << "[hw] free" << raw << "在飞" << live->load();
        }
        AVFrame *frame_to_free = const_cast<AVFrame *>(static_cast<const AVFrame *>(raw));
        av_frame_free(&frame_to_free);
        live->fetch_sub(1);
    });

    NativeTexture texture;
    texture.texture = native->texture;                                                              // ID3D12Resource*
    texture.subresource = native->subresource_index;
    texture.fence = native->sync_ctx.fence;                                                         // 解码写完了没
    texture.fence_value = native->sync_ctx.fence_value;
    texture.width = hardware_frame->width;
    texture.height = hardware_frame->height;

    // 等 GPU 真正写完再交出去：这个等待放在解码线程，别丢给渲染线程。
    // 实测渲染线程等它会卡 1.25ms，而解码线程每帧只花 0.5ms，余量大得多
    WaitForDecodeFence(native->sync_ctx);

    frame = Frame(QSize(texture.width, texture.height), texture, owner, hardware_frame->pts);
    return true;
}

// 阻塞等解码围栏到指定值。围栏是 FFmpeg 的，事件用我们自己的，免得跟它的内部状态打架
bool H264Decoder::WaitForDecodeFence(const AVD3D12VASyncContext &sync)
{
    if (sync.fence == nullptr)
    {
        return true;
    }
    if (sync.fence->GetCompletedValue() >= sync.fence_value)
    {
        return true;                                                                                    // 绝大多数情况已经写完了
    }

    if (fence_event_ == nullptr)
    {
        fence_event_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (fence_event_ == nullptr)
        {
            if (auto *probe = VideoPipelineProbe::Current())
            {
                probe->Fence(0, "create");
            }
            return false;
        }
    }
    if (FAILED(sync.fence->SetEventOnCompletion(sync.fence_value, fence_event_)))
    {
        if (auto *probe = VideoPipelineProbe::Current())
        {
            probe->Fence(0, "register");
        }
        return false;
    }
    // 50ms 是兜底：真等不到也别把解码线程钉死，后面渲染时会再等一次
    const auto start = VideoPipelineProbe::Start();
    const DWORD result = ::WaitForSingleObject(fence_event_, 50);
    if (auto *probe = VideoPipelineProbe::Current())
    {
        probe->Fence(start, result == WAIT_OBJECT_0 ? nullptr : (result == WAIT_TIMEOUT ? "timeout" : "wait"));
    }
    return result == WAIT_OBJECT_0;
}

// 把解码器里已经解好的帧全取出来
// 【架构】线程：解码线程｜输入：AVCodecContext 里积压的 AVFrame
// 输出：硬解交给 WrapHardwareFrame（不读回），软解直接包成 Frame 走 CPU 三平面
// 同步：无额外同步，解出来的帧按返回顺序就是显示顺序
bool H264Decoder::DrainFrames(QVector<Frame> &frames, QString *error)
{
    for (;;)
    {
        // 每帧单独分配 AVFrame：所有权要交给 Frame 带走，不能复用同一个
        AVFrame *av_frame = av_frame_alloc();
        if (av_frame == nullptr)
        {
            *error = QStringLiteral("分配 AVFrame 失败");
            return false;
        }

        const int ret = avcodec_receive_frame(context_, av_frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
        {
            av_frame_free(&av_frame);
            return true;
        }
        if (ret < 0)
        {
            av_frame_free(&av_frame);
            *error = QStringLiteral("收帧失败：%1").arg(AvErrorText(ret));
            return false;
        }

        static bool format_logged = false;
        if (!format_logged)
        {
            format_logged = true;
            qCInfo(qsc::base::lcStream) << "[decode] 首帧格式" << av_frame->format
                                       << "（D3D12 = " << AV_PIX_FMT_D3D12 << "）";
        }

        // 硬解帧只有 d3d12va 一种；留到下一帧就可能被解码器池复用，必须当场把纹理转出去
        const bool is_hardware_frame = av_frame->format == AV_PIX_FMT_D3D12;
        if (is_hardware_frame)
        {
            Frame frame;
            QString wrap_error;
            const bool wrapped = WrapHardwareFrame(av_frame, frame, &wrap_error);
            // 纹理引用已经转给 Frame 的 owner
            av_frame_free(&av_frame);

            if (!wrapped)
            {
                *error = wrap_error;
                return false;
            }

            frames.append(frame);
            continue;
        }

        // 设备端软解固定吐 YUV420P；万一不是，说明编码参数被改过，早点报出来
        if (av_frame->format != AV_PIX_FMT_YUV420P)
        {
            const int format = av_frame->format;
            av_frame_free(&av_frame);
            *error = QStringLiteral("不是 YUV420P 也不是 NV12，格式 = %1").arg(format);
            return false;
        }

        frames.append(WrapFrame(av_frame));
    }
}

} // namespace qsc::stream
