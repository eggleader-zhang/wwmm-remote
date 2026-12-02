#pragma once
#include <QWidget>
#include <QHostAddress>
class QAxWidget;
class QLabel;
class QPushButton;

namespace wwmm {
bool configureWindowsSignIn(QAxWidget &control, const QHostAddress &peer, quint16 port);

class WindowsSignInPage final : public QWidget {
    Q_OBJECT
public:
    WindowsSignInPage(const QString &peerName, const QHostAddress &peer, quint16 port, QWidget *parent);
    ~WindowsSignInPage() override;
    void desktopReceived();
signals:
    void signInConnectionLost(const QString &reason);
private slots:
    void begin();
    void loggedIn();
    void disconnected(int reason);
private:
    QHostAddress peer_;
    quint16 port_;
    QLabel *message_;
    QPushButton *start_;
    QAxWidget *control_ = nullptr;
    bool providingSession_ = false;
};
}
