#include "core/Sharing.h"

#include "core/Devices.h"
#include "core/DriveList.h"
#include "core/Paths.h"
#include "peer/PeerClient.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace {
QString settingsFile()
{
    return Paths::configFile(QStringLiteral("dirduo.ini"));
}
} // namespace

Sharing *Sharing::instance()
{
    static Sharing s;
    return &s;
}

bool Sharing::wanted() const
{
    return QSettings(settingsFile(), QSettings::IniFormat).value(QStringLiteral("Sharing/on"), false).toBool();
}

void Sharing::startIfWanted()
{
    if (wanted())
        start(nullptr);
}

Peer::Files::Roots Sharing::roots()
{
    Peer::Files::Roots out;
    QStringList names;
    for (const DriveEntry &d : DriveList::scan()) {
        if (d.kind == DriveEntry::Kind::Root || !QFileInfo(d.path).isReadable())
            continue;
        QString name = d.name;
        name.replace(QLatin1Char('/'), QLatin1Char('-'));
        name.replace(QLatin1Char('\\'), QLatin1Char('-'));
        const QString base = name.isEmpty() || name.startsWith(QLatin1Char('.')) ? QStringLiteral("Drive") : name;
        name = base;
        for (int n = 2; names.contains(name, Qt::CaseInsensitive); ++n)
            name = QStringLiteral("%1 %2").arg(base).arg(n);
        names << name;
        out.append({name, d.path});
    }
    return out;
}

QStringList Sharing::hidden()
{
    const QString home = QFileInfo(QDir::homePath()).canonicalFilePath();
    const QString config = QFileInfo(Paths::configFile(QString())).canonicalFilePath();
    QStringList out;
    for (const char *p : {"/.ssh", "/.gnupg", "/.pki", "/.password-store", "/.local/share/keyrings", "/.local/share/kwalletd", "/.config/kwalletrc",
                          // Browser profiles: passwords, and cookies that are as good as passwords.
                          "/.mozilla", "/.config/mozilla", "/.librewolf", "/.config/google-chrome", "/.config/chromium", "/.config/BraveSoftware",
                          "/.config/microsoft-edge", "/.config/vivaldi", "/.var/app/org.mozilla.firefox", "/.var/app/io.gitlab.librewolf-community",
                          "/.var/app/com.google.Chrome", "/.var/app/org.chromium.Chromium", "/.var/app/com.brave.Browser",
                          "/.var/app/com.microsoft.Edge", "/.var/app/com.vivaldi.Vivaldi"}) {
        out << home + QLatin1String(p);
        const QString real = QFileInfo(out.last()).canonicalFilePath(); // some keep these behind a link
        if (!real.isEmpty() && real != out.last())
            out << real;
    }
    if (!config.isEmpty())
        out << config;
    return out;
}

void Sharing::unlock()
{
    if (m_lock >= 0)
        ::close(m_lock);
    m_lock = -1;
}

