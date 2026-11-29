# QTcpSocket 读取的两个陷阱

## 一、背景

做音频转发时踩了个坑：明明 socket 里积压了 90KB 数据，我们每秒只读走 6KB，而且耗时统计显示
「一秒里有 1036ms 卡在读包上」。查下来是 `waitForReadyRead()` 的语义被想当然了。

这篇把两个相关陷阱写清楚，都是 Qt 的阻塞式 socket 读取里最容易踩的。

## 二、正文

### 1. `waitForReadyRead()` 只在"有新数据到达"时立刻返回

直觉理解是"没数据才等"，但实际语义是**"等新数据"**：

```
内核/Qt 缓存里压着 9 万字节
        │
        ├─ waitForReadyRead(200)   → 仍然阻塞，直到 socket 上再来一坨新数据
        └─ bytesAvailable()        → 90000（数据明明在）
```

后果非常隐蔽：程序不报错、不丢包、时序也连续，只是**消费速度被限流成"来一包处理一包"**。

实测（音频 Opus，20ms 一帧）：

| 写法 | 每秒包数 | 每秒媒体时长 | 积压 |
|---|---|---|---|
| `waitForReadyRead` 直接等 | 14~22 | 280~440 ms | 每秒 +10KB |
| 先看 `bytesAvailable()` | 52~66 | 1000~1080 ms | 0 |

正确写法：

```cpp
while (buffer.size() < want)
{
    // 先看已经缓存的；没有新的才去等
    if (socket_->bytesAvailable() == 0 && !socket_->waitForReadyRead(200))
    {
        // 这里才是真的没数据：判断开 / 判超时
    }
    buffer.append(socket_->read(want - buffer.size()));
}
```

**怎么发现**：光看"每秒收了多少包"看不出来——你会发现 PTS 是连续的、没有跳变，像是发送端慢。
必须同时看两个数：**socket 里还压着多少字节**（`bytesAvailable()`）和**读包耗时占比**。
积压持续增长 = 我们慢；积压为 0 且包少 = 发送端慢。

### 2. `read(n)` 要按"还差多少"要，别整块吞

这个坑小一些，但同样会丢数据：

```cpp
// 错：一次读 64KB，多读进来的部分是下一帧的开头，直接丢了
const QByteArray chunk = socket_->read(65536);

// 对：只读到刚好够解析这一帧
const QByteArray chunk = socket_->read(want - buffer.size());
```

TCP 是字节流，没有帧边界。解析循环正确的形状是：

```
while (需要更多字节)
{
    读 min(还差多少, 可用)
    一旦凑够一帧 → 解析、消费、继续
}
```

`QAbstractSocket::read(n)` 返回**最多** n 字节，可能少于 n；所以判断条件要看 `buffer.size()`，
不能看某一次 read 的返回值。

### 3. 顺带一条：这个坑在视频那边同样存在

`VideoReader::FillBuffer` 用的是同一种写法。视频没暴露问题，是因为视频包大（几 KB ~ 几十 KB）、
来得密（60~120 包/秒），`waitForReadyRead` 几乎每次都能立刻返回，掩盖了语义问题。

判断某条读链路要不要修，看一个数就够：**`bytesAvailable()` 会不会稳定在 0 附近**。
一直是 0 说明读取跟得上；缓慢增长就是被限流了。
