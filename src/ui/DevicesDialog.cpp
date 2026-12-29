#include "ui/DevicesDialog.h"

#include "core/Sharing.h"
#include "peer/PeerClient.h"

#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMutex>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QWaitCondition>
#include <QtConcurrent>

namespace {
constexpr int FingerprintRole = Qt::UserRole;
constexpr int PairedRole = Qt::UserRole + 1;
constexpr int AddressRole = Qt::UserRole + 2;
constexpr int NameRole = Qt::UserRole + 3;
} // namespace

// What the window and the pairing thread share: the answer to the question.
struct DevicesDialog::Pairing
{
    QMutex mutex;
    QWaitCondition changed;
    int answer = -1; // 0 no, 1 yes

    void say(int a)
    {
        QMutexLocker lock(&mutex);
        if (answer < 0)
            answer = a;
        changed.wakeAll();
    }
};

DevicesDialog::DevicesDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Paired Devices"));
    m_pages = new QStackedWidget(this);
    auto *outer = new QVBoxLayout(this);
    outer->addWidget(m_pages);

    // The list.
    auto *first = new QWidget(m_pages);
    auto *layout = new QVBoxLayout(first);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *intro = new QLabel(QStringLiteral("On the other device, open DirDuo's list of devices and leave it showing: <b>Devices</b> on a phone or tablet, "
                                            "this same window on a computer. It appears here when both are on the same network."),
                             first);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto *row = new QHBoxLayout;
    m_list = new QListWidget(first);
    const int icon = fontMetrics().height() * 2;
    m_list->setIconSize(QSize(icon, icon));
    m_list->setSpacing(2);
    row->addWidget(m_list, 1);
    auto *side = new QVBoxLayout;
    m_main = new QPushButton(QStringLiteral("&Open"), first);
    m_main->setDefault(true);
    m_forget = new QPushButton(QStringLiteral("&Forget..."), first);
    m_address = new QPushButton(QStringLiteral("Type an &Address..."), first);
    m_address->setToolTip(QStringLiteral("For a device that does not show up. Its address is in its Wi-Fi settings, under the network's details."));
    auto *close = new QPushButton(QStringLiteral("Close"), first);
    close->setAutoDefault(false);
    for (QPushButton *b : {m_main, m_forget, m_address})
        side->addWidget(b);
    side->addStretch(1);
    side->addWidget(close);
    row->addLayout(side);
    layout->addLayout(row, 1);
    m_status = new QLabel(first);
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    layout->addWidget(m_status);

    auto *share = new QGroupBox(QStringLiteral("This computer"), first);
    auto *sl = new QVBoxLayout(share);
    m_share = new QCheckBox(QStringLiteral("&Share this computer's files with paired devices"), share);
    m_shareText = new QLabel(share);
    m_shareText->setWordWrap(true);
    m_shareText->setTextFormat(Qt::PlainText);
    auto *ar = new QHBoxLayout;
    m_accessLabel = new QLabel(share);
    m_accessLabel->setTextFormat(Qt::PlainText);
    m_access = new QComboBox(share);
    m_access->addItem(QStringLiteral("Nothing"), QStringLiteral("none"));
    m_access->addItem(QStringLiteral("Reading only"), QStringLiteral("read"));
    m_access->addItem(QStringLiteral("Everything"), QStringLiteral("full"));
    m_accessLabel->setBuddy(m_access);
    ar->addWidget(m_accessLabel);
    ar->addWidget(m_access);
    ar->addStretch(1);
    sl->addWidget(m_share);
    sl->addWidget(m_shareText);
    sl->addLayout(ar);
    layout->addWidget(share);
    m_pages->addWidget(first);

    // The question.
    auto *second = new QWidget(m_pages);
    auto *ask = new QVBoxLayout(second);
    ask->setContentsMargins(0, 0, 0, 0);
    m_question = new QLabel(second);
    m_question->setWordWrap(true);
    m_question->setAlignment(Qt::AlignHCenter);
    m_question->setTextFormat(Qt::PlainText);
    m_code = new QLabel(second);
    m_code->setAlignment(Qt::AlignCenter);
    QFont big = font();
    big.setPointSizeF(big.pointSizeF() * 3.6);
    big.setBold(true);
    big.setLetterSpacing(QFont::AbsoluteSpacing, 3);
    m_code->setFont(big);
    m_waiting = new QLabel(second);
    m_waiting->setWordWrap(true);
    m_waiting->setAlignment(Qt::AlignHCenter);
    m_waiting->setTextFormat(Qt::PlainText);
    ask->addStretch(1);
    ask->addWidget(m_question);
    ask->addWidget(m_code);
    ask->addWidget(m_waiting);
    ask->addStretch(1);
    auto *buttons = new QHBoxLayout;
    m_no = new QPushButton(QStringLiteral("&No, Cancel"), second);
    m_no->setAutoDefault(false);
    m_yes = new QPushButton(QStringLiteral("&Yes, They Match"), second);
    m_yes->setAutoDefault(false);
    buttons->addStretch(1);
    buttons->addWidget(m_no);
    buttons->addWidget(m_yes);
    buttons->addStretch(1);
    ask->addLayout(buttons);
    m_pages->addWidget(second);

    connect(m_list, &QListWidget::currentItemChanged, this, &DevicesDialog::updateButtons);
    connect(m_list, &QListWidget::itemDoubleClicked, this, &DevicesDialog::openCurrent);
    connect(m_main, &QPushButton::clicked, this, &DevicesDialog::openCurrent);
    connect(m_forget, &QPushButton::clicked, this, &DevicesDialog::forgetCurrent);
    connect(m_address, &QPushButton::clicked, this, &DevicesDialog::typeAddress);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_yes, &QPushButton::clicked, this, [this]() { answer(true); });
    connect(m_no, &QPushButton::clicked, this, [this]() { answer(false); });
    connect(Devices::instance(), &Devices::changed, this, [this]() {
        rebuild();
        refreshSharing();
    });
    connect(&m_search, &QFutureWatcherBase::finished, this, [this]() {
        if (!m_searching)
            return;
        m_searchedOnce = true;
        m_found = m_search.result();
        for (const Peer::Found &f : std::as_const(m_found)) {
            const Device d = Devices::instance()->byFingerprint(f.fingerprint);
            if (d.fingerprint.isEmpty())
                continue;
            if (d.address != f.address)
                Devices::instance()->setAddress(f.fingerprint, f.address);
            if (d.computer != f.computer)
                Devices::instance()->setComputer(f.fingerprint, f.computer);
        }
        if (!m_pairing) {
            m_status->clear();
            rebuild();
        }
        QTimer::singleShot(1500, this, &DevicesDialog::search);
    });
    connect(m_share, &QCheckBox::clicked, this, &DevicesDialog::shareToggled);
    connect(m_access, &QComboBox::activated, this, [this](int i) {
        if (const QListWidgetItem *it = m_list->currentItem())
            Devices::instance()->setAccess(it->data(FingerprintRole).toString(), m_access->itemData(i).toString());
    });
    Sharing *sharing = Sharing::instance();
    connect(sharing, &Sharing::changed, this, &DevicesDialog::refreshSharing);
    connect(sharing, &Sharing::asked, this, &DevicesDialog::incoming);
    connect(sharing, &Sharing::askedNoMore, this, &DevicesDialog::incomingOver);
    connect(sharing, &Sharing::paired, this, [this](const QString &fp) {
        const QString name = Devices::instance()->byFingerprint(fp).name;
        m_incoming = 0;
        m_pages->setCurrentIndex(0);
        m_status->setText(QStringLiteral("Paired with %1. It can open this computer now.").arg(name));
        rebuild();
        select(fp);
    });
    sharing->setPairingOpen(true);
    rebuild();
    refreshSharing();
    resize(fontMetrics().averageCharWidth() * 82, fontMetrics().height() * 27);
    QTimer::singleShot(0, this, &DevicesDialog::search);
}

