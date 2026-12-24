#pragma once

// 渲染侧埋点：帧序号、逐帧追踪、延迟/间隔分档、每秒统计。
// 从 VideoItem 剥离出来，画布只负责"交帧"，统计与打印全在这里。
//
// 开关：环境变量 QS_TRACE_FRAMES=1 才逐帧打印。

#include <QAtomicInteger>
#include <QElapsedTimer>
#include <QSize>
#include <QString>

#include <memory>
#include <mutex>

class QMutex;

// 一帧在管道里的事件记录；只在开了逐帧追踪时创建
struct FrameTrace
{
    qint64 pts_us = 0;                                                                          // 手机媒体时间，不减电脑时间
    qint64 taken_us = 0;                                                                        // 渲染线程拿到帧
    qint64 draw_start_us = 0;                                                                   // 开始绘制
    quint64 id = 0;                                                                             // 帧序号
    qint64 arrive_us = 0;                                                                       // 到达画布的时刻
    qint64 gap_us = 0;                                                                          // 与上一帧的到达间隔
    qint64 sync_us = 0;                                                                         // synchronize 耗时
    qint64 draw_us = 0;                                                                         // render 里绘制耗时
    qint64 swap_us = 0;                                                                         // 提交到 frameSwapped 的间隔
    qint64 render_end_us = 0;                                                                   // render 结束时刻
    qint64 swap_gap_us = 0;                                                                     // 上屏间隔
    bool printed = false;                                                                       // 同一帧只打一次
};

using FrameTracePtr = std::shared_ptr<FrameTrace>;

// 一帧到画布时的公共前置结果：调用方不用再自己取时刻、算间隔
struct FrameArrival
{
    qint64 now_us = 0;                                                                          // 这一帧到达的时刻
    qint64 gap_us = 0;                                                                          // 与上一帧的到达间隔
    FrameTracePtr trace;                                                                        // 没开逐帧追踪时为空
};

class FrameProbe
{
public:
    FrameProbe();
    ~FrameProbe();

    bool Enabled() const { return trace_enabled_; }
    qint64 NowUs() const;

    // ---- 视频线程 ----
    FrameArrival OnFrameArrived();                                                              // 到帧统一入口：取时刻、算间隔、分档、建追踪记录
    void MarkArrived();
    void MarkTaken();                                                                           // 被 synchronize 取走（取走 ≠ 上屏，窗口不可见会卡在这一步）
    void MarkDropped();
    void OnReplaced(const FrameTracePtr &trace, qint64 alive_us);                               // 被新帧顶掉的旧帧
    // 渲染 pass 的去向：区分"画完了但没交换"和"提前 return"，别再把三种情况混成一个数
    void MarkRenderPass();
    void MarkDrawn();
    void MarkPipelineFail();
    void MarkConvertFail();
    void MarkNoFramePass();
    void OnQueueDepth(int depth);                                                               // 待上屏队列水位，看它是不是一直顶在满格
    void OnVideoPts(qint64 pts_us);                                                             // 设备端时间戳：用来量手机真实的出帧间隔

    // ---- 渲染线程 ----
    void BeginSyncPass();                                                                       // 一轮 synchronize 开始
    qint64 SyncStartUs() const { return sync_start_us_; }
    void SetPassArrive(qint64 arrive_us) { pass_arrive_us_.storeRelaxed(arrive_us); }
    void SetPassSync(qint64 sync_us) { pass_sync_us_.storeRelaxed(sync_us); }
    void EndSyncPass(qint64 sync_start_us, qint64 arrive_us, const FrameTracePtr &trace);       // 一轮 synchronize 收尾：记到达时刻与耗时
    void OnRenderEnd(qint64 draw_start_us, const FrameTracePtr &trace);
    void OnSwapped();                                                                           // frameSwapped
    void RecordConvert(qint64 record_us, qint64 wait_us);                                       // 转色耗时累计，每 2 秒打一行

    // ---- 每秒结算（GUI 线程）----
    void ReportSecond();

    // 帧率展示：上一秒算出来的值
    int Fps() const { return fps_; }

private:
    // 上面三个入口的零件：只有 OnFrameArrived / EndSyncPass 会用
    FrameTracePtr BeginFrame(qint64 arrive_us, qint64 gap_us);                                  // 建追踪记录（未开追踪返回空）
    qint64 TakeArrivalGap(qint64 now_us);                                                       // 算与上一帧的到达间隔
    void AccountGap(qint64 gap_us);                                                             // 到达间隔分档

