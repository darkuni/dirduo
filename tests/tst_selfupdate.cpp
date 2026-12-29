// DirDuo's own updates: when it looks, what it says, and (through
// tests/channel/run-channel-test.sh) a real update with the real flatpak.
#include "core/Paths.h"
#include "core/Prefs.h"
#include "core/SelfUpdate.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using State = SelfUpdate::State;

class TestSelfUpdate : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    QList<QStringList> m_ran;
    int m_code = 0;
    QString m_says;

    QString info(const QString &path, const QString &commit = QStringLiteral("c0"))
    {
        const QString file = m_dir.filePath(QStringLiteral("info"));
        QFile f(file);
        if (!f.open(QIODevice::WriteOnly))
            qFatal("cannot write");
        f.write(QStringLiteral("[Application]\nname=com.monroeworld.DirDuo\nruntime=runtime/org.kde.Platform/x86_64/6.10\n\n[Instance]\ninstance-id=42\nbranch=master\n"
                               "app-path=%1\napp-commit=%2\n")
                    .arg(path, commit)
                    .toUtf8());
        return file;
    }
    void fake(const QString &path = QStringLiteral("/home/deck/.local/share/flatpak/app/com.monroeworld.DirDuo/x86_64/master/c0/files"))
    {
        m_ran.clear();
        SelfUpdate::instance()->setForTesting(info(path), [this](const QStringList &cmd, SelfUpdate::Done done) {
            m_ran << cmd;
            done(m_code, m_says);
        });
    }
    void answer(int code, const QString &says)
    {
        m_code = code;
        m_says = says;
    }

private Q_SLOTS:
    void init()
    {
        QFile::remove(m_dir.filePath(QStringLiteral("dirduo.ini")));
        Paths::setConfigDirOverride(m_dir.path());
    }

    void notAFlatpak()
    {
        m_ran.clear();
        auto *u = SelfUpdate::instance();
        u->setForTesting(m_dir.filePath(QStringLiteral("missing")), [this](const QStringList &c, SelfUpdate::Done) { m_ran << c; });
        QVERIFY(!u->possible());
        u->check(true);
        QVERIFY(m_ran.isEmpty());
        QCOMPARE(u->state(), State::Idle);
        QVERIFY(u->note().contains(QStringLiteral("not installed as a Flatpak")));
    }

    void answers()
    {
        auto *u = SelfUpdate::instance();
        fake();
        answer(0, QStringLiteral("none"));
        u->check(true);
        QCOMPARE(m_ran.value(0).mid(m_ran.value(0).size() - 4),
                 (QStringList{QStringLiteral("--user"), QStringLiteral("com.monroeworld.DirDuo"), QStringLiteral("master"), QStringLiteral("c0")}));
        QCOMPARE(u->state(), State::Idle);
        QCOMPARE(u->note(), QStringLiteral("You have the newest version."));

        answer(0, QStringLiteral("file"));
        u->check(true);
        QVERIFY(u->note().contains(QStringLiteral("darkuni.github.io/dirduo")));

        answer(4, QString());
        u->check(true);
        QVERIFY(u->note().contains(QStringLiteral("Could not reach")));
        u->check(false); // by itself it keeps such things to itself
        QVERIFY(u->note().isEmpty());

        answer(0, QStringLiteral("restart"));
        u->check(false);
        QCOMPARE(u->state(), State::Restart);
        const auto n = m_ran.size();
        u->check(true); // nothing left to look for
        QCOMPARE(m_ran.size(), n);

        fake(QStringLiteral("/var/lib/flatpak/app/com.monroeworld.DirDuo/x86_64/master/c0/files"));
        answer(0, QStringLiteral("none"));
        u->check(true);
        QVERIFY(m_ran.value(0).contains(QStringLiteral("--system")));
    }

    void installs()
    {
        auto *u = SelfUpdate::instance();
        fake();
        u->install(); // nothing found yet
        QVERIFY(m_ran.isEmpty());
        answer(0, QStringLiteral("new 0.4.0"));
        u->check(false);
        QCOMPARE(u->state(), State::Ready);
        QCOMPARE(u->version(), QStringLiteral("0.4.0"));
        // Waved away: quiet about this version, not about the next, and asking brings it back.
        u->notNow();
        QVERIFY(u->waved());
        u->check(false);
        QVERIFY(u->waved());
        answer(0, QStringLiteral("new 0.5.0"));
        u->check(false);
        QVERIFY(!u->waved());
        u->notNow();
        u->check(true);
        QVERIFY(!u->waved());

        answer(5, QStringLiteral("error: No space left on device"));
        u->install();
        QCOMPARE(u->state(), State::Ready);
        QVERIFY(u->note().contains(QStringLiteral("No space left")));
        answer(0, QString());
        u->install();
        QCOMPARE(u->state(), State::Restart);

        fake();
        answer(0, QStringLiteral("new <b>evil</b> $(x)"));
        u->check(true);
        QCOMPARE(u->version(), QStringLiteral("A new version"));
    }

    void onceADay()
    {
        auto *u = SelfUpdate::instance();
        fake();
        answer(0, QStringLiteral("none"));
        QMetaObject::invokeMethod(u, [u]() { u->check(false); });
        QTRY_COMPARE(m_ran.size(), 1);
        const QSettings s(m_dir.filePath(QStringLiteral("dirduo.ini")), QSettings::IniFormat);
        QVERIFY(s.value(QStringLiteral("Update/last")).toDateTime().secsTo(QDateTime::currentDateTime()) < 5);
    }

    void realFlatpak()
    {
        const QString app = qEnvironmentVariable("DIRDUO_TEST_FLATPAK_APP");
        if (app.isEmpty())
            QSKIP("Run tests/channel/run-channel-test.sh with the build folder");
        auto *u = SelfUpdate::instance();
        u->setForTesting(info(app + QStringLiteral("/files"), QFileInfo(app).fileName()), {});
        QVERIFY(u->possible());
        u->check(true);
        QTRY_VERIFY_WITH_TIMEOUT(u->state() != State::Checking, 30000);
        QVERIFY2(u->state() == State::Ready, qPrintable(u->note()));
        QCOMPARE(u->version(), qEnvironmentVariable("DIRDUO_TEST_FLATPAK_WANT"));
        u->install();
        QCOMPARE(u->state(), State::Installing);
        QTRY_VERIFY_WITH_TIMEOUT(u->state() != State::Installing, 60000);
        QVERIFY2(u->state() == State::Restart, qPrintable(u->note()));
        // The running copy is the old one now, and a fresh look says so too.
        u->setForTesting(info(app + QStringLiteral("/files"), QFileInfo(app).fileName()), {});
        u->check(false);
        QTRY_COMPARE_WITH_TIMEOUT(u->state(), State::Restart, 30000);
    }
};

QTEST_GUILESS_MAIN(TestSelfUpdate)
#include "tst_selfupdate.moc"