DevicesDialog::~DevicesDialog()
{
    Sharing::instance()->setPairingOpen(false);
    if (m_pairing)
        m_pairing->say(0);
}

bool DevicesDialog::showsCode() const
{
    return m_pages->currentIndex() == 1;
}

void DevicesDialog::setFoundForTesting(const QList<Peer::Found> &found)
{
    m_searching = false;
    m_searchedOnce = true;
    m_found = found;
    m_status->clear();
    rebuild();
}

void DevicesDialog::search()
{
    if (m_searching && !m_search.isRunning())
        m_search.setFuture(QtConcurrent::run([]() { return Peer::discover(3000); }));
}

void DevicesDialog::rebuild()
{
    const QListWidgetItem *was = m_list->currentItem();
    const QString current = was ? was->data(FingerprintRole).toString() : QString();
    m_list->clear();
    auto add = [&](const QString &fp, const QString &name, const QString &line, const QString &address, bool paired, bool computer) {
        auto *it = new QListWidgetItem(computer ? QIcon::fromTheme(QStringLiteral("computer")) : QIcon::fromTheme(QStringLiteral("smartphone"), QIcon::fromTheme(QStringLiteral("phone"))),
                                       name + QLatin1Char('\n') + line, m_list);
        it->setData(FingerprintRole, fp);
        it->setData(PairedRole, paired);
        it->setData(AddressRole, address);
        it->setData(NameRole, name);
        if (fp == current)
            m_list->setCurrentItem(it);
    };
    const QList<Device> known = Devices::instance()->items();
    for (const Device &d : known) {
        bool here = false;
        for (const Peer::Found &f : std::as_const(m_found))
            here = here || f.fingerprint == d.fingerprint;
        add(d.fingerprint, d.name,
            here                    ? QStringLiteral("Paired. On this network now.")
                : d.address.isEmpty() ? QStringLiteral("Paired. It has not shared files of its own so far.")
                : m_searchedOnce ? QStringLiteral("Paired. Not seen on this network right now.")
                                 : QStringLiteral("Paired."),
            d.address, true, d.computer);
    }
    for (const Peer::Found &f : std::as_const(m_found)) {
        const bool paired = std::any_of(known.cbegin(), known.cend(), [&f](const Device &d) { return d.fingerprint == f.fingerprint; });
        if (!paired)
            add(f.fingerprint, f.name, QStringLiteral("Not paired yet. %1").arg(f.address), f.address, false, f.computer);
    }
    if (!m_list->currentItem() && m_list->count() > 0)
        m_list->setCurrentRow(0);
    if (!m_pairing && m_status->text().isEmpty()) {
        if (!m_searchedOnce)
            m_status->setText(QStringLiteral("Looking for devices..."));
        else if (m_list->count() == 0)
            m_status->setText(QStringLiteral("Nothing found yet. Still looking. Some guest networks keep devices apart; then neither side can see the other."));
    }
    updateButtons();
}

