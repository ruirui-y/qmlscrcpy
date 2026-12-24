#pragma once

#include <QByteArray>
#include <QString>

class QProcess;
class QTcpSocket;

namespace qsc::session::direct
{
// 仅接受明确的 IPv4:端口，不把 USB 串号、mDNS 名或本地转发地址当作 LAN 地址。
QString DeviceHost(const QString &serial);

struct Offer
{
    quint16 port = 0;
    QByteArray fingerprint;
};

bool ParseOffer(const QByteArray &line, Offer *offer);
QByteArray NewProof();
QTcpSocket *Connect(QProcess *process, const QString &host, const QByteArray &proof, QString *error);
} // namespace qsc::session::direct
