#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

// New versions of DirDuo itself. As a Flatpak it has a channel it came from
// (a signed repository on GitHub Pages); this asks Flatpak, outside the
// sandbox, whether there is something newer there, and has Flatpak install it
// when the user says so. Flatpak checks the signature. Discover sees the same
// updates; this is for people who don't open it.
class SelfUpdate : public QObject
{
    Q_OBJECT
public:
    enum class State {
        Idle,       // nothing to say; note() may hold the last answer
        Checking,
        Ready,      // version() can be installed
        Installing,
        Restart,    // installed, the running copy is the old one
    };
    Q_ENUM(State)

    static SelfUpdate *instance();

    // Whether this copy is a Flatpak that Flatpak can update.
    bool possible() const { return !m_scope.isEmpty(); }
    State state() const { return m_state; }
    QString version() const { return m_version; }
    QString note() const { return m_note; }
    bool waved() const { return m_waved; }

    // Looks once a day from now on, unless Preferences say no.
    void start();
    void check(bool asked);
    void install();
    void notNow();
    // Starts DirDuo again once this copy has ended. The caller quits.
    bool startAgain(QString *error);

    // Tests: another /.flatpak-info, and what runs instead of commands on the host.
    using Done = std::function<void(int exitCode, const QString &output)>;
    using Runner = std::function<void(const QStringList &command, Done done)>;
    void setForTesting(const QString &infoFile, Runner runner);

Q_SIGNALS:
    void changed();

private:
    SelfUpdate();
    void readInfo(const QString &file);
    void run(const QString &script, Done done);
    void set(State state, const QString &note = QString());
    void daily();

    State m_state = State::Idle;
    QString m_scope; // --user or --system; empty when this is no Flatpak
    QString m_id;
    QString m_branch;
    QString m_commit; // of the running copy
    QString m_instance;
    QString m_version;
    QString m_note;
    bool m_waved = false;
    Runner m_runner;
    QTimer m_timer;
};
