#pragma once

// 音频侧埋点：一秒一行，报「收包 / 解码 / 声卡」三边的数。
// 从 AudioReader 里搬出来，读音频逻辑时不用在业务代码里翻累加器。
//
// 开关：和视频共用 QS_TRACE_DECODE=1。事件类日志（WASAPI 起没起来）不走这里，那个永远打。

#include <QByteArray>
#include <QElapsedTimer>

namespace qsc::stream
{

class AudioDecodeProbe
{
public:
    AudioDecodeProbe();                                                                          // 读环境变量决定是否启用

    bool Enabled() const { return enabled_; }

    // 配置包（OpusHead）：一次性事件，不受开关影响
    void OnConfigPacket(int bytes, const QByteArray &head);

    // 一个解码完的音频包：样本数是这一包解出的每声道帧数
    void OnPacket(int bytes, qint64 pts_us, int samples, qint64 read_ns, qint64 decode_ns);

    // 满一秒打一行再清零；underruns / buffered_ms 由调用方从声卡那边取
    void ReportSecond(int underruns, int buffered_ms, qint64 playing_pts_us, int trimmed_frames);

private:
    bool enabled_ = false;
    QElapsedTimer window_;                                                                       // 满一秒结算一次

    int packets_ = 0;                                                                            // 这一秒的累计
    qint64 bytes_ = 0;
    qint64 samples_ = 0;
    qint64 read_ns_ = 0;
    qint64 decode_ns_ = 0;
    qint64 first_pts_ = -1;
    qint64 last_pts_ = 0;
    qint64 last_arrival_us_ = 0;                                                                 // 上一包的到达时刻（窗口内相对时间）
    qint64 max_gap_us_ = 0;                                                                      // 相邻两包最大间隔

    void Reset();                                                                                // 清零这一秒的累计
};

} // namespace qsc::stream
