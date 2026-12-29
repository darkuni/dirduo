// Paired Android devices: the list, the wire format, and, when
// DIRDUO_TEST_DEVICE holds the address of a stand-in phone running the app's
// real sharing code (see tests/remote/run-remote-tests.sh), pairing and files.

#include "core/Devices.h"
#include "core/DriveList.h"
#include "core/Location.h"
#include "core/Paths.h"
#include "peer/PeerClient.h"
#include "peer/PeerDiscovery.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSslKey>
#include <QTemporaryDir>
#include <QTest>

using namespace Peer;

class TestDevices : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        Paths::setConfigDirOverride(m_dir->path());
    }

    void namesBecomeAddresses()
    {
        auto *ds = Devices::instance();
        const QString a(64, QLatin1Char('a'));
        const QString b(64, QLatin1Char('b'));
        const QString c(64, QLatin1Char('c'));
        const QString d(64, QLatin1Char('d'));
        QCOMPARE(ds->add(a, QStringLiteral("Pixel 7"), QStringLiteral("10.0.0.2:8687")).url(), QStringLiteral("dirduo://pixel-7/"));
        QCOMPARE(ds->add(b, QStringLiteral("Pixel 7"), QString()).host, QStringLiteral("pixel-7-2"));
        QCOMPARE(ds->add(c, QStringLiteral("Shane\u2019s Tab \U0001F4F1"), QString()).host, QStringLiteral("shanes-tab"));
        QCOMPARE(ds->add(d, QStringLiteral("\u30BF\u30D6"), QString()).host, QStringLiteral("device"));
        // Pairing again keeps the address, so favorites still work.
        QCOMPARE(ds->add(a, QStringLiteral("Work phone"), QStringLiteral("10.0.0.9:8687")).host, QStringLiteral("pixel-7"));
        QCOMPARE(ds->items().size(), 4);
        QCOMPARE(ds->byName(QStringLiteral("work PHONE")).fingerprint, a);
        QCOMPARE(ds->byHost(QStringLiteral("PIXEL-7")).address, QStringLiteral("10.0.0.9:8687"));
        // Titles use the name, folders their own.
        QCOMPARE(Location::title(QStringLiteral("dirduo://pixel-7/")), QStringLiteral("Work phone"));
        QCOMPARE(Location::title(QStringLiteral("dirduo://pixel-7/Internal%20storage")), QStringLiteral("Internal storage"));
        const QList<DriveEntry> drives = DriveList::devices();
        QCOMPARE(drives.size(), 1); // the others never had an address, so there is nothing to open
        ds->setAddress(b, QStringLiteral("10.0.0.3:8687"));
        const QList<DriveEntry> two = DriveList::devices();
        QCOMPARE(two.size(), 2);
        QCOMPARE(DriveList::indexContaining(drives, QStringLiteral("dirduo://pixel-7/Internal%20storage/DCIM")), 0);
        QCOMPARE(DriveList::indexContaining(two, QStringLiteral("dirduo://pixel-7-2/")), 1);
        QCOMPARE(DriveList::indexContaining(drives, QStringLiteral("/home")), -1);
        QVERIFY(ds->remove(a));
        QVERIFY(!ds->remove(a));
        QVERIFY(ds->byHost(QStringLiteral("pixel-7")).fingerprint.isEmpty());
        QVERIFY(ds->add(QStringLiteral("nonsense"), QStringLiteral("x"), QString()).fingerprint.isEmpty());
    }

    void keyIsMadeOnceAndPrivate()
    {
        const QByteArray pem = Devices::identityPem();
        QVERIFY(!pem.isEmpty());
        QCOMPARE(Devices::identityPem(), pem);
        QVERIFY(!QSslCertificate(pem).isNull());
        QVERIFY(!QSslKey(pem, QSsl::Ec).isNull());
        const auto p = QFile::permissions(m_dir->filePath(QStringLiteral("device-key.pem")));
        QVERIFY(!(p & (QFile::ReadGroup | QFile::ReadOther | QFile::WriteGroup | QFile::WriteOther)));
    }

    void stringsAsJavaWritesThem()
    {
        const QString s = QStringLiteral("a\u00e9\u20ac\U0001F4F1") + QChar(0) + QStringLiteral("z");
        QCOMPARE(encodeString(s), QByteArray("a\xc3\xa9\xe2\x82\xac\xed\xa0\xbd\xed\xb3\xb1\xc0\x80z"));
        QCOMPARE(decodeString(encodeString(s)), s);
        QCOMPARE(decodeString(QByteArray("ok\xe2\x82")), QStringLiteral("ok\uFFFD\uFFFD"));
    }

    void addresses()
    {
        QString h;
        quint16 p = 0;
        QVERIFY(parseAddress(QStringLiteral(" 192.168.1.20 "), &h, &p));
        QCOMPARE(h, QStringLiteral("192.168.1.20"));
        QCOMPARE(p, quint16(8687));
        QVERIFY(parseAddress(QStringLiteral("[fe80::1%wlan0]:99"), &h, &p));
        QCOMPARE(h, QStringLiteral("fe80::1%wlan0"));
        QCOMPARE(p, quint16(99));
        for (const char *bad : {"", "a b", "1.2.3.4:", "1.2.3.4:99999", "1.2.3.4:0", "x/y", "fe80::1"})
            QVERIFY2(!parseAddress(QString::fromLatin1(bad), &h, &p), bad);
        QCOMPARE(cleanName(QStringLiteral(" Pi\u202Exel\n ")), QStringLiteral("Pixel"));
        QCOMPARE(cleanName(QStringLiteral("\n")), QStringLiteral("Unnamed device"));
    }

    void announcements()
    {
        const QByteArray q = dnsQuestion("_dirduo._tcp.local", 12);
        QHash<QByteArray, Announcement> out;
        QVERIFY(!parseDns(q, &out)); // a question is no answer
        const QByteArray fp(64, 'a');
        QByteArray m("\0\0\x84\0\0\0\0\1\0\0\0\2", 12);
        m += QByteArray("\7_dirduo\4_tcp\5local\0\0\x0c\0\1\0\0\0\x78\0\5\2Me\xc0\x0c", 35); // PTR Me._dirduo._tcp.local
        m += QByteArray("\2Me\xc0\x0c\0\x21\0\1\0\0\0\x78\0\x08\0\0\0\0\x21\xef\1x", 23) + '\0';
        const QByteArray txt = QByteArray("\x43" "fp=") + fp + QByteArray("\7n=Pixel");
        m += QByteArray("\2Me\xc0\x0c\0\x10\0\1\0\0\0\x78\0", 14) + char(txt.size()) + txt;
        // SRV's target is "x" and an end: 9 bytes with the terminator.
        m[12 + 35 + 14] = char(9);
        QVERIFY(parseDns(m, &out));
        const Announcement a = out.value("me._dirduo._tcp.local");
        QCOMPARE(a.port, 8687);
        QCOMPARE(a.txt.value(QStringLiteral("fp")), QString::fromLatin1(fp));
        QCOMPARE(a.txt.value(QStringLiteral("n")), QStringLiteral("Pixel"));
        // Cut anywhere, it must not read past the end.
        for (int i = 0; i < m.size(); ++i) {
            QHash<QByteArray, Announcement> o;
            parseDns(m.left(i), &o);
        }
        parseDns(QByteArray("\0\0\x84\0\0\1\0\0\0\0\0\0\xc0\x0c", 14), &out); // a pointer to itself
    }

    void unknownAndAbsent()
    {
        Client c(Device{QStringLiteral("gone"), QStringLiteral("Gone"), QString(64, QLatin1Char('a')), QStringLiteral("127.0.0.1:1")});
        QList<Entry> l;
        const Error e = c.list(QStringLiteral("/"), &l);
        QCOMPARE(e.problem, Problem::Unreachable);
        QVERIFY(e.text.contains(QStringLiteral("Gone can't be found")));
    }

    void withARealPhone()
    {
        const QString address = qEnvironmentVariable("DIRDUO_TEST_DEVICE");
        const QString folder = qEnvironmentVariable("DIRDUO_TEST_DEVICE_DIR");
        const QString control = qEnvironmentVariable("DIRDUO_TEST_DEVICE_CONTROL");
        if (address.isEmpty())
            QSKIP("No stand-in phone; run tests/remote/run-remote-tests.sh");
        auto access = [&](const char *what) {
            QFile f(control);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(what);
        };
        access("FULL");

        // Saying no pairs nothing.
        Device d;
        bool paired = true;
        QVERIFY(!pair(address, [](const QString &, const QString &, Connection &) { return false; }, &d, &paired));
        QVERIFY(!paired);
        QVERIFY(Devices::instance()->items().isEmpty());

        QString code;
        const Error pe = pair(address, [&](const QString &, const QString &c, Connection &) { code = c; return true; }, &d, &paired);
        QVERIFY2(!pe, qPrintable(pe.text));
        QVERIFY(paired);
        QCOMPARE(code.size(), 6);
        QCOMPARE(d.name, QStringLiteral("Test phone \U0001F4F1"));
        const QString codes = qEnvironmentVariable("DIRDUO_TEST_DEVICE_LOG");
        if (!codes.isEmpty()) {
            QFile f(codes);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QVERIFY(f.readAll().contains("CODE " + code.toLatin1())); // the phone showed the same
        }

        Client c(d);
        QList<Entry> l;
        QVERIFY(!c.list(QStringLiteral("/"), &l));
        QCOMPARE(l.size(), 1);
        const QString root = QStringLiteral("/Internal storage/");

        const QString name = root + QStringLiteral("Fot\u00f3 \U0001F3AE #1 100%?.bin");
        QByteArray big(9 * 1024 * 1024 + 7, Qt::Uninitialized);
        for (qsizetype i = 0; i < big.size(); ++i)
            big[i] = char((i * 31) ^ (i >> 9));
        qsizetype at = 0;
        const QDateTime when = QDateTime::fromSecsSinceEpoch(1600000000);
        QVERIFY(!c.write(name, [&](bool *) { const QByteArray p = big.mid(at, 300000); at += p.size(); return p; }));
        QVERIFY(!c.setModified(name, when));
        bool there = false;
        Entry e;
        QVERIFY(!c.stat(name, &there, &e));
        QVERIFY(there);
        QCOMPARE(e.size, big.size());
        QCOMPARE(e.modified, when);
        QByteArray back;
        QVERIFY(!c.read(name, 0, [&](const QByteArray &p) { back += p; return true; }));
        QVERIFY(back == big);
        // Stopping half way leaves the client usable.
        QVERIFY(!c.read(name, 0, [&](const QByteArray &) { return false; }));
        QVERIFY(!c.list(root.chopped(1), &l));

        // Giving up on an upload leaves nothing, not even a side file.
        int pieces = 0;
        QVERIFY(!c.write(root + QStringLiteral("half"), [&](bool *ok) { *ok = ++pieces < 3; return *ok ? QByteArray(200000, 'x') : QByteArray(); }));
        QTRY_COMPARE(QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size(), 1);

        QVERIFY(!c.mkdir(root + QStringLiteral("New")));
        QVERIFY(!c.rename(name, root + QStringLiteral("New/moved.bin")));
        QCOMPARE(c.remove(root + QStringLiteral("New")).problem, Problem::Refused); // not empty
        QVERIFY(!c.stat(name, &there, &e));
        QVERIFY(!there);
        qint64 total = 0;
        qint64 left = 0;
        QVERIFY(!c.space(root.chopped(1), &total, &left));
        QVERIFY(total > 0 && left > 0 && left <= total);
        QCOMPARE(c.remove(QStringLiteral("/Internal storage")).problem, Problem::Refused);
        QCOMPARE(c.list(root + QStringLiteral("../.."), &l).problem, Problem::Refused);

        access("READ");
        const Error no = c.mkdir(root + QStringLiteral("Nope"));
        QCOMPARE(no.problem, Problem::Refused);
        QVERIFY(no.text.contains(QStringLiteral("read only")));
        QVERIFY(!c.list(root.chopped(1), &l));
        access("NONE");
        QVERIFY(c.list(root.chopped(1), &l).text.contains(QStringLiteral("Pair it again")));
        access("FULL");
        QVERIFY(!c.remove(root + QStringLiteral("New/moved.bin")));
        QVERIFY(!c.remove(root + QStringLiteral("New")));

        // The right address but another key: nothing is sent.
        Device wrong = d;
        wrong.fingerprint = QString(64, QLatin1Char('b'));
        Connection conn;
        QCOMPARE(conn.open(address, wrong.fingerprint).problem, Problem::WrongDevice);
    }

private:
    std::unique_ptr<QTemporaryDir> m_dir;
};

QTEST_GUILESS_MAIN(TestDevices)
#include "tst_devices.moc"
