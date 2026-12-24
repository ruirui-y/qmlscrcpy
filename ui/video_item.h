#pragma once

#include <QAtomicInt>
#include <QAtomicInteger>
#include <QElapsedTimer>
#include <QEvent>
#include <QMutex>
#include <QWaitCondition>
#include <QQuickRhiItem>
#include <QSize>

#include <atomic>
#include <deque>
#include <mutex>
#include <functional>
#include <memory>

#include <QSet>
#include <QVariantList>

#include "stream/frame.h"
#include "ui/frame_pacer.h"

namespace qsc::stream
{
class H264Decoder;
}

class QTimer;

#include "ui/frame_probe.h"
#include "ui/av_sync_probe.h"
#include "base/spsc_queue.h"
#include "ui/video_input.h"

class VideoItem : public QQuickRhiItem
{
    Q_OBJECT
    Q_PROPERTY(QSize frameSize READ FrameSize NOTIFY SigFrameSizeChanged)
    Q_PROPERTY(bool keepAspect READ KeepAspect WRITE SetKeepAspect NOTIFY SigKeepAspectChanged)
    Q_PROPERTY(QString decodeMode READ DecodeMode NOTIFY SigDecodeModeChanged)
    Q_PROPERTY(int fps READ Fps NOTIFY SigFpsChanged)

public:
    explicit VideoItem(QQuickItem *parent = nullptr);
    ~VideoItem() override;                                                                      // 放掉设备那份引用

    QQuickRhiItemRenderer *createRenderer() override;

    QSize FrameSize() const;                                                                    // 最近一帧的尺寸，QML 里用来显示和算宽高比
    bool KeepAspect() const;
    int Fps() const;
    QString DecodeMode() const;

    void SetKeepAspect(bool keep_aspect);
#pragma region input // 输入：全部转发到 VideoInput，别在这里加逻辑
    void SetWheelMode(const QString &mode) { input_->SetWheelMode(mode); }
    void SetDragPixels(int pixels) { input_->SetDragPixels(pixels); }
    void SetDragScale(double scale) { input_->SetDragScale(scale); }
    void SetPinchModifier(const QString &modifier) { input_->SetPinchModifier(modifier); }
    bool IsPinching() const { return input_->IsPinching(); }
    void SetMapMode(int mode) { input_->SetMapMode(mode); }
    int MapMode() const { return input_->MapMode(); }
    void SetKeyMapPath(const QString &path) { input_->SetKeyMapPath(path); }
    QVariantList KeyMapItems() const { return input_->KeyMapItems(); }
    int AddKeyMapItem(int type, const QString &key, double x, double y, const QString &label)
    {
        return input_->AddKeyMapItem(type, key, x, y, label);
    }
    void MoveKeyMapItem(int index, double x, double y) { input_->MoveKeyMapItem(index, x, y); }
    void RemoveKeyMapItem(int index) { input_->RemoveKeyMapItem(index); }
    void SetSteerKeys(int index, const QString &up, const QString &down, const QString &left, const QString &right)
    {
        input_->SetSteerKeys(index, up, down, left, right);
    }
    void SetClickerInterval(int ms) { input_->SetClickerInterval(ms); }
    int ClickerInterval() const { return input_->ClickerInterval(); }
    void BeginKeyRecord(int index) { input_->BeginKeyRecord(index); }
    bool Recording() const { return input_->Recording(); }
    void BindRecordedKey(int qt_key) { input_->BindRecordedKey(qt_key); }
    void SaveKeyMap() { input_->SaveKeyMap(); }
    // 基类事件转发：VideoInput 不是 QQuickItem 的子类，只能通过画布调回基类实现
    void BaseMousePress(QMouseEvent *event) { QQuickRhiItem::mousePressEvent(event); }
    void BaseMouseMove(QMouseEvent *event) { QQuickRhiItem::mouseMoveEvent(event); }
    void BaseMouseRelease(QMouseEvent *event) { QQuickRhiItem::mouseReleaseEvent(event); }
    void BaseWheel(QWheelEvent *event) { QQuickRhiItem::wheelEvent(event); }
    void BaseKeyPress(QKeyEvent *event) { QQuickRhiItem::keyPressEvent(event); }
    void BaseKeyRelease(QKeyEvent *event) { QQuickRhiItem::keyReleaseEvent(event); }
    void TakeFocus() { forceActiveFocus(); }
#pragma endregion

