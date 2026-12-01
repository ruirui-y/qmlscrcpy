#include "stream/audio_reader.h"
#include "base/log.h"

#include "protocol/video_packet.h"
#include "stream/audio_decode_probe.h"
#include "stream/audio_decoder.h"
#include "stream/audio_output.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QTcpSocket>

namespace qsc::stream
{

AudioReader::AudioReader(QTcpSocket *socket, const QString &codec_id, QObject *parent)
    : QThread(parent), socket_(socket), codec_id_(codec_id)
{
}

// 置停止标志；socket 由调用方负责关，本线程只管读
void AudioReader::Stop()
{
    stop_.store(true);
    if (!wait(1000))
    {
        terminate();
        wait(200);
    }
}

// 读包 → 解码 → 写环形缓冲；统计全交给 AudioDecodeProbe
void AudioReader::run()
{
    if (socket_ == nullptr)
    {
        return;
    }

    QString error;
    AudioDecoder decoder;
    if (!decoder.Open(codec_id_, &error))
    {
        emit SigFailed(QStringLiteral("音频解码器打开失败：%1").arg(error));
        return;
    }

    // 声卡起不来就只解码不出声：视频那边不受影响
    const bool output_ready = output_.Start(&error);
    if (!output_ready)
    {
        qCWarning(qsc::base::lcStream) << "[audio] 声卡起不来，本次只解码不出声：" << error;
    }

    AudioDecodeProbe probe;
    QByteArray buffer;

QElapsedTimer clock;                                                                            // 只给探针计时用，不影响主流程
    clock.start();

    while (!stop_.load())
    {
        const qint64 packet_start_ns = clock.nsecsElapsed();

        // 包头 12 字节：8 字节大端（标志位 + 微秒时间戳）+ 4 字节大端负载长度
        if (!FillBuffer(buffer, qsc::protocol::VideoPacketHeader::kSize, &error))
        {
            if (!stop_.load() && !error.isEmpty())
            {
                emit SigFailed(error);
            }
            break;
        }

        qsc::protocol::VideoPacketHeader header;
        if (!qsc::protocol::VideoPacketHeader::Parse(buffer, header))
        {
            emit SigFailed(QStringLiteral("音频包头解析失败"));
            break;
        }
        buffer.remove(0, qsc::protocol::VideoPacketHeader::kSize);

        const int size = static_cast<int>(header.size_);
        if (size < 0 || size > 1024 * 1024)
        {
            emit SigFailed(QStringLiteral("音频包长度异常：%1").arg(size));
            break;
        }
        if (!FillBuffer(buffer, size, &error))
        {
            if (!stop_.load() && !error.isEmpty())
            {
                emit SigFailed(error);
            }
            break;
        }
        const QByteArray payload = buffer.left(size);
        buffer.remove(0, size);
        const qint64 decode_start_ns = clock.nsecsElapsed();

        // 配置包是 Opus 的 extradata（OpusHead），必须在第一个数据包之前喂给解码器
        if (header.IsConfig())
        {
            if (!decoder.SetExtradata(payload, &error))
            {
                emit SigFailed(QStringLiteral("设置音频 extradata 失败：%1").arg(error));
                break;
            }
            probe.OnConfigPacket(size, payload);
            continue;
        }

        int samples = 0;
        QByteArray pcm;
        if (!decoder.Decode(payload, &samples, &pcm, &error))
        {
            emit SigFailed(QStringLiteral("音频解码失败：%1").arg(error));
            break;
        }

        // 以 PCM 实际字节数算帧数：重采样后可能和输入帧数不完全一样
        if (output_ready && !pcm.isEmpty())
        {
            const int frames = pcm.size() / (2 * static_cast<int>(sizeof(float)));
            output_.Write(reinterpret_cast<const float *>(pcm.constData()), frames, header.PtsUs());
        }

        // read_ns 是"从进循环到解码开始"的差（含两次 FillBuffer），decode_ns 是解码本身
        probe.OnPacket(size, header.PtsUs(), samples, decode_start_ns - packet_start_ns,
                       clock.nsecsElapsed() - decode_start_ns);
        probe.ReportSecond(output_ready ? output_.TakeUnderruns() : 0, output_ready ? output_.BufferedMs() : 0,
                           output_ready ? output_.PlayingPtsUs() : 0, output_ready ? output_.TakeTrimmedFrames() : 0);
    }
}

// 把 buffer 补到 want 字节；连接断开或超过 2 秒没数据就返回 false
bool AudioReader::FillBuffer(QByteArray &buffer, int want, QString *reason)
{
    QElapsedTimer timer;
    timer.start();

    while (buffer.size() < want)
    {
        if (stop_.load())
        {
            return false;
        }

        // 必须先看内核/Qt 已经缓存的字节：waitForReadyRead 只在"有新数据到达"时立刻返回，
        // 缓存里压着几万字节它也照样等下一个包 —— 这就是之前每秒只读 20 个包（socket 积压 90KB）的原因。
        // 等待切成 50ms 一片：停机时最多 50ms 就能退出，不用干等 200ms
        bool ready = socket_->bytesAvailable() > 0;
        for (int waited = 0; !ready && waited < 200; waited += 50)
        {
            if (socket_->waitForReadyRead(50))
            {
                ready = true;
            }
            else if (stop_.load())
            {
                return false;
            }
        }
        if (!ready)
        {
            if (socket_->state() != QAbstractSocket::ConnectedState)
            {
                *reason = QStringLiteral("音频连接断开");
                return false;
            }
            if (timer.elapsed() > 2000)
            {
                *reason = QStringLiteral("音频 socket 2 秒没有数据");
                return false;
            }
            continue;
        }

        const QByteArray chunk = socket_->read(want - buffer.size());
        if (!chunk.isEmpty())
        {
            buffer.append(chunk);
        }
    }
    return true;
}

} // namespace qsc::stream
