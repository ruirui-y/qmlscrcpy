#pragma once

#include <QByteArray>
#include <QString>
#include <QThread>
#include <atomic>

class QTcpSocket;

namespace qsc::stream
{

// 音频线程：从 audio socket 阻塞读「12 字节头 + Opus 负载」，目前只做统计（第二步接解码和声卡）。
//
// 单独一条线程的理由：socket 的 recv 是阻塞的，和视频共用一条线程的话，
// 视频那边等解码围栏（约 1.1ms/帧）会把音频的喂食节奏打乱，直接表现成爆音。
class AudioReader : public QThread
{
    Q_OBJECT

public:
    explicit AudioReader(QTcpSocket *socket, QObject *parent = nullptr);

    void Stop();                                                                                    // 置停止标志，最多等 1 秒

signals:
    void SigFailed(QString reason);                                                                 // 读或解析出错

protected:
    void run() override;

private:
    // 把 buffer 补到 want 字节；false 表示已停止或连接断开
    bool FillBuffer(QByteArray &buffer, int want, QString *reason);

    QTcpSocket *socket_;                                                                            // 已建好连接的音频 socket，本对象只读
    std::atomic<bool> stop_{false};
};

} // namespace qsc::stream
