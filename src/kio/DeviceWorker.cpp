// The KIO worker behind dirduo://: paired Android devices as folders. KIO
// starts it as a process of its own, a few at a time per device.

#include "peer/PeerClient.h"

#include <KIO/WorkerBase>

#include <QCoreApplication>
#include <QMimeDatabase>
#include <QUrl>

#include <memory>
#include <sys/stat.h>

using KIO::WorkerResult;

class DeviceWorker : public KIO::WorkerBase
{
public:
    DeviceWorker(const QByteArray &pool, const QByteArray &app)
        : KIO::WorkerBase("dirduo", pool, app)
    {
    }

    WorkerResult listDir(const QUrl &url) override
    {
        WorkerResult r = use(url);
        if (!r.success())
            return r;
        QList<Peer::Entry> list;
        if (Peer::Error e = m_client->list(path(url), &list))
            return missingOr(url, e);
        KIO::UDSEntryList out;
        out.reserve(list.size());
        for (const Peer::Entry &e : std::as_const(list))
            out << uds(e, isTop(url));
        totalSize(KIO::filesize_t(out.size()));
        listEntries(out);
        return WorkerResult::pass();
    }

    WorkerResult stat(const QUrl &url) override
    {
        WorkerResult r = use(url);
        if (!r.success())
            return r;
        Peer::Entry e;
        r = find(url, &e);
        if (!r.success())
            return r;
        e.name = isTop(url) ? QStringLiteral(".") : url.fileName();
        statEntry(uds(e, isTop(url) || isStorage(url)));
        return WorkerResult::pass();
    }

    WorkerResult mimetype(const QUrl &url) override
    {
        WorkerResult r = use(url);
        if (!r.success())
            return r;
        Peer::Entry e;
        r = find(url, &e);
        if (!r.success())
            return r;
        mimeType(e.isDir ? QStringLiteral("inode/directory") : QMimeDatabase().mimeTypeForFile(url.fileName(), QMimeDatabase::MatchExtension).name());
        return WorkerResult::pass();
    }

    WorkerResult get(const QUrl &url) override
    {
        WorkerResult r = use(url);
        if (!r.success())
            return r;
        Peer::Entry e;
        r = find(url, &e);
        if (!r.success())
            return r;
        if (e.isDir)
            return WorkerResult::fail(KIO::ERR_IS_DIRECTORY, url.toDisplayString());
        totalSize(KIO::filesize_t(e.size));
        KIO::filesize_t done = 0;
        bool typed = false;
        auto type = [&](const QByteArray &start) {
            typed = true;
            mimeType(QMimeDatabase().mimeTypeForFileNameAndData(url.fileName(), start).name());
        };
        const Peer::Error err = m_client->read(path(url), 0, [&](const QByteArray &piece) {
            if (!typed)
                type(piece.left(4096));
            data(piece);
            done += KIO::filesize_t(piece.size());
            processedSize(done);
            return !wasKilled();
        });
        if (err)
            return fail(err);
        // The phone ends the stream early when a read fails there (a card
        // pulled out, say). Half a file must not pass for a whole one.
        if (done < KIO::filesize_t(e.size) && !wasKilled())
            return WorkerResult::fail(KIO::ERR_CANNOT_READ, url.toDisplayString());
        if (!typed)
            type(QByteArray());
        data(QByteArray());
        return WorkerResult::pass();
    }

    WorkerResult put(const QUrl &url, int, KIO::JobFlags flags) override
    {
        WorkerResult r = use(url);
        if (!r.success())
            return r;
        r = free(url, flags & KIO::Overwrite);
        if (!r.success())
            return r;
        bool gone = false;
        KIO::filesize_t done = 0;
        const Peer::Error err = m_client->write(path(url), [&](bool *ok) {
            QByteArray piece;
            dataReq();
            const int n = readData(piece);
            if (n < 0 || wasKilled()) {
                *ok = false;
                gone = true;
                return QByteArray();
            }
            done += KIO::filesize_t(n);
            processedSize(done);
            return n == 0 ? QByteArray() : piece;
        });
        if (err)
            return fail(err);
        if (gone)
            return WorkerResult::fail(KIO::ERR_CANNOT_WRITE, url.toDisplayString());
        const QDateTime when = QDateTime::fromString(metaData(QStringLiteral("modified")), Qt::ISODate);
        if (when.isValid())
            m_client->setModified(path(url), when); // the date is a nicety, not worth failing over
        return WorkerResult::pass();
    }

    WorkerResult mkdir(const QUrl &url, int) override
    {
        WorkerResult r = use(url);
        if (!r.success())
            return r;
        r = free(url, false);
        return r.success() ? fail(m_client->mkdir(path(url))) : r;
    }

    WorkerResult del(const QUrl &url, bool) override
    {
        const WorkerResult r = use(url);
        return r.success() ? fail(m_client->remove(path(url))) : r;
    }

    WorkerResult rename(const QUrl &src, const QUrl &dest, KIO::JobFlags flags) override
    {
        // Between devices, or between a phone's own memory and its card, KIO
        // copies and then deletes.
        if (src.host() != dest.host() || storage(src) != storage(dest))
            return WorkerResult::fail(KIO::ERR_UNSUPPORTED_ACTION, src.toDisplayString());
        WorkerResult r = use(src);
        if (!r.success())
            return r;
        // Phones ignore case: "readme" to "README" is one and the same file.
        if (path(src).compare(path(dest), Qt::CaseInsensitive) != 0) {
            r = free(dest, flags & KIO::Overwrite);
            if (!r.success())
                return r;
            bool there = false;
            Peer::Entry e;
            if (Peer::Error err = m_client->stat(path(dest), &there, &e))
                return fail(err);
            if (there) { // Overwrite, and it is a file
                if (Peer::Error err = m_client->remove(path(dest)))
                    return fail(err);
            }
        }
        return fail(m_client->rename(path(src), path(dest)));
    }

