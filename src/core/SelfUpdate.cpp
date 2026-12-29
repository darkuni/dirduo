#include "core/SelfUpdate.h"

#include "core/HostRun.h"
#include "core/Paths.h"
#include "core/Prefs.h"

#include <QDateTime>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>

namespace {

// Both run on the host with: scope, app id, branch, commit of the running copy.

// Says "file" (installed from a file, so there is nowhere to look), "restart"
// (something else updated it while it ran), "new <version>", or "none".
const char *const checkScript = R"(
ref="$2//$3"
now=$(LC_ALL=C flatpak info "$1" --show-commit "$ref") || exit 3
if [ -n "$4" ] && [ "$now" != "$4" ]; then echo restart; exit 0; fi
origin=$(LC_ALL=C flatpak info "$1" --show-origin "$ref") || exit 3
url=$(LC_ALL=C flatpak remotes "$1" --show-disabled --columns=name,url | awk -v o="$origin" '$1 == o { print $2 }')
case "$url" in http://*|https://*) ;; *) echo file; exit 0 ;; esac
flatpak update "$1" --appstream "$origin" >/dev/null 2>&1 # version numbers come from here
list=$(LC_ALL=C flatpak remote-ls "$1" --updates --app --columns=application,version "$origin") || exit 4
printf '%s\n' "$list" | awk -v a="$2" '$1 == a { print "new", $2; found = 1; exit } END { if (!found) print "none" }'
)";

const char *const installScript = R"(
ref="$2//$3"
said=$(LC_ALL=C flatpak update "$1" -y --noninteractive "$ref" 2>&1) || { printf '%s\n' "$said" | tail -n 1; exit 5; }
now=$(LC_ALL=C flatpak info "$1" --show-commit "$ref") || exit 3
if [ "$now" = "$4" ]; then printf '%s\n' "$said" | tail -n 1; exit 5; fi
)";

// Waits for this copy to end, so that the new one does not hand over to it.
const char *const restartScript = R"(
n=0
while [ $n -lt 150 ] && flatpak ps --columns=instance | grep -qx "$4"; do n=$((n + 1)); sleep 0.2; done
exec flatpak run "$1" --branch="$3" "$2"
)";

QSettings settings()
{
    return QSettings(Paths::configFile(QStringLiteral("dirduo.ini")), QSettings::IniFormat);
}

} // namespace

SelfUpdate *SelfUpdate::instance()
{
    static SelfUpdate u;
    return &u;
}

SelfUpdate::SelfUpdate()
{
    readInfo(QStringLiteral("/.flatpak-info"));
    connect(&m_timer, &QTimer::timeout, this, &SelfUpdate::daily);
}

void SelfUpdate::setForTesting(const QString &infoFile, Runner runner)
{
    m_runner = std::move(runner);
    m_state = State::Idle;
    m_version.clear();
    m_note.clear();
    m_waved = false;
    readInfo(infoFile);
    Q_EMIT changed();
}

void SelfUpdate::readInfo(const QString &file)
{
    m_scope.clear();
    const QSettings info(file, QSettings::IniFormat);
    m_id = info.value(QStringLiteral("Application/name")).toString();
    m_branch = info.value(QStringLiteral("Instance/branch"), QStringLiteral("master")).toString();
    m_commit = info.value(QStringLiteral("Instance/app-commit")).toString();
    m_instance = info.value(QStringLiteral("Instance/instance-id")).toString();
    const QString path = info.value(QStringLiteral("Instance/app-path")).toString();
    if (m_id.isEmpty() || path.isEmpty())
        return;
    m_scope = path.startsWith(QLatin1String("/var/lib/flatpak/")) ? QStringLiteral("--system") : QStringLiteral("--user");
}

void SelfUpdate::set(State state, const QString &note)
{
    m_state = state;
    m_note = note;
    Q_EMIT changed();
}

