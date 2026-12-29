// This computer's files for paired devices: what is let through, what is not,
// and what it says on the network. The devices here are DirDuo's own client;
// tests/remote/phone has the Android app's.

#include "core/Devices.h"
#include "core/Paths.h"
#include "core/Sharing.h"
#include "peer/PeerClient.h"
#include "peer/PeerDiscovery.h"
#include "peer/PeerFiles.h"
#include "peer/PeerServer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTcpSocket>
#include <QThread>

#include <arpa/inet.h>
#include <sys/stat.h>

using namespace Peer;

namespace {
void put(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        qFatal("cannot write %s", qPrintable(path));
    f.write(data);
}
QByteArray get(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}
}

class TestSharing : public QObject
{
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> m_dir;
    QString home, card;
    std::unique_ptr<Server> m_server;
    std::atomic<Access> m_access{Access::Full};
    std::atomic<bool> m_known{true};
    std::atomic<bool> m_pairing{false};
    Device m_me;

    Client client() { return Client(m_me); }
    QStringList names(const QString &path)
    {
        Client c = client();
        QList<Entry> l;
        const Error e = c.list(path, &l);
        if (e)
            return {e.text};
        QStringList n;
        for (const Entry &x : l)
            n << x.name;
        n.sort();
        return n;
    }
    Error write(Client &c, const QString &path, const QByteArray &data)
    {
        bool sent = false;
        return c.write(path, [&](bool *) { const QByteArray d = sent ? QByteArray() : data; sent = true; return d; });
    }

private Q_SLOTS:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        Paths::setConfigDirOverride(m_dir->filePath(QStringLiteral("config")));
        QDir().mkpath(m_dir->filePath(QStringLiteral("config")));
        home = m_dir->filePath(QStringLiteral("home/deck"));
        card = m_dir->filePath(QStringLiteral("card"));
        QDir().mkpath(home);
        QDir().mkpath(card);
        m_access = Access::Full;
        m_known = true;
        m_pairing = false;
        ServerPolicy p;
        p.name = []() { return QStringLiteral("Steam Deck"); };
        p.roots = [this]() { return Files::Roots{{QStringLiteral("Home"), home}, {QStringLiteral("SD Card"), card}}; };
        p.hidden = [this]() { return QStringList{home + QStringLiteral("/.ssh"), home + QStringLiteral("/.config/dirduo")}; };
        p.access = [this](const QString &, bool *known) { *known = m_known; return m_access.load(); };
        p.pairingOpen = [this]() { return m_pairing.load(); };
        p.confirm = [](const QString &, const QString &, const std::function<bool()> &) { return true; };
        p.paired = [](const QString &, const QString &) {};
        p.refused = []() {};
        m_server = std::make_unique<Server>(p);
        QString why;
        const QByteArray pem = Devices::identityPem();
        QVERIFY2(m_server->start(pem, 0, &why), qPrintable(why));
        m_me = Device{QStringLiteral("deck"), QStringLiteral("Steam Deck"), fingerprintOf(QSslCertificate(pem)),
                      QStringLiteral("127.0.0.1:%1").arg(m_server->port())};
    }
    void cleanup() { m_server.reset(); }

    void files()
    {
        QCOMPARE(names(QStringLiteral("/")), (QStringList{QStringLiteral("Home"), QStringLiteral("SD Card")}));
        Client c = client();
        const QString odd = QStringLiteral("/SD Card/Fot\u00f3 \U0001F3AE #1.bin");
        QByteArray big(3 * 1024 * 1024 + 5, 'x');
        big[1000] = 'y';
        QVERIFY(!write(c, odd, big));
        QCOMPARE(get(card + QStringLiteral("/Fot\u00f3 \U0001F3AE #1.bin")), big);
        QCOMPARE(QDir(card).entryList(QDir::Files | QDir::Hidden).size(), 1); // no side files
        QByteArray back;
        QVERIFY(!c.read(odd, 1000, [&](const QByteArray &p) { back += p; return true; }));
        QVERIFY(back == big.mid(1000));
        const QDateTime when = QDateTime::fromSecsSinceEpoch(1600000000);
        QVERIFY(!c.setModified(odd, when));
        bool there = false;
        Entry e;
        QVERIFY(!c.stat(odd, &there, &e));
        QVERIFY(there);
        QCOMPARE(e.modified, when);
        QCOMPARE(e.size, big.size());
        QVERIFY(!c.stat(QStringLiteral("/Home/no/such/thing"), &there, &e));
        QVERIFY(!there);
        QVERIFY(!c.mkdir(QStringLiteral("/Home/New")));
        QVERIFY(!c.mkdir(QStringLiteral("/Home/New"))); // it is there, which is what was wanted
        put(home + QStringLiteral("/a"), "a");
        put(home + QStringLiteral("/b"), "b");
        QVERIFY(c.rename(QStringLiteral("/Home/a"), QStringLiteral("/Home/b")).text.contains(QStringLiteral("already exists")));
        QCOMPARE(get(home + QStringLiteral("/b")), QByteArray("b"));
        QVERIFY(!c.rename(QStringLiteral("/Home/a"), QStringLiteral("/Home/New/c")));
        QCOMPARE(get(home + QStringLiteral("/New/c")), QByteArray("a"));
        QCOMPARE(c.remove(QStringLiteral("/Home/New")).problem, Problem::Refused); // not empty
        QVERIFY(!c.remove(QStringLiteral("/Home/New/c")));
        QVERIFY(!c.remove(QStringLiteral("/Home/New")));
        qint64 total = 0, left = 0;
        QVERIFY(!c.space(QStringLiteral("/Home"), &total, &left));
        QVERIFY(total > 0 && left > 0);
        // Replacing a program keeps it one.
        put(home + QStringLiteral("/run.sh"), "old");
        QFile::setPermissions(home + QStringLiteral("/run.sh"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QVERIFY(!write(c, QStringLiteral("/Home/run.sh"), "new"));
        QCOMPARE(get(home + QStringLiteral("/run.sh")), QByteArray("new"));
        QVERIFY(QFileInfo(home + QStringLiteral("/run.sh")).isExecutable());
        // Not the shared folders themselves, and nothing above them.
        for (const char *p : {"/Home", "/", "/Home/../card", "/Home/./x", "/Nope/x"}) {
            QCOMPARE(c.remove(QString::fromLatin1(p)).problem, Problem::Refused);
            QCOMPARE(write(c, QString::fromLatin1(p), "x").problem, Problem::Refused);
        }
        QVERIFY(QDir(home).exists());
    }

    void links()
    {
        // As on every Deck: ~/.steam/root leads to the library.
        put(home + QStringLiteral("/.local/share/Steam/library/game"), "game");
        QDir().mkpath(home + QStringLiteral("/.steam"));
        QVERIFY(QFile::link(home + QStringLiteral("/.local/share/Steam"), home + QStringLiteral("/.steam/root")));
        put(m_dir->filePath(QStringLiteral("outside/secret")), "secret");
        QVERIFY(QFile::link(m_dir->filePath(QStringLiteral("outside")), home + QStringLiteral("/away")));
        QVERIFY(QFile::link(home + QStringLiteral("/nowhere"), home + QStringLiteral("/broken")));
        Client c = client();
        // Followed for reading...
        QCOMPARE(names(QStringLiteral("/Home/.steam/root/library")), QStringList{QStringLiteral("game")});
        // ...never for deleting: this is what a phone does to delete ~/.steam.
        QCOMPARE(c.remove(QStringLiteral("/Home/.steam/root/library/game")).problem, Problem::Refused);
        QCOMPARE(c.remove(QStringLiteral("/Home/.steam/root/library")).problem, Problem::Refused);
        QCOMPARE(get(home + QStringLiteral("/.local/share/Steam/library/game")), QByteArray("game"));
        // The link itself may go, and only the link.
        QVERIFY(!c.remove(QStringLiteral("/Home/.steam/root")));
        QCOMPARE(get(home + QStringLiteral("/.local/share/Steam/library/game")), QByteArray("game"));
        // Links that leave what is shared lead nowhere.
        QByteArray got;
        auto sink = [&](const QByteArray &p) { got += p; return true; };
        QCOMPARE(c.read(QStringLiteral("/Home/away/secret"), 0, sink).problem, Problem::Refused);
        QCOMPARE(write(c, QStringLiteral("/Home/away/new"), "x").problem, Problem::Refused);
        QVERIFY(names(QStringLiteral("/Home/away")).first().contains(QStringLiteral("isn't shared")));
        QVERIFY(got.isEmpty());
        QVERIFY(!QFile::exists(m_dir->filePath(QStringLiteral("outside/new"))));
        // A link to nowhere shows, and can be tidied up.
        QVERIFY(names(QStringLiteral("/Home")).contains(QStringLiteral("broken")));
        QVERIFY(!c.remove(QStringLiteral("/Home/broken")));
        // Writing to a link changes what it points to, not the link.
        put(home + QStringLiteral("/real"), "1");
        QVERIFY(QFile::link(home + QStringLiteral("/real"), home + QStringLiteral("/alias")));
        QVERIFY(!write(c, QStringLiteral("/Home/alias"), "2"));
        QCOMPARE(get(home + QStringLiteral("/real")), QByteArray("2"));
        QVERIFY(QFileInfo(home + QStringLiteral("/alias")).isSymLink());
    }

    void keysStayHidden()
    {
        put(home + QStringLiteral("/.ssh/id_ed25519"), "KEY");
        put(home + QStringLiteral("/.config/dirduo/device-key.pem"), "KEY");
        put(home + QStringLiteral("/.config/other"), "fine");
        QVERIFY(QFile::link(home + QStringLiteral("/.ssh"), home + QStringLiteral("/innocent")));
        QVERIFY(QFile::link(home + QStringLiteral("/.ssh/id_ed25519"), home + QStringLiteral("/file")));
        QVERIFY(!names(QStringLiteral("/Home")).contains(QStringLiteral(".ssh")));
        QCOMPARE(names(QStringLiteral("/Home/.config")), QStringList{QStringLiteral("other")});
        Client c = client();
        QByteArray got;
        for (const char *p : {"/Home/.ssh/id_ed25519", "/Home/innocent/id_ed25519", "/Home/file", "/Home/.config/dirduo/device-key.pem"}) {
            QCOMPARE(c.read(QString::fromLatin1(p), 0, [&](const QByteArray &d) { got += d; return true; }).problem, Problem::Refused);
            QCOMPARE(write(c, QString::fromLatin1(p), "x").problem, Problem::Refused);
        }
        QVERIFY(got.isEmpty());
        QCOMPARE(write(c, QStringLiteral("/Home/.ssh/authorized_keys"), "me").problem, Problem::Refused);
        // Not by renaming the way there, either.
        QCOMPARE(c.rename(QStringLiteral("/Home/.config"), QStringLiteral("/Home/visible")).problem, Problem::Refused);
        QCOMPARE(c.rename(QStringLiteral("/Home/.ssh"), QStringLiteral("/Home/visible")).problem, Problem::Refused);
        QCOMPARE(c.rename(QStringLiteral("/Home/.config/other"), QStringLiteral("/Home/.ssh/config")).problem, Problem::Refused);
        QCOMPARE(get(home + QStringLiteral("/.ssh/id_ed25519")), QByteArray("KEY"));
    }

    void pipesDoNotHang()
    {
        QCOMPARE(::mkfifo(QFile::encodeName(home + QStringLiteral("/steam.pipe")).constData(), 0600), 0);
        Client c = client();
        QElapsedTimer clock;
        clock.start();
        QCOMPARE(c.read(QStringLiteral("/Home/steam.pipe"), 0, [](const QByteArray &) { return true; }).problem, Problem::Refused);
        QCOMPARE(write(c, QStringLiteral("/Home/steam.pipe"), "x").problem, Problem::Refused);
        QVERIFY(clock.elapsed() < 3000);
        QVERIFY(names(QStringLiteral("/Home")).contains(QStringLiteral("steam.pipe")));
    }

    void access()
    {
        put(home + QStringLiteral("/f"), QByteArray(20 * 1024 * 1024, 'z'));
        Client c = client();
        m_access = Access::Read;
        QVERIFY(c.mkdir(QStringLiteral("/Home/x")).text.contains(QStringLiteral("read only")));
        QCOMPARE(names(QStringLiteral("/Home")), QStringList{QStringLiteral("f")});
        m_access = Access::None;
        QVERIFY(names(QStringLiteral("/")).first().contains(QStringLiteral("doesn't share its files with this device")));
        m_known = false;
        QVERIFY(names(QStringLiteral("/")).first().contains(QStringLiteral("Pair it again")));
        // Taken away in the middle of a file.
        m_known = true;
        m_access = Access::Read;
        qint64 got = 0;
        const Error e = c.read(QStringLiteral("/Home/f"), 0, [&](const QByteArray &p) { got += p.size(); m_known = false; QThread::msleep(20); return true; });
        QCOMPARE(e.problem, Problem::Broken);
        QVERIFY(got < 20 * 1024 * 1024);
        // And in the middle of an upload: nothing is left.
        m_known = true;
        m_access = Access::Full;
        Client u = client();
        int n = 0;
        QVERIFY(u.write(QStringLiteral("/Home/up"), [&](bool *) { if (++n == 3) m_access = Access::Read; QThread::msleep(5); return n < 200 ? QByteArray(100000, 'q') : QByteArray(); }));
        QTRY_COMPARE(QDir(home).entryList(QDir::Files | QDir::Hidden), QStringList{QStringLiteral("f")});
    }

    void rubbish()
    {
        // Neither noise nor a flood of connections stops it from answering.
        for (int i = 0; i < 40; ++i) {
            QTcpSocket s;
            s.connectToHost(QHostAddress::LocalHost, m_server->port());
            if (s.waitForConnected(1000)) {
                s.write("GET / HTTP/1.1\r\n\r\n");
                s.waitForBytesWritten(200);
            }
        }
        for (int i = 0; i < 6; ++i) {
            Connection c;
            QVERIFY(!c.open(m_me.address, m_me.fingerprint));
            c.putByte(i == 0 ? 99 : 5);
            c.putString(i == 2 ? QStringLiteral("/Home/junk") : QStringLiteral("/Home/a\0b"));
            c.putInt(i == 2 ? -5 : 0x7fffffff);
            c.flushAll();
            c.setTimeout(3000);
            quint8 b;
            while (c.getByte(&b)) { }
        }
        QTRY_COMPARE(names(QStringLiteral("/")).size(), 2);
        QTRY_VERIFY(QDir(home).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void stopsAtOnce()
    {
        put(home + QStringLiteral("/f"), QByteArray(50 * 1024 * 1024, 'z'));
        auto *t = QThread::create([this]() {
            Client c = client();
            c.read(QStringLiteral("/Home/f"), 0, [](const QByteArray &) { QThread::msleep(20); return true; });
        });
        t->start();
        QTest::qWait(300);
        QElapsedTimer clock;
        clock.start();
        m_server->stop();
        QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
        QCOMPARE(m_server->connections(), 0);
        t->wait();
        delete t;
    }

    void announcement()
    {
        const Self self{QString(64, QLatin1Char('a')), QStringLiteral("Shane\u2019s Deck \U0001F3AE"), 8687};
        bool direct = false;
        const quint32 ip = htonl(0xc0a80114);
        QVERIFY(self.answer(dnsQuestion("_http._tcp.local", 12), ip, false, &direct).isEmpty());
        for (const char *q : {"_dirduo._tcp.local", "_DIRDUO._tcp.local"}) {
            const QByteArray a = self.answer(dnsQuestion(q, 12), ip, false, &direct);
            QVERIFY(direct); // it was asked for that way
            QHash<QByteArray, Announcement> out;
            QVERIFY(parseDns(a, &out));
            QCOMPARE(out.size(), 1);
            QCOMPARE(out.begin()->port, 8687);
            QCOMPARE(out.begin()->txt.value(QStringLiteral("fp")), self.fingerprint);
            QCOMPARE(out.begin()->txt.value(QStringLiteral("n")), self.name);
            QCOMPARE(out.begin()->txt.value(QStringLiteral("k")), QStringLiteral("computer"));
        }
        QVERIFY(!self.answer(dnsQuestion(self.instanceName(), 33), ip, false, &direct).isEmpty());
        QVERIFY(!self.answer(dnsQuestion(self.hostName(), 1), ip, false, &direct).isEmpty());
        QVERIFY(self.answer(self.packet(ip, 120, true), ip, false, &direct).isEmpty()); // never answers an answer
        const QByteArray q = dnsQuestion("_dirduo._tcp.local", 12);
        for (int i = 0; i < q.size(); ++i)
            self.answer(q.left(i), ip, true, &direct);
        Self longName = self;
        longName.name = QString(100, QChar(0x30BF));
        QHash<QByteArray, Announcement> out;
        QVERIFY(parseDns(longName.packet(ip, 120, true), &out));
        const QString cut = out.begin()->txt.value(QStringLiteral("n"));
        QVERIFY(cut.size() >= 38 && !cut.contains(QChar(QChar::ReplacementCharacter)));
    }

    // The controller, and two DirDuos pairing with each other.
    void fromOneComputerToAnother()
    {
        m_server->stop();
        auto *s = Sharing::instance();
        QVERIFY(!s->wanted());
        s->startIfWanted();
        QVERIFY(!s->isOn());
        s->setPortForTesting(18790);
        s->setRootsForTesting({{QStringLiteral("Home"), home}});
        QString why;
        QVERIFY2(s->start(&why), qPrintable(why));
        QVERIFY(s->wanted());
        const QString address = QStringLiteral("127.0.0.1:18790");
        // Both ends have the same settings here, so the device this computer
        // pairs with is itself; what it may do is on the same entry.
        auto pairNow = [&](bool sayYes) {
            Device d;
            bool ok = false;
            Error e;
            auto *t = QThread::create([&]() { e = Peer::pair(address, [&](const QString &, const QString &, Connection &) { return sayYes; }, &d, &ok); });
            t->start();
            while (!t->wait(20))
                QCoreApplication::processEvents();
            delete t;
            return std::tuple{e, ok, d};
        };
        QVERIFY(std::get<0>(pairNow(true)).text.contains(QStringLiteral("leave it showing"))); // the window is closed

        s->setPairingOpen(true);
        QSignalSpy asked(s, &Sharing::asked);
        QSignalSpy over(s, &Sharing::askedNoMore);
        QSignalSpy done(s, &Sharing::paired);
        bool say = false;
        const auto con = connect(s, &Sharing::asked, this, [&](int q, const QString &, const QString &code) { QCOMPARE(code.size(), 6); s->answer(q, say); });
        QVERIFY(!std::get<1>(pairNow(true)));
        QTRY_COMPARE(over.size(), 1);
        say = true;
        QVERIFY(!std::get<1>(pairNow(false)));
        QTRY_COMPARE(over.size(), 2);
        QCOMPARE(done.size(), 0);
        const auto [e, ok, d] = pairNow(true);
        QVERIFY2(!e && ok, qPrintable(e.text));
        QTRY_COMPARE(done.size(), 1);
        disconnect(con);
        QCOMPARE(Devices::instance()->byFingerprint(d.fingerprint).access, QStringLiteral("full"));

        put(home + QStringLiteral("/hello"), "hello");
        Client c(Devices::instance()->byFingerprint(d.fingerprint));
        QList<Entry> l;
        QVERIFY(!c.list(QStringLiteral("/Home"), &l));
        QCOMPARE(l.size(), 1);
        Devices::instance()->setAccess(d.fingerprint, QStringLiteral("read"));
        QTest::qWait(300);
        QVERIFY(c.mkdir(QStringLiteral("/Home/no")).text.contains(QStringLiteral("read only")));
        // Knowing a new address, or pairing again, changes none of that.
        Devices::instance()->setAddress(d.fingerprint, QStringLiteral("10.0.0.1:1"));
        QCOMPARE(Devices::instance()->byFingerprint(d.fingerprint).access, QStringLiteral("read"));
        s->stop();
        QVERIFY(!s->wanted());
        s->setPairingOpen(false);
    }

    void whatIsShared()
    {
        const Files::Roots r = Sharing::roots();
        QVERIFY(!r.isEmpty());
        QCOMPARE(r.first().first, QStringLiteral("Home"));
        for (const auto &x : r)
            QVERIFY(x.second != QLatin1String("/"));
        QVERIFY(Sharing::hidden().contains(m_dir->filePath(QStringLiteral("config"))));
    }
};

QTEST_GUILESS_MAIN(TestSharing)
#include "tst_sharing.moc"
