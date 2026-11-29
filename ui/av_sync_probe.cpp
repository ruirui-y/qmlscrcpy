#include "ui/av_sync_probe.h"

#include "base/log.h"

#include <QDebug>
#include <QtGlobal>

namespace qsc::ui
{

AvSyncProbe::AvSyncProbe()
{
    enabled_ = qEnvironmentVariableIntValue("QS_TRACE_SYNC") == 1;
}

// 每次上屏算一次偏差；满一秒打一行分布
void AvSyncProbe::OnFramePresented(qint64 video_pts_us, qint64 audio_pts_us)
{
    if (!enabled_)
    {
        return;
    }
    // 首帧把两侧原始值打出来：同步不生效时，一眼看出是视频没带 PTS 还是音频时钟没起来
    if (!first_logged_)
    {
        first_logged_ = true;
        qCInfo(qsc::base::lcStream).nospace() << "[sync] 首帧 video_pts=" << video_pts_us << " audio_pts=" << audio_pts_us;
    }

    // 任一侧还没时间戳（刚连上、音频没开）就跳过，别把 0 当成真实偏差
    if (video_pts_us <= 0 || audio_pts_us <= 0)
    {
        return;
    }
    if (!window_.isValid())
    {
        window_.start();
    }

    const qint64 delta_us = video_pts_us - audio_pts_us;                                         // 正数 = 画面比声音早
    ++samples_;
    sum_us_ += delta_us;
    const qint64 abs_us = qAbs(delta_us);
    if (abs_us < 40000)
    {
        ++within_40_;
    }
    else if (abs_us < 100000)
    {
        ++within_100_;
    }
    else
    {
        ++over_100_;
    }

    if (window_.elapsed() < 1000 || samples_ == 0)
    {
        return;
    }

    const auto percent = [this](int part) { return part * 100 / samples_; };
    qCInfo(qsc::base::lcStream).nospace()
        << "[sync] 1s |Δ| <40ms " << percent(within_40_) << "% / 40~100ms " << percent(within_100_)
        << "% / >100ms " << percent(over_100_) << "%，平均 " << (sum_us_ / samples_ / 1000) << " ms（正=画面早），样本 "
        << samples_;

    samples_ = 0;
    within_40_ = 0;
    within_100_ = 0;
    over_100_ = 0;
    sum_us_ = 0;
    window_.restart();
}

} // namespace qsc::ui
