#pragma once
#include <QDialog>
#include <QHostAddress>
class QAxWidget;
class QLabel;
class QPushButton;

namespace wwmm {
bool configureWindowsSignIn(QAxWidget &control, const QHostAddress &peer, quint16 port);

class WindowsSignInDialog final : public QDialog {
    Q_OBJECT
public:
    WindowsSignInDialog(const QString &peerName, const QHostAddress &peer, quint16 port, QWidget *parent);
    ~WindowsSignInDialog() override;
    void desktopPresented();
signals:
    void signInConnectionLost(const QString &reason);
    void desktopReady();
private slots:
    void begin();
    void loggedIn();
    void disconnected(int reason);
private:
    void showDesktopIfReady();
    QHostAddress peer_;
    quint16 port_;
    QLabel *message_;
    QPushButton *start_;
    QAxWidget *control_ = nullptr;
    bool loggedIn_ = false;
    bool presented_ = false;
};
}