void DevicesDialog::updateButtons()
{
    const QListWidgetItem *it = m_list->currentItem();
    const bool paired = it && it->data(PairedRole).toBool();
    m_main->setText(it && !paired ? QStringLiteral("&Pair...") : QStringLiteral("&Open"));
    m_main->setEnabled(it && !m_pairing && !(paired && it->data(AddressRole).toString().isEmpty()));
    m_forget->setEnabled(paired && !m_pairing);
    m_address->setEnabled(!m_pairing);
    // What the selected one may do here.
    const bool on = Sharing::instance()->isOn();
    m_accessLabel->setVisible(paired && on);
    m_access->setVisible(paired && on);
    if (paired) {
        m_accessLabel->setText(QStringLiteral("%1 &may open here:").arg(it->data(NameRole).toString().replace(QLatin1Char('&'), QLatin1String("&&"))));
        m_access->setCurrentIndex(qMax(0, m_access->findData(Devices::instance()->byFingerprint(it->data(FingerprintRole).toString()).access)));
    }
}

void DevicesDialog::shareToggled(bool on)
{
    if (!on) {
        Sharing::instance()->stop();
        return;
    }
    QString why;
    if (!Sharing::instance()->start(&why)) {
        m_share->setChecked(false);
        m_status->setText(why);
    }
}

