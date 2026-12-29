#pragma once

#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <utility>

// Turns a path sent by a paired device into a file here, and refuses what is
// not shared. What a phone does not have and a Linux computer does:
//
// - Links. They may be followed as long as they end up in a shared place.
//   Deleting never goes through one: a device that deletes a folder deletes
//   what is in it first, and ~/.steam/root is a link to the whole library.
// - Keys. Some folders stay out even with full access (hidden, below).
// - Pipes and sockets. They are listed, but not opened: that would hang.
namespace Peer {

struct Refusal
{
    QString text;
};

class Files
{
public:
    using Roots = QList<std::pair<QString, QString>>; // name, folder
    Files(std::function<Roots()> roots, std::function<QStringList()> hidden)
        : m_roots(std::move(roots))
        , m_hidden(std::move(hidden))
    {
    }

    enum class For {
        Reading,  // links are followed
        Writing,  // same, and what comes back is where to write
        Changing, // rename: the entry itself, not where it points
        Deleting, // the entry itself, and no link on the way to it
    };
    // The file for "/Home/a/b". Throws Refusal. Empty for "/", which only
    // Reading may have; a root itself only Reading may have, too.
    QString resolve(const QString &path, For what) const;
    // What a device sees in a folder ("" is the top).
    QList<std::pair<QString, QFileInfo>> list(const QString &folder) const;

private:
    bool isHidden(const QString &real) const;
    bool holdsHidden(const QString &real) const;

    std::function<Roots()> m_roots;
    std::function<QStringList()> m_hidden;
};

} // namespace Peer
