#pragma once

#include <QByteArray>
#include <QString>
#include <QThread>
#include <atomic>
#include <functional>
#include <memory>

#include "stream/frame.h"

class QTcpSocket;

namespace qsc::stream
{

class H264Decoder;

// 视频线程负责读包、解码，并通过直连把原生纹理或 CPU 平面交给画布。
class VideoReader : public QThread
{
    Q_OBJECT

public:
    using DeviceGetter = std::function<std::shared_ptr<void>()>;
    // 接管视频 socket，调用方在 start 前将它移到本线程。解码器由画布持有。
    VideoReader(QTcpSocket *socket, H264Decoder *decoder, DeviceGetter device_getter, QObject *parent = nullptr);

    void Stop();

signals:
    void SigTransportLost();                                                                    // 视频套接字断开，不含主动停止和解码错误
    void SigFrameReady(qsc::stream::Frame frame);                                               // 每解出一帧发一次；接收方用直连，跑在本线程
    void SigFailed(QString reason);                                                             // 读或解码出错，连接实质上不可用了
    void SigEnded();                                                                            // 线程正常退出（收到 Stop 或者对端断开）

protected:
    void run() override;

private:
    // 把缓冲补到 want 字节（按读偏移算，不按缓冲区总长）；返回 false 表示已停止或连接断开
    bool FillBuffer(QByteArray &buffer, int read_pos, int want, QString *reason);

    // 等数据到达，切成 50ms 一片：Stop() 最多等 50ms 就能让线程退出去
    bool WaitForData();

    QTcpSocket *socket_;                                                                        // 已建好连接的视频 socket，本对象只读
    H264Decoder *decoder_;                                                                      // 解码器，和本线程一一对应，别跨线程共用
    DeviceGetter device_getter_;
    std::atomic<bool> stop_{false};
};

} // namespace qsc::stream
