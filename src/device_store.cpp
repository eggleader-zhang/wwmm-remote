#include "device_store.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSettings>
#include <QSysInfo>
#include <QtConcurrentRun>
#include <algorithm>
#include <memory>
#include <openssl/curve25519.h>
#include <openssl/crypto.h>
#include <openssl/mem.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>

namespace wwmm
{
namespace
{
auto bytes(const QByteArray &a) { return reinterpret_cast<const uint8_t *>(a.constData()); }
auto writable(QByteArray &a) { return reinterpret_cast<uint8_t *>(a.data()); }

bool validSigningKeyEncoding(QByteArray key)
{
    if (key.size() != ED25519_PUBLIC_KEY_LEN)
        return false;
    // 压缩点以小端存放 y，最高位是 x 的符号。按大端比较，排除非规范编码与全部小阶点。
    key.back() = char(quint8(key.back()) & 0x7f);
    std::reverse(key.begin(), key.end());
    static const auto one = QByteArray(31, '\0') + char(1);
    static const auto minusOne = QByteArray::fromHex("7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffec");
    // 除 y 为 0、1 或 p−1 外，八阶点只有以下两个 y 坐标，两种符号都须拒绝。
    static const auto orderEightY = QByteArray::fromHex("05fc536d880238b13933c6d305acdfd5f098eff289f4c345b027b2c28f95e826");
    static const auto negOrderEightY = QByteArray::fromHex("7a03ac9277fdc74ec6cc392cfa53202a0f67100d760b3cba4fd84d3d706a17c7");
    return key > one && key < minusOne && key != orderEightY && key != negOrderEightY;
}

struct OpenedStore {
    QByteArray publicKey, signingKey;
    QMap<QByteArray, QString> peers;
    QSet<QByteArray> directAccess;
    QJsonObject internet;
    QJsonObject account;
    QString error;
    ~OpenedStore() { OPENSSL_cleanse(signingKey.data(), signingKey.size()); }
};
} // namespace

PeerMap::PeerMap(Map peers, std::function<std::optional<QString>(const QByteArray &)> resolver)
    : peers_(std::move(peers)), resolver_(std::move(resolver))
{
}

bool PeerMap::contains(const QByteArray &key) const
{
    if (peers_.contains(key))
        return true;
    return key.size() == 32 && resolver_ && resolver_(key).has_value();
}

QString PeerMap::value(const QByteArray &key, const QString &defaultValue) const
{
    const auto it = peers_.constFind(key);
    if (it != peers_.cend())
        return it.value();
    if (key.size() == 32 && resolver_) {
        if (const auto name = resolver_(key))
            return *name;
    }
    return defaultValue;
}

QDebug operator<<(QDebug debug, const PeerMap &peers)
{
    debug << peers.persisted();
    return debug;
}

bool validDeviceName(const QString &name)
{
    if (name.trimmed().isEmpty() || name.toUtf8().size() > 63)
        return false;
    for (auto cp : name.toUcs4())
        if (!QChar::isPrint(cp))
            return false;
    return true;
}

QString localDeviceName()
{
    QString name = QSysInfo::machineHostName().trimmed();
    while (name.toUtf8().size() > 63)
        name.chop(1);
    return validDeviceName(name) ? name : QStringLiteral("WWMM Remote");
}

QString fingerprint(const QByteArray &key)
{
    return QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(12));
}

DeviceStore::DeviceStore(QString directory, VaultIO vault)
    : directory_(std::move(directory)), vault_(std::move(vault))
{
}

DeviceStore::~DeviceStore() { OPENSSL_cleanse(signingKey_.data(), signingKey_.size()); }

bool DeviceStore::open(QString &error) { return update(Change::Load, {}, {}, error); }

bool DeviceStore::addTlsIdentity(SSL_CTX *context) const
{
    if (signingKey_.size() != 64)
        return false;
    bssl::UniquePtr<EVP_PKEY> key(
        EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, bytes(signingKey_), 32));
    bssl::UniquePtr<SSL_CREDENTIAL> credential(key ? SSL_CREDENTIAL_new_raw_public_key(key.get()) : nullptr);
    return credential && SSL_CTX_add1_credential(context, credential.get());
}

