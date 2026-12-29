#pragma once

#include "core/Devices.h"
#include "peer/PeerDiscovery.h"

#include <QDialog>
#include <QFutureWatcher>

#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;

// Devices running DirDuo: the paired ones, and those on this network that
// could be, plus whether and how far this computer lets them in. Pairing shows the same six digits on both
// screens; both people say yes and that is all there is to it.
class DevicesDialog : public QDialog
{
    Q_OBJECT
public:
    explicit DevicesDialog(QWidget *parent = nullptr);
    ~DevicesDialog() override;

    // Pairs with the device at an address (the button, or a typed address).
    void pairWith(const QString &address, const QString &name);

    // For tests and screenshots: show these instead of searching.
    void setFoundForTesting(const QList<Peer::Found> &found);
    void showCodeForTesting(const QString &name, const QString &code) { showCode(name, code); }

    QListWidget *list() const { return m_list; }
    QPushButton *mainButton() const { return m_main; }
    QPushButton *forgetButton() const { return m_forget; }
    QPushButton *yesButton() const { return m_yes; }
    QPushButton *noButton() const { return m_no; }
    QLabel *codeLabel() const { return m_code; }
    QLabel *statusLabel() const { return m_status; }
    bool showsCode() const;
    QCheckBox *shareBox() const { return m_share; }
    QComboBox *accessBox() const { return m_access; }

Q_SIGNALS:
    void openRequested(const QString &url);
    void paired(const QString &url);

private:
    struct Pairing;
    void search();
    void rebuild();
    void updateButtons();
    void showCode(const QString &name, const QString &code);
    void answer(bool yes);
    void pairingDone(const Peer::Found &with, const QString &error, const Device &device, bool ok);
    void forgetCurrent();
    void typeAddress();
    void openCurrent();
    void shareToggled(bool on);
    void refreshSharing();
    void incoming(int question, const QString &name, const QString &code);
    void incomingOver(int question);
    void select(const QString &fingerprint);

    QStackedWidget *m_pages;
    QListWidget *m_list;
    QLabel *m_status;
    QPushButton *m_main;
    QPushButton *m_forget;
    QPushButton *m_address;
    QLabel *m_code;
    QLabel *m_question;
    QLabel *m_waiting;
    QPushButton *m_yes;
    QPushButton *m_no;
    QList<Peer::Found> m_found;
    QFutureWatcher<QList<Peer::Found>> m_search;
    bool m_searching = true;
    bool m_searchedOnce = false;
    std::shared_ptr<Pairing> m_pairing;
    QCheckBox *m_share;
    QLabel *m_shareText;
    QComboBox *m_access;
    QLabel *m_accessLabel;
    int m_incoming = 0; // a device asks us, rather than we it
};
