#include "peer/PeerClient.h"

#include "peer/PeerDiscovery.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSslKey>
#include <QSslSocket>
#include <QtEndian>

#include <unistd.h>

namespace Peer {

namespace {

enum Op : quint8 { OpPair = 1, OpList, OpStat, OpRead, OpWrite, OpMkdir, OpDelete, OpRename, OpSetModified, OpBlock, OpSpace };
constexpr int chunk = 128 * 1024;

bool safeName(const QString &n)
{
    return !n.isEmpty() && n != QLatin1String(".") && n != QLatin1String("..") && !n.contains(QLatin1Char('/'))
        && !n.contains(QLatin1Char('\\')) && !n.contains(QChar(0));
}

} // namespace

QByteArray encodeString(const QString &s)
{
    QByteArray b;
    b.reserve(s.size());
    for (const QChar ch : s) {
        const ushort c = ch.unicode();
        if (c >= 1 && c < 0x80) {
            b += char(c);
        } else if (c < 0x800) {
            b += char(0xc0 | (c >> 6));
            b += char(0x80 | (c & 0x3f));
        } else {
            b += char(0xe0 | (c >> 12));
            b += char(0x80 | ((c >> 6) & 0x3f));
            b += char(0x80 | (c & 0x3f));
        }
    }
    return b;
}

QString decodeString(const QByteArray &b)
{
    QString s;
    s.reserve(b.size());
    auto at = [&b](qsizetype i) { return i < b.size() ? uchar(b.at(i)) : uchar(0); };
    for (qsizetype i = 0; i < b.size();) {
        const uchar c = at(i);
        if (c < 0x80) {
            s += QChar(ushort(c));
            i += 1;
        } else if ((c & 0xe0) == 0xc0 && (at(i + 1) & 0xc0) == 0x80) {
            s += QChar(ushort(((c & 0x1f) << 6) | (at(i + 1) & 0x3f)));
            i += 2;
        } else if ((c & 0xf0) == 0xe0 && (at(i + 1) & 0xc0) == 0x80 && (at(i + 2) & 0xc0) == 0x80) {
            s += QChar(ushort(((c & 0x0f) << 12) | ((at(i + 1) & 0x3f) << 6) | (at(i + 2) & 0x3f)));
            i += 3;
        } else {
            s += QChar(QChar::ReplacementCharacter);
            i += 1;
        }
    }
    return s;
}

QString cleanName(const QString &s)
{
    QList<uint> out;
    for (const uint c : s.toUcs4()) {
        const QChar::Category cat = QChar::category(c);
        if (cat != QChar::Other_Control && cat != QChar::Other_Format && cat != QChar::Separator_Line && cat != QChar::Separator_Paragraph
            && cat != QChar::Other_Surrogate)
            out << c;
    }
    if (out.size() > 48)
        out.resize(48);
    const QString name = QString::fromUcs4(reinterpret_cast<const char32_t *>(out.constData()), out.size()).trimmed();
    return name.isEmpty() ? QStringLiteral("Unnamed device") : name;
}

bool parseAddress(const QString &address, QString *host, quint16 *port)
{
    static const QRegularExpression re(QStringLiteral("^(?:\\[([0-9A-Fa-f:.%\\w]+)\\]|([^\\s:/\\[\\]]+))(?::([0-9]{1,5}))?\\z"));
    const auto m = re.match(address.trimmed());
    if (!m.hasMatch())
        return false;
    const uint p = m.captured(3).isEmpty() ? defaultPort : m.captured(3).toUInt();
    if (p == 0 || p > 65535)
        return false;
    *host = m.captured(1).isEmpty() ? m.captured(2) : m.captured(1);
    *port = quint16(p);
    return true;
}

QString fingerprintOf(const QSslCertificate &cert)
{
    return QString::fromLatin1(cert.digest(QCryptographicHash::Sha256).toHex());
}

QString pairingCode(const QString &clientFp, const QString &serverFp, const QByteArray &clientNonce, const QByteArray &serverNonce)
{
    const QByteArray h = QCryptographicHash::hash("dirduo-pair-v1" + clientFp.toLatin1() + serverFp.toLatin1() + clientNonce + serverNonce,
                                                  QCryptographicHash::Sha256);
    quint64 v = 0;
    for (int i = 0; i < 7; ++i)
        v = (v << 8) | uchar(h.at(i));
    return QStringLiteral("%1").arg(v % 1000000, 6, 10, QLatin1Char('0'));
}

// ---------------------------------------------------------------- connection

Connection::Connection() = default;
Connection::~Connection()
{
    close();
}

void Connection::close()
{
    if (m_socket) {
        m_socket->abort();
        m_socket.reset();
    }
    m_out.clear();
}

bool Connection::isOpen() const
{
    return m_socket && m_socket->state() == QAbstractSocket::ConnectedState;
}

void Connection::prepare(const QSslCertificate &cert, const QSslKey &key)
{
    m_socket = std::make_unique<QSslSocket>();
    m_socket->setProxy(QNetworkProxy::NoProxy);
    QSslConfiguration conf = m_socket->sslConfiguration();
    conf.setProtocol(QSsl::TlsV1_2OrLater);
    conf.setLocalCertificate(cert);
    conf.setPrivateKey(key);
    conf.setCaCertificates({});
    // There is no certificate authority between a computer and a phone.
    // Instead of a chain check, the certificate itself has to be the one seen
    // at pairing: compared by whoever calls, before anything is sent.
    conf.setPeerVerifyMode(QSslSocket::VerifyNone);
    m_socket->setSslConfiguration(conf);
}

bool Connection::accept(int fd, const QByteArray &identityPem)
{
    close();
    const QSslCertificate cert(identityPem, QSsl::Pem);
    const QSslKey key(identityPem, QSsl::Ec, QSsl::Pem);
    m_ownFingerprint = fingerprintOf(cert);
    prepare(cert, key);
    m_socket->setPeerVerifyMode(QSslSocket::QueryPeer); // asks for theirs
    if (!m_socket->setSocketDescriptor(fd)) {
        ::close(fd);
        m_socket.reset();
        return false;
    }
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    m_socket->startServerEncryption();
    if (!m_socket->waitForEncrypted(15000) || m_socket->peerCertificate().isNull()) {
        close();
        return false;
    }
    m_fingerprint = fingerprintOf(m_socket->peerCertificate());
    return true;
}

bool Connection::flushAll()
{
    if (!flush())
        return false;
    while (m_socket->bytesToWrite() + m_socket->encryptedBytesToWrite() > 0) {
        if (!m_socket->waitForBytesWritten(5000))
            return false;
    }
    return true;
}

void Connection::drain(int ms)
{
    QElapsedTimer clock;
    clock.start();
    while (isOpen() && clock.elapsed() < ms && waitForData(300))
        m_socket->readAll();
}

Error Connection::open(const QString &address, const QString &want)
{
    close();
    QString host;
    quint16 port = 0;
    if (!parseAddress(address, &host, &port))
        return {Problem::Unreachable, QStringLiteral("\"%1\" is not an address.").arg(address)};
    QString why;
    const QByteArray pem = Devices::identityPem(&why);
    const QSslCertificate cert(pem, QSsl::Pem);
    const QSslKey key(pem, QSsl::Ec, QSsl::Pem);
    if (cert.isNull() || key.isNull())
        return {Problem::Setup, why.isEmpty() ? QStringLiteral("This computer's key (device-key.pem) is damaged.") : why};
    m_ownFingerprint = fingerprintOf(cert);

    prepare(cert, key);
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    m_socket->connectToHostEncrypted(host, port);
    if (!m_socket->waitForConnected(5000)) {
        const QString text = m_socket->errorString();
        close();
        return {Problem::Unreachable, text};
    }
    if (!m_socket->waitForEncrypted(15000)) {
        const QString text = m_socket->errorString();
        close();
        return {Problem::Unreachable, text};
    }
    const QSslCertificate theirs = m_socket->peerCertificate();
    m_fingerprint = theirs.isNull() ? QString() : fingerprintOf(theirs);
    if (theirs.isNull() || (!want.isEmpty() && m_fingerprint != want)) {
        close();
        return {Problem::WrongDevice, QStringLiteral("A different device answered at that address.")};
    }
    return {};
}

void Connection::putByte(quint8 v)
{
    m_out += char(v);
}

void Connection::putInt(qint32 v)
{
    char b[4];
    qToBigEndian(v, b);
    m_out.append(b, 4);
}

void Connection::putLong(qint64 v)
{
    char b[8];
    qToBigEndian(v, b);
    m_out.append(b, 8);
}

void Connection::putString(const QString &s)
{
    const QByteArray b = encodeString(s).left(65535);
    m_out += char(b.size() >> 8);
    m_out += char(b.size() & 0xff);
    m_out += b;
}

void Connection::putRaw(const QByteArray &b)
{
    m_out += b;
}

bool Connection::flush()
{
    if (!isOpen())
        return false;
    if (!m_out.isEmpty()) {
        m_socket->write(m_out);
        m_out.clear();
    }
    // A little may stay in flight, so that a slow network does not turn every
    // piece of a big file into a round trip.
    while (m_socket->bytesToWrite() + m_socket->encryptedBytesToWrite() > 512 * 1024) {
        if (!m_socket->waitForBytesWritten(m_timeout))
            return false;
    }
    m_socket->flush();
    return true;
}

bool Connection::waitForData(int ms)
{
    return waiting() > 0 || (isOpen() && m_socket->waitForReadyRead(ms) && waiting() > 0);
}

qint64 Connection::waiting() const
{
    return m_socket ? m_socket->bytesAvailable() : 0;
}

bool Connection::getRaw(char *to, qint64 n)
{
    while (n > 0) {
        if (!m_socket)
            return false;
        if (m_socket->bytesAvailable() == 0 && !m_socket->waitForReadyRead(m_timeout) && m_socket->bytesAvailable() == 0)
            return false;
        const qint64 got = m_socket->read(to, n);
        if (got < 0)
            return false;
        to += got;
        n -= got;
    }
    return true;
}

bool Connection::getByte(quint8 *v)
{
    return getRaw(reinterpret_cast<char *>(v), 1);
}

bool Connection::getInt(qint32 *v)
{
    char b[4];
    if (!getRaw(b, 4))
        return false;
    *v = qFromBigEndian<qint32>(b);
    return true;
}

bool Connection::getLong(qint64 *v)
{
    char b[8];
    if (!getRaw(b, 8))
        return false;
    *v = qFromBigEndian<qint64>(b);
    return true;
}

bool Connection::getString(QString *s)
{
    char n[2];
    if (!getRaw(n, 2))
        return false;
    QByteArray b(qFromBigEndian<quint16>(n), Qt::Uninitialized);
    if (!getRaw(b.data(), b.size()))
        return false;
    *s = decodeString(b);
    return true;
}

Error Connection::broken() const
{
    return {Problem::Broken, QStringLiteral("The connection to the device was lost.")};
}

Error Connection::answer()
{
    quint8 v = 0;
    if (!getByte(&v))
        return broken();
    if (v == 0)
        return {};
    QString why;
    if (v != 1 || !getString(&why))
        return broken();
    return {Problem::Refused, why.isEmpty() ? QStringLiteral("The device refused.") : why};
}

// ---------------------------------------------------------------- client

Client::Client(const Device &device)
    : m_device(device)
{
}

QString Client::friendly(const QString &refusal) const
{
    if (refusal == QLatin1String("This device isn't paired"))
        return QStringLiteral("%1 no longer has this computer in its list. Pair it again: Go > Network and Servers > Paired Devices...").arg(m_device.name);
    if (refusal == QLatin1String("The other device allows reading only"))
        return QStringLiteral("%1 lets this computer read only. To change that, open the list of paired devices in DirDuo on %1 and give this computer full access.").arg(m_device.name);
    if (refusal == QLatin1String("Update DirDuo on the other device"))
        return QStringLiteral("DirDuo on %1 is too old for this. Update it there.").arg(m_device.name);
    return refusal;
}

Error Client::connect()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // The phone hangs up after a minute without requests.
    if (m_c.isOpen() && now - m_lastUse < 20000) {
        // Nothing should be waiting between two requests; this also notices
        // that the phone has hung up.
        const bool stray = m_c.waitForData(0);
        if (m_c.isOpen() && !stray)
            return {};
        m_c.close();
    }
    Error e{Problem::Unreachable, {}};
    if (!m_device.address.isEmpty())
        e = m_c.open(m_device.address, m_device.fingerprint);
    if (e && e.problem != Problem::Setup) {
        // Not there: routers hand out new addresses. Ask the network.
        const QList<Found> found = discover(3000, m_device.fingerprint);
        for (const Found &f : found) {
            if (f.fingerprint != m_device.fingerprint)
                continue;
            e = m_c.open(f.address, m_device.fingerprint);
            if (!e && f.address != m_device.address) {
                m_device.address = f.address;
                Devices::instance()->setAddress(m_device.fingerprint, f.address);
            }
        }
    }
    if (e && e.problem != Problem::Setup)
        e.text = QStringLiteral("%1 can't be found on this network. Check that it is awake, on the same Wi-Fi, and that sharing is on in its DirDuo.")
                     .arg(m_device.name);
    return e;
}

