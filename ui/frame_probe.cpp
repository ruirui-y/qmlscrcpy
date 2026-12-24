#include "ui/frame_probe.h"

#include "stream/video_traffic.h"
#include "stream/video_pipeline_probe.h"

#include <QDebug>
#include <QThread>

namespace
{

constexpr qint64 kSecondUs = 1000000;                                                           // 一秒，单位微秒

double ToMs(qint64 us)
{
    return static_cast<double>(us) / 1000.0;
}

// 打印一帧的追踪行：上屏或被顶掉
void PrintTrace(const FrameTracePtr &trace, bool swapped, qint64 alive_us)
{
    if (!trace)
    {
        return;
    }
    if (!swapped)
    {
        qInfo().nospace() << "  帧 " << trace->id << " 丢掉：到达间隔 " << ToMs(trace->gap_us) << " ms，存活 "
                          << ToMs(alive_us) << " ms";
        return;
    }
    qInfo().nospace() << "  帧 " << trace->id << " 上屏：到达间隔 " << ToMs(trace->gap_us) << " ms，上屏间隔 "
                      << ToMs(trace->swap_gap_us) << " ms，synchronize " << ToMs(trace->sync_us) << " ms，绘制 "
                      << ToMs(trace->draw_us) << " ms，提交 " << ToMs(trace->swap_us) << " ms";
}

} // namespace

FrameProbe::FrameProbe()
{
    report_us_ = NowUs();
    trace_enabled_ = qEnvironmentVariableIntValue("QS_TRACE_FRAMES") == 1;
    convert_report_ = trace_enabled_;
    qInfo() << "[perf] 逐帧追踪" << (trace_enabled_ ? "开" : "关");
}

FrameProbe::~FrameProbe() = default;

// 跟读线程共用同一个单调时钟，跨线程也能对齐。
qint64 FrameProbe::NowUs() const
{
    return qsc::stream::VideoPipelineProbe::Now();
}

// 到帧统一入口：把"取时刻 → 算间隔 → 分档 → 建追踪记录"收成一次调用
FrameArrival FrameProbe::OnFrameArrived()
{
    FrameArrival arrival;
    arrival.now_us = NowUs();
    arrival.gap_us = TakeArrivalGap(arrival.now_us);
    AccountGap(arrival.gap_us);
    arrival.trace = BeginFrame(arrival.now_us, arrival.gap_us);
    return arrival;
}

// 建这一帧的追踪记录：没开逐帧追踪时返回空，调用方不用判断
FrameTracePtr FrameProbe::BeginFrame(qint64 arrive_us, qint64 gap_us)
{
    auto *pipe = qsc::stream::VideoPipelineProbe::Current();
    if (!trace_enabled_ && !pipe)
    {
        return FrameTracePtr();
    }
    auto trace = std::make_shared<FrameTrace>();
    trace->id = pipe ? pipe->Id() : ++next_frame_id_;
    trace->arrive_us = arrive_us;
    trace->gap_us = gap_us;
    return trace;
}

// 到达间隔：与上一帧的时间差；第一帧返回 0
qint64 FrameProbe::TakeArrivalGap(qint64 now_us)
{
    const qint64 prev = last_present_us_.fetchAndStoreRelaxed(now_us);
    return prev > 0 ? now_us - prev : 0;
}

// 到达间隔分档：和上屏延迟分开统计
void FrameProbe::AccountGap(qint64 gap_us)
{
    if (gap_us >= kSecondUs)
    {
        long_arrivals_.ref();
    }
    if (gap_us <= 0)
    {
        return;
    }
    if (gap_us < 8500)
    {
        gap_lt85_.ref();
    }
    else if (gap_us < 17000)
    {
        gap_85_17_.ref();
    }
    else if (gap_us < 34000)
    {
        gap_17_34_.ref();
    }
    else
    {
        gap_gt34_.ref();
    }
}

void FrameProbe::OnReplaced(const FrameTracePtr &trace, qint64 alive_us)
{
    PrintTrace(trace, false, alive_us);
}

void FrameProbe::MarkArrived()
{
    frames_arrived_.ref();
}

