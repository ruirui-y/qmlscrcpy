#pragma once

#include "stream/frame.h"

#include <QByteArray>

namespace qsc::stream
{
// 把 CPU 帧整理为 R8 和 RG8 纹理需要的紧凑行。两个缓冲由渲染器跨帧复用。
bool PackNv12(const Frame &frame, QByteArray &y, QByteArray &uv);
}
