#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>

// Finds devices running DirDuo on this network with DNS-SD over multicast
// DNS, the way printers are found. What comes back is only a claim until the
// encrypted connection has checked the key.
namespace Peer {

struct Found
{
    QString fingerprint;
    QString name;
    QString address; // 192.168.1.20:8687
};

// Asks on every network this computer is on and collects answers for that
// long. With wanted (a fingerprint), returns as soon as that one is found.
// Blocks; safe in any thread.
QList<Found> discover(int milliseconds, const QString &wanted = QString());

// For tests: one question, and what one packet says.
struct Announcement
{
    int port = 0;
    QHash<QString, QString> txt;
    bool hasTxt = false;
};
QByteArray dnsQuestion(const QByteArray &name, quint16 type);
bool parseDns(const QByteArray &packet, QHash<QByteArray, Announcement> *out);

} // namespace Peer
