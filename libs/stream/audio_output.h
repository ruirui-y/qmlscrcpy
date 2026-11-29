#pragma once

#include <QByteArray>
#include <QString>

#include <memory>

namespace qsc::stream
{

// WASAPI 播放器：共享模式、48kHz、float32 立体声。
//
// 内部有一颗环形缓冲 + 一条自己的线程：调用方只管把 PCM 写进来（Write），
// 线程按声卡节奏往外拿。这么做是因为读 socket 会阻塞，绝不能让它拖住喂声卡的节奏 ——
// 声卡欠载的表现就是爆音/咔哒声。
//
// 延迟预算：缓冲目标 200ms，实际水位在 120~240ms 之间波动，超了就丢旧数据。
class AudioOutput
{
public:
    AudioOutput();
    ~AudioOutput();

    AudioOutput(const AudioOutput &) = delete;
    AudioOutput &operator=(const AudioOutput &) = delete;

    bool Start(QString *error);                                                                 // 打开默认扬声器并起线程
    void Stop();

    // 写一段交错 float32 PCM（frames 是每声道帧数，pts_us 是这包在设备端的时间戳）；缓冲满了丢最旧的
    void Write(const float *interleaved, int frames, qint64 pts_us);

    // 声卡"此刻正在播"的那一帧对应的设备端时间戳（微秒）；没播过返回 0。
    // 音视频同步拿它当主时钟：视频帧的 PTS 比它大说明画面跑在前面。
    qint64 PlayingPtsUs() const;

    int SampleRate() const { return 48000; }
    int Channels() const { return 2; }

    // 每秒统计用：这一秒欠载多少次、当前缓冲水位（毫秒）
    int TakeUnderruns();
    int TakeTrimmedFrames();                                                                    // 取走这一秒因水位过高被裁掉的帧数
    int BufferedMs() const;

    struct Impl;                                                                                // 实现细节，播放线程要直接用它
    std::unique_ptr<Impl> impl_;
};

} // namespace qsc::stream
