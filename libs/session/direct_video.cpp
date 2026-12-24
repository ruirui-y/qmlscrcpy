#include "session/direct_video.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QProcess>
#include <QRandomGenerator>
#include <QSslCertificate>
#include <QSslSocket>

#include <array>
#include <memory>

namespace qsc::session::direct
{
QString DeviceHost(const QString &serial)
{
    const auto parts = serial.split(QLatin1Char(':'));
    if (parts.size() != 2 || !parts.last().toUShort() || QString::number(parts.last().toUShort()) != parts.last())
    {
        return {};
    }
    const QHostAddress host(parts.first());
    if (host.protocol() != QAbstractSocket::IPv4Protocol || host.toString() != parts.first()
        || host.isLoopback() || host.isMulticast() || host == QHostAddress::AnyIPv4 || host == QHostAddress::Broadcast)
    {
        return {};
    }
    return host.toString();
}

bool ParseOffer(const QByteArray &line, Offer *offer)
{
    const auto fields = line.trimmed().split(' ');
    if (fields.size() != 3 || fields.first() != "QSC1" || fields.last().size() != 44)
    {
        return false;
    }
    const quint16 port = fields[1].toUShort();
    const auto pin = QByteArray::fromBase64(fields.last(), QByteArray::AbortOnBase64DecodingErrors);
    if (!port || QByteArray::number(port) != fields[1] || pin.size() != 32 || pin.toBase64() != fields.last())
    {
        return false;
    }
    *offer = {port, pin};
    return true;
}

QByteArray NewProof()
{
    std::array<quint32, 8> words;
    QRandomGenerator::system()->generate(words.begin(), words.end());
    return QByteArray(reinterpret_cast<const char *>(words.data()), sizeof(words));
}

QTcpSocket *Connect(QProcess *process, const QString &host, const QByteArray &proof, QString *error)
{
    // 只信任本次 adb shell 的标准输出，不从局域网发现或缓存端口、指纹。
    QDeadlineTimer deadline(3500);
    Offer offer;
    while (!deadline.hasExpired())
    {
        if (process->canReadLine())
        {
            if (ParseOffer(process->readLine(512), &offer))
            {
                break;
            }
        }
        else if (!process->waitForReadyRead(static_cast<int>(deadline.remainingTime())))
        {
            break;
        }
    }
    if (!offer.port)
    {
        *error = QStringLiteral("手机未提供直连端口和证书指纹");
        return nullptr;
    }

    auto socket = std::make_unique<QSslSocket>();
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->setProtocol(QSsl::TlsV1_2OrLater);
    // 每次启动生成新的自签证书。由下方精确匹配叶证书 SHA-256 代替公共 CA 认证。
    socket->setPeerVerifyMode(QSslSocket::QueryPeer);
    socket->connectToHostEncrypted(host, offer.port);
    if (!socket->waitForEncrypted(2500))
    {
        *error = QStringLiteral("直连 TLS 握手失败：%1").arg(socket->errorString());
        return nullptr;
    }
    const auto cert = socket->peerCertificate();
    if (cert.isNull() || cert.digest(QCryptographicHash::Sha256) != offer.fingerprint)
    {
        *error = QStringLiteral("直连证书与当前 ADB 会话不匹配");
        return nullptr;
    }
    if (socket->write(proof) != proof.size() || (socket->bytesToWrite() > 0 && !socket->waitForBytesWritten(1000)))
    {
        *error = QStringLiteral("发送直连凭据失败");
        return nullptr;
    }
    return socket.release();
}
} // namespace qsc::session::direct
