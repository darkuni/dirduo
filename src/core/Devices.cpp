#include "core/Devices.h"

#include "core/Paths.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSysInfo>
#include <QUrl>

#ifdef DIRDUO_HAVE_OPENSSL
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include <memory>
#endif

namespace {

QString lockFile()
{
    return Paths::configFile(QStringLiteral("devices.lock"));
}

// pixel-7 from "Pixel 7": what may stand in an address.
QString hostFrom(const QString &name)
{
    QString s;
    for (const QChar c : name.normalized(QString::NormalizationForm_KD).toLower()) {
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('0') && c <= QLatin1Char('9')))
            s += c;
        else if (!c.isMark() && c != QLatin1Char('\'') && c.unicode() != 0x2019 && !s.isEmpty() && !s.endsWith(QLatin1Char('-')))
            s += QLatin1Char('-');
    }
    s.truncate(40);
    while (s.endsWith(QLatin1Char('-')))
        s.chop(1);
    // All digits would read as an IP address.
    static const QRegularExpression digits(QStringLiteral("^[0-9]*$"));
    if (digits.match(s).hasMatch())
        s = s.isEmpty() ? QStringLiteral("device") : QStringLiteral("device-") + s;
    return s;
}

#ifdef DIRDUO_HAVE_OPENSSL
QByteArray makeIdentity()
{
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(EVP_EC_gen("P-256"), EVP_PKEY_free);
    std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
    std::unique_ptr<BIO, decltype(&BIO_free)> out(BIO_new(BIO_s_mem()), BIO_free);
    if (!key || !cert || !out)
        return {};
    quint32 serial = 0;
    if (RAND_bytes(reinterpret_cast<unsigned char *>(&serial), sizeof serial) != 1)
        return {};
    X509_NAME *name = X509_get_subject_name(cert.get());
    const bool ok = X509_set_version(cert.get(), 2) == 1 && ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), long(serial >> 1) + 1) == 1
        && ASN1_TIME_set_string(X509_getm_notBefore(cert.get()), "700101000000Z") == 1
        && ASN1_TIME_set_string(X509_getm_notAfter(cert.get()), "21000101000000Z") == 1
        && X509_set_pubkey(cert.get(), key.get()) == 1
        && X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("DirDuo"), -1, -1, 0) == 1
        && X509_set_issuer_name(cert.get(), name) == 1 && X509_sign(cert.get(), key.get(), EVP_sha256()) > 0
        && PEM_write_bio_X509(out.get(), cert.get()) == 1
        && PEM_write_bio_PrivateKey(out.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) == 1;
    if (!ok)
        return {};
    char *data = nullptr;
    const long n = BIO_get_mem_data(out.get(), &data);
    return QByteArray(data, n);
}
#endif

} // namespace

QString Device::url() const
{
    return QStringLiteral("dirduo://") + host + QLatin1Char('/');
}

Devices *Devices::instance()
{
    static Devices d;
    return &d;
}

bool Devices::isDeviceUrl(const QString &location)
{
    return location.startsWith(QLatin1String("dirduo:"), Qt::CaseInsensitive);
}

bool Devices::isFingerprint(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}\\z"));
    return re.match(s).hasMatch();
}

QString Devices::file() const
{
    return Paths::configFile(QStringLiteral("devices.json"));
}

QList<Device> Devices::items() const
{
    QList<Device> out;
    QFile f(file());
    if (!f.open(QIODevice::ReadOnly))
        return out;
    const QJsonArray arr = QJsonDocument::fromJson(f.readAll()).array();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        Device d{o.value(QStringLiteral("host")).toString(), o.value(QStringLiteral("name")).toString(),
                 o.value(QStringLiteral("fingerprint")).toString(), o.value(QStringLiteral("address")).toString(),
                 o.value(QStringLiteral("access")).toString(), o.value(QStringLiteral("computer")).toBool()};
        if (!d.host.isEmpty() && isFingerprint(d.fingerprint))
            out << d;
    }
    return out;
}

bool Devices::save(const QList<Device> &items, QString *error)
{
    QJsonArray arr;
    for (const Device &d : items)
        arr.append(QJsonObject{{QStringLiteral("host"), d.host},
                               {QStringLiteral("name"), d.name},
                               {QStringLiteral("fingerprint"), d.fingerprint},
                               {QStringLiteral("address"), d.address},
                               {QStringLiteral("access"), d.access},
                               {QStringLiteral("computer"), d.computer}});
    QSaveFile f(file());
    if (f.open(QIODevice::WriteOnly)) {
        f.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        f.write(QJsonDocument(arr).toJson());
        if (f.commit())
            return true;
    }
    if (error)
        *error = QStringLiteral("Could not save the paired devices: %1").arg(f.errorString());
    return false;
}

