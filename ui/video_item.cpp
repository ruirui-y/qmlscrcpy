#include "ui/video_item.h"

#include "stream/video_traffic.h"
#include "stream/h264_decoder.h"
#include "ui/video_input.h"
#include "ui/video_rhi_renderer.h"

#include <QDebug>
#include <QDeadlineTimer>
#include <QGuiApplication>

#include <QThread>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QMutexLocker>
#include <QDir>
#include <QFileInfo>
#include <QKeySequence>
#include <QCursor>
#include <QTimer>
#include <QQuickWindow>
#include <windows.h>
#include <unknwn.h>                                                                              // IUnknown：设备引用计数

#include <cstring>

#include "base/log.h"

// Release 里不定义这个宏，下面的每帧追踪代码整段不会被编进去

using qsc::stream::Frame;

namespace
{

constexpr quint64 kClickerPointerId = 99;                                                       // 连点专用手指，避开鼠标和映射键

// 这两个和 video_item_input.cpp 各留一份：匿名命名空间是内部链接，两个 TU 互不影响
quint8 ActionCode(qsc::input::KeyMapAction::Kind kind)
{
    switch (kind)
    {
    case qsc::input::KeyMapAction::Kind::Up:
        return 1;
    case qsc::input::KeyMapAction::Kind::Move:
        return 2;
    case qsc::input::KeyMapAction::Kind::Down:
    default:
        return 0;
    }
}

bool ModifierDownNow(const QString &modifier)
{
    const auto down = [](int vk) { return (::GetAsyncKeyState(vk) & 0x8000) != 0; };
    if (modifier == QStringLiteral("none"))
    {
        return false;
    }
    if (modifier == QStringLiteral("alt"))
    {
        return down(VK_MENU);
    }
    if (modifier == QStringLiteral("shift"))
    {
        return down(VK_SHIFT);
    }
    if (modifier == QStringLiteral("ctrl_alt"))
    {
        return down(VK_CONTROL) && down(VK_MENU);
    }
    return down(VK_CONTROL);
}

} // namespace

VideoItem::VideoItem(QQuickItem *parent) : QQuickRhiItem(parent)
{
    probe_ = std::make_shared<FrameProbe>();
    sync_probe_ = new qsc::ui::AvSyncProbe();
    input_ = new VideoInput(this);
    QObject::connect(input_, &VideoInput::SigControlMessage, this, &VideoItem::SigControlMessageReady);
    QObject::connect(input_, &VideoInput::SigPinchingChanged, this, &VideoItem::SigPinchingChanged);
    QObject::connect(input_, &VideoInput::SigMapModeChanged, this, &VideoItem::SigMapModeChanged);
    QObject::connect(input_, &VideoInput::SigKeyMapChanged, this, &VideoItem::SigKeyMapChanged);
    QObject::connect(input_, &VideoInput::SigRecordingChanged, this, &VideoItem::SigRecordingChanged);
    setFlag(QQuickItem::ItemHasContents, true);
    setAcceptedMouseButtons(Qt::LeftButton);                                                    // 只认左键：右键留给后面做菜单

    // Present 合并尚未执行的重绘通知，尺寸变化独立通知。
    pace_timer_ = new QTimer(this);
    pace_timer_->setSingleShot(true);
    pace_timer_->setTimerType(Qt::PreciseTimer);
    QObject::connect(pace_timer_, &QTimer::timeout, this, [this]() { update(); });

    // 每秒结算一次：到达 / 上屏 / 丢帧率 / 延迟分布
    fps_timer_ = new QTimer(this);
    fps_timer_->setInterval(1000);
    QObject::connect(fps_timer_, &QTimer::timeout, this, [this]()
    {
        const auto start = trace_gui_ ? probe_->NowUs() : 0;
        probe_->ReportSecond();
        if (trace_gui_)
        {
            const auto report_us = probe_->NowUs() - start;
            const auto log = qsc::base::TakeLogTimings();
            qInfo() << "[gui-probe] us end tickMax tick50 updateMax updates merged report fileMax outputMax"
                    << start << max_tick_us_ << slow_ticks_ << max_update_us_ << updates_ << merged_updates_.exchange(0)
                    << report_us << log.file_us << log.output_us;
            max_tick_us_ = max_update_us_ = 0;
            updates_ = slow_ticks_ = 0;
        }
        emit SigFpsChanged();
    });
    fps_timer_->start();

    // 摇杆心跳：部分设备会把完全静止的触摸判成别的状态，每 100ms 补一条同样的 MOVE
    keymap_tick_timer_ = new QTimer(this);
    keymap_tick_timer_->setInterval(100);
    QObject::connect(keymap_tick_timer_, &QTimer::timeout, this, [this]() { input_->TickKeymap(); });
    keymap_tick_timer_->start();

    // 映射键用轮询判断按下/松开：Qt 的自动重复事件在 Windows 上不可信，成对的 Press/Release 会互相干扰
    keymap_poll_timer_ = new QTimer(this);
    keymap_poll_timer_->setInterval(16);
    QObject::connect(keymap_poll_timer_, &QTimer::timeout, this, [this]()
    {
        if (trace_gui_)
        {
            const auto now = probe_->NowUs();
            if (last_tick_us_)
            {
                const auto gap = now - last_tick_us_;
                max_tick_us_ = qMax(max_tick_us_, gap);
                slow_ticks_ += gap >= 50000;
            }
            last_tick_us_ = now;
        }
        input_->TickKeymapPoll();
    });
    keymap_poll_timer_->start();

    // 连点：按住空格时按设定间隔在鼠标位置连续点击
    clicker_timer_ = new QTimer(this);
    clicker_timer_->setInterval(10);
    QObject::connect(clicker_timer_, &QTimer::timeout, this, [this]() { input_->TickClicker(); });
    clicker_timer_->start();

    // 松开修饰键时要抬两指，但窗口没焦点时收不到 keyRelease，所以每 250ms 问一次键盘状态兜底
    pinch_watch_timer_ = new QTimer(this);
    pinch_watch_timer_->setInterval(250);
    QObject::connect(pinch_watch_timer_, &QTimer::timeout, this, [this]() { input_->TickPinchWatch(); });
    pinch_watch_timer_->start();
}