// 设备端 PTS 间隔：这是手机真实的出帧节奏，和我们"取走的时刻"不是一回事
void FrameProbe::OnVideoPts(qint64 pts_us)
{
    std::lock_guard<std::mutex> guard(pts_mutex_);
    if (pts_us <= 0)
    {
        return;
    }
    if (last_pts_us_ > 0)
    {
        const qint64 gap_us = pts_us - last_pts_us_;
        if (gap_us > 0 && gap_us < 1000000)                                                     // 跳变（重连、清缓存）不算
        {
            ++pts_samples_;
            pts_sum_us_ += gap_us;
            if (pts_min_us_ == 0 || gap_us < pts_min_us_)
            {
                pts_min_us_ = gap_us;
            }
            if (gap_us > pts_max_us_)
            {
                pts_max_us_ = gap_us;
            }
            // 细档：120Hz = 8.33ms，60Hz = 16.67ms
            if (gap_us < 6000)
            {
                ++pts_lt6_;
            }
            else if (gap_us < 7500)
            {
                ++pts_6_75_;
            }
            else if (gap_us < 8800)
            {
                ++pts_75_88_;
            }
            else if (gap_us < 10000)
            {
                ++pts_88_10_;
            }
            else if (gap_us < 14000)
            {
                ++pts_10_14_;
            }
            else if (gap_us < 18000)
            {
                ++pts_14_18_;
            }
            else
            {
                ++pts_gt18_;
            }
        }
    }
    last_pts_us_ = pts_us;
}

// 渲染线程取走一帧：它可能画出上屏，也可能因为窗口不可见而消失，后者不该算"丢"
// 渲染 pass 的四种去向，分开记
void FrameProbe::MarkRenderPass()
{
    render_pass_.ref();
}

void FrameProbe::MarkDrawn()
{
    render_drawn_.ref();
}

void FrameProbe::MarkPipelineFail()
{
    pipe_fail_.ref();
}

void FrameProbe::MarkConvertFail()
{
    conv_fail_.ref();
}

void FrameProbe::MarkNoFramePass()
{
    no_frame_.ref();
}

void FrameProbe::MarkTaken()
{
    frames_taken_.ref();
}

// 队列水位：一直顶在 5 说明入队快于出队，丢帧不可避免
void FrameProbe::OnQueueDepth(int depth)
{
    int peak = queue_max_.loadRelaxed();
    while (depth > peak && !queue_max_.testAndSetRelaxed(peak, depth))
    {
        peak = queue_max_.loadRelaxed();
    }
}

void FrameProbe::MarkDropped()
{
    frames_dropped_.ref();
}

// 一轮 synchronize 开始：记起点，顺便算两轮间隔
void FrameProbe::BeginSyncPass()
{
    drawn_new_ = false;
    swapped_trace_.reset();
    const qint64 now_us = NowUs();
    sync_start_us_.storeRelaxed(now_us);
}

// 一轮 synchronize 收尾：这一轮取走那帧的到达时刻，以及 synchronize 本身花了多久
void FrameProbe::EndSyncPass(qint64 sync_start_us, qint64 arrive_us, const FrameTracePtr &trace)
{
    pass_arrive_us_.storeRelaxed(arrive_us);
    if (trace)
    {
        trace->sync_us = NowUs() - sync_start_us;
    }
}

// 转色耗时：录命令/提交与 CPU 等围栏分开累计，每 2 秒打一行（只在 QS_TRACE_FRAMES=1 时打）
void FrameProbe::RecordConvert(qint64 record_us, qint64 wait_us)
{
    if (!convert_report_)
    {
        return;
    }
    if (!convert_timer_.isValid())
    {
        convert_timer_.start();
    }

    convert_record_us_ += record_us;
    convert_wait_us_ += wait_us;
    ++convert_frames_;
    if (convert_timer_.elapsed() < 2000 || convert_frames_ <= 0)
    {
        return;
    }

    qInfo().nospace() << "[convert] " << convert_frames_ << " 帧：录命令+提交 "
                      << (convert_record_us_ / convert_frames_) << " us，等围栏 "
                      << (convert_wait_us_ / convert_frames_) << " us";
    convert_record_us_ = 0;
    convert_wait_us_ = 0;
    convert_frames_ = 0;
    convert_timer_.restart();
}

