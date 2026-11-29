#include "stream/audio_reader.h"

#include "protocol/video_packet.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QTcpSocket>

namespace qsc::stream
{

AudioReader::AudioReader(QTcpSocket *socket, QObject *parent) : QThread(parent), socket_(socket)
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

    QByteArray buffer;
    QString error;

    // 每满一秒打一行：音频包里暂时不解析内容，只看"收到多少、PTS 走多快"
    QElapsedTimer window;
    window.start();
    int packets = 0;
    qint64 bytes = 0;
    qint64 first_pts = -1;
    qint64 last_pts = 0;

    while (!stop_.load())
    {
        // 包头 12 字节：8 字节大端（标志位 + 纳秒时间戳）+ 4 字节大端负载长度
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
        buffer.remove(0, size);

        // 配置包（Opus 的 extradata）没有时间戳，单独计数不参与 PTS 统计
        if (!header.IsConfig())
        {
            const qint64 pts = header.PtsUs();
            if (first_pts < 0)
            {
                first_pts = pts;
            }
            last_pts = pts;
            ++packets;
        }
        bytes += size;

        if (window.elapsed() >= 1000)
        {
            // PTS 单位是微秒（见 protocol/video_packet.h），换算成毫秒要除 1000
            const qint64 span_ms = first_pts < 0 ? 0 : (last_pts - first_pts) / 1000;
            qInfo().nospace() << "[audio] 1s " << packets << " 包 / " << bytes << " 字节，PTS 跨度 " << span_ms
                              << " ms（首 " << first_pts << " 末 " << last_pts << "，配置包另计）";
            packets = 0;
            bytes = 0;
            first_pts = -1;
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
        if (!socket_->waitForReadyRead(200))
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
