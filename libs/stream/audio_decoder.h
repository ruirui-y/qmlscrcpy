#pragma once

#include <QByteArray>
#include <QString>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace qsc::stream
{

// 音频解码器：现在只支持 Opus（服务端也是按我们传的 audio_codec 编的）。
// 第二步只把包解成帧、统计样本数，输出到声卡放第三步。
//
// 用法和 H264Decoder 一样：送一个包 → 取若干帧。区别是音频没有硬件路径，
// 也不需要围栏，解出来的 PCM 就在系统内存里。
class AudioDecoder
{
public:
    AudioDecoder();
    ~AudioDecoder();

    AudioDecoder(const AudioDecoder &) = delete;
    AudioDecoder &operator=(const AudioDecoder &) = delete;

    bool Open(const QString &codec_id, QString *error);                                         // 按 FourCC（"opus"）建解码器
    void Close();
    bool IsOpen() const { return context_ != nullptr; }

    // Opus 的 extradata（OpusHead）；scrcpy 把它当第一个"配置包"发过来，必须在解数据包之前喂进去
    bool SetExtradata(const QByteArray &data, QString *error);

    // 解一个包：samples_out 是这一包解出的每声道帧数，pcm_out 追加交错 float32（48kHz 立体声）
    bool Decode(const QByteArray &packet, int *samples_out, QByteArray *pcm_out, QString *error);

    int SampleRate() const;                                                                     // 解出帧的采样率，没解过返回 0
    int Channels() const;                                                                       // 声道数

private:
    bool Drain(int *samples_out, QByteArray *pcm_out, QString *error);                          // 把解码器里已解好的帧取干净并重采样

    AVCodecContext *context_ = nullptr;
    AVPacket *packet_ = nullptr;
    AVFrame *frame_ = nullptr;
    void *swr_ = nullptr;                                                                       // SwrContext，懒创建
    int sample_rate_ = 0;
    int channels_ = 0;
};

} // namespace qsc::stream