bool Sharing::start(QString *error)
{
    if (isOn())
        return true;
    QString why;
    const QByteArray pem = Devices::identityPem(&why);
    if (pem.isEmpty()) {
        if (error)
            *error = why;
        return false;
    }
    // Not a QLockFile: that goes by process numbers, and those start over in
    // every Flatpak sandbox. This one ends with the process, whatever happens.
    m_lock = ::open(QFile::encodeName(Paths::configFile(QStringLiteral("sharing.lock"))).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (m_lock < 0 || ::flock(m_lock, LOCK_EX | LOCK_NB) != 0) {
        unlock();
        if (error)
            *error = QStringLiteral("Another DirDuo that is running shares this computer already.");
        return false;
    }

    Peer::ServerPolicy p;
    p.name = []() { return Devices::ownName(); };
    p.roots = [this]() {
        if (!m_testRoots.isEmpty())
            return m_testRoots;
        QMutexLocker lock(&m_rootsMutex);
        if (!m_rootsAge.isValid() || m_rootsAge.elapsed() > 3000) {
            m_roots = roots();
            m_rootsAge.start();
        }
        return m_roots;
    };
    p.hidden = &Sharing::hidden;
    p.access = [this](const QString &fingerprint, bool *known) {
        // Asked for every piece of a file, so the list is not read each time.
        QMutexLocker lock(&m_devicesMutex);
        if (!m_devicesAge.isValid() || m_devicesAge.elapsed() > 200) {
            m_devices = Devices::instance()->items();
            m_devicesAge.start();
        }
        Device d;
        for (const Device &e : std::as_const(m_devices)) {
            if (e.fingerprint == fingerprint)
                d = e;
        }
        *known = !d.fingerprint.isEmpty();
        return d.access == QLatin1String("full") ? Peer::Access::Full
            : d.access == QLatin1String("read")  ? Peer::Access::Read
                                                 : Peer::Access::None;
    };
    p.pairingOpen = [this]() { return m_pairingOpen.load(); };
    p.confirm = [this](const QString &name, const QString &code, const std::function<bool()> &gone) { return confirm(name, code, gone); };
    p.paired = [this](const QString &fingerprint, const QString &name) {
        // Everything, unless it was here before and may do less.
        const bool known = !Devices::instance()->byFingerprint(fingerprint).access.isEmpty();
        if (!Devices::instance()->add(fingerprint, name, QString(), nullptr, known ? QString() : QStringLiteral("full")).fingerprint.isEmpty())
            Q_EMIT paired(fingerprint);
        QMutexLocker lock(&m_devicesMutex);
        m_devicesAge.invalidate();
    };
    p.refused = [this]() {
        int question = 0;
        {
            QMutexLocker lock(&m_mutex);
            question = m_question;
        }
        Q_EMIT askedNoMore(question);
    };

    auto server = std::make_unique<Peer::Server>(std::move(p));
    // The usual port first, so that a typed address needs no number.
    const quint16 port = m_wantedPort ? m_wantedPort : Peer::defaultPort;
    if (!server->start(pem, port, &why) && !server->start(pem, 0, &why)) {
        unlock();
        if (error)
            *error = why;
        return false;
    }
    m_announcer.start({Peer::fingerprintOf(QSslCertificate(pem)), Devices::ownName(), server->port()});
    m_server = std::move(server);
    QSettings(settingsFile(), QSettings::IniFormat).setValue(QStringLiteral("Sharing/on"), true);
    Q_EMIT changed();
    return true;
}

void Sharing::shutDown()
{
    if (!isOn())
        return;
    m_announcer.stop();
    m_server.reset(); // waits for its threads; confirm() notices and lets go
    unlock();
}

void Sharing::stop()
{
    QSettings(settingsFile(), QSettings::IniFormat).setValue(QStringLiteral("Sharing/on"), false);
    shutDown();
    Q_EMIT changed();
}

QString Sharing::address() const
{
    const QStringList a = Peer::ownAddresses();
    if (!isOn() || a.isEmpty())
        return {};
    return m_server->port() == Peer::defaultPort ? a.first() : a.first() + QLatin1Char(':') + QString::number(m_server->port());
}

void Sharing::setPairingOpen(bool open)
{
    m_pairingOpen = open;
    if (!open) {
        QMutexLocker lock(&m_mutex);
        m_answer = 0;
        m_answered.wakeAll();
    }
}

void Sharing::answer(int question, bool yes)
{
    QMutexLocker lock(&m_mutex);
    if (question == m_question && m_answer < 0) {
        m_answer = yes ? 1 : 0;
        m_answered.wakeAll();
    }
}

// On a connection's thread. The server lets only one in at a time.
bool Sharing::confirm(const QString &name, const QString &code, const std::function<bool()> &gone)
{
    int question = 0;
    {
        QMutexLocker lock(&m_mutex);
        question = ++m_question;
        m_answer = -1;
    }
    Q_EMIT asked(question, name, code);
    QElapsedTimer clock;
    clock.start();
    bool yes = false;
    while (m_pairingOpen && clock.elapsed() < 110000 && !gone()) {
        QMutexLocker lock(&m_mutex);
        if (m_answer < 0)
            m_answered.wait(&m_mutex, 200);
        if (m_answer >= 0) {
            yes = m_answer == 1;
            break;
        }
    }
    if (!yes)
        Q_EMIT askedNoMore(question);
    return yes;
}