void SelfUpdate::run(const QString &script, Done done)
{
    const QStringList args{QStringLiteral("-c"), script, QStringLiteral("dirduo-update"), m_scope, m_id, m_branch, m_commit};
    const QStringList cmd = HostRun::commandLine(QStringLiteral("sh"), args, QString());
    if (m_runner) {
        m_runner(cmd, std::move(done));
        return;
    }
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this, [p, done](int code, QProcess::ExitStatus how) {
        p->deleteLater();
        done(how == QProcess::NormalExit ? code : -1, QString::fromUtf8(p->readAllStandardOutput()).trimmed());
    });
    connect(p, &QProcess::errorOccurred, this, [p, done](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return; // finished() comes too
        p->deleteLater();
        done(-1, QString());
    });
    p->start(cmd.first(), cmd.mid(1), QIODevice::ReadOnly);
}

void SelfUpdate::start()
{
    if (!possible() || m_timer.isActive())
        return;
    m_timer.start(20 * 60 * 1000);
    QTimer::singleShot(20 * 1000, this, &SelfUpdate::daily); // not while everything else starts
}

void SelfUpdate::daily()
{
    if (!Prefs::instance()->values().lookForUpdates || m_state == State::Restart)
        return;
    const QDateTime last = settings().value(QStringLiteral("Update/last")).toDateTime();
    const qint64 since = last.secsTo(QDateTime::currentDateTime());
    if (!last.isValid() || since < 0 || since > 24 * 3600)
        check(false);
}

void SelfUpdate::check(bool asked)
{
    if (m_state == State::Checking || m_state == State::Installing || m_state == State::Restart)
        return;
    if (!possible()) {
        set(State::Idle, QStringLiteral("This copy was not installed as a Flatpak, so it is updated the way it was installed."));
        return;
    }
    set(State::Checking);
    run(QString::fromLatin1(checkScript), [this, asked](int code, const QString &out) {
        if (code != 0) {
            // A Deck without a network does not need to hear about it every day.
            set(m_version.isEmpty() ? State::Idle : State::Ready,
                !asked       ? QString()
                    : code == 4 ? QStringLiteral("Could not reach the place updates come from. Try again later.")
                                : QStringLiteral("Flatpak did not answer, so there is no telling."));
            return;
        }
        QSettings s = settings();
        s.setValue(QStringLiteral("Update/last"), QDateTime::currentDateTime());
        if (asked)
            s.remove(QStringLiteral("Update/notNow"));
        m_version.clear();
        m_waved = false;
        if (out == QLatin1String("restart")) {
            set(State::Restart);
        } else if (out.startsWith(QLatin1String("new"))) {
            static const QRegularExpression shape(QStringLiteral("^[0-9A-Za-z.+~-]{1,40}\\z"));
            const QString v = out.mid(4).trimmed();
            m_version = shape.match(v).hasMatch() ? v : QStringLiteral("A new version");
            m_waved = s.value(QStringLiteral("Update/notNow")).toString() == m_version;
            set(State::Ready);
        } else if (out == QLatin1String("file")) {
            set(State::Idle, QStringLiteral("This copy was installed from a downloaded file that has no updates. Install it once from "
                                            "https://darkuni.github.io/dirduo and it gets them from then on."));
        } else {
            set(State::Idle, QStringLiteral("You have the newest version."));
        }
    });
}

void SelfUpdate::install()
{
    if (m_state != State::Ready)
        return;
    set(State::Installing);
    run(QString::fromLatin1(installScript), [this](int code, const QString &out) {
        if (code == 0) {
            set(State::Restart);
            return;
        }
        m_waved = false;
        set(State::Ready, out.isEmpty() ? QStringLiteral("The update did not work. Try again later.")
                                        : QStringLiteral("The update did not work. Flatpak says: %1").arg(out.left(300)));
    });
}

void SelfUpdate::notNow()
{
    if (m_state == State::Ready)
        settings().setValue(QStringLiteral("Update/notNow"), m_version);
    m_waved = true;
    Q_EMIT changed();
}

bool SelfUpdate::startAgain(QString *error)
{
    return HostRun::start(QStringLiteral("sh"),
                          {QStringLiteral("-c"), QString::fromLatin1(restartScript), QStringLiteral("dirduo-restart"), m_scope, m_id, m_branch, m_instance},
                          QString(), error);
}