    // 视频线程调：把最新一帧放进来（引用计数，不拷像素），旧的直接丢掉
    void Present(const qsc::stream::Frame &frame);

    void Clear();                                                                               // 断开连接时调：清队列 + 让渲染线程丢掉手里那帧
    bool TakeDropHeldFrame() { return drop_held_frame_.exchange(false); }                       // 渲染线程问：要不要把手里的帧放掉

    // 渲染线程 synchronize() 里调：取走最新一帧，没有就返回无效帧
    qsc::stream::Frame TakePendingFrame(FrameTracePtr *trace_out, qint64 *arrive_us_out);
    void BeginSyncPass() { probe_->BeginSyncPass(); }                                           // 一轮 synchronize 开始
    qint64 SyncStartUs() const { return probe_->SyncStartUs(); }
    void EndSyncPass(qint64 sync_start_us, qint64 arrive_us, const FrameTracePtr &trace) { probe_->EndSyncPass(sync_start_us, arrive_us, trace); }
    void MarkRenderEnd(qint64 draw_start_us, const FrameTracePtr &trace) { probe_->OnRenderEnd(draw_start_us, trace); }
    void MarkSwapped() { probe_->OnSwapped(); }
    // 队列深度：界面里改了立刻生效，不用重连
    void SetPendingMax(int frames) { pending_max_.store(qBound(0, frames, kQueueMaxLimit)); }
    int PendingMax() const { return pending_max_.load(); }
    void SetPacingMs(int ms) { pacing_ms_ = qBound(0, ms, 8); }
    void NotifyClick(const QPointF &item_pos, const QPoint &device_pos);                        // 按下时通知界面画标记（顺带记日志）
    // 渲染 pass 去向：这四种计数是用来区分"画完没交换"和"提前 return"的
    void MarkRenderPass() { probe_->MarkRenderPass(); }
    void MarkDrawn() { probe_->MarkDrawn(); }
    void MarkPipelineFail() { probe_->MarkPipelineFail(); }
    void MarkConvertFail() { probe_->MarkConvertFail(); }
    void MarkNoFramePass() { probe_->MarkNoFramePass(); }                                       // 取走一帧：取走≠上屏
    // 转色耗时交给探针统计
    void RecordConvert(qint64 record_us, qint64 wait_us) { probe_->RecordConvert(record_us, wait_us); }
    // 音频时钟：返回"声卡此刻正在播的 PTS"，没开音频时返回 0（同步探针会跳过）
    void SetAudioClockGetter(std::function<qint64()> getter) { audio_clock_ = std::move(getter); }
    void RecordSync(qint64 video_pts_us) { if (audio_clock_) { sync_probe_->OnFramePresented(video_pts_us, audio_clock_()); } }
    qint64 ClockUs() const { return probe_->NowUs(); }
    void SetPassArriveUs(qint64 arrive_us) { probe_->SetPassArrive(arrive_us); }
    void SetPassSyncUs(qint64 sync_us) { probe_->SetPassSync(sync_us); }

    // 渲染线程调：把 Qt RHI 的 D3D12 设备交过来（内部 AddRef，画布持有一份）
    void ProvideDevice(void *device);
    std::shared_ptr<void> WaitForDevice();

    // 解码器归画布：一个窗口一条视频管线，窗口没了解码器才没
    qsc::stream::H264Decoder *Decoder(bool hardware, int soft_threads);                         // 懒创建，参数由控制器传，不负责 Open
    void CloseDecoder();                                                                        // 断开连接时关掉，画布还在

signals:
    void SigFrameSizeChanged();
    // 鼠标按下：把"画布坐标"和"换算出的设备坐标"一起抛给 QML，画一个落点标记
    void SigClicked(qreal x, qreal y, int device_x, int device_y);
    void SigKeepAspectChanged();
    void SigFpsChanged();
    void SigDecodeModeChanged();
    void SigControlMessageReady(const QByteArray &message);                                     // 鼠标键盘翻好的控制消息，交给控制器发出去
    void SigPinchingChanged();                                                                  // 捏合开始或结束，界面用它显示双手状态
    void SigMapModeChanged();                                                                   // 映射模式变了，工具栏和叠加层跟着切
    void SigKeyMapChanged();                                                                    // 键位列表变了，叠加层重画
    void SigRecordingChanged();                                                                 // 进入或退出按键录制

protected:
    // Qt5 叫 geometryChanged，Qt6 改名成 geometryChange，参数含义没变
    void geometryChange(const QRectF &new_geometry, const QRectF &old_geometry) override;

