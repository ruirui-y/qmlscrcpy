#include "stream/audio_decoder.h"

#include <QDebug>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libswresample/swresample.h>
}

namespace
{

// 把 FFmpeg 的负错误码翻成能看懂的文字
QString AvErrorText(int code)
{
    char buffer[256] = {0};
    av_strerror(code, buffer, sizeof(buffer) - 1);
    return QString::fromUtf8(buffer);
}

} // namespace

namespace qsc::stream
{

AudioDecoder::AudioDecoder() = default;

AudioDecoder::~AudioDecoder()
{
    Close();
}

// 按 FourCC 建解码器：目前只认 "opus"
bool AudioDecoder::Open(const QString &codec_id, QString *error)
{
    if (context_ != nullptr)
    {
        return true;
    }

    const AVCodecID id = codec_id == QStringLiteral("opus") ? AV_CODEC_ID_OPUS : AV_CODEC_ID_NONE;
    if (id == AV_CODEC_ID_NONE)
    {
        *error = QStringLiteral("不支持的音频编码器：%1").arg(codec_id);
        return false;
    }

    const AVCodec *codec = avcodec_find_decoder(id);
    if (codec == nullptr)
    {
        *error = QStringLiteral("FFmpeg 里没有这个解码器：%1").arg(codec_id);
        return false;
    }

    context_ = avcodec_alloc_context3(codec);
    if (context_ == nullptr)
    {
        *error = QStringLiteral("分配音频解码上下文失败");
        return false;
    }

    // Opus 固定 48kHz；声道数由 extradata 决定，没给就先按立体声
    context_->sample_rate = 48000;
    av_channel_layout_default(&context_->ch_layout, 2);

    const int ret = avcodec_open2(context_, codec, nullptr);
    if (ret < 0)
    {
        *error = QStringLiteral("打开音频解码器失败：%1").arg(AvErrorText(ret));
        Close();
        return false;
    }

    packet_ = av_packet_alloc();
    frame_ = av_frame_alloc();
    if (packet_ == nullptr || frame_ == nullptr)
    {
        *error = QStringLiteral("分配音频包/帧失败");
        Close();
        return false;
    }

    return true;
}

void AudioDecoder::Close()
{
    if (swr_ != nullptr)
    {
        SwrContext *swr = static_cast<SwrContext *>(swr_);
        swr_free(&swr);
        swr_ = nullptr;
    }
    if (packet_ != nullptr)
    {
        av_packet_free(&packet_);
    }
    if (frame_ != nullptr)
    {
        av_frame_free(&frame_);
    }
    if (context_ != nullptr)
    {
        avcodec_free_context(&context_);
    }
    sample_rate_ = 0;
    channels_ = 0;
}

// extradata 必须由我们持有：FFmpeg 关闭上下文时会自己 free，所以要 av_malloc 一份
bool AudioDecoder::SetExtradata(const QByteArray &data, QString *error)
{
    if (context_ == nullptr)
    {
        *error = QStringLiteral("解码器还没打开");
        return false;
    }
    if (data.isEmpty())
    {
        return true;
    }

    auto *buffer = static_cast<uint8_t *>(av_mallocz(static_cast<size_t>(data.size()) + AV_INPUT_BUFFER_PADDING_SIZE));
    if (buffer == nullptr)
    {
        *error = QStringLiteral("分配音频 extradata 失败");
        return false;
    }
    memcpy(buffer, data.constData(), static_cast<size_t>(data.size()));

    av_freep(&context_->extradata);
    context_->extradata = buffer;
    context_->extradata_size = data.size();

    // 换了 extradata 需要重新打开一次，解码器才会采纳
    if (avcodec_open2(context_, context_->codec, nullptr) < 0)
    {
        *error = QStringLiteral("带 extradata 重开音频解码器失败");
        return false;
    }
    return true;
}

// 解一个包：送进去，再把能取出来的帧全取出来（顺手重采样成 48kHz 交错 float32）
bool AudioDecoder::Decode(const QByteArray &packet, int *samples_out, QByteArray *pcm_out, QString *error)
{
    if (context_ == nullptr)
    {
        *error = QStringLiteral("解码器还没打开");
        return false;
    }

    av_packet_unref(packet_);
    // scrcpy 发来的已是裸 Opus 包，没有容器头；时间戳由外面的 12 字节包头负责
    if (av_new_packet(packet_, packet.size()) < 0)
    {
        *error = QStringLiteral("分配音频包缓冲失败");
        return false;
    }
    memcpy(packet_->data, packet.constData(), static_cast<size_t>(packet.size()));

    const int ret = avcodec_send_packet(context_, packet_);
    if (ret < 0)
    {
        *error = QStringLiteral("送音频包失败：%1").arg(AvErrorText(ret));
        return false;
    }

    return Drain(samples_out, pcm_out, error);
}

// 取干净所有已解出的帧：顺手用 swresample 转成 48kHz 交错 float32，直接能给 WASAPI 用
bool AudioDecoder::Drain(int *samples_out, QByteArray *pcm_out, QString *error)
{
    for (;;)
    {
        const int ret = avcodec_receive_frame(context_, frame_);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
        {
            return true;
        }
        if (ret < 0)
        {
            *error = QStringLiteral("收音频帧失败：%1").arg(AvErrorText(ret));
            return false;
        }

        sample_rate_ = frame_->sample_rate > 0 ? frame_->sample_rate : context_->sample_rate;
        channels_ = frame_->ch_layout.nb_channels > 0 ? frame_->ch_layout.nb_channels
                                                      : context_->ch_layout.nb_channels;
        if (samples_out != nullptr)
        {
            *samples_out += frame_->nb_samples;
        }

        if (pcm_out == nullptr)
        {
            continue;
        }

        // 第一次拿到帧才知道源格式（Opus 一般是 fltp），这时候建重采样器
        if (swr_ == nullptr)
        {
            AVChannelLayout out_layout = {};
            av_channel_layout_default(&out_layout, 2);
            SwrContext *swr = nullptr;
            const int init = swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_FLT, 48000,
                                                 &frame_->ch_layout, static_cast<AVSampleFormat>(frame_->format),
                                                 sample_rate_ > 0 ? sample_rate_ : 48000, 0, nullptr);
            av_channel_layout_uninit(&out_layout);
            if (init < 0 || swr_init(swr) < 0)
            {
                if (swr != nullptr)
                {
                    swr_free(&swr);
                }
                *error = QStringLiteral("初始化音频重采样器失败");
                return false;
            }
            swr_ = swr;
        }

        // 输出 48kHz 立体声，最多可能比输入多几帧，留点余量
        const int max_out = static_cast<int>(frame_->nb_samples) + 256;
        QByteArray chunk(static_cast<int>(max_out * 2 * sizeof(float)), Qt::Uninitialized);
        auto *out = reinterpret_cast<uint8_t *>(chunk.data());
        const int converted = swr_convert(static_cast<SwrContext *>(swr_), &out, max_out,
                                          const_cast<const uint8_t **>(frame_->extended_data), frame_->nb_samples);
        if (converted > 0)
        {
            chunk.resize(static_cast<int>(converted * 2 * sizeof(float)));
            pcm_out->append(chunk);
        }
    }
}

int AudioDecoder::SampleRate() const
{
    return sample_rate_;
}

int AudioDecoder::Channels() const
{
    return channels_;
}

} // namespace qsc::stream
