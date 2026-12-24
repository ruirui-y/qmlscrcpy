#include "stream/video_pipeline_probe.h"
#include "base/log.h"

#include <QDebug>
#include <chrono>

namespace qsc::stream
{
namespace
{
// 两次发帧起点之间的互斥分段；围栏是解码子项，不再加一遍。
struct Gap
{
    qint64 dispatch = 0;                                                                         // 上一帧同步派发
    qint64 wait = 0;                                                                             // 等 Qt 可读
    qint64 read = 0;                                                                             // 取字节并追加
    qint64 push = 0;                                                                             // 解码调用总耗时
    qint64 fence = 0;                                                                            // 其中实际等待围栏
    int pushes = 0;                                                                             // 含零产出调用
    int reads = 0;                                                                              // 读取次数
    int timeouts = 0;                                                                           // socket 超时数
};
} // namespace

// 秒窗只清汇总，没结束的输出间隔不清。日志在派发返回后写，不算入派发。
struct VideoPipelineProbe::State
{
    Gap gap;
    qint64 window = Now();
    qint64 header = 0;
    qint64 packet = 0;
    qint64 packet_gap = 0;
    qint64 payload = 0;
    qint64 input_pts = 0;
    qint64 left = 0;
    int size = 0;
    qint64 previous = 0;
    qint64 previous_pts = 0;
    qint64 output_pts_gap = 0;
    quint64 id = 0;
    int batch = 0;
    int index = 0;
    int packets = 0;
    int outputs = 0;
    int stalls = 0;
    int long_gaps = 0;
    int wait_errors = 0;
    int fence_errors = 0;
    int fence_timeouts = 0;
    qint64 bytes = 0;
    qint64 max_packet = 0;
    qint64 max_output = 0;
    Gap totals;
};

thread_local VideoPipelineProbe *VideoPipelineProbe::current_ = nullptr;

VideoPipelineProbe::VideoPipelineProbe()
{
    if (qEnvironmentVariableIntValue("QS_TRACE_PIPE") == 1)
    {
        state_ = std::make_unique<State>();
        current_ = this;
        qCInfo(base::lcStream) << "[pipe] v2 enabled, unit=us";
    }
}

VideoPipelineProbe::~VideoPipelineProbe()
{
    current_ = nullptr;
}

// 所有客户端探针使用同一个单调时钟原点。
qint64 VideoPipelineProbe::Now()
{
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

// 直连的画布取走本次输出序号，不把输入包当作输出帧。
quint64 VideoPipelineProbe::Id() const
{
    return state_->id;
}

// 和 Id 一起在读线程内复制到本帧，首帧没有前驱，返回 0。
qint64 VideoPipelineProbe::OutputPtsGap() const
{
    return state_->output_pts_gap;
}

// 每次实际等待都入账，超时与连接错误分开。
void VideoPipelineProbe::Wait(qint64 start, bool ready, bool timeout)
{
    auto &s = *state_;
    s.gap.wait += Now() - start;
    s.gap.timeouts += !ready && timeout;
    s.wait_errors += !ready && !timeout;
}

// 只计 readAll 与追加，不含等待。
void VideoPipelineProbe::Read(qint64 start, qint64 bytes)
{
    state_->gap.read += Now() - start;
    ++state_->gap.reads;
    state_->bytes += bytes;
}

// 包头凑齐的时刻，不代表网卡收包时刻。
void VideoPipelineProbe::Header()
{
    state_->header = Now();
}

// 只用普通视频包更新基准，配置包不改变间隔。
void VideoPipelineProbe::Packet(qint64 pts, int size, qint64 left)
{
    auto &s = *state_;
    const auto now = Now();
    s.packet_gap = s.packet ? now - s.packet : 0;
    s.packet = now;
    s.payload = now - s.header;
    s.max_packet = qMax(s.max_packet, s.packet_gap);
    s.input_pts = pts;
    s.size = size;
    s.left = left;
    ++s.packets;
}

// 创建或注册失败时没有真正等待。
void VideoPipelineProbe::Fence(qint64 start, const char *result)
{
    if (start)
    {
        state_->gap.fence += Now() - start;
    }
    if (result)
    {
        ++state_->fence_errors;
        state_->fence_timeouts += qstrcmp(result, "timeout") == 0;
        qCWarning(base::lcStream) << "[pipe] fence_error" << result;
    }
}

// 一次解码可能没有输出，也可能连续交出多帧。
void VideoPipelineProbe::Push(qint64 start, int outputs)
{
    state_->gap.push += Now() - start;
    ++state_->gap.pushes;
    state_->batch = outputs;
    state_->index = 0;
}

// 以相邻两次发帧前的时间点结账，负余量保留，方便排查重复计时。
void VideoPipelineProbe::Output(qint64 pts)
{
    auto &s = *state_;
    const auto now = Now();
    const auto delta = s.previous ? now - s.previous : 0;
    // 按输出更新，包括没有触发长间隔日志的帧。一次 Push 可能输出多帧。
    const auto previous_pts = s.previous_pts;
    s.output_pts_gap = s.id ? pts - previous_pts : 0;
    s.previous_pts = pts;
    const Gap g = s.gap;
    s.gap = {};
    s.previous = now;
    ++s.id;
    ++s.index;
    ++s.outputs;
    s.max_output = qMax(s.max_output, delta);
    s.totals.wait += g.wait;
    s.totals.read += g.read;
    s.totals.push += g.push;
    s.totals.fence += g.fence;
    s.totals.dispatch += g.dispatch;
    s.totals.reads += g.reads;
    s.totals.pushes += g.pushes;
    s.totals.timeouts += g.timeouts;
    if (delta >= 34000)
    {
        ++s.stalls;
        s.long_gaps += delta >= 1000000;
        const auto other = delta - g.dispatch - g.wait - g.read - g.push;
        qCInfo(base::lcStream) << "[stall] id pts at gap dispatch wait read push fence other" << s.id << pts
            << now << delta << g.dispatch << g.wait << g.read << g.push << g.fence << other
            << "packetGap payload inputPts size left reads pushes index batch timeouts" << s.packet_gap
            << s.payload << s.input_pts << s.size << s.left << g.reads << g.pushes << s.index << s.batch << g.timeouts
            << "prevPts ptsGap" << previous_pts << s.output_pts_gap;
    }
}

// 派发只计直连回调，秒报同步打印留在下一间隔的余量里。
void VideoPipelineProbe::Dispatched(qint64 start)
{
    auto &s = *state_;
    const auto now = Now();
    s.gap.dispatch = now - start;
    const auto elapsed = now - s.window;
    if (elapsed < 1000000)
    {
        return;
    }
    const auto &t = s.totals;
    qCInfo(base::lcStream) << "[pipe] us end elapsed packets outputs bytes stalls ge1s maxPacket maxOutput"
        << now << elapsed << s.packets << s.outputs << s.bytes << s.stalls << s.long_gaps << s.max_packet << s.max_output
        << "wait read push fence dispatch reads pushes timeouts errors fenceErrors fenceTimeouts"
        << t.wait << t.read << t.push << t.fence << t.dispatch << t.reads << t.pushes << t.timeouts
        << s.wait_errors << s.fence_errors << s.fence_timeouts;
    s.window = now;
    s.totals = {};
    s.packets = s.outputs = s.stalls = s.long_gaps = 0;
    s.bytes = s.max_packet = s.max_output = 0;
    s.wait_errors = s.fence_errors = s.fence_timeouts = 0;
}
} // namespace qsc::stream
