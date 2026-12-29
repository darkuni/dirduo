#include "peer/PeerDiscovery.h"

#include "core/Devices.h"
#include "core/Paths.h"
#include "peer/PeerClient.h"

#include <QElapsedTimer>
#include <QFile>
#include <QSslCertificate>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <vector>

namespace Peer {

namespace {

const QByteArray service = QByteArrayLiteral("_dirduo._tcp.local");

quint16 u16(const QByteArray &m, qsizetype i)
{
    return i + 1 < m.size() ? quint16((uchar(m.at(i)) << 8) | uchar(m.at(i + 1))) : quint16(0);
}

// Reads a name, following pointers. The position after it, or -1.
qsizetype dnsName(const QByteArray &m, qsizetype at, QByteArray *name)
{
    name->clear();
    qsizetype end = -1;
    for (int hops = 0; hops < 64; ++hops) {
        if (at >= m.size())
            return -1;
        const uchar n = uchar(m.at(at));
        if (n == 0)
            return end < 0 ? at + 1 : end;
        if (n >= 0xc0) {
            if (at + 1 >= m.size())
                return -1;
            if (end < 0)
                end = at + 2;
            at = ((n & 0x3f) << 8) | uchar(m.at(at + 1));
        } else if (n < 64 && at + 1 + n <= m.size()) {
            if (!name->isEmpty())
                *name += '.';
            *name += m.mid(at + 1, n);
            at += 1 + n;
        } else {
            return -1;
        }
    }
    return -1;
}


sockaddr_in groupAddress()
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(5353);
    a.sin_addr.s_addr = inet_addr("224.0.0.251");
    return a;
}

void send(int fd, const QByteArray &packet)
{
    const sockaddr_in to = groupAddress();
    ::sendto(fd, packet.constData(), size_t(packet.size()), MSG_NOSIGNAL, reinterpret_cast<const sockaddr *>(&to), sizeof to);
}

int openSocket(in_addr local, unsigned index, bool shared)
{
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    const int on = 1;
    sockaddr_in bindTo{};
    bindTo.sin_family = AF_INET;
    bindTo.sin_addr = local;
    if (shared) {
        // The usual mDNS port hears answers sent to everyone. Avahi has it
        // too, so it has to be shared.
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
        bindTo = groupAddress();
    }
    ip_mreqn via{};
    via.imr_multiaddr = groupAddress().sin_addr;
    via.imr_address = local;
    via.imr_ifindex = int(index);
    const unsigned char ttl = 255;
    ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    if (::bind(fd, reinterpret_cast<const sockaddr *>(&bindTo), sizeof bindTo) != 0
        || ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &via, sizeof via) != 0
        || (shared && ::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &via, sizeof via) != 0)) {
        ::close(fd);
        return -1;
    }
    return fd;
}

QString ownFingerprint()
{
    // Only looks; making a key is for pairing.
    QFile f(Paths::configFile(QStringLiteral("device-key.pem")));
    return f.open(QIODevice::ReadOnly) ? fingerprintOf(QSslCertificate(f.readAll())) : QString();
}

struct Net
{
    unsigned index;
    in_addr address;
    bool operator==(const Net &o) const { return index == o.index && address.s_addr == o.address.s_addr; }
};

QList<Net> networks()
{
    QList<Net> out;
    ifaddrs *list = nullptr;
    if (::getifaddrs(&list) != 0)
        return out;
    for (ifaddrs *i = list; i; i = i->ifa_next) {
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && (i->ifa_flags & IFF_MULTICAST)
            && !(i->ifa_flags & IFF_LOOPBACK))
            out << Net{::if_nametoindex(i->ifa_name), reinterpret_cast<sockaddr_in *>(i->ifa_addr)->sin_addr};
    }
    ::freeifaddrs(list);
    return out;
}

} // namespace

QByteArray dnsQuestion(const QByteArray &name, quint16 type)
{
    QByteArray b("\0\0\0\0\0\1\0\0\0\0\0\0", 12);
    for (const QByteArray &label : name.split('.')) {
        b += char(label.size());
        b += label;
    }
    b += '\0';
    b += char(type >> 8);
    b += char(type & 0xff);
    b += char(0x80); // internet class, and "answer me directly, please"
    b += char(0x01);
    return b;
}

