#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <thread>

// Finds devices running DirDuo on this network with DNS-SD over multicast
// DNS, the way printers are found. What comes back is only a claim until the
// encrypted connection has checked the key.
namespace Peer {

struct Found
{
    QString fingerprint;
    QString name;
    QString address; // 192.168.1.20:8687
    bool computer = false; // DirDuo on Linux says so; phones say nothing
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

// What this computer says about itself, in the same words.
struct Self
{
    QString fingerprint;
    QString name;
    quint16 port = 0;

    QByteArray instanceName() const;
    QByteArray hostName() const;
    // address as it goes over the wire. Empty when the query is not for us.
    QByteArray answer(const QByteArray &query, quint32 address, bool legacy, bool *direct) const;
    QByteArray packet(quint32 address, quint32 ttl, bool withPtr, const QByteArray &id = QByteArray(2, '\0'), const QByteArray &questions = {},
                      int count = 0, bool unique = true) const;
};

// Answers those who look for devices, until stopped. Shares the port with
// Avahi and does not need it.
class Announcer
{
public:
    ~Announcer();
    void start(const Self &self);
    void stop();

private:
    void run();
    Self m_self;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

// This computer's addresses on home networks, for typing in.
QStringList ownAddresses();

} // namespace Peer