void DeviceStore::openAsync()
{
    if (opening_)
        return;
    opening_ = true;
    auto *job = new QFutureWatcher<std::shared_ptr<OpenedStore>>(this);
    connect(job, &QFutureWatcherBase::finished, this, [this, job, revision = revision_] {
        const auto snapshot = job->result();
        job->deleteLater();
        opening_ = false;
        // A local pairing or revocation may have committed while this result was queued.
        if (snapshot->error.isEmpty() && revision == revision_) {
            if (publicKey_.isEmpty()) {
                publicKey_.swap(snapshot->publicKey);
                signingKey_.swap(snapshot->signingKey);
            }
            if (peers_ != snapshot->peers || directAccess_ != snapshot->directAccess ||
                internet_ != snapshot->internet || account_ != snapshot->account) {
                internet_ = snapshot->internet;
                account_ = snapshot->account;
                peers_.swap(snapshot->peers);
                directAccess_.swap(snapshot->directAccess);
                rebuildVisiblePeers();
                emit changed();
            }
        }
        emit openFinished(snapshot->error);
    });
    job->setFuture(QtConcurrent::run([dir = directory_, vault = vault_, expectedKey = publicKey_] {
        auto snapshot = std::make_shared<OpenedStore>();
        DeviceStore reader(dir, vault);
        reader.publicKey_ = expectedKey;
        if (reader.open(snapshot->error)) {
            snapshot->publicKey.swap(reader.publicKey_);
            snapshot->signingKey.swap(reader.signingKey_);
            snapshot->internet = reader.internet_;
            snapshot->account = reader.account_;
            snapshot->peers.swap(reader.peers_);
            snapshot->directAccess.swap(reader.directAccess_);
        } else if (snapshot->error.isEmpty()) {
            snapshot->error = tr("无法读取本机设备身份。");
        }
        return snapshot;
    }));
}

bool DeviceStore::remember(const QByteArray &key, const QString &name, QString &error, bool allowDirectAccess)
{
    if (!validSigningKeyEncoding(key) || key == publicKey_ || !validDeviceName(name)) {
        error = tr("设备身份无效。");
        return false;
    }
    return update(allowDirectAccess ? Change::PairWithDirectAccess : Change::Pair, key, name, error);
}

bool DeviceStore::setDirectAccess(const QByteArray &key, bool allow, QString &error)
{
    return update(allow ? Change::AllowDirect : Change::RequireConsent, key, {}, error);
}

bool DeviceStore::forget(const QByteArray &key, QString &error)
{
    if (key.size() != 32) {
        error = tr("设备身份无效。");
        return false;
    }
    if (!update(Change::Forget, key, {}, error))
        return false;
    savePreferredDisplay(key, {});
    return true;
}

QString DeviceStore::preferredDisplay(const QByteArray &peer) const
{
    QSettings settings(QDir(directory_).filePath("displays.ini"), QSettings::IniFormat);
    return settings.value(QString::fromLatin1(publicKey_.toHex() + '/' + peer.toHex())).toString();
}

void DeviceStore::savePreferredDisplay(const QByteArray &peer, const QString &display) const
{
    QSettings settings(QDir(directory_).filePath("displays.ini"), QSettings::IniFormat);
    const auto key = QString::fromLatin1(publicKey_.toHex() + '/' + peer.toHex());
    if (display.isEmpty())
        settings.remove(key);
    else if (peers_.contains(peer))
        settings.setValue(key, display);
}

std::optional<Endpoint> DeviceStore::savedEndpoint(const QByteArray &peer) const
{
    if (!peers_.contains(peer))
        return {};
    QSettings settings(QDir(directory_).filePath("endpoints.ini"), QSettings::IniFormat);
    return parseEndpoint(settings.value(QString::fromLatin1(publicKey_.toHex() + '/' + peer.toHex())).toString());
}