Error Client::request(quint8 op, const QString &path, bool repeatable, const std::function<void()> &args)
{
    for (int round = 0;; ++round) {
        const bool reused = m_c.isOpen();
        if (Error e = connect())
            return e;
        m_c.setTimeout(30000);
        m_c.putByte(op);
        m_c.putString(path);
        if (args)
            args();
        Error e = m_c.flush() ? m_c.answer() : m_c.broken();
        m_lastUse = QDateTime::currentMSecsSinceEpoch();
        if (e.problem == Problem::Refused) {
            // After these two the phone hangs up.
            if (e.text == QLatin1String("This device isn't paired") || e.text == QLatin1String("Update DirDuo on the other device"))
                m_c.close();
            e.text = friendly(e.text);
            return e;
        }
        if (!e)
            return e;
        m_c.close();
        // A kept connection may have died quietly: once more on a new one.
        if (!reused || !repeatable || round > 0)
            return e;
    }
}

Error Client::finish(bool ok)
{
    m_lastUse = QDateTime::currentMSecsSinceEpoch();
    if (ok)
        return {};
    const Error e = m_c.broken();
    m_c.close();
    return e;
}

Error Client::list(const QString &path, QList<Entry> *out)
{
    out->clear();
    if (Error e = request(OpList, path, true))
        return e;
    qint32 n = 0;
    if (!m_c.getInt(&n) || n < 0 || n > 2000000)
        return finish(false);
    out->reserve(qMin(n, 20000));
    for (; n > 0; --n) {
        Entry e;
        quint8 dir = 0;
        qint64 ms = 0;
        if (!m_c.getString(&e.name) || !m_c.getByte(&dir) || !m_c.getLong(&e.size) || !m_c.getLong(&ms))
            return finish(false);
        e.isDir = dir != 0;
        e.modified = ms > 0 ? QDateTime::fromMSecsSinceEpoch(ms) : QDateTime();
        if (safeName(e.name))
            *out << e;
    }
    return finish(true);
}

