// Shares a folder the way DirDuo does, and says yes to every device: for
// tests with other programs. shareserver <folder> <settings folder> <port>
#include "core/Paths.h"
#include "core/Sharing.h"

#include <QCoreApplication>

#include <cstdio>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 4)
        return 2;
    Paths::setConfigDirOverride(QString::fromLocal8Bit(argv[2]));
    auto *s = Sharing::instance();
    s->setRootsForTesting({{QStringLiteral("Home"), QString::fromLocal8Bit(argv[1])}});
    s->setPortForTesting(QByteArray(argv[3]).toUShort());
    s->setPairingOpen(true);
    QObject::connect(s, &Sharing::asked, &app, [s](int q, const QString &name, const QString &code) {
        std::printf("CODE %s %s\n", qPrintable(code), qPrintable(name));
        std::fflush(stdout);
        s->answer(q, true);
    });
    QString why;
    if (!s->start(&why)) {
        std::printf("%s\n", qPrintable(why));
        return 1;
    }
    std::printf("READY\n");
    std::fflush(stdout);
    return app.exec();
}