// render() 画完：把绘制耗时写进这一帧的记录，等 frameSwapped 再结算
void FrameProbe::OnRenderEnd(qint64 draw_start_us, const FrameTracePtr &trace)
{
    drawn_new_ = pass_arrive_us_.loadRelaxed() > 0;
    if (!trace)
    {
        return;
    }
    const qint64 now_us = NowUs();
    if (now_us > draw_start_us)
    {
        trace->draw_us = now_us - draw_start_us;
    }
    trace->draw_start_us = draw_start_us;
    trace->render_end_us = now_us;
    swapped_trace_ = trace;
}

// frameSwapped：上屏间隔、上屏延迟分档、逐帧打印都在这结算
void FrameProbe::OnSwapped()
{
    const qint64 now_us = NowUs();

    FrameTracePtr trace = swapped_trace_;
    swapped_trace_.reset();

    const qint64 arrive_us = pass_arrive_us_.fetchAndStoreRelaxed(0);
    if (!drawn_new_ || arrive_us <= 0 || now_us < arrive_us)
    {
        repeats_.ref();
        return;
    }
    drawn_new_ = false;

    // 上屏间隔
    if (last_swap_us_ > 0 && now_us > last_swap_us_)
    {
        const qint64 swap_gap = now_us - last_swap_us_;
        if (swap_gap >= kSecondUs)
        {
            long_swaps_.ref();
        }
        if (trace)
        {
            trace->swap_gap_us = swap_gap;
        }
        if (swap_gap < 8500)
        {
            swap_lt85_.ref();
        }
        else if (swap_gap < 17000)
        {
            swap_85_17_.ref();
        }
        else if (swap_gap < 34000)
        {
            swap_17_34_.ref();
        }
        else
        {
            swap_gt34_.ref();
        }
    }
    last_swap_us_ = now_us;

    // 已确认同轮绘制，长尾不能当成陈旧帧丢掉。
    {
        const qint64 latency_us = now_us - arrive_us;
        if (latency_us >= 100000)
        {
            long_latency_.ref();
        }
        frames_swapped_.ref();
        if (latency_us < 1000)
        {
            lat_lt1_.ref();
        }
        else if (latency_us < 2000)
        {
            lat_1_2_.ref();
        }
        else if (latency_us < 3000)
        {
            lat_2_3_.ref();
        }
        else
        {
            lat_gt3_.ref();
        }
        auto peak = lat_max_us_.loadRelaxed();
        while (latency_us > peak && !lat_max_us_.testAndSetRelaxed(peak, latency_us))
        {
            peak = lat_max_us_.loadRelaxed();
        }
    }

    if (!trace)
    {
        return;
    }
    if (trace->render_end_us > 0 && now_us > trace->render_end_us)
    {
        trace->swap_us = now_us - trace->render_end_us;
    }
    if (trace->swap_gap_us >= 34000 || now_us - arrive_us >= 34000 || trace->gap_us >= 34000)
    {
        qInfo() << "[display] id pts at gap arrivalGap total queue prepare draw swap us" << trace->id
                << trace->pts_us << now_us << trace->swap_gap_us << trace->gap_us << now_us - arrive_us
                << trace->taken_us - arrive_us << trace->draw_start_us - trace->taken_us
                << trace->render_end_us - trace->draw_start_us << now_us - trace->render_end_us;
    }
    if (trace_enabled_ && !trace->printed)
    {
        trace->printed = true;
        PrintTrace(trace, true, 0);
    }
}

