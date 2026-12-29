#include "peer/PeerFiles.h"

#include <QDir>

namespace Peer {

namespace {

bool inside(const QString &path, const QString &folder)
{
    return path == folder || path.startsWith(folder.endsWith(QLatin1Char('/')) ? folder : folder + QLatin1Char('/'));
}

bool there(const QFileInfo &f)
{
    return f.exists() || f.isSymLink();
}

} // namespace

bool Files::isHidden(const QString &real) const
{
    for (const QString &h : m_hidden()) {
        if (inside(real, h))
            return true;
    }
    return false;
}

bool Files::holdsHidden(const QString &real) const
{
    for (const QString &h : m_hidden()) {
        if (inside(h, real) && QFileInfo::exists(h))
            return true;
    }
    return false;
}

QString Files::resolve(const QString &path, For what) const
{
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    const bool entry = what != For::Reading;
    if (parts.size() < (entry ? 2 : 0))
        throw Refusal{QStringLiteral("Can't change this folder")};
    if (parts.isEmpty())
        return {};
    for (const QString &p : parts) {
        if (p == QLatin1String(".") || p == QLatin1String("..") || p.contains(QChar(0)))
            throw Refusal{QStringLiteral("Bad path")};
    }
    const Roots roots = m_roots();
    QString root;
    QStringList shared;
    for (const auto &r : roots) {
        const QString real = QFileInfo(r.second).canonicalFilePath();
        if (real.isEmpty())
            continue;
        shared << real;
        if (r.first == parts.first())
            root = real;
    }
    if (root.isEmpty())
        throw Refusal{QStringLiteral("No such storage")};
    auto check = [&](const QString &real) {
        if (!std::any_of(shared.cbegin(), shared.cend(), [&real](const QString &s) { return inside(real, s); }))
            throw Refusal{QStringLiteral("That is a link to something that isn't shared")};
        if (isHidden(real))
            throw Refusal{QStringLiteral("This isn't shared")};
    };
    if (parts.size() == 1)
        return root;

    const QString parentAsked = root + QLatin1Char('/') + parts.mid(1, parts.size() - 2).join(QLatin1Char('/'));
    const QString parent = QFileInfo(parentAsked).canonicalFilePath();
    if (parent.isEmpty())
        throw Refusal{QStringLiteral("%1 isn't there").arg(path)};
    check(parent);
    const QString asked = (parent == QLatin1String("/") ? parent : parent + QLatin1Char('/')) + parts.last();
    check(asked);
    const QFileInfo info(asked);
    if (what == For::Deleting && parent != QDir::cleanPath(parentAsked))
        throw Refusal{QStringLiteral("%1 is reached through a link. Delete it in its real place, or only the link on the computer itself").arg(path)};
    if (what == For::Changing || what == For::Deleting) {
        if (!info.isSymLink() && holdsHidden(asked))
            throw Refusal{QStringLiteral("There are things in %1 that aren't shared, so it stays").arg(path)};
        return asked;
    }
    if (!info.exists())
        return asked; // new, gone, or a link to nowhere
    const QString real = info.canonicalFilePath();
    check(real);
    return real;
}

QList<std::pair<QString, QFileInfo>> Files::list(const QString &folder) const
{
    QList<std::pair<QString, QFileInfo>> out;
    if (folder.isEmpty()) {
        const Roots roots = m_roots();
        for (const auto &r : roots) {
            if (QFileInfo(r.second).isDir())
                out.append({r.first, QFileInfo(r.second)});
        }
        return out;
    }
    const QDir dir(folder);
    if (!QFileInfo(folder).isDir() || !dir.isReadable())
        throw Refusal{QStringLiteral("Can't open this folder")};
    const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::NoSort);
    for (const QFileInfo &e : entries) {
        if (there(e) && !isHidden(e.filePath()))
            out.append({e.fileName(), e});
    }
    return out;
}

} // namespace Peer