VideoItem::~VideoItem()
{
    probe_ = nullptr;
    delete sync_probe_;
    sync_probe_ = nullptr;
}

QQuickRhiItemRenderer *VideoItem::createRenderer()
{
    return new VideoRhiRenderer(const_cast<VideoItem *>(this));
}

QSize VideoItem::FrameSize() const
{
    return QSize(frame_w_.load(), frame_h_.load());
}

bool VideoItem::KeepAspect() const
{
    return keep_aspect_.load();
}

int VideoItem::Fps() const
{
    return probe_->Fps();
}

QString VideoItem::DecodeMode() const
{
    switch (decode_path_.load())
    {
    case DecodePath::Gpu: return QStringLiteral("GPU");
    case DecodePath::Cpu: return QStringLiteral("CPU");
    default: return {};
    }
}

// 开关等比缩放，变了要重绘一次
void VideoItem::SetKeepAspect(bool keep_aspect)
{
    if (keep_aspect_.exchange(keep_aspect) == keep_aspect)
    {
        return;
    }
    emit SigKeepAspectChanged();
    update();
}

// 视频线程调：存下最新一帧，等渲染线程来取
void VideoItem::Present(const Frame &frame)
{
    if (!frame.IsValid())
    {
        return;
    }

    // 以实际输出帧为准，硬解配置开启时仍可能收到 CPU 帧。
    const auto path = frame.HasNative() ? DecodePath::Gpu : DecodePath::Cpu;
    if (decode_path_.load() != path)
    {
        decode_path_.store(path);
        qInfo() << "[decode] 实际解码" << DecodeMode();
        QMetaObject::invokeMethod(this, &VideoItem::SigDecodeModeChanged, Qt::QueuedConnection);
    }

    const FrameArrival arrival = probe_->OnFrameArrived();
    const FrameTracePtr trace = arrival.trace;
    if (trace)
    {
        trace->pts_us = frame.PtsUs();
    }

    FrameTracePtr dropped_trace;
    qint64 dropped_alive_us = 0;
    bool size_changed = false;
    {
        // 丢旧帧必须和渲染线程的取帧互斥：两边都会 Pop，同一格会被 move 两次，
        // 而 shared_ptr 的移动不加引用计数 —— 会出现两个持有者共用一个计数
        std::lock_guard<std::mutex> lock(queue_mutex_);

        // 队列上限来自配置：0 表示"只留最新一帧"，这时每来一帧都要把旧的扔掉
        const int limit = pending_max_.load();
        PendingFrame old;
        if (limit <= 0)
        {
            while (pending_.Pop(&old))
            {
                if (probe_->Enabled() && old.trace)
                {
                    dropped_trace = old.trace;
                    dropped_alive_us = arrival.now_us - old.trace->arrive_us;
                }
                probe_->MarkDropped();
            }
        }
        else
        {
            // 队列满：丢最旧的那帧（保留最新的画面，延迟不被拖长）
            while (pending_.Size() >= static_cast<std::size_t>(limit) && pending_.Pop(&old))
            {
                if (probe_->Enabled() && old.trace)
                {
                    dropped_trace = old.trace;
                    dropped_alive_us = arrival.now_us - old.trace->arrive_us;
                }
                probe_->MarkDropped();
            }
        }
    }

    size_changed = QSize(frame_w_.load(), frame_h_.load()) != frame.Size();
    PendingFrame entry;
    entry.frame = frame;
    entry.arrive_us = arrival.now_us;
    entry.trace = trace;
    pending_.Push(entry);
    frame_w_.store(frame.Size().width());
    frame_h_.store(frame.Size().height());

    probe_->MarkArrived();
    probe_->OnQueueDepth(static_cast<int>(pending_.Size()));                                    // 队列水位
    probe_->OnVideoPts(frame.PtsUs());                                                          // 设备端出帧节奏

    // 尺寸变了（设备旋转）才通知 QML；emit 只能在 GUI 线程做，投递一次
    if (size_changed)
    {
        QMetaObject::invokeMethod(this, [this]() { NotifyFrameSize(); }, Qt::QueuedConnection);
    }

    // 被丢掉的那帧当场结算：它从到达到被丢弃活了多久
    if (dropped_trace)
    {
        probe_->OnReplaced(dropped_trace, dropped_alive_us);
    }

    const auto target = pacing_ms_ > 0
        ? pacer_.Schedule(frame.PtsUs(), arrival.now_us, pending_max_.load() > 0 ? pacing_ms_ : 0)
        : 0;
    RequestFrameUpdate(target);
}