void DeviceStore::saveEndpoint(const QByteArray &peer, const std::optional<Endpoint> &endpoint) const
{
    if (publicKey_.size() != 32 || peer.size() != 32)
        return;
    QSettings settings(QDir(directory_).filePath("endpoints.ini"), QSettings::IniFormat);
    const auto key = QString::fromLatin1(publicKey_.toHex() + '/' + peer.toHex());
    if (!endpoint) {
        settings.remove(key);
    } else if (peers_.contains(peer)) {
        const auto value = formatEndpoint(*endpoint);
        if (parseEndpoint(value))
            settings.setValue(key, value);
    }
}

bool DeviceStore::saveInternetProfile(const QJsonObject &profile, QString &error)
{
    return update(Change::Configure, {}, {}, error, profile);
}

void DeviceStore::setPeerTrustResolver(std::function<std::optional<QString>(const QByteArray &)> resolver)
{
    trustResolver_ = std::move(resolver);
    rebuildVisiblePeers();
}

void DeviceStore::rebuildVisiblePeers()
{
    bool hasPeers = false;
    if (trustResolver_) {
        // 仅在解析器实际能识别账号设备时保留，避免无意义的回调拷贝。
        hasPeers = true;
    }
    visiblePeers_ = PeerMap(peers_, hasPeers ? trustResolver_ : std::function<std::optional<QString>(const QByteArray &)>{});
}

bool DeviceStore::saveAccountProfile(const QJsonObject &profile, QString &error)
{
    return update(Change::Account, {}, {}, error, profile);
}

QJsonObject DeviceStore::hashLocalSecret(const QString &secret)
{
    const QByteArray password = secret.toUtf8();
    if (password.isEmpty())
        return {};
    uint8_t salt[16];
    uint8_t derived[32];
    if (RAND_bytes(salt, sizeof(salt)) != 1)
        return {};
    const auto ok = PKCS5_PBKDF2_HMAC(password.constData(), password.size(), salt, sizeof(salt), 100000,
                                      EVP_sha256(), sizeof(derived), derived);
    if (ok != 1) {
        OPENSSL_cleanse(derived, sizeof(derived));
        return {};
    }
    const QByteArray saltBytes(reinterpret_cast<const char *>(salt), sizeof(salt));
    const QByteArray hashBytes(reinterpret_cast<const char *>(derived), sizeof(derived));
    OPENSSL_cleanse(derived, sizeof(derived));
    return {{"salt", QString::fromLatin1(saltBytes.toBase64())},
            {"hash", QString::fromLatin1(hashBytes.toBase64())}};
}

bool DeviceStore::verifyLocalSecret(const QJsonObject &stored, const QString &secret)
{
    const QByteArray password = secret.toUtf8();
    if (password.isEmpty())
        return false;
    const auto salt = QByteArray::fromBase64(stored["salt"].toString().toLatin1(),
                                             QByteArray::AbortOnBase64DecodingErrors);
    const auto expected = QByteArray::fromBase64(stored["hash"].toString().toLatin1(),
                                                 QByteArray::AbortOnBase64DecodingErrors);
    if (salt.size() != 16 || expected.size() != 32)
        return false;
    uint8_t derived[32];
    const auto ok = PKCS5_PBKDF2_HMAC(password.constData(), password.size(),
                                      reinterpret_cast<const uint8_t *>(salt.constData()), salt.size(), 100000,
                                      EVP_sha256(), sizeof(derived), derived);
    if (ok != 1) {
        OPENSSL_cleanse(derived, sizeof(derived));
        return false;
    }
    const bool matched = CRYPTO_memcmp(derived, expected.constData(), sizeof(derived)) == 0;
    OPENSSL_cleanse(derived, sizeof(derived));
    return matched;
}

QString DeviceStore::rememberedPeerSecret(const QByteArray &peerKey) const
{
    if (peerKey.size() != 32)
        return {};
    return account_["rememberedSecrets"].toObject().value(QString::fromLatin1(peerKey.toHex())).toString();
}

