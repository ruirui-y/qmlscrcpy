#pragma once

#include <QByteArray>
#include <QString>
#include <QThread>
#include <atomic>

#include "stream/frame.h"

class QTcpSocket;

namespace qsc::stream
{

class H264Decoder;

// 视频线程：从 socket 阻塞读「12 字节头 + 负载」，解码、转成 RGB32，
// 把图直接交给 VideoItem（调用方用直连，不经过 GUI 线程的事件循环）。
//
// 转换放在这个线程：720p 一帧 3~4 ms，放 GUI 线程会拖累拖窗口这类操作，
// 而且拖窗口时 GUI 线程会被系统模态循环卡住，帧在队列里越堆越多。
class VideoReader : public QThread
{
    Q_OBJECT

public:
    // device_getter：向画布要 D3D12 设备。RHI 初始化比连接晚，所以要等到设备就绪再开硬解
    VideoReader(QTcpSocket *socket, H264Decoder *decoder, std::function<void *()> device_getter,
                QObject *parent = nullptr);

    void Stop();                                                                                    // 置停止标志，最多等 1 秒

signals:
    void SigFrameReady(qsc::stream::Frame frame);                                                   // 每解出一帧发一次；接收方用直连，跑在本线程
    void SigFailed(QString reason);                                                                 // 读或解码出错，连接实质上不可用了
    void SigEnded();                                                                                // 线程正常退出（收到 Stop 或者对端断开）

protected:
    void run() override;

private:
    // 把缓冲补到 want 字节（按读偏移算，不按缓冲区总长）；返回 false 表示已停止或连接断开
    bool FillBuffer(QByteArray &buffer, int read_pos, int want, QString *reason);

    // 等数据到达，切成 50ms 一片：Stop() 最多等 50ms 就能让线程退出去
    bool WaitForData();

    QTcpSocket *socket_;                                                                            // 已建好连接的视频 socket，本对象只读
    H264Decoder *decoder_;                                                                          // 解码器，和本线程一一对应，别跨线程共用
    std::function<void *()> device_getter_;                                                         // 取画布的 D3D12 设备，可能返回空
    std::atomic<bool> stop_{false};
};

} // namespace qsc::stream
