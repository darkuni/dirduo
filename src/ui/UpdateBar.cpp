#include "ui/UpdateBar.h"

#include "core/SelfUpdate.h"

#include <QDesktopServices>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QUrl>

UpdateBar::UpdateBar(QWidget *parent)
    : QFrame(parent)
{
    setFrameShape(QFrame::StyledPanel);
    auto *row = new QHBoxLayout(this);
    m_text = new QLabel(this);
    m_text->setTextFormat(Qt::PlainText);
    m_text->setWordWrap(true);
    m_busy = new QProgressBar(this);
    m_busy->setRange(0, 0);
    m_busy->setMaximumWidth(fontMetrics().averageCharWidth() * 24);
    m_news = new QPushButton(QStringLiteral("What's New"), this);
    m_later = new QPushButton(QStringLiteral("Not Now"), this);
    m_main = new QPushButton(this);
    row->addWidget(m_text, 1);
    for (QWidget *w : {static_cast<QWidget *>(m_busy), static_cast<QWidget *>(m_news), static_cast<QWidget *>(m_later), static_cast<QWidget *>(m_main)})
        row->addWidget(w);
    for (QPushButton *b : {m_news, m_later, m_main})
        b->setFocusPolicy(Qt::TabFocus); // a click must not take the focus from the file list
    connect(m_news, &QPushButton::clicked, this,
            []() { QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/darkuni/dirduo/releases"))); });
    connect(m_later, &QPushButton::clicked, this, []() { SelfUpdate::instance()->notNow(); });
    connect(m_main, &QPushButton::clicked, this, [this]() {
        if (SelfUpdate::instance()->state() == SelfUpdate::State::Restart)
            Q_EMIT restartRequested();
        else
            SelfUpdate::instance()->install();
    });
    connect(SelfUpdate::instance(), &SelfUpdate::changed, this, &UpdateBar::refresh);
    refresh();
}

void UpdateBar::refresh()
{
    const SelfUpdate *u = SelfUpdate::instance();
    const SelfUpdate::State s = u->state();
    const bool ready = s == SelfUpdate::State::Ready;
    const bool installing = s == SelfUpdate::State::Installing;
    const bool restart = s == SelfUpdate::State::Restart;
    setVisible(!u->waved() && (ready || installing || restart));
    m_busy->setVisible(installing);
    m_news->setVisible(ready);
    m_later->setVisible(ready || restart);
    m_main->setVisible(ready || restart);
    m_main->setText(restart ? QStringLiteral("Restart Now") : QStringLiteral("Update"));
    if (ready)
        m_text->setText(u->note().isEmpty() ? QStringLiteral("DirDuo %1 is ready. You can keep working while it installs.").arg(u->version()) : u->note());
    else if (installing)
        m_text->setText(QStringLiteral("Installing DirDuo %1. Keep working if you like.").arg(u->version()));
    else if (restart)
        m_text->setText(QStringLiteral("DirDuo is updated. The new version starts the next time you open it, or right now."));
}