bool parseDns(const QByteArray &m, QHash<QByteArray, Announcement> *out)
{
    if (m.size() < 12 || !(uchar(m.at(2)) & 0x80))
        return false;
    qsizetype at = 12;
    QByteArray name;
    for (int i = u16(m, 4); i > 0; --i) {
        at = dnsName(m, at, &name);
        if (at < 0)
            return false;
        at += 4;
    }
    for (int i = u16(m, 6) + u16(m, 8) + u16(m, 10); i > 0; --i) {
        const qsizetype e = dnsName(m, at, &name);
        if (e < 0 || e + 10 > m.size())
            return false;
        const int type = u16(m, e);
        const int size = u16(m, e + 8);
        const qsizetype d = e + 10;
        at = d + size;
        if (at > m.size())
            return false;
        const QByteArray key = name.toLower();
        const bool ours = key.endsWith('.' + service);
        if (type == 12 && key == service) {
            QByteArray target;
            if (dnsName(m, d, &target) >= 0)
                (*out)[target.toLower()];
        } else if (type == 33 && ours && size > 6) {
            (*out)[key].port = u16(m, d + 4);
        } else if (type == 16 && ours) {
            Announcement &a = (*out)[key];
            a.txt.clear();
            a.hasTxt = true;
            for (qsizetype p = d; p < at;) {
                const int l = uchar(m.at(p));
                if (p + 1 + l > at)
                    break;
                const QByteArray pair = m.mid(p + 1, l);
                const qsizetype eq = pair.indexOf('=');
                a.txt.insert(QString::fromUtf8(pair.left(eq)).toLower(), eq < 0 ? QString() : QString::fromUtf8(pair.mid(eq + 1)));
                p += 1 + l;
            }
        }
    }
    return true;
}

QList<Found> discover(int milliseconds, const QString &wanted)
{
    std::vector<pollfd> fds;
    QList<unsigned> joined;
    for (const Net &n : networks()) {
        const int fd = openSocket(n.address, n.index, false);
        if (fd >= 0)
            fds.push_back({fd, POLLIN, 0});
        if (!joined.contains(n.index)) {
            joined << n.index;
            const int shared = openSocket(n.address, n.index, true);
            if (shared >= 0)
                fds.push_back({shared, POLLIN, 0});
        }
    }

    const QString own = ownFingerprint();
    QHash<QString, Found> found;
    QHash<QByteArray, QHash<QByteArray, Announcement>> heard; // per sender
    const QByteArray ask = dnsQuestion(service, 12);
    QElapsedTimer clock;
    clock.start();
    int asked = 0;
    char buf[9000];
    while (!fds.empty()) {
        const qint64 now = clock.elapsed();
        if (now >= milliseconds)
            break;
        if (asked < 3 && now >= asked * milliseconds / 4) {
            for (const pollfd &p : fds)
                send(p.fd, ask);
            ++asked;
        }
        const qint64 next = asked < 3 ? qMin<qint64>(milliseconds, asked * milliseconds / 4) : milliseconds;
        if (::poll(fds.data(), nfds_t(fds.size()), int(qMax<qint64>(1, next - now))) <= 0)
            continue;
        for (const pollfd &p : fds) {
            if (!(p.revents & (POLLIN | POLLERR)))
                continue;
            sockaddr_in from{};
            socklen_t len = sizeof from;
            const ssize_t n = ::recvfrom(p.fd, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&from), &len);
            if (n <= 0)
                continue;
            char ip[INET_ADDRSTRLEN] = {};
            ::inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
            QHash<QByteArray, Announcement> &per = heard[ip];
            if (!parseDns(QByteArray(buf, n), &per))
                continue;
            for (auto it = per.constBegin(); it != per.constEnd(); ++it) {
                const QString fp = it->txt.value(QStringLiteral("fp"));
                if (it->port == 0 || !it->hasTxt) {
                    send(p.fd, dnsQuestion(it.key(), 33));
                    send(p.fd, dnsQuestion(it.key(), 16));
                } else if (Devices::isFingerprint(fp) && fp != own) {
                    found.insert(fp, {fp, cleanName(it->txt.value(QStringLiteral("n"))),
                                      QString::fromLatin1(ip) + QLatin1Char(':') + QString::number(it->port),
                                      it->txt.value(QStringLiteral("k")) == QLatin1String("computer")});
                }
            }
        }
        if (!wanted.isEmpty() && found.contains(wanted))
            break;
    }
    for (const pollfd &p : fds)
        ::close(p.fd);
    return found.values();
}

