#include "session/server_session.h"

#include "base/log.h"
#include "session/direct_video.h"

#include <QCryptographicHash>
#include <QSslSocket>

#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHostAddress>
#include <QProcess>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QThread>

#include <utility>

#include "adb/adb_args.h"
#include "adb/adb_runner.h"
#include "protocol/wire.h"

namespace qsc::session
{
namespace
{

constexpr int kReverseAcceptTimeoutMs = 10000;                                                  // reverse 模式下等设备连过来
constexpr int kForwardConnectAttempts = 30;                                                     // forward 模式下重试次数
constexpr int kForwardConnectIntervalMs = 300;                                                  // 每次重试间隔
constexpr int kForwardConnectTimeoutMs = 1000;                                                  // 单次 connect 超时
constexpr int kInfoPollMs = 300;                                                                // 设备信息轮询间隔
constexpr int kInfoTimeoutMs = 3000;                                                            // 设备信息总超时
constexpr int kDeviceNameBytes = 64;                                                            // 设备名固定 64 字节，后面补 0
constexpr int kInfoBytes = kDeviceNameBytes + 16;                                               // 再加 4 字节编码器 id + 4 会话标志 + 4 宽 + 4 高
constexpr int kPushTimeoutMs = 60000;                                                           // 首次 push 可能要传几十 MB 的 jar
constexpr quint32 kScidUnset = 0xFFFFFFFFu;

} // namespace

ServerSession::ServerSession(ServerParams params) : params_(std::move(params))
{
}

ServerSession::~ServerSession()
{
    Stop();
}

// 同步建链：推 server、建隧道、起进程、连两个 socket、读设备信息
ConnectResult ServerSession::Start()
{
    if (params_.direct_video_ && params_.use_reverse_ && params_.control_)
    {
        const QString host = direct::DeviceHost(params_.serial_);
        if (!host.isEmpty())
        {
            ConnectResult result = StartAttempt(host);
            if (result.ok_)
            {
                return result;
            }
            qWarning() << "[direct] 直连失败，回退 ADB" << result.error_;
            // 上一次服务可能已删除 jar。重新推送并换一个 socket 名，避免串入迟到的连接。
            params_.scid_ = kScidUnset;
        }
    }
    return StartAttempt({});
}

ConnectResult ServerSession::StartAttempt(const QString &direct_host)
{
    direct_mode_ = !direct_host.isEmpty();
    ConnectResult result;

    // 不传 scid 服务端会自己抽一个，我们就不知道 socket 名；这里先定死一个
    if (params_.scid_ == kScidUnset)
    {
        params_.scid_ = static_cast<quint32>(QRandomGenerator::global()->bounded(1, 0x7FFFFFFF));
    }

    qInfo() << "[session] 开始连接" << (params_.serial_.isEmpty() ? QStringLiteral("(默认设备)")
                                                                 : params_.serial_);

    QElapsedTimer timer;
    timer.start();

    QString error;
    if (!PushServer(&error))
    {
        result.error_ = error;
        Stop();
        return result;
    }
    if (!SetUpTunnel(&error))
    {
        result.error_ = error;
        Stop();
        return result;
    }
    const bool started = direct_mode_ ? StartDirect(direct_host, &error) : StartServerProcess(&error);
    if (!started)
    {
        result.error_ = error;
        Stop();
        return result;
    }
    if (!ConnectSockets(&result))
    {
        Stop();
        return result;
    }

    result.ok_ = true;
    result.used_forward_ = forward_mode_;
    result.used_direct_ = direct_mode_;
    qInfo() << "[session] 连接完成：" << result.device_name_ << result.frame_size_
            << (direct_mode_ ? "direct-tls" : forward_mode_ ? "forward" : "reverse") << "耗时" << timer.elapsed() << "ms";
    return result;
}

// 把 server jar 推到设备临时目录
bool ServerSession::PushServer(QString *error)
{
    const QString local_path = ResolveLocalServerPath();
    if (!QFileInfo::exists(local_path))
    {
        *error = QStringLiteral("找不到本地的 scrcpy-server：%1").arg(local_path);
        return false;
    }

    const QStringList args = adb::AdbArgs::Push(params_.serial_, local_path, params_.server_remote_path_);
    const adb::AdbResult pushed = adb::Run(args, kPushTimeoutMs);
    if (!pushed.Ok())
    {
        *error = QStringLiteral("推送 scrcpy-server 失败：%1")
                     .arg(pushed.ErrorText());
        return false;
    }

    qInfo() << "[session] server 已推送到" << params_.server_remote_path_;
    return true;
}

// 按 reverse 或 forward 建 adb 隧道
bool ServerSession::SetUpTunnel(QString *error)
{
    if (params_.use_reverse_)
    {
        const QStringList reverse_args = adb::AdbArgs::Reverse(params_.serial_, TunnelName(), params_.local_port_);
        const adb::AdbResult reversed = adb::Run(reverse_args);

        // reverse 设好后是本机先 listen，设备连过来
        if (reversed.Ok())
        {
            tunnel_enabled_ = true;
            if (!server_socket_.listen(QHostAddress::LocalHost, params_.local_port_))
            {
                *error = QStringLiteral("本机监听 %1 端口失败：%2")
                             .arg(params_.local_port_)
                             .arg(server_socket_.errorString());
                return false;
            }
            forward_mode_ = false;
            qInfo() << "[session] adb reverse 就绪，本机已监听" << params_.local_port_;
            return true;
        }

        if (direct_mode_)
        {
            *error = QStringLiteral("辅助通道 reverse 建立失败");
            return false;
        }
        // 国产机 reverse 会报 more than one device（USB+无线两条通道），照样降级 forward
        qWarning() << "[session] adb reverse 失败，降级 forward："
                   << reversed.ErrorText();
    }

    const QStringList forward_args = adb::AdbArgs::Forward(params_.serial_, params_.local_port_, SocketName());
    const adb::AdbResult forwarded = adb::Run(forward_args);
    if (!forwarded.Ok())
    {
        *error = QStringLiteral("adb forward 失败：%1")
                     .arg(forwarded.ErrorText());
        return false;
    }

    forward_mode_ = true;
    tunnel_enabled_ = true;
    qInfo() << "[session] adb forward 就绪";
    return true;
}

QString ServerSession::TunnelName() const
{
    return direct_mode_ ? SocketName() + QStringLiteral("_adb") : SocketName();
}

bool ServerSession::StartDirect(const QString &host, QString *error)
{
    const QString jar = QCoreApplication::applicationDirPath() + QStringLiteral("/qsc-direct.jar");
    const QString remote = QStringLiteral("/data/local/tmp/qsc-direct.jar");
    if (!QSslSocket::supportsSsl() || !QFileInfo(jar).isFile())
    {
        *error = QStringLiteral("缺少 TLS 后端或 qsc-direct.jar");
        return false;
    }
    if (!adb::Run(adb::AdbArgs::Push(params_.serial_, jar, remote), 5000).Ok())
    {
        *error = QStringLiteral("直连桥接程序推送失败");
        return false;
    }

    const auto proof = direct::NewProof();
    const auto digest = QCryptographicHash::hash(proof, QCryptographicHash::Sha256).toBase64();
    auto launch = ServerArgs::BuildDirect(params_, remote, host, digest);
    server_process_ = adb::StartLongRunning(adb::AdbArgs::Shell(params_.serial_, launch), error);
    if (!server_process_)
    {
        return false;
    }
    video_socket_ = direct::Connect(server_process_, host, proof, error);
    if (!video_socket_)
    {
        DrainServerOutput();
        *error += QStringLiteral("，服务端输出：%1").arg(ServerOutputTail());
        return false;
    }
    return true;
}

// 在设备上拉起 server 进程
bool ServerSession::StartServerProcess(QString *error)
{
    ServerParams launch = params_;
    launch.tunnel_forward_ = forward_mode_;

    const QStringList args = adb::AdbArgs::Shell(params_.serial_, ServerArgs::Build(launch));

    QString start_error;
    server_process_ = adb::StartLongRunning(args, &start_error);
    if (server_process_ == nullptr)
    {
        *error = QStringLiteral("启动 scrcpy-server 失败：%1").arg(start_error);
        return false;
    }

    // 参数拼错服务端会立刻退出；等一会儿看一眼能把它的报错原样带出来
    if (server_process_->waitForFinished(800))
    {
        DrainServerOutput();
        *error = QStringLiteral("scrcpy-server 立刻退出了：%1").arg(ServerOutputTail());
        return false;
    }

    qInfo() << "[session] server 进程已启动，" << (forward_mode_ ? "forward" : "reverse");
    return true;
}

// 拿到视频和控制两个 socket，两种模式的连接顺序不同
bool ServerSession::ConnectSockets(ConnectResult *result)
{
    if (direct_mode_)
    {
        return ReadInfo(video_socket_, result) && AcceptAuxiliary(result);
    }
    if (forward_mode_)
    {
        return ConnectForForward(result);
    }
    return AcceptForReverse(result);
}

// reverse 模式：等 server 反向连过来，控制连接可能晚到
bool ServerSession::AcceptForReverse(ConnectResult *result)
{
    // 设备端先连视频 socket，再连控制 socket，顺序不能反
    bool timed_out = false;
    if (!server_socket_.waitForNewConnection(kReverseAcceptTimeoutMs, &timed_out) || timed_out)
    {
        DrainServerOutput();
        result->error_ = QStringLiteral("等待设备连入超时（reverse），端口 %1；服务端输出：%2")
                             .arg(params_.local_port_)
                             .arg(ServerOutputTail());
        return false;
    }
    video_socket_ = server_socket_.nextPendingConnection();
    if (video_socket_ == nullptr)
    {
        result->error_ = QStringLiteral("拿到视频 socket 失败");
        return false;
    }

    // 先把视频通道上的设备信息读掉，再等控制连接
    if (!ReadInfo(video_socket_, result))
    {
        DrainServerOutput();
        result->error_ += QStringLiteral("；服务端输出：%1").arg(ServerOutputTail());
        return false;
    }

    return AcceptAuxiliary(result);
}

bool ServerSession::AcceptAuxiliary(ConnectResult *result)
{
    // 开了音频时，设备会在视频之后先连一条音频 socket。它开头是 4 字节编码器 FourCC（"opus"），
    // 不是包，所以先把这 4 字节读掉，剩下的包流留给 AudioReader
    if (params_.audio_)
    {
        QElapsedTimer audio_wait;
        audio_wait.start();
        while (audio_wait.elapsed() < kReverseAcceptTimeoutMs)
        {
            if (server_socket_.hasPendingConnections() || server_socket_.waitForNewConnection(500))
            {
                break;
            }
        }

        if (!server_socket_.hasPendingConnections())
        {
            DrainServerOutput();
            result->error_ = QStringLiteral("等待音频 socket 超时（reverse）；服务端输出：%1").arg(ServerOutputTail());
            return false;
        }

        audio_socket_ = server_socket_.nextPendingConnection();
        if (audio_socket_ == nullptr || !ReadAudioMeta(audio_socket_, result))
        {
            DrainServerOutput();
            result->error_ += QStringLiteral("；服务端输出：%1").arg(ServerOutputTail());
            return false;
        }
        qInfo() << "[session] 音频 socket 就绪，编码器" << audio_codec_;
    }

    // 第二条控制连接用轮询：adb 转发会把两条连接串行化，一次长等会一直超时
    QElapsedTimer control_wait;
    control_wait.start();
    while (control_wait.elapsed() < kReverseAcceptTimeoutMs)
    {
        if (server_socket_.hasPendingConnections() || server_socket_.waitForNewConnection(500))
        {
            break;
        }
        qInfo() << "[session] 还在等控制 socket，" << control_wait.elapsed()
                << "ms；监听中:" << server_socket_.isListening();
    }

    if (!server_socket_.hasPendingConnections())
    {
        DrainServerOutput();
        const QString state = (server_process_ != nullptr
                               && server_process_->state() == QProcess::NotRunning)
                                  ? QStringLiteral("已退出，exit=%1").arg(server_process_->exitCode())
                                  : QStringLiteral("仍在运行");
        result->error_ = QStringLiteral("等待控制 socket 超时（reverse）；服务端%1；输出：%2")
                             .arg(state, ServerOutputTail());
        return false;
    }

    control_socket_ = server_socket_.nextPendingConnection();
    if (control_socket_ == nullptr)
    {
        result->error_ = QStringLiteral("拿到控制 socket 失败");
        return false;
    }

    // 两条都到手了，监听端口可以放掉
    server_socket_.close();
    return true;
}

// forward 模式：主动连本机端口，两个都连上再读
bool ServerSession::ConnectForForward(ConnectResult *result)
{
    for (int attempt = 0; attempt < kForwardConnectAttempts; ++attempt)
    {
        auto *video = new QTcpSocket();
        auto *audio = params_.audio_ ? new QTcpSocket() : nullptr;
        auto *control = new QTcpSocket();

        // 三条连接都建好服务端才往下走：它按 video → audio → control 的顺序发 dummy/元信息
        video->connectToHost(QHostAddress::LocalHost, params_.local_port_);
        if (audio != nullptr)
        {
            audio->connectToHost(QHostAddress::LocalHost, params_.local_port_);
        }
        control->connectToHost(QHostAddress::LocalHost, params_.local_port_);

        bool ready = false;
        if (video->waitForConnected(kForwardConnectTimeoutMs)
            && control->waitForConnected(kForwardConnectTimeoutMs)
            && (audio == nullptr || audio->waitForConnected(kForwardConnectTimeoutMs)))
        {
            if (video->waitForReadyRead(kForwardConnectTimeoutMs))
            {
                video->read(1);                                                                 // 吃掉握手用的 dummy 字节
                ready = ReadInfo(video, result);
            }
            if (ready && audio != nullptr)
            {
                ready = ReadAudioMeta(audio, result);                                           // 音频 socket 开头是 4 字节编码器 FourCC
            }
        }

        if (ready)
        {
            // control 上也有一个 dummy 字节，吃掉免得后面当垃圾数据
            if (control->waitForReadyRead(kForwardConnectTimeoutMs))
            {
                control->read(1);
            }
            video_socket_ = video;
            audio_socket_ = audio;
            control_socket_ = control;
            result->error_.clear();
            break;
        }

        delete video;
        delete audio;
        delete control;
        QThread::msleep(kForwardConnectIntervalMs);
    }

    if (video_socket_ == nullptr)
    {
        if (result->error_.isEmpty())
        {
            result->error_ = QStringLiteral("连接视频 socket 失败（forward），重试 %1 次")
                                 .arg(kForwardConnectAttempts);
        }
        DrainServerOutput();
        result->error_ += QStringLiteral("；服务端输出：%1").arg(ServerOutputTail());
        return false;
    }

    return true;
}

// 读音频 socket 开头的 4 字节编码器 FourCC（大端 ASCII，例如 "opus"）；包流从第 5 字节开始
bool ServerSession::ReadAudioMeta(QTcpSocket *socket, ConnectResult *result)
{
    QByteArray buffer;
    QElapsedTimer timer;
    timer.start();

    while (buffer.size() < 4)
    {
        if (timer.elapsed() > kInfoTimeoutMs)
        {
            result->error_ = QStringLiteral("读取音频编码器标识超时，只收到 %1/4 字节").arg(buffer.size());
            return false;
        }
        if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(kInfoPollMs)
            && socket->state() != QAbstractSocket::ConnectedState)
        {
            result->error_ = QStringLiteral("读取音频编码器标识时连接断开");
            return false;
        }
        const QByteArray chunk = socket->read(4 - buffer.size());
        if (!chunk.isEmpty())
        {
            buffer.append(chunk);
        }
    }