void DevicesDialog::refreshSharing()
{
    const Sharing *s = Sharing::instance();
    m_share->setChecked(s->isOn());
    if (!s->isOn()) {
        m_shareText->setText(QStringLiteral("Off. Nobody can open this computer."));
    } else {
        const QString address = s->address();
        QString text = QStringLiteral("On while DirDuo is open, as \"%1\"").arg(Devices::ownName());
        if (!address.isEmpty())
            text += QStringLiteral(" at %1").arg(address);
        text += QStringLiteral(". Your home folder and drives are shared, except SSH and GPG keys, wallets and web browser profiles.");
        const QList<Device> all = Devices::instance()->items();
        if (std::any_of(all.cbegin(), all.cend(), [](const Device &d) { return d.access.isEmpty(); }))
            text += QStringLiteral(" Devices you paired before this was on may open nothing until you choose below.");
        m_shareText->setText(text);
    }
    updateButtons();
}

void DevicesDialog::incoming(int question, const QString &name, const QString &code)
{
    if (m_pairing) { // one question at a time
        Sharing::instance()->answer(question, false);
        return;
    }
    m_incoming = question;
    showCode(name, code);
    m_waiting->setText(QStringLiteral("Say yes on both. That device can then open and change this computer's files. You can cut that back to reading, or end it, in this window at any time."));
}

void DevicesDialog::incomingOver(int question)
{
    if (question != m_incoming)
        return;
    m_incoming = 0;
    m_pages->setCurrentIndex(0);
    m_status->setText(QStringLiteral("Not paired: one side said no, or the time ran out."));
}

void DevicesDialog::select(const QString &fingerprint)
{
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(FingerprintRole).toString() == fingerprint)
            m_list->setCurrentRow(i);
    }
}

void DevicesDialog::openCurrent()
{
    const QListWidgetItem *it = m_list->currentItem();
    if (!it || m_pairing)
        return;
    if (it->data(PairedRole).toBool() && it->data(AddressRole).toString().isEmpty())
        return;
    if (!it->data(PairedRole).toBool()) {
        pairWith(it->data(AddressRole).toString(), it->data(NameRole).toString());
        return;
    }
    const QString url = Devices::instance()->byFingerprint(it->data(FingerprintRole).toString()).url();
    Q_EMIT openRequested(url);
    accept();
}

void DevicesDialog::typeAddress()
{
    bool ok = false;
    const QString typed = QInputDialog::getText(this, QStringLiteral("Type an Address"),
                                                QStringLiteral("The device's address, like 192.168.1.20 (in its Wi-Fi settings, under the network's details):"),
                                                QLineEdit::Normal, QString(), &ok)
                              .trimmed();
    if (!ok || typed.isEmpty())
        return;
    QString host;
    quint16 port = 0;
    if (!Peer::parseAddress(typed, &host, &port)) {
        m_status->setText(QStringLiteral("\"%1\" is not an address. It looks like 192.168.1.20.").arg(typed));
        return;
    }
    pairWith((host.contains(QLatin1Char(':')) ? QStringLiteral("[%1]") : QStringLiteral("%1")).arg(host) + QLatin1Char(':') + QString::number(port),
             host);
}