// ------------------------------------------------------------- announcing

namespace {

constexpr quint16 typeA = 1, typePtr = 12, typeTxt = 16, typeSrv = 33, typeNsec = 47, typeAny = 255;

QByteArray be16(quint16 v)
{
    return QByteArray(1, char(v >> 8)) + char(v & 0xff);
}

QByteArray wireName(const QByteArray &name)
{
    QByteArray b;
    for (const QByteArray &label : name.split('.'))
        b += char(label.size()) + label;
    return b + '\0';
}

QByteArray record(const QByteArray &name, quint16 type, bool unique, quint32 ttl, const QByteArray &data)
{
    return wireName(name) + be16(type) + be16(unique ? 0x8001 : 1) + be16(quint16(ttl >> 16)) + be16(quint16(ttl)) + be16(quint16(data.size())) + data;
}

QByteArray txt(const QByteArray &key, const QByteArray &value)
{
    const QByteArray b = key + '=' + value;
    return char(b.size()) + b;
}

} // namespace

QByteArray Self::answer(const QByteArray &query, quint32 address, bool legacy, bool *direct) const
{
    *direct = legacy;
    if (query.size() < 12 || (uchar(query.at(2)) & 0x80))
        return {};
    bool ptr = false, instance = false, host = false;
    QByteArray questions;
    qsizetype at = 12;
    for (int i = u16(query, 4); i > 0; --i) {
        QByteArray name;
        const qsizetype e = dnsName(query, at, &name);
        if (e < 0 || e + 4 > query.size())
            return {};
        const quint16 type = u16(query, e);
        const QByteArray key = name.toLower();
        bool mine = true;
        if (key == service && (type == typePtr || type == typeAny))
            ptr = true;
        else if (key == instanceName().toLower() && (type == typeSrv || type == typeTxt || type == typeAny))
            instance = true;
        else if (key == hostName())
            host = true; // for its IPv6 address, too: the answer says there is none
        else
            mine = false;
        if (mine) {
            *direct = *direct || (uchar(query.at(e + 2)) & 0x80);
            questions += wireName(name) + be16(type) + be16(1);
        }
        at = e + 4;
    }
    if (!ptr && !instance && !host)
        return {};
    // A plain DNS client wants its question and number back, and must not
    // keep the answer for long.
    return packet(address, legacy ? 10 : 120, ptr, legacy ? query.left(2) : QByteArray(2, '\0'), legacy ? questions : QByteArray(),
                  legacy ? int(ptr) + int(instance) + int(host) : 0, !legacy);
}

QByteArray Self::instanceName() const
{
    return "DirDuo-" + fingerprint.left(12).toLatin1() + '.' + service;
}

QByteArray Self::hostName() const
{
    return "dirduo-" + fingerprint.left(12).toLatin1() + ".local";
}

