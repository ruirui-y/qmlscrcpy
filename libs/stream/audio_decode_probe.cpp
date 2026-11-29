#include "audio_decode_probe.h"
#include "base/log.h"

#include <QDebug>
#include <QtGlobal>

namespace qsc::stream
{

AudioDecodeProbe::AudioDecodeProbe()
{
    enabled_ = qEnvironmentVariableIntValue("QS_TRACE_DECODE") == 1;
}

// 配置包是 extradata（OpusHead），整个会话只有一条，直接打出来便于排查
void AudioDecodeProbe::OnConfigPacket(int bytes, const QByteArray &head)
{
    qCInfo(qsc::base::lcStream) << "[audio] 收到配置包" << bytes << "字节，前 8 字节" << head.left(8).toHex(' ');
}

// 每解完一个包喂一次：只累加，不打印
void AudioDecodeProbe::OnPacket(int bytes, qint64 pts_us, int samples, qint64 read_ns, qint64 decode_ns)
{
    if (!enabled_)
    {
        return;
    }
    if (!window_.isValid())
    {
        window_.start();
    }

    ++packets_;
    bytes_ += bytes;
    samples_ += samples;
    read_ns_ += read_ns;
    decode_ns_ += decode_ns;
    if (first_pts_ < 0)
    {
        first_pts_ = pts_us;
    }
    last_pts_ = pts_us;

    // 相邻两包的到达间隔：区分"发送端慢"和"我们读得慢"
    const qint64 now_us = window_.elapsed() * 1000;
    if (last_arrival_us_ > 0 && now_us - last_arrival_us_ > max_gap_us_)
    {
        max_gap_us_ = now_us - last_arrival_us_;
    }
    last_arrival_us_ = now_us;
}

// 一秒一行：包数、字节、样本、媒体时长、PTS 跨度、间隔、耗时、声卡水位与欠载
void AudioDecodeProbe::ReportSecond(int underruns, int buffered_ms, qint64 playing_pts_us, int trimmed_frames)
{
    if (!enabled_ || !window_.isValid())
    {
        return;
    }
    if (window_.elapsed() < 1000)
    {
        return;
    }

    const int rate = 48000;                                                                      // Opus 固定 48kHz
    const qint64 media_ms = samples_ * 1000 / rate;
    const qint64 span_ms = first_pts_ < 0 ? 0 : (last_pts_ - first_pts_) / 1000;                 // PTS 单位是微秒
    qCInfo(qsc::base::lcStream).nospace() << "[audio] 1s " << packets_ << " 包 / " << bytes_ << " 字节 / 解出 " << samples_
                      << " 样本（" << media_ms << " ms），PTS 跨度 " << span_ms << " ms，最大到达间隔 "
                      << max_gap_us_ / 1000 << " ms，读 " << read_ns_ / 1000000 << " ms / 解码 "
                      << decode_ns_ / 1000000 << " ms，声卡缓冲 " << buffered_ms << " ms，欠载 " << underruns
                      << " 次，播到 " << playing_pts_us << "，裁剪 " << trimmed_frames << " 帧";

    Reset();
    window_.restart();
}

void AudioDecodeProbe::Reset()
{
    packets_ = 0;
    bytes_ = 0;
    samples_ = 0;
    read_ns_ = 0;
    decode_ns_ = 0;
    first_pts_ = -1;
    last_pts_ = 0;
    max_gap_us_ = 0;
}

} // namespace qsc::stream