bool DeviceStore::saveRememberedPeerSecret(const QByteArray &peerKey, const QString &secret, QString &error)
{
    if (peerKey.size() != 32) {
        error = tr("设备身份无效。");
        return false;
    }
    const QByteArray bytes = secret.toUtf8();
    if (!secret.isEmpty() && (bytes.size() > 200 || secret.contains(u'\r') || secret.contains(u'\n'))) {
        error = tr("访问密码无效。");
        return false;
    }
    auto profile = account_;
    auto remembered = profile["rememberedSecrets"].toObject();
    const auto id = QString::fromLatin1(peerKey.toHex());
    if (secret.isEmpty())
        remembered.remove(id);
    else
        remembered.insert(id, secret);
    if (remembered.isEmpty())
        profile.remove("rememberedSecrets");
    else
        profile["rememberedSecrets"] = remembered;
    return saveAccountProfile(profile, error);
}

bool DeviceStore::rememberInternet(const QByteArray &key, const QString &name, const QString &id,
                                   bool pending, QString &error)
{
    if (!validSigningKeyEncoding(key) || key == publicKey_ || !validDeviceName(name) || id.size() != 12 ||
        id == internet_["id"].toString() || !std::all_of(id.begin(), id.end(), [](QChar c) {
            return c >= u'0' && c <= u'9';
        })) {
        error = tr("公网设备身份无效。");
        return false;
    }
    return update(pending ? Change::PrepareInternet : Change::PairInternet, key, name, error, {{"remote", id}});
}