QByteArray Self::packet(quint32 address, quint32 ttl, bool withPtr, const QByteArray &id, const QByteArray &questions, int count, bool unique) const
{
    QByteArray b = id + QByteArray("\x84\0", 2) + be16(quint16(count)) + be16(quint16(withPtr ? 5 : 4)) + be16(0) + be16(0) + questions;
    const QByteArray in = instanceName();
    const QByteArray host = hostName();
    QByteArray shown = name.toUtf8();
    while (shown.size() > 120) { // whole characters only
        shown.chop(1);
        while (!shown.isEmpty() && (uchar(shown.back()) & 0xc0) == 0x80)
            shown.chop(1);
        if (!shown.isEmpty() && (uchar(shown.back()) & 0xc0) == 0xc0)
            shown.chop(1);
    }
    if (withPtr)
        b += record(service, typePtr, false, ttl, wireName(in));
    b += record(in, typeSrv, unique, ttl, QByteArray(4, '\0') + be16(port) + wireName(host));
    b += record(in, typeTxt, unique, ttl, txt("fp", fingerprint.toLatin1()) + txt("n", shown) + txt("k", "computer"));
    b += record(host, typeA, unique, ttl, QByteArray(reinterpret_cast<const char *>(&address), 4));
    b += record(host, typeNsec, unique, ttl, wireName(host) + QByteArray("\0\1\x40", 3)); // only an IPv4 address
    return b;
}

Announcer::~Announcer()
{
    stop();
}

void Announcer::start(const Self &self)
{
    stop();
    m_stop = false;
    m_self = self;
    m_thread = std::thread([this]() { run(); });
}

void Announcer::stop()
{
    m_stop = true;
    if (m_thread.joinable())
        m_thread.join();
}

void Announcer::run()
{
    struct Line
    {
        int fd;
        Net net;
    };
    std::vector<Line> lines;
    QList<Net> nets;
    auto toAll = [&](quint32 ttl) {
        for (const Line &l : lines)
            send(l.fd, m_self.packet(l.net.address.s_addr, ttl, true));
    };
    auto closeAll = [&]() {
        for (const Line &l : lines)
            ::close(l.fd);
        lines.clear();
    };
    QElapsedTimer clock;
    clock.start();
    qint64 look = 0;
    qint64 again = -1;
    char buf[9000];
    while (!m_stop) {
        // Networks come and go: Wi-Fi, a dock, waking up.
        if (clock.elapsed() >= look) {
            look = clock.elapsed() + 4000;
            const QList<Net> now = networks();
            if (now != nets || lines.empty()) {
                closeAll();
                nets = now;
                QList<unsigned> joined;
                for (const Net &n : now) {
                    if (joined.contains(n.index))
                        continue;
                    joined << n.index;
                    const int fd = openSocket(n.address, n.index, true);
                    if (fd >= 0)
                        lines.push_back({fd, n});
                }
                toAll(120);
                again = clock.elapsed() + 1000; // once more, as the first may get lost
            }
        }
        if (again >= 0 && clock.elapsed() >= again) {
            toAll(120);
            again = -1;
        }
        std::vector<pollfd> fds;
        for (const Line &l : lines)
            fds.push_back({l.fd, POLLIN, 0});
        if (::poll(fds.data(), nfds_t(fds.size()), 250) <= 0)
            continue;
        for (size_t i = 0; i < fds.size(); ++i) {
            if (!(fds[i].revents & (POLLIN | POLLERR)))
                continue;
            sockaddr_in from{};
            socklen_t len = sizeof from;
            const ssize_t n = ::recvfrom(fds[i].fd, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&from), &len);
            if (n <= 0)
                continue;
            const bool legacy = ntohs(from.sin_port) != 5353;
            bool direct = false;
            const QByteArray out = m_self.answer(QByteArray(buf, n), lines[i].net.address.s_addr, legacy, &direct);
            if (out.isEmpty())
                continue;
            if (direct)
                ::sendto(fds[i].fd, out.constData(), size_t(out.size()), MSG_NOSIGNAL, reinterpret_cast<sockaddr *>(&from), sizeof from);
            if (!legacy)
                send(fds[i].fd, out);
        }
    }
    toAll(0); // gone
    closeAll();
}

QStringList ownAddresses()
{
    QStringList out;
    for (const Net &n : networks()) {
        const quint32 a = ntohl(n.address.s_addr);
        char ip[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &n.address, ip, sizeof ip);
        const bool home = (a >> 24) == 10 || (a >> 20) == 0xac1 || (a >> 16) == 0xc0a8;
        if (home)
            out << QString::fromLatin1(ip);
    }
    return out;
}

} // namespace Peer