    audio_codec_ = QString::fromLatin1(buffer);
    if (audio_codec_ != QStringLiteral("opus"))
    {
        // 只支持 opus：服务端也是按我们传的 audio_codec 来编的，出现别的说明参数没生效
        result->error_ = QStringLiteral("音频编码器不支持：%1").arg(audio_codec_);
        return false;
    }
    return true;
}

// 音频 socket 交给读线程：交出去之后本对象不再管它
QTcpSocket *ServerSession::TakeAudioSocket()
{
    QTcpSocket *socket = audio_socket_;
    audio_socket_ = nullptr;
    return socket;
}

// 读 server 发来的设备信息：名字长度、名字、宽高
bool ServerSession::ReadInfo(QTcpSocket *socket, ConnectResult *result)
{
    // 设备信息固定 80 字节：名 64 + 编码器 id 4 + 会话标志 4 + 宽 4 + 高 4
    QByteArray buffer;
    QElapsedTimer timer;
    timer.start();

    while (buffer.size() < kInfoBytes)
    {
        if (timer.elapsed() > kInfoTimeoutMs)
        {
            result->error_ = QStringLiteral("读取设备信息超时，只收到 %1/%2 字节")
                                 .arg(buffer.size())
                                 .arg(kInfoBytes);
            return false;
        }
        if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(kInfoPollMs)
            && socket->state() != QAbstractSocket::ConnectedState)
            {
            result->error_ = QStringLiteral("读取设备信息时连接断开");
            return false;
        }

        // 只读还缺的字节：readAll 会把设备信息之后的流数据一起读进来丢掉
        const QByteArray chunk = socket->read(kInfoBytes - buffer.size());
        if (!chunk.isEmpty())
        {
            buffer.append(chunk);
        }
    }

    int name_length = static_cast<int>(buffer.indexOf('\0'));
    if (name_length <= 0 || name_length > kDeviceNameBytes)
    {
        name_length = kDeviceNameBytes;
    }
    result->device_name_ = QString::fromUtf8(buffer.left(name_length));

    protocol::WireReader reader(buffer);
    quint32 codec_id = 0;
    quint32 width = 0;
    quint32 height = 0;
    // 中间那个 4 字节是会话标志（最高位固定置 1），这里用不上，跳过
    if (!reader.Skip(kDeviceNameBytes) || !reader.ReadU32(codec_id) || !reader.Skip(4)
        || !reader.ReadU32(width) || !reader.ReadU32(height))
        {
        result->error_ = QStringLiteral("设备信息解析失败");
        return false;
    }

    result->codec_id_ = codec_id;
    result->frame_size_ = QSize(static_cast<int>(width), static_cast<int>(height));
    return true;
}

