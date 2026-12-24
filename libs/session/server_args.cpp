#include "session/server_args.h"
#include "adb/adb_args.h"

#include <QtGlobal>

namespace qsc::session
{

// 把参数结构体拼成 scrcpy-server 的启动参数
QStringList ServerArgs::Build(const ServerParams &params)
{
    return BuildDirect(params, {}, {}, {});
}

QStringList ServerArgs::BuildDirect(const ServerParams &params, const QString &bridge, const QString &host,
                                    const QByteArray &proof_digest)
{
    QStringList args;
    QString classpath = params.server_remote_path_;
    if (!bridge.isEmpty())
    {
        classpath += QLatin1Char(':') + bridge;
    }
    args << QStringLiteral("CLASSPATH=%1").arg(classpath);
    args << QStringLiteral("app_process");
    args << QStringLiteral("/");
    if (bridge.isEmpty())
    {
        args << QStringLiteral("com.genymobile.scrcpy.Server");
    }
    else
    {
        args << QStringLiteral("qsc.direct.VideoBridge") << host << QString::fromLatin1(proof_digest)
             << adb::AdbArgs::SocketName(params.scid_);
    }
    args << params.server_version_;

    if (!params.log_level_.isEmpty())
    {
        args << QStringLiteral("log_level=%1").arg(params.log_level_);
    }

    args << QStringLiteral("video_bit_rate=%1").arg(params.bit_rate_);

    // 0 表示不缩放，交给服务端默认，别传
    if (params.max_size_ > 0)
    {
        args << QStringLiteral("max_size=%1").arg(params.max_size_);
    }
    if (params.max_fps_ > 0)
    {
        args << QStringLiteral("max_fps=%1").arg(params.max_fps_);
    }

    // 采集方向：带 @ 表示锁定，@ 后面没数字表示锁原始方向
    if (params.capture_orientation_lock_ == 1)
    {
        args << QStringLiteral("capture_orientation=@%1").arg(params.capture_orientation_);
    }
    else if (params.capture_orientation_lock_ == 2)
    {
        args << QStringLiteral("capture_orientation=@");
    }
    else
    {
        args << QStringLiteral("capture_orientation=%1").arg(params.capture_orientation_);
    }

    // 只有 forward 模式才需要：让服务端连本机，而不是本机连服务端
    if (params.tunnel_forward_)
    {
        args << QStringLiteral("tunnel_forward=true");
    }
    if (!params.crop_.isEmpty())
    {
        args << QStringLiteral("crop=%1").arg(params.crop_);
    }
    if (!params.control_)
    {
        args << QStringLiteral("control=false");
    }
    if (params.stay_awake_)
    {
        args << QStringLiteral("stay_awake=true");
    }
    if (!params.codec_options_.isEmpty())
    {
        args << QStringLiteral("codec_options=%1").arg(params.codec_options_);
    }
    if (!params.encoder_name_.isEmpty())
    {
        args << QStringLiteral("encoder_name=%1").arg(params.encoder_name_);
    }

    // 音频：要就把 codec 和码率一起传；不要就显式关掉（服务端默认值是 true，不传会多开一条 socket）
    if (params.audio_)
    {
        args << QStringLiteral("audio=true");
        args << QStringLiteral("audio_codec=opus");
        args << QStringLiteral("audio_bit_rate=%1").arg(params.audio_bit_rate_);
    }
    else
    {
        args << QStringLiteral("audio=false");
    }

    // 不传 scid 时服务端用默认值；传了就定宽 8 位十六进制，和 socket 名一致
    if (params.scid_ != 0xFFFFFFFFu)
    {
        args << QStringLiteral("scid=%1").arg(params.scid_, 8, 16, QLatin1Char('0'));
    }

    return args;
}

} // namespace qsc::session
