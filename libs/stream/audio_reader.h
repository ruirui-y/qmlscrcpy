#pragma once

#include <QByteArray>
#include <QString>
#include <QThread>
#include <atomic>

#include "stream/audio_output.h"

class QTcpSocket;

namespace qsc::stream
{

// 音频线程：从 audio socket 阻塞读「12 字节头 + Opus 负载」，解码成 PCM 并统计。
// 播放（WASAPI）放第三步，这里只管把数据解出来、确认时序对得上。
//
// 单独一条线程的理由：socket 的 recv 是阻塞的，和视频共用一条线程的话，
// 视频那边等解码围栏（约 1.1ms/帧）会把音频的喂食节奏打乱，直接表现成爆音。
class AudioReader : public QThread
{
    Q_OBJECT

public:
    AudioReader(QTcpSocket *socket, const QString &codec_id, QObject *parent = nullptr);

    void Stop();                                                                                    // 置停止标志，最多等 1 秒

    qint64 PlayingPtsUs() const { return output_.PlayingPtsUs(); }                                   // 声卡正在播的时间戳，同步用

signals:
    void SigFailed(QString reason);                                                                 // 读、解析或解码出错

protected:
    void run() override;

private:
    // 把 buffer 补到 want 字节；false 表示已停止或连接断开
    bool FillBuffer(QByteArray &buffer, int want, QString *reason);

    QTcpSocket *socket_;                                                                            // 已建好连接的音频 socket，本对象只读
    QString codec_id_;                                                                              // 编码器 FourCC，例如 "opus"
    std::atomic<bool> stop_{false};
    AudioOutput output_;                                                                             // 声卡输出，Start 在 run() 里做
};

} // namespace qsc::stream
