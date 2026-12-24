#include <QtTest>

#include <QDeadlineTimer>
#include <QSemaphore>
#include <QTcpSocket>

#include <atomic>
#include <memory>

#include "stream/h264_decoder.h"
#include "stream/nv12_upload.h"
#include "stream/video_reader.h"
#include "stream/video_pipeline_probe.h"
#include "../ui/frame_pacer.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

// 验证 third_party 里那份预编译 FFmpeg 真的能用：版本够、H.264 解码器在、上下文能开。
class FfmpegTest : public QObject
{
    Q_OBJECT

private slots:
    void VersionIsUsable();
    void H264DecoderIsAvailable();
    void DecoderContextOpens();
    void PackPaddedYuv420P();
    void PackOddNv12();
    void StopDuringDeviceWait();
    void SoftwareSkipsDeviceWait();
    void AdjacentOutputPts();
    void FramePacing();
};

// FFmpeg 版本要够我们用到的 API
void FfmpegTest::VersionIsUsable()
{
    qInfo() << "avcodec" << avcodec_version() << "avutil" << avutil_version();
    QVERIFY(avcodec_version() >= AV_VERSION_INT(58, 0, 0));
}

// H.264 解码器必须存在
void FfmpegTest::H264DecoderIsAvailable()
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    QVERIFY(codec != nullptr);
    QCOMPARE(codec->id, AV_CODEC_ID_H264);
}

// 按 H.264 能打开解码上下文
void FfmpegTest::DecoderContextOpens()
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    QVERIFY(codec != nullptr);

    AVCodecContext *context = avcodec_alloc_context3(codec);
    QVERIFY(context != nullptr);
    QCOMPARE(avcodec_open2(context, codec, nullptr), 0);

    // avcodec_free_context 会把指针置空，顺手把这条也钉住
    avcodec_free_context(&context);
    QVERIFY(context == nullptr);
}

// 654 像素宽时，U/V 每行各有 327 个样本。填充和下一行都不能被当成有效色度。
void FfmpegTest::PackPaddedYuv420P()
{
    using namespace qsc::stream;
    QByteArray y(672 * 4, 'Y'), u(384 * 2, 'X'), v(352 * 2, 'Z');
    QByteArray expected;
    for (int row = 0; row < 2; ++row)
    {
        for (int col = 0; col < 327; ++col)
        {
            u[row * 384 + col] = static_cast<char>((col + row) % 97);
            v[row * 352 + col] = static_cast<char>(128 + (col + row) % 97);
            expected.append(u[row * 384 + col]);
            expected.append(v[row * 352 + col]);
        }
    }
    const auto *yp = reinterpret_cast<const quint8 *>(y.constData());
    const auto *up = reinterpret_cast<const quint8 *>(u.constData());
    const auto *vp = reinterpret_cast<const quint8 *>(v.constData());
    QByteArray luma, chroma;
    QVERIFY(PackNv12(Frame({654, 4}, PixelFormat::Yuv420P, yp, up, vp, 672, 384, 352, {}), luma, chroma));
    QCOMPARE(luma, QByteArray(654 * 4, 'Y'));
    QCOMPARE(chroma, expected);
    QVERIFY(!PackNv12(Frame({654, 4}, PixelFormat::Yuv420P, yp, up, nullptr, 672, 384, 352, {}), luma, chroma));
    QVERIFY(!PackNv12(Frame({654, 4}, PixelFormat::Yuv420P, yp, up, vp, 672, 326, 352, {}), luma, chroma));
}

void FfmpegTest::PackOddNv12()
{
    using namespace qsc::stream;
    const quint8 y[] = {1, 2, 3, 0, 4, 5, 6, 0, 7, 8, 9, 0};
    const quint8 uv[] = {1, 2, 3, 4, 0, 5, 6, 7, 8, 0};
    QByteArray luma, chroma;
    QVERIFY(PackNv12(Frame({3, 3}, PixelFormat::Nv12, y, uv, nullptr, 4, 5, 0, {}), luma, chroma));
    QCOMPARE(luma, QByteArray::fromHex("010203040506070809"));
    QCOMPARE(chroma, QByteArray::fromHex("0102030405060708"));
}

