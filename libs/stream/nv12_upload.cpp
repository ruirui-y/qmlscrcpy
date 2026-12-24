#include "stream/nv12_upload.h"

#include <cstring>

namespace qsc::stream
{
bool PackNv12(const Frame &frame, QByteArray &y, QByteArray &uv)
{
    const qsizetype width = frame.Size().width();
    const qsizetype height = frame.Size().height();
    const qsizetype cols = (width + 1) / 2;
    const qsizetype rows = (height + 1) / 2;
    const qsizetype uv_bytes = 2 * cols;
    const bool planar = frame.Format() == PixelFormat::Yuv420P;
    if (width <= 0 || height <= 0 || !frame.Y() || !frame.U()
        || qAbs(qsizetype(frame.StrideY())) < width
        || qAbs(qsizetype(frame.StrideU())) < (planar ? cols : uv_bytes)
        || (planar && (!frame.V() || qAbs(qsizetype(frame.StrideV())) < cols)))
    {
        return false;
    }

    y.resize(width * height);
    uv.resize(uv_bytes * rows);
    auto *dst_y = y.data();
    auto *dst_uv = reinterpret_cast<quint8 *>(uv.data());
    for (qsizetype row = 0; row < height; ++row)
    {
        std::memcpy(dst_y + row * width, frame.Y() + row * frame.StrideY(), width);
    }
    for (qsizetype row = 0; row < rows; ++row)
    {
        auto *dst = dst_uv + row * uv_bytes;
        const auto *u = frame.U() + row * frame.StrideU();
        if (!planar)
        {
            std::memcpy(dst, u, uv_bytes);
            continue;
        }
        const auto *v = frame.V() + row * frame.StrideV();
        for (qsizetype col = 0; col < cols; ++col)
        {
            dst[2 * col] = u[col];
            dst[2 * col + 1] = v[col];
        }
    }
    return true;
}
} // namespace qsc::stream
