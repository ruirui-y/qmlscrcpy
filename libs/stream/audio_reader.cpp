#include "stream/audio_reader.h"

#include "protocol/video_packet.h"
#include "stream/audio_decoder.h"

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

    QByteArray buffer;

    // 每满一秒打一行：包数、字节数、解出的样本数，以及样本数反推的媒体时长
    QElapsedTimer window;
    window.start();
    int packets = 0;
    int config_packets = 0;
    qint64 bytes = 0;
    qint64 samples = 0;
    qint64 first_pts = -1;
    qint64 last_pts = 0;
    qint64 last_arrival_us = 0;
    qint64 max_gap_us = 0;
    qint64 read_ns = 0;
    qint64 decode_ns = 0;

    while (!stop_.load())
    {
        // 包头 12 字节：8 字节大端（标志位 + 微秒时间戳）+ 4 字节大端负载长度
        const qint64 packet_start_ns = window.nsecsElapsed();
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
        bytes += size;

        // 配置包是 Opus 的 extradata（OpusHead），必须在第一个数据包之前喂给解码器
        if (header.IsConfig())
        {
            ++config_packets;
            if (!decoder.SetExtradata(payload, &error))
            {
                emit SigFailed(QStringLiteral("设置音频 extradata 失败：%1").arg(error));
                break;
            }
            qInfo() << "[audio] 收到配置包" << size << "字节，前 8 字节" << payload.left(8).toHex(' ');
            continue;
        }

        ++packets;
        const qint64 decode_start_ns = window.nsecsElapsed();
        int packet_samples = 0;
        if (!decoder.Decode(payload, &packet_samples, &error))
        {
            emit SigFailed(QStringLiteral("音频解码失败：%1").arg(error));
            break;
        }
        samples += packet_samples;
        decode_ns += window.nsecsElapsed() - decode_start_ns;
        read_ns += decode_start_ns - packet_start_ns;

        const qint64 pts = header.PtsUs();
        if (first_pts < 0)
        {
            first_pts = pts;
        }
        last_pts = pts;

        // 记录相邻两包的到达间隔：区分"服务端发得慢"和"设备静音时采集暂停"
        const qint64 now_us = window.elapsed() * 1000 + 1;                                    // 只是相对量，配合 last_arrival_us 算差
        if (last_arrival_us > 0 && now_us - last_arrival_us > max_gap_us)
        {
            max_gap_us = now_us - last_arrival_us;
        }
        last_arrival_us = now_us;

        if (window.elapsed() >= 1000)
        {
            const int rate = decoder.SampleRate() > 0 ? decoder.SampleRate() : 48000;
            // samples 是"每声道样本数"，除以采样率就是这批数据覆盖的媒体时长
            const qint64 media_ms = rate > 0 ? samples * 1000 / rate : 0;
            // PTS 单位是微秒（见 protocol/video_packet.h）
            const qint64 span_ms = first_pts < 0 ? 0 : (last_pts - first_pts) / 1000;
            qInfo().nospace() << "[audio] 1s " << packets << " 包 / " << bytes << " 字节 / 解出 " << samples
                              << " 样本（" << media_ms << " ms，" << rate << "Hz " << decoder.Channels()
                              << "ch），PTS 跨度 " << span_ms << " ms，最大到达间隔 " << max_gap_us / 1000
                              << " ms，配置包 " << config_packets
                              << "，平均间隔 " << (packets > 0 ? 1000 / packets : 0) << " ms/包，socket 里还压着 "
                              << socket_->bytesAvailable() << " 字节";
            qInfo().nospace() << "[audio] 耗时：读 " << read_ns / 1000000 << " ms，解码 " << decode_ns / 1000000
                              << " ms（这一秒内）";
            read_ns = 0;
            decode_ns = 0;
            packets = 0;
            config_packets = 0;
            bytes = 0;
            samples = 0;
            first_pts = -1;
            max_gap_us = 0;
            window.restart();
        }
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
        // 缓存里压着几万字节它也照样等下一个包 —— 这就是之前每秒只读 20 个包（socket 积压 90KB）的原因
        if (socket_->bytesAvailable() == 0 && !socket_->waitForReadyRead(200))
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
