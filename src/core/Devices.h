#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

class QUrl;

// Phones, tablets and computers paired with this one. Each one is a
// place of its own: dirduo://<host>/Internal storage/... The host is a short
// form of its name; what really identifies a device is the fingerprint of its
// certificate, checked on every connection.
//
// Kept in devices.json, next to this computer's own key (device-key.pem).
// The KIO worker that does the talking is a separate process and reads and
// updates the same file.
struct Device
{
    QString host;        // pixel-7: the address bar's word for it, unique here
    QString name;        // Pixel 7
    QString fingerprint; // SHA-256 of its certificate, 64 hex digits
    QString address;     // where it was last seen, 192.168.1.20:8687
    QString access;      // to this computer's files: "full", "read", "none"; empty: never said
    bool computer = false; // runs DirDuo for Linux
    bool operator==(const Device &o) const = default;
    QString url() const;
};

class Devices : public QObject
{
    Q_OBJECT
public:
    static Devices *instance();
    static QString scheme() { return QStringLiteral("dirduo"); }
    static bool isDeviceUrl(const QString &location);
    static bool isFingerprint(const QString &s);

    QList<Device> items() const;
    // Null fingerprint when there is none.
    Device byHost(const QString &host) const;
    Device byFingerprint(const QString &fingerprint) const;
    Device byName(const QString &name) const; // name or host, any case
    // The name to show for a dirduo:// address: the device's own, or the host.
    static QString nameFor(const QUrl &url);

    // After pairing. A device paired before keeps its host, so links to it
    // still work. Returns what was saved, with a null fingerprint on failure.
    // An empty address keeps the one known. access: what it may do here from
    // now on; empty leaves that as it was (nothing, for a new one).
    Device add(const QString &fingerprint, const QString &name, const QString &address, QString *error = nullptr, const QString &access = QString());
    bool remove(const QString &fingerprint);
    void setAddress(const QString &fingerprint, const QString &address);
    void setComputer(const QString &fingerprint, bool computer);
    void setAccess(const QString &fingerprint, const QString &access);

    // This computer's certificate and key in PEM, made on first use.
    // Empty with an error when it cannot be made or saved.
    static QByteArray identityPem(QString *error = nullptr);
    // The name the other device shows for this computer.
    static QString ownName();

    QString file() const;

Q_SIGNALS:
    void changed();

private:
    Devices() = default;
    bool change(const QString &fingerprint, const std::function<void(Device &)> &how);
    bool save(const QList<Device> &items, QString *error = nullptr);
};