// 把 server 进程的日志读干净，只留尾部，出错才说得清原因
void ServerSession::DrainServerOutput()
{
    if (server_process_ == nullptr)
    {
        return;
    }
    // readAll* 不会阻塞，有多少拿多少
    server_output_.append(server_process_->readAllStandardError());
    server_output_.append(server_process_->readAllStandardOutput());
}

QString ServerSession::ServerOutputTail() const
{
    const QString text = QString::fromUtf8(server_output_).trimmed();
    if (text.isEmpty())
    {
        return QStringLiteral("(无输出)");
    }
    // 报错信息里只留最后一段，前面的多是 JVM 噪声
    static constexpr int kTailChars = 600;
    if (text.size() <= kTailChars)
    {
        return text;
    }
    return QStringLiteral("…") + text.right(kTailChars);
}

// 拆掉这次建的所有隧道
void ServerSession::RemoveTunnel()
{
    if (!tunnel_enabled_)
    {
        return;
    }

    if (forward_mode_)
    {
        adb::Run(adb::AdbArgs::ForwardRemove(params_.serial_, params_.local_port_), 5000);
    }
    else
    {
        adb::Run(adb::AdbArgs::ReverseRemove(params_.serial_, TunnelName()), 5000);
    }
    tunnel_enabled_ = false;
}