Error Client::stat(const QString &path, bool *exists, Entry *out)
{
    *exists = false;
    if (Error e = request(OpStat, path, true))
        return e;
    quint8 there = 0;
    if (!m_c.getByte(&there))
        return finish(false);
    if (there) {
        quint8 dir = 0;
        qint64 ms = 0;
        if (!m_c.getString(&out->name) || !m_c.getByte(&dir) || !m_c.getLong(&out->size) || !m_c.getLong(&ms))
            return finish(false);
        out->isDir = dir != 0;
        out->modified = ms > 0 ? QDateTime::fromMSecsSinceEpoch(ms) : QDateTime();
        *exists = true;
    }
    return finish(true);
}

Error Client::read(const QString &path, qint64 offset, const std::function<bool(const QByteArray &)> &sink)
{
    if (Error e = request(OpRead, path, true, [&]() { m_c.putLong(offset); }))
        return e;
    QByteArray buf;
    while (true) {
        qint32 n = 0;
        if (!m_c.getInt(&n) || n < 0 || n > 4 * 1024 * 1024)
            return finish(false);
        if (n == 0)
            return finish(true);
        buf = QByteArray(n, Qt::Uninitialized);
        if (!m_c.getRaw(buf.data(), n))
            return finish(false);
        if (!sink(buf)) {
            m_c.close(); // the rest would still be on its way
            return {};
        }
    }
}

