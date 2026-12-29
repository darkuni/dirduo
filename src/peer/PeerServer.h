#pragma once

#include "peer/PeerFiles.h"

#include <QByteArray>
#include <QMutex>
#include <QSet>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>

class QThread;

// The other half of the protocol in PeerClient: answers paired devices that
// want to see this computer's files, the same way DirDuo for Android does.
// Each connection has a thread; the callbacks are called on those.
namespace Peer {

enum class Access { None, Read, Full };

struct ServerPolicy
{
    std::function<QString()> name;
    std::function<Files::Roots()> roots;
    std::function<QStringList()> hidden;
    // Asked again for every request and every piece of a file, so taking
    // access away works at once. known: whether it is paired at all.
    std::function<Access(const QString &fingerprint, bool *known)> access;
    std::function<bool()> pairingOpen;
    // Shows the code and waits. gone says that the other side hung up.
    std::function<bool(const QString &name, const QString &code, const std::function<bool()> &gone)> confirm;
    std::function<void(const QString &fingerprint, const QString &name)> paired;
    std::function<void()> refused; // after a yes here: the other side said no
};

class Server
{
public:
    explicit Server(ServerPolicy policy);
    ~Server();

    // Port 0: any. False with why when it cannot listen.
    bool start(const QByteArray &identityPem, quint16 port, QString *error);
    void stop();
    quint16 port() const { return m_port; }
    int connections() const { return m_open; }

private:
    void acceptLoop();
    void serve(int fd);

    ServerPolicy m_policy;
    Files m_files;
    QByteArray m_pem;
    int m_listen = -1;
    quint16 m_port = 0;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_open{0};
    std::atomic<bool> m_pairing{false};
    QMutex m_mutex;
    QSet<int> m_fds;
    std::unique_ptr<QThread> m_acceptor;
};

} // namespace Peer
