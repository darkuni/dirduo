#pragma once

#include "core/Devices.h"

#include <QDateTime>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QString>

#include <functional>
#include <memory>

class QSslKey;
class QSslSocket;

// The client side of DirDuo for Android's file sharing: TLS with a certificate
// on both ends, each checked against the one seen at pairing, and a small
// request and answer protocol inside. Everything here blocks, so it belongs in
// a KIO worker or a thread, never in the window's.
namespace Peer {

constexpr quint16 defaultPort = 8687;

enum class Problem {
    None,
    Refused,     // the device answered and said no; text is its reason
    Unreachable, // not on this network, asleep, or sharing is off
    WrongDevice, // something else answered at that address
    Broken,      // the connection dropped half way
    Setup,       // this computer's own key is missing
};

struct Error
{
    Problem problem = Problem::None;
    QString text;
    explicit operator bool() const { return problem != Problem::None; }
};

struct Entry
{
    QString name;
    bool isDir = false;
    qint64 size = 0;
    QDateTime modified;
};

// Java's modified UTF-8, which is what goes over the wire.
QByteArray encodeString(const QString &s);
QString decodeString(const QByteArray &b);
// A device's name as sent, without anything that could upset a label.
QString cleanName(const QString &s);
// host:port, [v6]:port, or just the host. False when it is none of those.
bool parseAddress(const QString &address, QString *host, quint16 *port);

QString fingerprintOf(const QSslCertificate &cert);
QString pairingCode(const QString &clientFp, const QString &serverFp, const QByteArray &clientNonce, const QByteArray &serverNonce);

// One encrypted connection.
class Connection
{
public:
    Connection();
    ~Connection();

    // want: the fingerprint it must show; empty only while pairing.
    Error open(const QString &address, const QString &want);
    // The other end: a device connected to us. Takes the descriptor over.
    bool accept(int fd, const QByteArray &identityPem);
    void close();
    bool isOpen() const;
    QString fingerprint() const { return m_fingerprint; }
    QString ownFingerprint() const { return m_ownFingerprint; }

    void setTimeout(int ms) { m_timeout = ms; }
    void putByte(quint8 v);
    void putInt(qint32 v);
    void putLong(qint64 v);
    void putString(const QString &s);
    void putRaw(const QByteArray &b);
    bool flush();
    bool flushAll(); // and wait until it is on its way
    void drain(int ms); // reads and forgets what still comes
    bool getRaw(char *to, qint64 n);
    bool getByte(quint8 *v);
    bool getInt(qint32 *v);
    bool getLong(qint64 *v);
    bool getString(QString *s);
    // The answer's first byte: fine, or no and why.
    Error answer();
    qint64 waiting() const; // bytes that arrived already
    bool waitForData(int ms);
    Error broken() const;

private:
    void prepare(const QSslCertificate &cert, const QSslKey &key);
    std::unique_ptr<QSslSocket> m_socket;
    QByteArray m_out;
    QString m_fingerprint;
    QString m_ownFingerprint;
    int m_timeout = 30000;
};

// Files on one paired device. Keeps its connection between calls, finds the
// device again when its address changed, and opens a new connection when the
// old one died while idle.
class Client
{
public:
    explicit Client(const Device &device);

    const Device &device() const { return m_device; }

    Error list(const QString &path, QList<Entry> *out);
    Error stat(const QString &path, bool *exists, Entry *out);
    // Sends the file to sink piece by piece until sink says stop.
    Error read(const QString &path, qint64 offset, const std::function<bool(const QByteArray &)> &sink);
    // Takes pieces from source until it gives an empty one; ok false gives up.
    // Nothing appears under the real name until all of it has arrived.
    Error write(const QString &path, const std::function<QByteArray(bool *ok)> &source);
    Error mkdir(const QString &path);
    Error remove(const QString &path); // a file or an empty folder
    Error rename(const QString &from, const QString &to);
    Error setModified(const QString &path, const QDateTime &when);
    Error space(const QString &path, qint64 *total, qint64 *free);

private:
    Error connect();
    // Sends one request and reads the first byte of its answer.
    Error request(quint8 op, const QString &path, bool repeatable, const std::function<void()> &args = {});
    Error finish(bool ok);
    QString friendly(const QString &refusal) const;

    Device m_device;
    Connection m_c;
    qint64 m_lastUse = 0;
};

// Pairing. confirm gets the device's name and the six digits both screens
// show, and says whether the person here agreed. paired is false without an
// error when either side said no.
Error pair(const QString &address, const std::function<bool(const QString &name, const QString &code, Connection &c)> &confirm,
           Device *out, bool *paired);

} // namespace Peer