void DevicesDialog::forgetCurrent()
{
    const QListWidgetItem *it = m_list->currentItem();
    if (!it)
        return;
    const QString name = it->data(NameRole).toString();
    const QString fp = it->data(FingerprintRole).toString();
    if (QMessageBox::question(this, windowTitle(),
                              QStringLiteral("Forget %1? Neither can open the other from here on. Its own list keeps this computer until you remove it there.").arg(name))
        == QMessageBox::Yes)
        Devices::instance()->remove(fp);
}

void DevicesDialog::pairWith(const QString &address, const QString &name)
{
    if (m_pairing || m_incoming)
        return;
    m_pairing = std::make_shared<Pairing>();
    m_status->setText(QStringLiteral("Connecting to %1...").arg(name));
    updateButtons();
    QPointer<DevicesDialog> self(this);
    auto shared = m_pairing;
    const Peer::Found with{QString(), name, address};
    auto *thread = QThread::create([self, shared, with]() {
        // To the window, if it is still there and still in this pairing.
        auto tell = [&](auto what) {
            QMetaObject::invokeMethod(
                qApp,
                [self, shared, what]() {
                    if (self && self->m_pairing == shared)
                        what(self.data());
                },
                Qt::QueuedConnection);
        };
        Device device;
        bool ok = false;
        const Peer::Error e = Peer::pair(
            with.address,
            [&](const QString &theirName, const QString &code, Peer::Connection &c) {
                tell([theirName, code](DevicesDialog *d) { d->showCode(theirName, code); });
                QElapsedTimer clock;
                clock.start();
                while (clock.elapsed() < 110000) {
                    {
                        QMutexLocker lock(&shared->mutex);
                        if (shared->answer < 0)
                            shared->changed.wait(&shared->mutex, 200);
                        if (shared->answer >= 0)
                            return shared->answer == 1;
                    }
                    c.waitForData(0); // notices the other side hanging up
                    if (!c.isOpen())
                        return false;
                }
                return false;
            },
            &device, &ok);
        tell([with, e, device, ok](DevicesDialog *d) { d->pairingDone(with, e.text, device, ok); });
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DevicesDialog::showCode(const QString &name, const QString &code)
{
    m_question->setText(QStringLiteral("Does %1 show this number too?").arg(name));
    m_code->setText(code.left(3) + QLatin1Char(' ') + code.mid(3));
    m_waiting->setText(QStringLiteral("Say yes on both. This computer can then open that device's files%1. Either side can cut that back to reading, or end it, at any time.")
                           .arg(Sharing::instance()->isOn() ? QStringLiteral(", and it can open and change this computer's") : QString()));
    m_yes->setEnabled(true);
    m_pages->setCurrentIndex(1);
    m_no->setFocus(); // a stray Enter must not say yes
}

void DevicesDialog::answer(bool yes)
{
    if (m_pairing)
        m_pairing->say(yes ? 1 : 0);
    else if (m_incoming)
        Sharing::instance()->answer(m_incoming, yes);
    m_yes->setEnabled(false);
    if (yes)
        m_waiting->setText(QStringLiteral("Waiting for the other device. Say yes there too."));
    else
        m_pages->setCurrentIndex(0);
}

void DevicesDialog::pairingDone(const Peer::Found &with, const QString &error, const Device &device, bool ok)
{
    m_pairing.reset();
    m_pages->setCurrentIndex(0);
    if (ok)
        m_status->setText(QStringLiteral("Paired with %1. It is on the drives bar and under Network from now on.").arg(device.name));
    else if (!error.isEmpty())
        m_status->setText(error);
    else
        m_status->setText(QStringLiteral("Not paired with %1: one side said no, or the time ran out.").arg(with.name));
    rebuild();
    if (!ok)
        return;
    // The question said that it goes both ways when sharing is on.
    if (Sharing::instance()->isOn() && device.access.isEmpty())
        Devices::instance()->setAccess(device.fingerprint, QStringLiteral("full"));
    select(device.fingerprint);
    m_main->setFocus();
    Q_EMIT paired(device.url());
}