Error Client::write(const QString &path, const std::function<QByteArray(bool *ok)> &source)
{
    if (Error e = request(OpWrite, path, true))
        return e;
    // The phone says something early only when it had to give up, a full disk
    // say; its reason is worth more than "connection lost".
    auto early = [this]() {
        Error e = m_c.waiting() > 0 || m_c.waitForData(500) ? m_c.answer() : m_c.broken();
        if (!e)
            e = m_c.broken();
        e.text = friendly(e.text);
        m_c.close();
        return e;
    };
    m_c.setTimeout(60000);
    while (true) {
        bool ok = true;
        const QByteArray data = source(&ok);
        if (!ok) {
            m_c.close(); // the phone throws the half file away
            return {};
        }
        if (data.isEmpty())
            break;
        for (qsizetype at = 0; at < data.size(); at += chunk) {
            const QByteArray piece = data.mid(at, chunk);
            m_c.putInt(qint32(piece.size()));
            m_c.putRaw(piece);
            if (m_c.waitForData(0) || !m_c.flush())
                return early();
        }
    }
    m_c.putInt(0);
    if (!m_c.flush())
        return early();
    Error e = m_c.answer();
    if (e.problem == Problem::Refused) {
        // Refused at the very end; whether it still reads us is unknown.
        e.text = friendly(e.text);
        m_c.close();
        return e;
    }
    return e ? finish(false) : finish(true);
}

