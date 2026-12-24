#pragma once

#include "lan_address.h"
#include <QByteArray>
#include <QDebug>
#include <QMap>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <functional>
#include <optional>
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

// 只读设备公钥视图：持久化配对记录由 peers_ 决定，额外的信任查询回调仅用于
// 让底层 TLS / 数据通道承认当前账号的绑定设备，不把账号设备混入局域网配对列表。
class PeerMap
{
  public:
    using Map = QMap<QByteArray, QString>;
    PeerMap() = default;
    PeerMap(Map peers, std::function<std::optional<QString>(const QByteArray &)> resolver = {});
    bool contains(const QByteArray &key) const;
    QString value(const QByteArray &key, const QString &defaultValue = {}) const;
    bool isEmpty() const { return peers_.isEmpty(); }
    qsizetype size() const { return peers_.size(); }
    QList<QByteArray> keys() const { return peers_.keys(); }
    Map::const_iterator begin() const { return peers_.cbegin(); }
    Map::const_iterator end() const { return peers_.cend(); }
    Map::const_iterator cbegin() const { return peers_.cbegin(); }
    Map::const_iterator cend() const { return peers_.cend(); }
    Map::const_iterator constBegin() const { return peers_.cbegin(); }
    Map::const_iterator constEnd() const { return peers_.cend(); }
    Map::const_iterator constFind(const QByteArray &key) const { return peers_.constFind(key); }
    Map::const_iterator find(const QByteArray &key) const { return peers_.constFind(key); }
    operator const Map &() const { return peers_; }
    bool operator==(const PeerMap &other) const { return peers_ == other.peers_; }
    bool operator!=(const PeerMap &other) const { return peers_ != other.peers_; }
    bool operator==(const Map &other) const { return peers_ == other; }
    bool operator!=(const Map &other) const { return peers_ != other; }
    const Map &persisted() const { return peers_; }

  private:
    Map peers_;
    std::function<std::optional<QString>(const QByteArray &)> resolver_;
};
QDebug operator<<(QDebug debug, const PeerMap &peers);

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
    const PeerMap &peers() const { return visiblePeers_; }
    // 账号设备只作为临时信任来源，不写入局域网配对记录。
    void setPeerTrustResolver(std::function<std::optional<QString>(const QByteArray &)> resolver);
    const QJsonObject &internetProfile() const { return internet_; }
    bool saveInternetProfile(const QJsonObject &profile, QString &error);
    const QJsonObject &accountProfile() const { return account_; }
    bool saveAccountProfile(const QJsonObject &profile, QString &error);
    static QJsonObject hashLocalSecret(const QString &secret);
    static bool verifyLocalSecret(const QJsonObject &stored, const QString &secret);
    QString rememberedPeerSecret(const QByteArray &peerKey) const;
    bool saveRememberedPeerSecret(const QByteArray &peerKey, const QString &secret, QString &error);
    bool rememberInternet(const QByteArray &key, const QString &name, const QString &id, bool pending, QString &error);
    QByteArray sign(const QByteArray &message) const;
    bool addTlsIdentity(SSL_CTX *context) const;
    static bool verify(const QByteArray &key, const QByteArray &message, const QByteArray &signature);
  signals:
    void changed();
    void openFinished(const QString &error);

  private:
    enum class Change { Load, Pair, PairWithDirectAccess, Forget, AllowDirect, RequireConsent, Configure, PrepareInternet, PairInternet, Account };
    bool update(Change change, const QByteArray &key, const QString &name, QString &error, QJsonObject profile = {});
    void rebuildVisiblePeers();
    QJsonObject internet_;
    QJsonObject account_;
    QString directory_;
    VaultIO vault_;
    QByteArray publicKey_;
    QByteArray signingKey_;
    QMap<QByteArray, QString> peers_;
    PeerMap visiblePeers_;
    std::function<std::optional<QString>(const QByteArray &)> trustResolver_;
    QSet<QByteArray> directAccess_;
    quint64 revision_ = 0;
    bool opening_ = false;
};
} // namespace wwmm
