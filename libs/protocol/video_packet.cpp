#include "protocol/video_packet.h"

#include "protocol/wire.h"

namespace qsc::protocol
{

// 解析 12 字节视频包头，低 61 位是 PTS 微秒
bool VideoPacketHeader::Parse(const QByteArray &buffer, VideoPacketHeader &header)
{
    return Parse(buffer.constData(), static_cast<int>(buffer.size()), header);
}

// 指针版本：读循环里手上有读偏移，用这个就不用为 12 字节再切一个 QByteArray
bool VideoPacketHeader::Parse(const char *data, int available, VideoPacketHeader &header)
{
    if (data == nullptr || available < kSize)
    {
        return false;
    }

    WireReader reader(QByteArray::fromRawData(data, kSize));
    VideoPacketHeader parsed;
    // 顺序固定：先 8 字节标志位+时间戳，再 4 字节长度
    if (!reader.ReadU64(parsed.pts_flags_) || !reader.ReadU32(parsed.size_))
    {
        return false;
    }

    header = parsed;
    return true;
}

QByteArray VideoPacketHeader::Serialize() const
{
    QByteArray out;
    out.reserve(kSize);
    AppendU64(out, pts_flags_);
    AppendU32(out, size_);
    return out;
}

} // namespace qsc::protocol