// 最多挂一个 GUI 回调。先清标志再 update，回调执行期间到达的帧仍可触发下一次重绘。
void VideoItem::RequestFrameUpdate(qint64 target)
{
    if (update_posted_.exchange(true))
    {
        if (trace_gui_)
        {
            ++merged_updates_;
        }
        return;
    }
    const auto posted = trace_gui_ ? probe_->NowUs() : 0;
    QMetaObject::invokeMethod(this, [this, posted, target]()
    {
        update_posted_.store(false);
        if (trace_gui_)
        {
            max_update_us_ = qMax(max_update_us_, probe_->NowUs() - posted);
            ++updates_;
        }
        // 只推迟孤立的早到帧。已有积压或目标时间已过时直接请求绘制，不阻塞读线程。
        const auto delay = pacing_ms_ && target ? (target - probe_->NowUs()) / 1000 : 0;
        if (delay > 0 && pending_max_.load() > 0 && pending_.Size() == 1)
        {
            if (!pace_timer_->isActive())
            {
                pace_timer_->start(static_cast<int>(delay));
            }
            return;
        }
        if (pace_timer_->isActive())
        {
            pace_timer_->stop();
        }
        update();
    }, Qt::QueuedConnection);
}

// 渲染线程调：取走最新一帧（连它的到达时刻和事件记录），没有就返回无效帧
Frame VideoItem::TakePendingFrame(FrameTracePtr *trace_out, qint64 *arrive_us_out)
{
    PendingFrame entry;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (!pending_.Pop(&entry))
        {
            return Frame();
        }
    }
    // 合并的是通知，队列仍逐帧消费。最后一批到达后即使源静止，也要把尾帧画出来。
    if (pending_.Size() > 0)
    {
        RequestFrameUpdate();
    }
    if (trace_out != nullptr)
    {
        *trace_out = entry.trace;
    }
    if (arrive_us_out != nullptr)
    {
        *arrive_us_out = entry.arrive_us;
    }
    return entry.frame;
}

// 渲染线程调：把 Qt RHI 的 D3D12 设备存下来。FFmpeg 关闭硬件上下文时会 Release 这个设备，
// 所以我们必须自己先 AddRef 留住一份，否则 Qt 的设备会被提前销毁。
void VideoItem::ProvideDevice(void *device)
{
    if (device == nullptr)
    {
        return;
    }

    QMutexLocker locker(&device_mutex_);
    if (d3d_device_.get() == device)
    {
        return;
    }
    reinterpret_cast<IUnknown *>(device)->AddRef();
    d3d_device_.reset(device, [](void *ptr) { reinterpret_cast<IUnknown *>(ptr)->Release(); });
    qInfo() << "[rhi] 设备已交给画布" << device;
    device_ready_.wakeAll();
}

// 仅视频线程等待。正常启动由渲染器唤醒，窗口一直不可见时允许退回软解。
std::shared_ptr<void> VideoItem::WaitForDevice()
{
    QDeadlineTimer deadline(3000);
    QMutexLocker locker(&device_mutex_);
    while (!d3d_device_ && !QThread::currentThread()->isInterruptionRequested())
    {
        if (deadline.hasExpired())
        {
            qWarning() << "[decode] 等待画布 D3D12 设备超时 (3000 ms)";
            break;
        }
        // 分段检查断开请求，不能让 Stop 等到整个超时结束。
        device_ready_.wait(&device_mutex_, static_cast<unsigned long>(qMin<qint64>(50, deadline.remainingTime())));
    }
    return d3d_device_;
}