// 每秒一行：帧率、丢帧、延迟与间隔分档
void FrameProbe::ReportSecond()
{
    const auto now = NowUs();
    const auto elapsed = qMax<qint64>(1, now - report_us_);
    report_us_ = now;
    const int arrived = frames_arrived_.loadRelaxed();
    const int swapped = frames_swapped_.loadRelaxed();
    const int dropped = frames_dropped_.fetchAndStoreRelaxed(0);
    const int peak = queue_max_.fetchAndStoreRelaxed(0);

    const int second_arrived = arrived - fps_last_arrived_;
    const int second_swapped = swapped - fps_last_swapped_;
    fps_last_arrived_ = arrived;
    fps_last_swapped_ = swapped;
    fps_ = qRound(second_swapped * 1000000.0 / elapsed);

    // 取走但没上屏：窗口被遮挡 / 最小化 / 正在重建时，帧被 synchronize 拿走却没能画出来。
    // 这既不是我们的性能问题，也不是"被新帧顶掉"，必须单独计数，否则丢帧率会被它污染
    const int taken = frames_taken_.loadRelaxed();
    const int second_taken = taken - fps_last_taken_;
    fps_last_taken_ = taken;
    const int second_unshown = qMax(0, second_taken - second_swapped);

    // 渲染 pass 的去向（提到 1s 行之前读，两行日志用同一批数）
    const int passes = render_pass_.fetchAndStoreRelaxed(0);
    const int drawn = render_drawn_.fetchAndStoreRelaxed(0);
    const int pipe_fail = pipe_fail_.fetchAndStoreRelaxed(0);
    const int conv_fail = conv_fail_.fetchAndStoreRelaxed(0);
    const int no_frame = no_frame_.fetchAndStoreRelaxed(0);
    const int drawn_unswapped = qMax(0, drawn - second_swapped);

    const int dropped_second = dropped;

    int lat_lt1 = lat_lt1_.fetchAndStoreRelaxed(0);
    int lat_1_2 = lat_1_2_.fetchAndStoreRelaxed(0);
    int lat_2_3 = lat_2_3_.fetchAndStoreRelaxed(0);
    int lat_gt3 = lat_gt3_.fetchAndStoreRelaxed(0);
    const int lat_total = lat_lt1 + lat_1_2 + lat_2_3 + lat_gt3;
    const qint64 lat_max = lat_max_us_.fetchAndStoreRelaxed(0);

    int gap_lt85 = gap_lt85_.fetchAndStoreRelaxed(0);
    int gap_85_17 = gap_85_17_.fetchAndStoreRelaxed(0);
    int gap_17_34 = gap_17_34_.fetchAndStoreRelaxed(0);
    int gap_gt34 = gap_gt34_.fetchAndStoreRelaxed(0);
    const int gap_total = gap_lt85 + gap_85_17 + gap_17_34 + gap_gt34;

    int swap_lt85 = swap_lt85_.fetchAndStoreRelaxed(0);
    int swap_85_17 = swap_85_17_.fetchAndStoreRelaxed(0);
    int swap_17_34 = swap_17_34_.fetchAndStoreRelaxed(0);
    int swap_gt34 = swap_gt34_.fetchAndStoreRelaxed(0);
    const int swap_total = swap_lt85 + swap_85_17 + swap_17_34 + swap_gt34;

    const auto percent = [](int part, int total) -> int
    {
        return total > 0 ? part * 100 / total : 0;
    };

    const qint64 bytes = qsc::stream::VideoTraffic::Instance().TakeBytes();
    const double mbps = static_cast<double>(bytes) * 8.0 / elapsed;
    qInfo() << "[window] endUs elapsedUs fps noNew arrivalGe1s swapGe1s latencyGe100ms arrival34/N swap34/N"
            << now << elapsed << fps_ << repeats_.fetchAndStoreRelaxed(0) << long_arrivals_.fetchAndStoreRelaxed(0)
            << long_swaps_.fetchAndStoreRelaxed(0) << long_latency_.fetchAndStoreRelaxed(0)
            << gap_gt34 << gap_total << swap_gt34 << swap_total;

    qInfo().noquote() << QStringLiteral("[perf] 本窗到达 %1 帧，新帧交换 %2 帧，丢 %3（%4%），绘制与新帧交换差 %5，实际 %6 Mbps")
                             .arg(second_arrived)
                             .arg(second_swapped)
                             .arg(dropped_second)
                             .arg(second_arrived > 0 ? dropped_second * 100 / second_arrived : 0)
                             .arg(drawn_unswapped)
                             .arg(mbps, 0, 'f', 1);

    if (lat_total > 0)
    {
        qInfo().noquote() << QStringLiteral("[perf] 画布到交换 <1ms %1% / 1~2ms %2% / 2~3ms %3% / >=3ms %4%，最大 %5 ms")
                                 .arg(percent(lat_lt1, lat_total))
                                 .arg(percent(lat_1_2, lat_total))
                                 .arg(percent(lat_2_3, lat_total))
                                 .arg(percent(lat_gt3, lat_total))
                                 .arg(ToMs(lat_max), 0, 'f', 1);
    }
    if (gap_total > 0)
    {
        qInfo().noquote() << QStringLiteral("[perf] 到达间隔 <8.5ms %1% / 8.5~17ms %2% / 17~34ms %3% / >=34ms %4%")
                                 .arg(percent(gap_lt85, gap_total))
                                 .arg(percent(gap_85_17, gap_total))
                                 .arg(percent(gap_17_34, gap_total))
                                 .arg(percent(gap_gt34, gap_total));
    }
    if (swap_total > 0)
    {
        qInfo().noquote() << QStringLiteral("[perf] 新帧交换间隔 <8.5ms %1% / 8.5~17ms %2% / 17~34ms %3% / >=34ms %4%")
                                 .arg(percent(swap_lt85, swap_total))
                                 .arg(percent(swap_85_17, swap_total))
                                 .arg(percent(swap_17_34, swap_total))
                                 .arg(percent(swap_gt34, swap_total));
    }

    qInfo().noquote() << QStringLiteral("[perf]     待上屏队列峰值 %1 帧").arg(peak);

    // 渲染 pass 的去向：pass ≥ 画完 ≥ 交换；差额落在哪一栏就说明卡在哪一步
    qInfo().noquote() << QStringLiteral("[perf]     渲染 pass %1 / 画完 %2 / 交换 %3 / 无帧 %4 / 管线失败 %5 / 转色失败 %6")
                             .arg(passes)
                             .arg(drawn)
                             .arg(second_swapped)
                             .arg(no_frame)
                             .arg(pipe_fail)
                             .arg(conv_fail);

    // 先在锁内生成快照，解锁后才写日志。
    std::unique_lock<std::mutex> guard(pts_mutex_);
    QString pts_line;
    if (pts_samples_ > 0)
    {
        const auto pct = [this](int part) { return part * 100 / qMax(1, pts_samples_); };
        pts_line = QStringLiteral("[video] 解码输出PTS间隔 <6 %1% / 6~7.5 %2% / 7.5~8.8 %3% / 8.8~10 %4% / 10~14 %5% / "
                                           "14~18 %6% / >18 %7%｜平均 %8 ms，最小 %9，最大 %10，样本 %11")
                                 .arg(pct(pts_lt6_))
                                 .arg(pct(pts_6_75_))
                                 .arg(pct(pts_75_88_))
                                 .arg(pct(pts_88_10_))
                                 .arg(pct(pts_10_14_))
                                 .arg(pct(pts_14_18_))
                                 .arg(pct(pts_gt18_))
                                 .arg(pts_sum_us_ / 1000.0 / pts_samples_, 0, 'f', 2)
                                 .arg(pts_min_us_ / 1000.0, 0, 'f', 2)
                                 .arg(pts_max_us_ / 1000.0, 0, 'f', 2)
                                 .arg(pts_samples_);
    }

    // 清零这一秒的 PTS 统计
    pts_sum_us_ = 0;
    pts_samples_ = 0;
    pts_lt6_ = 0;
    pts_6_75_ = 0;
    pts_75_88_ = 0;
    pts_88_10_ = 0;
    pts_10_14_ = 0;
    pts_14_18_ = 0;
    pts_gt18_ = 0;
    pts_min_us_ = 0;
    pts_max_us_ = 0;
    guard.unlock();
    if (!pts_line.isEmpty())
    {
        qInfo().noquote() << pts_line;
    }

    Q_UNUSED(lat_lt1)
    Q_UNUSED(lat_1_2)
    Q_UNUSED(lat_2_3)
    Q_UNUSED(lat_gt3)
    Q_UNUSED(gap_lt85)
    Q_UNUSED(gap_85_17)
    Q_UNUSED(gap_17_34)
    Q_UNUSED(gap_gt34)
    Q_UNUSED(swap_lt85)
    Q_UNUSED(swap_85_17)
    Q_UNUSED(swap_17_34)
    Q_UNUSED(swap_gt34)
}
