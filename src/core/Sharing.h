#pragma once

#include "core/Devices.h"
#include "peer/PeerDiscovery.h"
#include "peer/PeerServer.h"

#include <QElapsedTimer>
#include <QMutex>
#include <QObject>
#include <QWaitCondition>

#include <atomic>
#include <memory>

// This computer's files for paired devices: phones with DirDuo for Android,
// DirDuo Drive on Windows, and DirDuo on other Linux computers. Off until
// turned on, and only while DirDuo runs.
class Sharing : public QObject
{
    Q_OBJECT
public:
    static Sharing *instance();

    // Turned on in an earlier run?
    bool wanted() const;
    void startIfWanted();
    bool start(QString *error);
    void stop(); // and stays off
    void shutDown(); // for the end of the program
    bool isOn() const { return m_server != nullptr; }
    // What to type on a device that does not find this computer by itself.
    QString address() const;

    // The Paired Devices window is showing, so new devices may ask.
    void setPairingOpen(bool open);
    void answer(int question, bool yes);

    // The folders devices see, by name.
    static Peer::Files::Roots roots();
    // Never shared: keys, wallets and browser profiles.
    static QStringList hidden();

    void setPortForTesting(quint16 port) { m_wantedPort = port; }
    void setRootsForTesting(const Peer::Files::Roots &roots) { m_testRoots = roots; }

Q_SIGNALS:
    void changed();
    void asked(int question, const QString &name, const QString &code);
    void askedNoMore(int question); // paired, refused, gone or too late
    void paired(const QString &fingerprint);

private:
    Sharing() = default;
    bool confirm(const QString &name, const QString &code, const std::function<bool()> &gone);

    std::unique_ptr<Peer::Server> m_server;
    Peer::Announcer m_announcer;
    int m_lock = -1; // one DirDuo at a time
    void unlock();
    quint16 m_wantedPort = 0;
    Peer::Files::Roots m_testRoots;
    std::atomic<bool> m_pairingOpen{false};
    QMutex m_mutex;
    QWaitCondition m_answered;
    int m_question = 0;
    int m_answer = -1;
    QMutex m_devicesMutex;
    QElapsedTimer m_devicesAge;
    QList<Device> m_devices;
    QMutex m_rootsMutex;
    QElapsedTimer m_rootsAge;
    Peer::Files::Roots m_roots;
};