    // 挂在窗口上的两个信号只在这里接一次：放到每帧的队列回调里会在 Qt6 下重入
    void componentComplete() override;

    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;

private:
    void RequestFrameUpdate(qint64 target = 0);
    qsc::ui::FramePacer pacer_;
    int pacing_ms_ = 0;                                                                        // 仅在启动视频线程前配置
    QTimer *pace_timer_ = nullptr;
    std::atomic<bool> update_posted_{false};
    std::atomic<int> merged_updates_{0};
    const bool trace_gui_ = qEnvironmentVariableIntValue("QS_TRACE_GUI") == 1;
    qint64 last_tick_us_ = 0;
    qint64 max_tick_us_ = 0;
    qint64 max_update_us_ = 0;
    int updates_ = 0;
    int slow_ticks_ = 0;

    void NotifyFrameSize();                                                                     // GUI 线程：帧尺寸变了才发信号

    // 待上屏队列：最多 kPendingMax 帧，满了丢最旧的。
    // 5 帧 = 最坏 41.6ms 额外延迟（120Hz），换来把"晚到一两个 vsync"的帧排进去，而不是直接扔掉
    static constexpr int kQueueMaxLimit = 30;                                                   // 上限，防止配置写疯了把延迟拖成秒级
    struct PendingFrame
    {
        qsc::stream::Frame frame;                                                               // 解码后的画面
        qint64 arrive_us = 0;                                                                   // 到达画布的时刻
        FrameTracePtr trace;                                                                    // 事件记录（只在开追踪时有）
    };
    // 单生产者（视频线程）单消费者（渲染线程）无锁队列：容量 32，可用 31 格，够配置上限 30
    qsc::base::SpscQueue<PendingFrame, 32> pending_;
    // 这把锁不是给队列本身用的，是给"丢旧帧"用的：解码线程会替渲染线程把旧帧扔掉，
    // 那一瞬间队列就有两个消费者，SPSC 的前提没了（2026-12-02 的重复释放就是这么来的）
    mutable std::mutex queue_mutex_;
    std::atomic<int> pending_max_{2};                                                           // 队列上限帧数，0 = 只留最新一帧
    std::atomic<bool> drop_held_frame_{false};                                                  // 断开时置位：渲染线程下一次 synchronize 把 native_frame_ 放掉
    std::size_t pending_peak_ = 0;                                                              // 这一秒队列水位峰值，探针用
    // 帧尺寸拆成两个原子量：最后那层锁就是为了它，宽高分开读最多让宽高比错一帧，无害
    std::atomic<int> frame_w_{0};                                                               // 最近一帧宽
    std::atomic<int> frame_h_{0};                                                               // 最近一帧高
    QSize notified_size_;                                                                       // 已经通知给 QML 的尺寸
    std::atomic<bool> keep_aspect_{false};                                                      // true 保持宽高比居中，false 拉满
    std::shared_ptr<FrameProbe> probe_;                                                         // 交换回调只持有探针，不访问已析构的画布
    qsc::ui::AvSyncProbe *sync_probe_ = nullptr;                                                // 埋点：音视频偏差（只测不改行为）
    std::function<qint64()> audio_clock_;                                                       // 取"声卡正在播的 PTS"，没开音频时为空
    VideoInput *input_ = nullptr;                                                               // 输入：鼠标/键盘/键位映射/连点

    std::unique_ptr<qsc::stream::H264Decoder> decoder_;                                         // 本窗口的解码器

    enum class DecodePath { Unknown, Cpu, Gpu };
    std::atomic<DecodePath> decode_path_{DecodePath::Unknown};
    QMutex device_mutex_;
    QWaitCondition device_ready_;
    std::shared_ptr<void> d3d_device_;

    bool swap_hooked_ = false;                                                                  // frameSwapped 只接一次
    QTimer *fps_timer_ = nullptr;                                                               // 每秒结算统计
    QTimer *keymap_tick_timer_ = nullptr;                                                       // 摇杆心跳，100ms
    QTimer *keymap_poll_timer_ = nullptr;                                                       // 16ms 轮询物理按键
    QTimer *clicker_timer_ = nullptr;                                                           // 连点，10ms
    QTimer *pinch_watch_timer_ = nullptr;                                                       // 250ms 捏合兜底
};
