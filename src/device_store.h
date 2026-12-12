#pragma once

#include "lan_address.h"
#include <QByteArray>
#include <QMap>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <functional>
#include <openssl/base.h>

namespace wwmm
{

struct VaultIO {
    // A missing item is a successful read of an empty array.
    std::function<bool(QByteArray &, QString &)> read;
    std::function<bool(const QByteArray &, QString &)> write;
};
VaultIO systemVault(const QString &directory, const QString &account = QStringLiteral("local-device"));
bool validDeviceName(const QString &name);
QString localDeviceName();
QString fingerprint(const QByteArray &publicKey);

class DeviceStore final : public QObject
{
    Q_OBJECT
  public:
    DeviceStore(QString directory, VaultIO vault);
    ~DeviceStore() override;
    bool open(QString &error);
    void openAsync();
    bool remember(const QByteArray &key, const QString &name, QString &error, bool allowDirectAccess = false);
    bool forget(const QByteArray &key, QString &error);
    bool allowsDirectAccess(const QByteArray &key) const { return directAccess_.contains(key); }
    bool setDirectAccess(const QByteArray &key, bool allow, QString &error);
    QString preferredDisplay(const QByteArray &peer) const;
    void savePreferredDisplay(const QByteArray &peer, const QString &display) const;
    std::optional<Endpoint> savedEndpoint(const QByteArray &peer) const;
    void saveEndpoint(const QByteArray &peer, const std::optional<Endpoint> &endpoint) const;
    const QByteArray &publicKey() const { return publicKey_; }
    const QMap<QByteArray, QString> &peers() const { return peers_; }
    const QJsonObject &internetProfile() const { return internet_; }
    bool saveInternetProfile(const QJsonObject &profile, QString &error);
    bool rememberInternet(const QByteArray &key, const QString &name, const QString &id, bool pending, QString &error);
    QByteArray sign(const QByteArray &message) const;
    bool addTlsIdentity(SSL_CTX *context) const;
    static bool verify(const QByteArray &key, const QByteArray &message, const QByteArray &signature);
  signals:
    void changed();
    void openFinished(const QString &error);

  private:
    enum class Change { Load, Pair, PairWithDirectAccess, Forget, AllowDirect, RequireConsent, Configure, PrepareInternet, PairInternet };
    bool update(Change change, const QByteArray &key, const QString &name, QString &error, QJsonObject profile = {});
    QJsonObject internet_;
    QString directory_;
    VaultIO vault_;
    QByteArray publicKey_;
    QByteArray signingKey_;
    QMap<QByteArray, QString> peers_;
    QSet<QByteArray> directAccess_;
    quint64 revision_ = 0;
    bool opening_ = false;
};
} // namespace wwmm