void FfmpegTest::StopDuringDeviceWait()
{
    using namespace qsc::stream;
    H264Decoder decoder;
    QSemaphore waiting;
    auto *socket = new QTcpSocket;
    VideoReader reader(socket, &decoder, [&waiting]()
    {
        waiting.release();
        QDeadlineTimer timeout(2000);
        while (!QThread::currentThread()->isInterruptionRequested() && !timeout.hasExpired())
        {
            QThread::msleep(5);
        }
        return std::shared_ptr<void>();
    });
    socket->moveToThread(&reader);
    QSignalSpy ended(&reader, &VideoReader::SigEnded);
    QSignalSpy failed(&reader, &VideoReader::SigFailed);
    QSignalSpy lost(&reader, &VideoReader::SigTransportLost);
    reader.start();
    const bool entered = waiting.tryAcquire(1, 2000);
    reader.Stop();
    QVERIFY(entered);
    QCOMPARE(ended.count(), 1);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(lost.count(), 0);
}

void FfmpegTest::SoftwareSkipsDeviceWait()
{
    using namespace qsc::stream;
    H264Decoder decoder;
    decoder.SetHardwareAllowed(false);
    auto *socket = new QTcpSocket;
    std::atomic<bool> requested{false};
    VideoReader reader(socket, &decoder, [&requested]()
    {
        requested = true;
        return std::shared_ptr<void>();
    });
    socket->moveToThread(&reader);
    QSignalSpy lost(&reader, &VideoReader::SigTransportLost);
    reader.start();
    const bool finished = reader.wait(2000);
    reader.Stop();
    QVERIFY(finished);
    QVERIFY(!requested.load());
    QCOMPARE(lost.count(), 1);
}

void FfmpegTest::AdjacentOutputPts()
{
    using qsc::stream::VideoPipelineProbe;
    const auto old = qgetenv("QS_TRACE_PIPE");
    qputenv("QS_TRACE_PIPE", "1");
    VideoPipelineProbe probe;
    if (old.isNull())
    {
        qunsetenv("QS_TRACE_PIPE");
    }
    else
    {
        qputenv("QS_TRACE_PIPE", old);
    }
    QVERIFY(VideoPipelineProbe::Current() == &probe);
    probe.Push(VideoPipelineProbe::Now(), 2);
    probe.Output(90000);
    QCOMPARE(probe.OutputPtsGap(), 0);
    probe.Output(98333);
    QCOMPARE(probe.OutputPtsGap(), 8333);
    probe.Push(VideoPipelineProbe::Now(), 0);
    probe.Push(VideoPipelineProbe::Now(), 1);
    probe.Output(97000);
    QCOMPARE(probe.OutputPtsGap(), -1333);
    QCOMPARE(probe.Id(), 3u);
}

void FfmpegTest::FramePacing()
{
    qsc::ui::FramePacer pacer;
    QCOMPARE(pacer.Schedule(0, 10000, 6), 10000);
    QCOMPARE(pacer.Schedule(8333, 11000, 6), 17000);
    QCOMPARE(pacer.Schedule(16666, 30000, 6), 30000);
    QCOMPARE(pacer.Schedule(24999, 36000, 6), 38333);
    QCOMPARE(pacer.Schedule(25000, 37000, 0), 37000);
    QCOMPARE(pacer.Schedule(1000, 38000, 6), 38000);
    QCOMPARE(pacer.Schedule(101000, 39000, 6), 39000);
    QCOMPARE(pacer.Schedule(109333, 200000, 6), 200000);
}

QTEST_GUILESS_MAIN(FfmpegTest)

#include "tst_ffmpeg.moc"
