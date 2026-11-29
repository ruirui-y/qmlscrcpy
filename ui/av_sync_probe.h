#pragma once

// 音视频偏差探针：只测量，不改行为。
// 每次视频帧上屏时，拿它的 PTS 和"声卡此刻正播到的时间戳"相减，按秒统计分布。
//
// 开关：QS_TRACE_SYNC=1。视频/音频解码各自的秒结用 QS_TRACE_DECODE，别混。

#include <QElapsedTimer>

namespace qsc::ui
{

class AvSyncProbe
{
public:
    AvSyncProbe();                                                                               // 读环境变量决定是否启用

    bool Enabled() const { return enabled_; }

    // video_pts_us：这一帧的设备端时间戳；audio_pts_us：声卡正在播的时间戳（0 表示还没开始播）
    void OnFramePresented(qint64 video_pts_us, qint64 audio_pts_us);

private:
    bool enabled_ = false;
    bool first_logged_ = false;                                                                   // 首帧打一行原始值，排查哪一侧没时间戳
    QElapsedTimer window_;                                                                       // 满一秒结算一次

    int samples_ = 0;                                                                            // 这一秒参与统计的帧数
    int within_40_ = 0;                                                                          // |Δ| < 40ms
    int within_100_ = 0;                                                                         // 40~100ms
    int over_100_ = 0;                                                                           // > 100ms
    qint64 sum_us_ = 0;                                                                          // 带符号累加，算平均偏差（正 = 画面跑在声音前面）
};

} // namespace qsc::ui