Device Devices::byHost(const QString &host) const
{
    for (const Device &d : items()) {
        if (d.host.compare(host, Qt::CaseInsensitive) == 0)
            return d;
    }
    return {};
}

Device Devices::byFingerprint(const QString &fingerprint) const
{
    for (const Device &d : items()) {
        if (d.fingerprint == fingerprint)
            return d;
    }
    return {};
}

Device Devices::byName(const QString &name) const
{
    for (const Device &d : items()) {
        if (d.name.compare(name, Qt::CaseInsensitive) == 0)
            return d;
    }
    return byHost(name);
}

QString Devices::nameFor(const QUrl &url)
{
    const Device d = instance()->byHost(url.host());
    return d.name.isEmpty() ? url.host() : d.name;
}

Device Devices::add(const QString &fingerprint, const QString &name, const QString &address, QString *error, const QString &access)
{
    if (!isFingerprint(fingerprint)) {
        if (error)
            *error = QStringLiteral("That is not a device's fingerprint.");
        return {};
    }
    Device d{hostFrom(name), name, fingerprint, address, access};
    {
        QLockFile lock(lockFile());
        lock.tryLock(3000);
        QList<Device> list = items();
        bool known = false;
        for (Device &e : list) {
            if (e.fingerprint == fingerprint) {
                d.host = e.host;
                d.computer = e.computer;
                if (address.isEmpty())
                    d.address = e.address;
                if (access.isEmpty())
                    d.access = e.access;
                e = d;
                known = true;
            }
        }
        if (!known) {
            const QString base = d.host;
            auto taken = [&list](const QString &h) {
                return std::any_of(list.cbegin(), list.cend(), [&h](const Device &e) { return e.host == h; });
            };
            for (int n = 2; taken(d.host); ++n)
                d.host = base + QLatin1Char('-') + QString::number(n);
            list << d;
        }
        if (!save(list, error))
            return {};
    }
    Q_EMIT changed();
    return d;
}

bool Devices::remove(const QString &fingerprint)
{
    {
        QLockFile lock(lockFile());
        lock.tryLock(3000);
        QList<Device> list = items();
        if (list.removeIf([&](const Device &d) { return d.fingerprint == fingerprint; }) == 0 || !save(list))
            return false;
    }
    Q_EMIT changed();
    return true;
}

bool Devices::change(const QString &fingerprint, const std::function<void(Device &)> &how)
{
    QLockFile lock(lockFile());
    lock.tryLock(3000);
    QList<Device> list = items();
    for (Device &d : list) {
        if (d.fingerprint != fingerprint)
            continue;
        const Device was = d;
        how(d);
        return !(d == was) && save(list);
    }
    return false;
}

void Devices::setAddress(const QString &fingerprint, const QString &address)
{
    bool first = false;
    const bool did = change(fingerprint, [&](Device &d) {
        first = d.address.isEmpty();
        d.address = address;
    });
    if (did && first)
        Q_EMIT changed(); // it has files to open now
}

void Devices::setComputer(const QString &fingerprint, bool computer)
{
    change(fingerprint, [&](Device &d) { d.computer = computer; });
}

void Devices::setAccess(const QString &fingerprint, const QString &access)
{
    if (change(fingerprint, [&](Device &d) { d.access = access; }))
        Q_EMIT changed();
}

QByteArray Devices::identityPem(QString *error)
{
    const QString path = Paths::configFile(QStringLiteral("device-key.pem"));
    auto read = [&path]() {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    QByteArray pem = read();
    if (!pem.isEmpty())
        return pem;
    // A key that is there but cannot be read must not be replaced: every
    // paired phone knows this computer by it.
    if (QFile::exists(path) && QFileInfo(path).size() > 0) {
        if (error)
            *error = QStringLiteral("Could not read this computer's key: %1").arg(path);
        return {};
    }
#ifdef DIRDUO_HAVE_OPENSSL
    QLockFile lock(lockFile());
    lock.tryLock(3000);
    pem = read(); // someone else may have made it just now
    if (!pem.isEmpty())
        return pem;
    pem = makeIdentity();
    QSaveFile f(path);
    if (!pem.isEmpty() && f.open(QIODevice::WriteOnly)) {
        f.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        f.write(pem);
        if (f.commit())
            return pem;
    }
    if (error)
        *error = QStringLiteral("Could not make a key for this computer: %1").arg(f.errorString());
#else
    if (error)
        *error = QStringLiteral("This build of DirDuo was made without OpenSSL and cannot pair devices.");
#endif
    return {};
}

QString Devices::ownName()
{
    const QString host = QSysInfo::machineHostName().section(QLatin1Char('.'), 0, 0);
    if (host == QLatin1String("steamdeck"))
        return QStringLiteral("Steam Deck");
    if (host.isEmpty() || host == QLatin1String("localhost"))
        return QStringLiteral("DirDuo on Linux");
    return host;
}