bool DeviceStore::update(Change change, const QByteArray &key, const QString &name, QString &error, QJsonObject profile)
{
    if (!QDir().mkpath(directory_)) {
        error = tr("无法创建本机设备数据目录。");
        return false;
    }
    QLockFile lock(QDir(directory_).filePath("identity.lock"));
    // The OS may wait indefinitely for the user to unlock the identity.
    lock.setStaleLockTime(0);
    if (!lock.tryLock(400)) {
        error = tr("设备数据正在使用，请重试。");
        return false;
    }
    QByteArray record;
    if (!vault_.read(record, error))
        return false;
    const bool create = record.isEmpty() && publicKey_.isEmpty() && change == Change::Load;
    auto obj = QJsonDocument::fromJson(record).object();
    QByteArray priv(64, '\0'), pub(32, '\0');
    struct Wipe {
        QByteArray &value;
        ~Wipe() { OPENSSL_cleanse(value.data(), value.size()); }
    } wipe{priv};
    if (create) {
        ED25519_keypair(writable(pub), writable(priv));
        obj.insert("version", 1);
        obj.insert("seed", QString::fromLatin1(priv.first(32).toBase64()));
        obj.insert("peers", QJsonObject{});
    } else {
        auto seed = QByteArray::fromBase64(obj["seed"].toString().toLatin1(),
                                           QByteArray::AbortOnBase64DecodingErrors);
        Wipe wipeSeed{seed};
        if (seed.size() != 32 || obj["version"].toInt() != 1 || !obj["peers"].isObject()) {
            error = tr("无法读取原有设备身份。");
            return false;
        }
        ED25519_keypair_from_seed(writable(pub), writable(priv), bytes(seed));
    }
    if (!publicKey_.isEmpty() && pub != publicKey_) {
        error = tr("本机设备身份已改变，请重新打开应用。");
        return false;
    }
    auto peers = obj["peers"].toObject();
    const auto permissions = obj["directAccess"].toObject();
    QMap<QByteArray, QString> verified;
    QSet<QByteArray> direct;
    for (auto it = peers.begin(); it != peers.end(); ++it) {
        const auto raw = QByteArray::fromHex(it.key().toLatin1());
        if (raw.size() != 32 || raw.toHex() != it.key().toLatin1() || raw == pub ||
            !validDeviceName(it.value().toString())) {
            error = tr("已配对设备记录损坏。");
            return false;
        }
        verified.insert(raw, it.value().toString());
        if (permissions.value(it.key()).toBool(false))
            direct.insert(raw);
    }
    const auto id = QString::fromLatin1(key.toHex());
    auto internet = obj.value("internet").toObject();
    auto account = obj.value("account").isObject() ? obj.value("account").toObject() : QJsonObject{};
    auto bindings = internet.value("peers").toObject();
    auto pending = internet.value("pending").toObject();
    // 公网配对不能改变局域网免确认权限。身份、服务绑定与确认状态在同一次保险库写入中提交。
    if (change == Change::Configure) {
        const bool same = internet["url"] == profile["url"] && internet["hub"] == profile["hub"] &&
                          internet["id"] == profile["id"];
        if (!same) {
            bindings = {};
            pending = {};
        }
        internet = profile;
    }
    if (change == Change::Account)
        account = profile;
    if (change == Change::Pair || change == Change::PairWithDirectAccess ||
        change == Change::PairInternet || change == Change::PrepareInternet) {
        if (!verified.contains(key) && verified.size() >= 128) {
            error = tr("已保存 128 台设备，请先撤销不用的设备。");
            return false;
        }
        if (change == Change::PrepareInternet || change == Change::PairInternet) {
            const auto remote = profile.value("remote").toString();
            if (internet.value("hub").toString().isEmpty() || internet != internet_ ||
                (bindings.contains(id) && bindings[id] != remote)) {
                error = tr("公网服务或设备身份已改变，请核对后重新配对。");
                return false;
            }
            for (auto i = bindings.begin(); i != bindings.end(); ++i)
                if (i.key() != id && i.value().toString() == remote) {
                    error = tr("设备 ID 已绑定其他公钥。");
                    return false;
                }
            if (change == Change::PrepareInternet) {
                if (pending.size() >= 128 && !pending.contains(id)) {
                    error = tr("待确认设备过多。");
                    return false;
                }
                pending.insert(id, remote);
            } else {
                if (pending.value(id).toString() != remote)
                    return false;
                pending.remove(id);
                bindings.insert(id, remote);
            }
        }
        if (change != Change::PrepareInternet) {
            peers.insert(id, name);
            verified.insert(key, name);
        }
        if (change == Change::PairWithDirectAccess)
            direct.insert(key);
        else if (change == Change::Pair)
            direct.remove(key);
    } else if (change == Change::Forget) {
        bindings.remove(id);
        pending.remove(id);
        peers.remove(id);
        verified.remove(key);
        direct.remove(key);
    } else if (change == Change::AllowDirect || change == Change::RequireConsent) {
        if (!verified.contains(key)) {
            error = tr("请先与这台设备配对。");
            return false;
        }
        if (change == Change::AllowDirect)
            direct.insert(key);
        else
            direct.remove(key);
    }
    if (change != Change::Load || create) {
        if (!internet.isEmpty()) {
            internet.insert("peers", bindings);
            internet.insert("pending", pending);
            obj.insert("internet", internet);
        }
        if (!account.isEmpty() || change == Change::Account)
            obj.insert("account", account);
        obj.insert("peers", peers);
        QJsonObject grants;
        for (const auto &peer : direct)
            grants.insert(QString::fromLatin1(peer.toHex()), true);
        obj.insert("directAccess", grants);
        if (!vault_.write(QJsonDocument(obj).toJson(QJsonDocument::Compact), error))
            return false;
    }
    if (publicKey_.isEmpty()) {
        publicKey_ = pub;
        signingKey_ = QByteArray(priv.constData(), priv.size());
    }
    const bool notify = peers_ != verified || directAccess_ != direct || internet != internet_ || account != account_;
    internet_ = std::move(internet);
    account_ = std::move(account);
    peers_ = std::move(verified);
    directAccess_ = std::move(direct);
    rebuildVisiblePeers();
    if (change == Change::Forget)
        saveEndpoint(key, {});
    ++revision_;
    lock.unlock();
    if (notify || change == Change::Account)
        emit changed();
    return true;
}

QByteArray DeviceStore::sign(const QByteArray &message) const
{
    QByteArray signature(64, '\0');
    return signingKey_.size() == 64 &&
                   ED25519_sign(writable(signature), bytes(message), message.size(), bytes(signingKey_))
               ? signature
               : QByteArray{};
}

bool DeviceStore::verify(const QByteArray &key, const QByteArray &message, const QByteArray &signature)
{
    return validSigningKeyEncoding(key) && signature.size() == ED25519_SIGNATURE_LEN &&
           ED25519_verify(bytes(message), message.size(), bytes(signature), bytes(key)) == 1;
}
} // namespace wwmm