    WorkerResult setModificationTime(const QUrl &url, const QDateTime &when) override
    {
        const WorkerResult r = use(url);
        return r.success() ? fail(m_client->setModified(path(url), when)) : r;
    }

    WorkerResult fileSystemFreeSpace(const QUrl &url) override
    {
        const WorkerResult r = use(url);
        if (!r.success())
            return r;
        qint64 total = 0;
        qint64 left = 0;
        if (Peer::Error e = m_client->space(path(url), &total, &left))
            return fail(e);
        setMetaData(QStringLiteral("total"), QString::number(total));
        setMetaData(QStringLiteral("available"), QString::number(left));
        return WorkerResult::pass();
    }

private:
    static QString path(const QUrl &url)
    {
        QString p = url.path(QUrl::FullyDecoded);
        while (p.size() > 1 && p.endsWith(QLatin1Char('/')))
            p.chop(1);
        return p.isEmpty() ? QStringLiteral("/") : p;
    }
    static bool isTop(const QUrl &url) { return path(url) == QLatin1String("/"); }
    static bool isStorage(const QUrl &url) { return path(url).lastIndexOf(QLatin1Char('/')) == 0; }
    static QString storage(const QUrl &url) { return path(url).section(QLatin1Char('/'), 1, 1); }

    static KIO::UDSEntry uds(const Peer::Entry &e, bool storage)
    {
        KIO::UDSEntry u;
        u.reserve(6);
        u.fastInsert(KIO::UDSEntry::UDS_NAME, e.name);
        u.fastInsert(KIO::UDSEntry::UDS_FILE_TYPE, e.isDir ? S_IFDIR : S_IFREG);
        u.fastInsert(KIO::UDSEntry::UDS_ACCESS, e.isDir ? 0755 : 0644);
        if (!e.isDir)
            u.fastInsert(KIO::UDSEntry::UDS_SIZE, e.size);
        if (e.modified.isValid())
            u.fastInsert(KIO::UDSEntry::UDS_MODIFICATION_TIME, e.modified.toSecsSinceEpoch());
        if (e.isDir)
            u.fastInsert(KIO::UDSEntry::UDS_MIME_TYPE, QStringLiteral("inode/directory"));
        if (storage)
            u.fastInsert(KIO::UDSEntry::UDS_ICON_NAME, QStringLiteral("drive-harddisk"));
        return u;
    }

    // Gets the client for the device in the address ready.
    WorkerResult use(const QUrl &url)
    {
        const Device d = Devices::instance()->byHost(url.host());
        if (d.fingerprint.isEmpty()) {
            m_client.reset();
            return WorkerResult::fail(KIO::ERR_WORKER_DEFINED,
                                      QStringLiteral("No paired device is called \"%1\". Pair one with Go > Network and Servers > Android Devices...")
                                          .arg(url.host()));
        }
        if (!m_client || m_client->device().fingerprint != d.fingerprint)
            m_client = std::make_unique<Peer::Client>(d);
        return WorkerResult::pass();
    }

    WorkerResult find(const QUrl &url, Peer::Entry *out)
    {
        bool there = false;
        if (Peer::Error e = m_client->stat(path(url), &there, out))
            return fail(e);
        return there ? WorkerResult::pass() : WorkerResult::fail(KIO::ERR_DOES_NOT_EXIST, url.toDisplayString());
    }

    // The name must be free, or a file that may be replaced.
    WorkerResult free(const QUrl &url, bool overwrite)
    {
        bool there = false;
        Peer::Entry e;
        if (Peer::Error err = m_client->stat(path(url), &there, &e))
            return fail(err);
        if (there && e.isDir)
            return WorkerResult::fail(KIO::ERR_DIR_ALREADY_EXIST, url.toDisplayString());
        if (there && !overwrite)
            return WorkerResult::fail(KIO::ERR_FILE_ALREADY_EXIST, url.toDisplayString());
        return WorkerResult::pass();
    }

    WorkerResult missingOr(const QUrl &url, const Peer::Error &e)
    {
        if (e.problem == Peer::Problem::Refused) {
            Peer::Entry entry;
            bool there = true;
            if (!m_client->stat(path(url), &there, &entry) && !there)
                return WorkerResult::fail(KIO::ERR_DOES_NOT_EXIST, url.toDisplayString());
        }
        return fail(e);
    }

    WorkerResult fail(const Peer::Error &e)
    {
        switch (e.problem) {
        case Peer::Problem::None:
            return WorkerResult::pass();
        case Peer::Problem::Broken:
            // DirDuo offers Retry for this one.
            return WorkerResult::fail(KIO::ERR_CONNECTION_BROKEN, m_client->device().name);
        default:
            return WorkerResult::fail(KIO::ERR_WORKER_DEFINED, e.text);
        }
    }

    std::unique_ptr<Peer::Client> m_client;
};

class DeviceWorkerPlugin : public QObject
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.kde.kio.worker.dirduo" FILE "dirduo.json")
};

extern "C" Q_DECL_EXPORT int kdemain(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("kio_dirduo"));
    if (argc != 4)
        return -1;
    DeviceWorker worker(argv[2], argv[3]);
    worker.dispatchLoop();
    return 0;
}

#include "DeviceWorker.moc"
