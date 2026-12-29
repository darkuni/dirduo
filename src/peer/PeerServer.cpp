#include "peer/PeerServer.h"

#include "peer/PeerClient.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QRandomGenerator>
#include <QStorageInfo>
#include <QThread>
#include <QUuid>

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <thread>

namespace Peer {

namespace {

enum Op : quint8 { OpPair = 1, OpList, OpStat, OpRead, OpWrite, OpMkdir, OpDelete, OpRename, OpSetModified, OpBlock, OpSpace };
constexpr int chunk = 128 * 1024;
constexpr int maxBlock = 1024 * 1024;
constexpr int maxConnections = 32;

Refusal because(const QString &what)
{
    return Refusal{QStringLiteral("%1: %2").arg(what, QString::fromLocal8Bit(std::strerror(errno)))};
}

void putRefusal(Connection &c, const QString &text)
{
    c.putByte(1);
    c.putString(text.left(500));
    c.flushAll();
}

void putEntry(Connection &c, const QString &name, const QFileInfo &f)
{
    const bool dir = f.isDir();
    c.putString(name);
    c.putByte(dir ? 1 : 0);
    c.putLong(dir || !f.isFile() ? 0 : f.size());
    c.putLong(f.exists() ? f.lastModified().toMSecsSinceEpoch() : 0);
}

void openRegular(QFile &f)
{
    if (!QFileInfo(f.fileName()).isFile())
        throw Refusal{QFileInfo(f.fileName()).exists() ? QStringLiteral("That isn't an ordinary file") : QStringLiteral("It isn't there any more")};
    if (!f.open(QIODevice::ReadOnly))
        throw Refusal{QStringLiteral("Can't open it: %1").arg(f.errorString())};
}

bool sameFile(const QString &a, const QString &b)
{
    struct stat x, y;
    return ::lstat(QFile::encodeName(a).constData(), &x) == 0 && ::lstat(QFile::encodeName(b).constData(), &y) == 0 && x.st_dev == y.st_dev
        && x.st_ino == y.st_ino;
}

bool exists(const QString &path)
{
    struct stat s;
    return ::lstat(QFile::encodeName(path).constData(), &s) == 0;
}

} // namespace

Server::Server(ServerPolicy policy)
    : m_policy(std::move(policy))
    , m_files(m_policy.roots, m_policy.hidden)
{
}

Server::~Server()
{
    stop();
}

bool Server::start(const QByteArray &identityPem, quint16 port, QString *error)
{
    stop();
    m_stop = false;
    m_pem = identityPem;
    const int on = 1;
    const int off = 0;
    // One socket for both kinds of address, or only the old kind where IPv6 is off.
    m_listen = ::socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (m_listen >= 0) {
        ::setsockopt(m_listen, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
        ::setsockopt(m_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_port = htons(port);
        if (::bind(m_listen, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
            const int why = errno;
            ::close(m_listen);
            m_listen = -1;
            errno = why;
        }
    }
    if (m_listen < 0 && errno != EADDRINUSE) {
        m_listen = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        ::setsockopt(m_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        if (m_listen >= 0 && ::bind(m_listen, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
            const int why = errno;
            ::close(m_listen);
            m_listen = -1;
            errno = why;
        }
    }
    if (m_listen < 0 || ::listen(m_listen, 16) != 0) {
        if (error)
            *error = QStringLiteral("Could not wait for devices: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        if (m_listen >= 0)
            ::close(m_listen);
        m_listen = -1;
        return false;
    }
    sockaddr_storage got{};
    socklen_t len = sizeof got;
    ::getsockname(m_listen, reinterpret_cast<sockaddr *>(&got), &len);
    m_port = ntohs(got.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6 *>(&got)->sin6_port : reinterpret_cast<sockaddr_in *>(&got)->sin_port);
    m_acceptor.reset(QThread::create([this]() { acceptLoop(); }));
    m_acceptor->start();
    return true;
}

void Server::stop()
{
    m_stop = true;
    if (m_acceptor) {
        m_acceptor->wait();
        m_acceptor.reset();
    }
    if (m_listen >= 0)
        ::close(m_listen);
    m_listen = -1;
    m_port = 0;
    // Connections in the middle of something notice at once.
    {
        QMutexLocker lock(&m_mutex);
        for (const int fd : std::as_const(m_fds))
            ::shutdown(fd, SHUT_RDWR);
    }
    while (m_open > 0)
        QThread::msleep(10);
}

void Server::acceptLoop()
{
    while (!m_stop) {
        pollfd p{m_listen, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0)
            continue;
        const int fd = ::accept4(m_listen, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) {
            QThread::msleep(50);
            continue;
        }
        if (m_open >= maxConnections) {
            ::close(fd);
            continue;
        }
        ++m_open;
        std::thread([this, fd]() {
            {
                QMutexLocker lock(&m_mutex);
                m_fds.insert(fd);
            }
            serve(fd);
            --m_open;
        }).detach(); // stop() waits for the count
    }
}

void Server::serve(int fd)
{
    // Out of the list before the socket goes away: its number may be used
    // again right after.
    struct Forget
    {
        Server *s;
        int fd;
        ~Forget()
        {
            QMutexLocker lock(&s->m_mutex);
            s->m_fds.remove(fd);
        }
    };
    Connection c;
    const Forget forget{this, fd};
    if (m_stop || !c.accept(fd, m_pem))
        return;
    const QString fp = c.fingerprint();
    c.setTimeout(60000);

    auto allowed = [&](Access least) {
        bool known = false;
        const Access a = m_policy.access(fp, &known);
        return known && a >= least;
    };

    auto pair = [&]() {
        QString name;
        QByteArray promise(32, Qt::Uninitialized);
        if (!c.getString(&name) || !c.getRaw(promise.data(), 32))
            return;
        name = cleanName(name);
        if (!m_policy.pairingOpen())
            return putRefusal(c, QStringLiteral("Open the pairing screen on the other device first"));
        if (m_pairing.exchange(true))
            return putRefusal(c, QStringLiteral("Already pairing with another device"));
        struct Done
        {
            std::atomic<bool> &b;
            ~Done() { b = false; }
        } done{m_pairing};
        QByteArray mine(32, Qt::Uninitialized);
        QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(mine.data()), 8);
        c.putByte(0);
        c.putRaw(mine);
        c.putString(m_policy.name());
        QByteArray theirs(32, Qt::Uninitialized);
        if (!c.flush() || !c.getRaw(theirs.data(), 32))
            return;
        if (QCryptographicHash::hash("dirduo-commit" + theirs, QCryptographicHash::Sha256) != promise)
            return;
        const bool yes = m_policy.confirm(name, pairingCode(fp, c.ownFingerprint(), theirs, mine), [&]() {
            c.waitForData(0);
            return m_stop || !c.isOpen();
        });
        c.setTimeout(120000);
        c.putByte(yes ? 1 : 0);
        quint8 other = 0;
        const bool both = c.flush() && c.getByte(&other) && other && yes;
        if (both)
            m_policy.paired(fp, name);
        else if (yes)
            m_policy.refused();
    };

    auto send = [&](const QString &path, qint64 offset) {
        QFile f(m_files.resolve(path, Files::For::Reading));
        openRegular(f);
        if (!f.seek(qMax<qint64>(0, offset)))
            throw Refusal{QStringLiteral("Can't read from there")};
        c.putByte(0);
        QByteArray buf(chunk, Qt::Uninitialized);
        while (true) {
            if (m_stop || !allowed(Access::Read))
                return false;
            const qint64 n = f.read(buf.data(), chunk);
            if (n < 0)
                return false; // cut off, so that it does not pass for the whole file
            c.putInt(qint32(n));
            if (n == 0)
                return true;
            c.putRaw(buf.left(n));
            if (!c.flush())
                return false;
        }
    };

    // Lands in a side file: a dropped connection never leaves half a file
    // under the real name. False when the two sides are out of step.
    auto receive = [&](const QString &path) {
        const QString to = m_files.resolve(path, Files::For::Writing);
        const QFileInfo old(to);
        if (old.isDir())
            throw Refusal{QStringLiteral("A folder with this name is in the way")};
        if (old.exists() && !old.isFile())
            throw Refusal{QStringLiteral("That isn't an ordinary file")};
        QFile part(old.path() + QStringLiteral("/.") + QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".ddpart"));
        struct Remove
        {
            QFile &f;
            ~Remove() { f.remove(); }
        } remove{part};
        if (!part.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            throw Refusal{QStringLiteral("Can't write there: %1").arg(part.errorString())};
        c.putByte(0);
        if (!c.flush())
            return false;
        QByteArray buf(chunk, Qt::Uninitialized);
        while (true) {
            qint32 n = 0;
            if (!c.getInt(&n) || n < 0 || n > chunk || m_stop || !allowed(Access::Full))
                return false;
            if (n == 0)
                break;
            if (!c.getRaw(buf.data(), n))
                return false;
            if (part.write(buf.constData(), n) != n) {
                putRefusal(c, QStringLiteral("Can't write there: %1").arg(part.errorString()));
                c.drain(3000); // hanging up while it still sends would lose the reason
                return false;
            }
        }
        if (!part.flush())
            throw Refusal{QStringLiteral("Can't write there: %1").arg(part.errorString())};
        if (old.exists())
            part.setPermissions(QFile::permissions(to)); // a script stays a program
        part.close();
        if (::rename(QFile::encodeName(part.fileName()).constData(), QFile::encodeName(to).constData()) != 0)
            throw because(QStringLiteral("Can't write there"));
        c.putByte(0);
        return true;
    };

    while (!m_stop) {
        quint8 op = 0;
        if (!c.getByte(&op))
            return;
        if (op == OpPair)
            return pair();
        bool known = false;
        const Access access = m_policy.access(fp, &known);
        if (!known)
            return putRefusal(c, QStringLiteral("This device isn't paired"));

        QString path;
        QString other;
        qint64 number = 0;
        qint32 want = 0;
        if (!c.getString(&path) || (op == OpRename && !c.getString(&other))
            || ((op == OpRead || op == OpSetModified || op == OpBlock) && !c.getLong(&number)) || (op == OpBlock && !c.getInt(&want)))
            return;
        try {
            if (access == Access::None)
                throw Refusal{QStringLiteral("%1 doesn't share its files with this device. Allow it there, in DirDuo's Paired Devices").arg(m_policy.name())};
            if (op >= OpWrite && op <= OpSetModified && access != Access::Full)
                throw Refusal{QStringLiteral("The other device allows reading only")};
            switch (op) {
            case OpList: {
                const auto entries = m_files.list(m_files.resolve(path, Files::For::Reading));
                c.putByte(0);
                c.putInt(qint32(entries.size()));
                for (const auto &e : entries)
                    putEntry(c, e.first, e.second);
                break;
            }
            case OpStat: {
                QString f;
                bool found = true;
                try {
                    f = m_files.resolve(path, Files::For::Reading);
                } catch (const Refusal &) {
                    // Asking about something in a folder that is not there is
                    // a question, not a mistake.
                    if (path.contains(QLatin1String("..")))
                        throw;
                    found = false;
                }
                found = found && (f.isEmpty() || exists(f));
                c.putByte(0);
                c.putByte(found ? 1 : 0);
                if (found && f.isEmpty()) {
                    c.putString(QString());
                    c.putByte(1);
                    c.putLong(0);
                    c.putLong(0);
                } else if (found) {
                    putEntry(c, path.section(QLatin1Char('/'), -1, -1, QString::SectionSkipEmpty), QFileInfo(f));
                }
                break;
            }
            case OpRead:
                if (!send(path, number))
                    return;
                break;
            case OpBlock: {
                if (want < 0 || want > maxBlock)
                    throw Refusal{QStringLiteral("Bad block size")};
                QFile f(m_files.resolve(path, Files::For::Reading));
                openRegular(f);
                QByteArray data;
                if (f.seek(qMax<qint64>(0, number)))
                    data = f.read(want);
                if (f.error() != QFile::NoError)
                    throw Refusal{QStringLiteral("Can't read it: %1").arg(f.errorString())};
                c.putByte(0);
                c.putInt(qint32(data.size()));
                c.putRaw(data);
                break;
            }
            case OpSpace: {
                const QString f = m_files.resolve(path, Files::For::Reading);
                QStorageInfo best(f.isEmpty() ? QDir::homePath() : f);
                if (!best.isValid())
                    throw Refusal{QStringLiteral("No storage")};
                c.putByte(0);
                c.putLong(best.bytesTotal());
                c.putLong(best.bytesAvailable());
                break;
            }
            case OpWrite:
                if (!receive(path))
                    return;
                break;
            case OpMkdir: {
                const QString f = m_files.resolve(path, Files::For::Writing);
                if (::mkdir(QFile::encodeName(f).constData(), 0777) != 0 && !(errno == EEXIST && QFileInfo(f).isDir()))
                    throw because(QStringLiteral("Can't make %1").arg(path));
                c.putByte(0);
                break;
            }
            case OpDelete: {
                const QString f = m_files.resolve(path, Files::For::Deleting);
                if (::remove(QFile::encodeName(f).constData()) != 0)
                    throw because(QStringLiteral("Can't delete %1").arg(path));
                c.putByte(0);
                break;
            }
            case OpRename: {
                const QString from = m_files.resolve(path, Files::For::Changing);
                const QString to = m_files.resolve(other, Files::For::Changing);
                if (!exists(from))
                    throw Refusal{QStringLiteral("%1 isn't there").arg(path)};
                if (exists(to) && !sameFile(from, to))
                    throw Refusal{QStringLiteral("%1 already exists").arg(other)};
                if (::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) != 0)
                    throw because(QStringLiteral("Can't rename %1").arg(path));
                c.putByte(0);
                break;
            }
            case OpSetModified: {
                const QString f = m_files.resolve(path, Files::For::Writing);
                timespec when[2];
                when[0].tv_nsec = UTIME_OMIT;
                when[0].tv_sec = 0;
                when[1].tv_sec = time_t(number / 1000);
                when[1].tv_nsec = long(qAbs(number % 1000)) * 1000000;
                if (::utimensat(AT_FDCWD, QFile::encodeName(f).constData(), when, 0) != 0)
                    throw because(QStringLiteral("Can't change the date of %1").arg(path));
                c.putByte(0);
                break;
            }
            default:
                return putRefusal(c, QStringLiteral("Update DirDuo on the other device"));
            }
        } catch (const Refusal &r) {
            putRefusal(c, r.text);
        }
        if (!c.flush())
            return;
    }
}

} // namespace Peer