    std::mutex pts_mutex_;                                                                      // 视频线程写，GUI 线程取快照
    qint64 report_us_ = 0;                                                                      // 上次统计边界
    bool drawn_new_ = false;                                                                    // 本轮确实绘制了新帧
    QAtomicInt repeats_{0};                                                                     // 没有对应新帧的窗口交换
    QAtomicInt long_latency_{0};                                                                // 画布到交换至少 100ms
    QAtomicInt long_arrivals_{0};                                                               // 到达间隔至少一秒
    QAtomicInt long_swaps_{0};                                                                  // 新帧交换间隔至少一秒

    bool trace_enabled_ = false;
    bool convert_report_ = false;                                                               // 转色统计是否打印（QS_TRACE_FRAMES=1）
    quint64 next_frame_id_ = 0;

    qint64 convert_record_us_ = 0;                                                              // 累计：录命令 + 提交
    qint64 convert_wait_us_ = 0;                                                                // 累计：CPU 等自己的围栏
    int convert_frames_ = 0;                                                                    // 这一轮统计了几帧
    QElapsedTimer convert_timer_;                                                               // 距上次打印过了多久

    FrameTracePtr swapped_trace_;                                                               // 刚提交完、等着打印的那一帧

    QAtomicInt frames_arrived_;
    QAtomicInt frames_taken_{0};
    QAtomicInt render_pass_{0};                                                                 // 进入 render 的次数
    QAtomicInt render_drawn_{0};                                                                // 画完并提交的次数
    QAtomicInt pipe_fail_{0};                                                                   // 管线未就绪就返回
    QAtomicInt conv_fail_{0};                                                                   // 转色失败
    QAtomicInt no_frame_{0};                                                                    // 没有待画帧的空 pass                                                                // 取走计数：和上屏数的差就是"取走但没画出来"
    QAtomicInt frames_swapped_{0};
    QAtomicInt frames_dropped_{0};
    QAtomicInt lat_lt1_{0};
    QAtomicInt lat_1_2_{0};
    QAtomicInt lat_2_3_{0};
    QAtomicInt lat_gt3_{0};
    QAtomicInt gap_lt85_{0};
    QAtomicInt gap_85_17_{0};
    QAtomicInt gap_17_34_{0};
    QAtomicInt gap_gt34_{0};
    QAtomicInt swap_lt85_{0};
    QAtomicInt swap_85_17_{0};
    QAtomicInt swap_17_34_{0};
    QAtomicInt swap_gt34_{0};

    int fps_last_taken_ = 0;                                                                    // 上一次结算时的取走总数
    qint64 last_swap_us_ = 0;
    qint64 last_pts_us_ = 0;                                                                    // 上一帧的设备端 PTS，算手机出帧间隔
    qint64 pts_sum_us_ = 0;                                                                     // 这一秒的 PTS 间隔累计，算平均
    int pts_samples_ = 0;                                                                       // 这一秒参与统计的间隔数
    // 分档细化到 1ms 以内：120Hz 是 8.33ms、60Hz 是 16.67ms，粗档看不出"到底踩在哪"
    QAtomicInt queue_max_{0};                                                                   // 本窗观测到的最大深度
    int pts_lt6_ = 0;                                                                           // <6ms（比 120Hz 还快，多见于连发）
    int pts_6_75_ = 0;                                                                          // 6~7.5ms
    int pts_75_88_ = 0;                                                                         // 7.5~8.8ms（正对 120Hz）
    int pts_88_10_ = 0;                                                                         // 8.8~10ms
    int pts_10_14_ = 0;                                                                         // 10~14ms
    int pts_14_18_ = 0;                                                                         // 14~18ms（正对 60Hz）
    int pts_gt18_ = 0;                                                                          // >18ms
    qint64 pts_min_us_ = 0;                                                                     // 这一秒最小间隔
    qint64 pts_max_us_ = 0;                                                                     // 这一秒最大间隔
    QAtomicInteger<qint64> lat_max_us_{0};
    QAtomicInteger<qint64> pass_arrive_us_{0};
    QAtomicInteger<qint64> pass_sync_us_{0};
    QAtomicInteger<qint64> sync_start_us_{0};
    QAtomicInteger<qint64> last_present_us_{0};

    int fps_ = 0;
    int fps_last_swapped_ = 0;
    int fps_last_arrived_ = 0;
};
