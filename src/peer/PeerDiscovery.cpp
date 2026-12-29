#include "peer/PeerDiscovery.h"

#include "core/Devices.h"
#include "peer/PeerClient.h"

#include <QElapsedTimer>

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
    ifaddrs *list = nullptr;
    if (::getifaddrs(&list) != 0)
        return {};
    QList<unsigned> joined;
    for (ifaddrs *i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_MULTICAST)
            || (i->ifa_flags & IFF_LOOPBACK))
            continue;
        const in_addr local = reinterpret_cast<sockaddr_in *>(i->ifa_addr)->sin_addr;
        const unsigned index = ::if_nametoindex(i->ifa_name);
        const int own = openSocket(local, index, false);
        if (own >= 0)
            fds.push_back({own, POLLIN, 0});
        if (!joined.contains(index)) {
            joined << index;
            const int shared = openSocket(local, index, true);
            if (shared >= 0)
                fds.push_back({shared, POLLIN, 0});
        }
    }
    ::freeifaddrs(list);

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
                } else if (Devices::isFingerprint(fp)) {
                    found.insert(fp, {fp, cleanName(it->txt.value(QStringLiteral("n"))),
                                      QString::fromLatin1(ip) + QLatin1Char(':') + QString::number(it->port)});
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

} // namespace Peer