Error Client::mkdir(const QString &path)
{
    return request(OpMkdir, path, true);
}

Error Client::remove(const QString &path)
{
    return request(OpDelete, path, false);
}

Error Client::rename(const QString &from, const QString &to)
{
    return request(OpRename, from, false, [&]() { m_c.putString(to); });
}

Error Client::setModified(const QString &path, const QDateTime &when)
{
    return request(OpSetModified, path, true, [&]() { m_c.putLong(when.toMSecsSinceEpoch()); });
}

Error Client::space(const QString &path, qint64 *total, qint64 *free)
{
    if (Error e = request(OpSpace, path, true))
        return e;
    return finish(m_c.getLong(total) && m_c.getLong(free));
}

// ---------------------------------------------------------------- pairing

Error pair(const QString &address, const std::function<bool(const QString &, const QString &, Connection &)> &confirm, Device *out, bool *paired)
{
    *paired = false;
    Connection c;
    if (Error e = c.open(address, QString())) {
        if (e.problem == Problem::Unreachable)
            e.text = QStringLiteral("No answer from %1. Open DirDuo there with its list of devices showing and sharing on, and try again.").arg(address);
        return e;
    }
    // Both sides mix in a random number, and ours is promised (as a hash)
    // before theirs is known, so nobody in between can steer the code.
    QByteArray mine(32, Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(mine.data()), 8);
    c.putByte(OpPair);
    c.putString(Devices::ownName());
    c.putRaw(QCryptographicHash::hash("dirduo-commit" + mine, QCryptographicHash::Sha256));
    if (!c.flush())
        return c.broken();
    if (Error e = c.answer()) {
        if (e.text == QLatin1String("Open the pairing screen on the other device first"))
            e.text = QStringLiteral("Open the list of devices in DirDuo on the other device, leave it showing, then try again.");
        return e;
    }
    QByteArray theirs(32, Qt::Uninitialized);
    QString name;
    if (!c.getRaw(theirs.data(), 32) || !c.getString(&name))
        return c.broken();
    c.putRaw(mine);
    if (!c.flush())
        return c.broken();
    name = cleanName(name);
    const bool yes = confirm(name, pairingCode(c.ownFingerprint(), c.fingerprint(), mine, theirs), c);
    c.setTimeout(120000);
    c.putByte(yes ? 1 : 0);
    quint8 other = 0;
    if (!c.flush())
        return yes ? c.broken() : Error{};
    if (!yes) {
        c.waitForData(1000);
        return {};
    }
    if (!c.getByte(&other))
        return {Problem::Broken, QStringLiteral("%1 didn't answer. Try again and confirm on both screens.").arg(name)};
    if (!other)
        return {};
    QString why;
    *out = Devices::instance()->add(c.fingerprint(), name, address, &why);
    if (out->fingerprint.isEmpty())
        return {Problem::Setup, why};
    *paired = true;
    return {};
}

} // namespace Peer