QString ServerSession::ResolveLocalServerPath() const
{
    if (!params_.server_local_path_.isEmpty())
    {
        return params_.server_local_path_;
    }
    // 默认和 exe 放一起：部署时 third_party/scrcpy-server 会被拷到输出目录
    return QCoreApplication::applicationDirPath() + QStringLiteral("/scrcpy-server");
}

QString ServerSession::SocketName() const
{
    return adb::AdbArgs::SocketName(params_.scid_);
}

// 关进程、拆隧道、放 socket
void ServerSession::Stop()
{
    if (video_socket_ != nullptr)
    {
        video_socket_->close();
        delete video_socket_;
        video_socket_ = nullptr;
    }
    if (control_socket_ != nullptr)
    {
        control_socket_->close();
        delete control_socket_;
        control_socket_ = nullptr;
    }
    if (audio_socket_ != nullptr)
    {
        audio_socket_->close();
        delete audio_socket_;
        audio_socket_ = nullptr;
    }

    server_socket_.close();
    while (server_socket_.hasPendingConnections())
    {
        delete server_socket_.nextPendingConnection();
    }

    if (server_process_ != nullptr)
    {
        // adb shell 起来的是一个长驻进程，杀掉 adb 客户端会连带把设备上的服务端收掉
        server_process_->kill();
        server_process_->waitForFinished(3000);
        delete server_process_;
        server_process_ = nullptr;
    }

    RemoveTunnel();
    forward_mode_ = false;
    server_output_.clear();
}

// 交出视频 socket，之后归读取方管
QTcpSocket *ServerSession::TakeVideoSocket()
{
    QTcpSocket *socket = video_socket_;
    video_socket_ = nullptr;
    return socket;
}

// 控制 socket 指针，调用方只读不拥有
QTcpSocket *ServerSession::ControlSocket() const
{
    return control_socket_;
}
// 往控制 socket 写一条消息；只负责发，不等对方回应
bool ServerSession::SendControl(const QByteArray &message)
{
    if (control_socket_ == nullptr || control_socket_->state() != QAbstractSocket::ConnectedState)
    {
        qCDebug(qsc::base::lcInput) << "控制 socket 不可用" << (control_socket_ == nullptr);
        return false;
    }

    // write 只保证进缓冲，flush 尽量推出去；推不动也不报错，后面还会写
    if (control_socket_->write(message) != message.size())
    {
        return false;
    }
    control_socket_->flush();
    return true;
}

} // namespace qsc::session