// 重连时即使复用画布和解码器，也要重新应用当前设置。
qsc::stream::H264Decoder *VideoItem::Decoder(bool hardware, int soft_threads)
{
    if (!decoder_)
    {
        decoder_ = std::make_unique<qsc::stream::H264Decoder>();
    }
    decoder_->SetHardwareAllowed(hardware);
    decoder_->SetSoftThreads(soft_threads);
    return decoder_.get();
}

// 断开连接时关掉解码器，但画布还在（重连时要能再开）
void VideoItem::CloseDecoder()
{
    if (decoder_ != nullptr)
    {
        decoder_->Close();
    }
}

void VideoItem::Clear()
{
    pace_timer_->stop();
    pacer_ = {};
    if (decode_path_.exchange(DecodePath::Unknown) != DecodePath::Unknown)
    {
        emit SigDecodeModeChanged();
    }
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        pending_.Clear();                                                                       // 断开时清空待上屏队列（此时读线程已停）
    }
    drop_held_frame_.store(true);                                                               // 让渲染线程把手里那帧也放掉
    // 断开时把按键重复计数一起清掉，下次连接不会从第 3 次重复开始
    input_->ResetKeys();
    update();
}

// GUI 线程：帧尺寸变了才通知 QML（由 Present 投递过来，不再轮询）
// 鼠标按下：给界面一个落点标记，并在开了 QS_TRACE_CLICKS 时把换算过程打进日志。
// 日志里同时有画布尺寸、帧尺寸和换算结果，长时间使用后如果点击变偏，拿两行一比就能看出是哪一项变了。
void VideoItem::NotifyClick(const QPointF &item_pos, const QPoint &device_pos)
{
    static const bool trace = qEnvironmentVariableIntValue("QS_TRACE_CLICKS") == 1;
    if (trace)
    {
        const QSize frame = FrameSize();
        qCInfo(qsc::base::lcStream).nospace()
            << "[click] 画布 " << width() << "x" << height() << " 帧 " << frame.width() << "x" << frame.height()
            << " 等比 " << (KeepAspect() ? "是" : "否") << " 点击 (" << item_pos.x() << ", " << item_pos.y()
            << ") -> 设备 (" << device_pos.x() << ", " << device_pos.y() << ")";
    }
    emit SigClicked(item_pos.x(), item_pos.y(), device_pos.x(), device_pos.y());
}

void VideoItem::NotifyFrameSize()
{
    const QSize current_size(frame_w_.load(), frame_h_.load());

    if (current_size != notified_size_)
    {
        notified_size_ = current_size;
        emit SigFrameSizeChanged();
    }
}

void VideoItem::geometryChange(const QRectF &new_geometry, const QRectF &old_geometry)
{
    QQuickItem::geometryChange(new_geometry, old_geometry);
    // 画布尺寸变了，FBO 也要跟着变，请一次重绘让渲染线程重新拿尺寸
    update();
}

// 组件树建好后窗口才一定有：交换缓冲和同步起点的两个信号只在这里接一次。
// 之前放在每帧的队列回调里，Qt6 下 update() 会同步进渲染循环再回到这里，栈直接爆掉
void VideoItem::componentComplete()
{
    QQuickRhiItem::componentComplete();

    if (window() == nullptr)
    {
        return;
    }

    QObject::connect(window(), &QQuickWindow::sceneGraphInvalidated, this, [this]()
    {
        QMutexLocker locker(&device_mutex_);
        d3d_device_.reset();
    }, Qt::DirectConnection);

    // 在交换信号发出时就结账，不能等 GUI 排队回来再读下一轮的帧。
    QObject::connect(window(), &QQuickWindow::frameSwapped, this, [probe = probe_]()
    {
        probe->OnSwapped();
    }, Qt::DirectConnection);
}

#pragma region input // Qt 事件转发到 VideoInput
void VideoItem::mousePressEvent(QMouseEvent *event) { input_->OnMousePress(event); }
void VideoItem::mouseMoveEvent(QMouseEvent *event) { input_->OnMouseMove(event); }
void VideoItem::mouseReleaseEvent(QMouseEvent *event) { input_->OnMouseRelease(event); }
void VideoItem::wheelEvent(QWheelEvent *event) { input_->OnWheel(event); }
void VideoItem::keyPressEvent(QKeyEvent *event) { input_->OnKeyPress(event); }
void VideoItem::keyReleaseEvent(QKeyEvent *event) { input_->OnKeyRelease(event); }
#pragma endregion
