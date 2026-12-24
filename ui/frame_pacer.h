#pragma once

#include <QtGlobal>

namespace qsc::ui
{
// 视频线程只传递相对 PTS。用上一帧计划时刻约束早到的帧，迟到帧立即提交。
class FramePacer
{
public:
    qint64 Schedule(qint64 pts, qint64 arrival, int budget_ms)
    {
        const auto previous = last_pts_;
        last_pts_ = pts;
        if (budget_ms <= 0 || previous < 0 || pts <= previous || pts - previous > 50000
            || arrival - last_target_ > 50000)
        {
            last_target_ = arrival;
        }
        else
        {
            const auto expected = last_target_ + (pts - previous);
            last_target_ = qBound(arrival, expected, arrival + budget_ms * 1000);
        }
        return last_target_;
    }

private:
    qint64 last_pts_ = -1;
    qint64 last_target_ = 0;
};
} // namespace qsc::ui
