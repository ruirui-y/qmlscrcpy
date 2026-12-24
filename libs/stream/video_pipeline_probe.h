#pragma once

#include <QtGlobal>
#include <memory>

namespace qsc::stream
{
// 每个读线程一份，生命周期跟随 run。解码和画布直连都在这个线程借用它。
// 时间单位统一为微秒；手机 PTS 只做关联，不跟电脑时钟相减。
class VideoPipelineProbe
{
public:
    VideoPipelineProbe();
    ~VideoPipelineProbe();
    static VideoPipelineProbe *Current() { return current_; }
    static qint64 Now();
    static qint64 Start() { return current_ ? Now() : 0; }
    void Wait(qint64 start, bool ready, bool timeout);
    void Read(qint64 start, qint64 bytes);
    void Header();
    void Packet(qint64 pts, int size, qint64 left);
    void Fence(qint64 start, const char *result);
    void Push(qint64 start, int outputs);
    void Output(qint64 pts);
    void Dispatched(qint64 start);
    quint64 Id() const;
    qint64 OutputPtsGap() const;

private:
    struct State;
    std::unique_ptr<State> state_;                                                               // 关闭时不分配
    static thread_local VideoPipelineProbe *current_;                                            // 仅限视频线程同步调用
};
} // namespace qsc::stream
