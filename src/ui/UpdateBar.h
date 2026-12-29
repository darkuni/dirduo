#pragma once

#include <QFrame>

class QLabel;
class QProgressBar;
class QPushButton;

// One quiet line at the bottom of the window when there is a new DirDuo.
class UpdateBar : public QFrame
{
    Q_OBJECT
public:
    explicit UpdateBar(QWidget *parent = nullptr);
    QLabel *label() const { return m_text; }
    QPushButton *mainButton() const { return m_main; }
    QPushButton *laterButton() const { return m_later; }

Q_SIGNALS:
    void restartRequested();

private:
    void refresh();
    QLabel *m_text;
    QProgressBar *m_busy;
    QPushButton *m_news;
    QPushButton *m_later;
    QPushButton *m_main;
};
