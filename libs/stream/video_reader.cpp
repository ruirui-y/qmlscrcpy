#include "stream/video_reader.h"
#include "base/log.h"

#include <QDebug>
#include <QTcpSocket>

#include "protocol/video_packet.h"
#include "stream/h264_decoder.h"
#include "stream/video_traffic.h"
#include "stream/video_pipeline_probe.h"

namespace qsc::stream
{

using protocol::VideoPacketHeader;

VideoReader::VideoReader(QTcpSocket *socket, H264Decoder *decoder, DeviceGetter device_getter, QObject *parent)
    : QThread(parent), socket_(socket), decoder_(decoder), device_getter_(std::move(device_getter))
{
}

// 读偏移攒够一批才真正挪内存：QByteArray::remove(0, n) 每次都把后面的字节整体往前搬
namespace
{

constexpr int kCompactThreshold = 64 * 1024;                                                    // 攒到 64KB 才压缩一次，太小反而搬得勤

void CompactBuffer(QByteArray &buffer, int &read_pos)                                           // 把已处理的字节一次性丢掉
{
    if (read_pos < kCompactThreshold || read_pos * 2 < buffer.size())
    {
        return;
    }
    buffer.remove(0, read_pos);
    read_pos = 0;
}

} // namespace

// 取消设备等待和读包，线程退出后调用方才能销毁解码器。
void VideoReader::Stop()
{
    stop_.store(true);
    requestInterruption();
    wait();
}

// 等数据到达；200ms 一整片的时候，断开连接正好卡在这段等待里，界面会顿一下
bool VideoReader::WaitForData()
{
    for (int waited = 0; waited < 200; waited += 50)
    {
        const auto start = VideoPipelineProbe::Start();
        const bool ready = socket_->waitForReadyRead(50);
        if (auto *probe = VideoPipelineProbe::Current())
        {
            probe->Wait(start, ready, socket_->error() == QAbstractSocket::SocketTimeoutError);
        }
        if (ready)
        {
            return true;
        }
        if (stop_.load())
        {
            return false;
        }
    }
    return false;
}

// 把缓冲补到 want 字节（按读偏移算）；停机或断线返回 false 并给出原因
bool VideoReader::FillBuffer(QByteArray &buffer, int read_pos, int want, QString *reason)
{
    // 只往尾部追加，已读过的字节原地不动，压缩交给 CompactBuffer
    while (buffer.size() - read_pos < want)
    {
        if (stop_.load())
        {
            *reason = QStringLiteral("已停止");
            return false;
        }

        // 先看缓存里有没有：waitForReadyRead 只在"有新数据到达"时立刻返回，
        // 缓存里压着几十 KB 它也照样等下一个包 —— 音频那边就是这么被限流成 20 包/秒的
        if (socket_->bytesAvailable() == 0 && !WaitForData())
        {
            // 超时未必是断线，可能只是设备这会儿没画面
            if (socket_->state() != QAbstractSocket::ConnectedState)
            {
                *reason = QStringLiteral("视频连接断开：%1").arg(socket_->errorString());
                if (!stop_.load())
                {
                    emit SigTransportLost();
                }
                return false;
            }
            continue;
        }

        // 这里读多了不要紧：多出来的留在 buffer 里给下一轮，不能像 ReadInfo 那样丢掉
        const auto before = buffer.size();
        const auto start = VideoPipelineProbe::Start();
        buffer.append(socket_->readAll());
        if (auto *probe = VideoPipelineProbe::Current())
        {
            probe->Read(start, buffer.size() - before);
        }
    }
    return true;
}

// 读包、解码、发帧，循环到停机或断线
void VideoReader::run()
{
    // 还没处理完的零碎字节，半帧就存在这儿，跨循环保留
    QByteArray buffer;
    // 已经处理到 buffer 的哪个位置；攒够一批才真正挪内存
    int read_pos = 0;
    QVector<Frame> frames;                                                                      // 一次 Push 可能吐出多帧，所以用容器接
    QString error;                                                                              // 出错原因，往上传给界面

    // TakeVideoSocket 已转移所有权，所有退出路径都在读线程释放它。
    std::unique_ptr<QTcpSocket> socket_owner(socket_);
    std::shared_ptr<void> device;
    if (decoder_->HardwareAllowed() && device_getter_ && !stop_.load())
    {
        device = device_getter_();
    }
    if (stop_.load())
    {
        emit SigEnded();
        return;
    }
    decoder_->SetExternalDevice(device.get());
    if (!decoder_->Open(&error))
    {
        emit SigFailed(QStringLiteral("解码器打开失败：%1").arg(error));
        emit SigEnded();
        return;
    }
    qCInfo(qsc::base::lcStream) << "[decode] 硬解" << (decoder_->Hardware() ? "d3d12va" : "关(软解)");

    VideoPipelineProbe scope;
    auto *probe = VideoPipelineProbe::Current();
    // 即使缓存里堆着完整帧，断开时也无需先解完所有积压。
    while (!stop_.load())
    {
        // TCP 是字节流，帧边界得自己数：先凑够 12 字节包头，才知道这一帧有多长
        if (!FillBuffer(buffer, read_pos, VideoPacketHeader::kSize, &error))
        {
            // 用户主动断开不算错误，只有真出事才往界面上抛
            if (!stop_.load())
            {
                emit SigFailed(error);
            }
            emit SigEnded();
            return;
        }

        if (probe)
        {
            probe->Header();
        }
        // 解析只读不消费：包头原地不动，等整帧到齐再一起前进读偏移
        VideoPacketHeader header;
        if (!VideoPacketHeader::Parse(buffer.constData() + read_pos, buffer.size() - read_pos, header))
        {
            emit SigFailed(QStringLiteral("包头解析失败"));
            emit SigEnded();
            return;
        }

        // 5.0 起尺寸变化会插一条 SESSION 包：12 字节就是全部，后面没有负载
        if (header.IsSession())
        {
            read_pos += VideoPacketHeader::kSize;
            CompactBuffer(buffer, read_pos);
            qCInfo(qsc::base::lcStream) << "[read] 尺寸变化" << header.SessionWidth() << "x" << header.SessionHeight();
            continue;
        }

        // 第二次补的是整帧的长度：包头已经在 buffer 里，这里只是把负载等齐
        const int total = VideoPacketHeader::kSize + static_cast<int>(header.size_);
        if (!FillBuffer(buffer, read_pos, total, &error))
        {
            if (!stop_.load())
            {
                emit SigFailed(error);
            }
            emit SigEnded();
            return;
        }

        if (probe && !header.IsConfig())
        {
            probe->Packet(header.PtsUs(), total, buffer.size() - read_pos - total);
        }
        // 负载直接把指针交给解码器：不切副本，解码器自己拷进 AVPacket
        const char *payload = buffer.constData() + read_pos + VideoPacketHeader::kSize;
        read_pos += total;
        // 记实际流量：头 + 负载才是线上真正收到的字节
        VideoTraffic::Instance().AddBytes(total);

        // 配置包只存不放画面；容器复用，clear 只清大小不释放容量
        frames.clear();
        const auto push_start = VideoPipelineProbe::Start();
        const bool pushed = decoder_->Push(payload, static_cast<int>(header.size_), header.IsConfig(),
                                           header.PtsUs(), frames, &error);
        if (probe)
        {
            probe->Push(push_start, static_cast<int>(frames.size()));
        }
        CompactBuffer(buffer, read_pos);
        if (!pushed)
        {
            emit SigFailed(error);
            emit SigEnded();
            return;
        }

        // 直连：这里等于就地调 VideoItem::Present，不进 GUI 线程队列
        for (const Frame &frame : frames)
        {
            if (probe)
            {
                probe->Output(frame.PtsUs());
            }
            const auto dispatch_start = VideoPipelineProbe::Start();
            emit SigFrameReady(frame);
            if (probe)
            {
                probe->Dispatched(dispatch_start);
            }
        }
    }
    emit SigEnded();
}

} // namespace qsc::stream
