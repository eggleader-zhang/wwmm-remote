#pragma once
#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <compare>
#include <functional>
#include <memory>
#include <optional>

class QAction;
class QMenu;
class QNetworkAccessManager;
class QNetworkReply;
class QTemporaryDir;
class QWidget;

namespace wwmm {
class DesktopSession;
class ProgressDialog;

struct ReleaseVersion {
    int major = 0, minor = 0, patch = 0, revision = 0;
    auto operator<=>(const ReleaseVersion &) const = default;
};

struct RemoteRelease {
    QString tag, version, notes, sha256;
    QUrl pageUrl, assetUrl, sumsUrl;
    qint64 assetSize = -1;
};

std::optional<ReleaseVersion> parseReleaseTag(const QString &tag);
bool isNewerRelease(const QString &candidateTag, const QString &currentVersion);
bool isTrustedReleaseUrl(const QUrl &url);
std::optional<RemoteRelease> parseGitHubReleaseJson(const QByteArray &json, const QString &assetName);
std::optional<QString> parseReleaseRedirectTag(const QUrl &url);
std::optional<QString> parseSha256Sums(const QByteArray &data, const QString &assetName);
bool triggerCheckForUpdates(QWidget *context);

class DesktopUpdate final : public QObject {
    Q_OBJECT
public:
    // 离线测试只访问指定回环地址，文件保存在指定目录内。
    struct TestConfig {
        QUrl origin;
        QString directory;
        bool portable = false;
    };

    DesktopUpdate(QMenu &menu, QWidget &window, QObject *parent, std::optional<TestConfig> test = std::nullopt);
    ~DesktopUpdate() override;
    void watch(DesktopSession &session);
    void setExtraIdleCheck(std::function<bool()> check);
    void checkIdle();

public slots:
    void checkForUpdates();

private:
    enum class Request { Api, Latest, Sums, PortableProof, Package };
    struct Download;

    QString cacheDirectory() const;
    QUrl releasesUrl(const QString &path) const;
    const QUrl *testOrigin() const;
    void get(const QUrl &url, Request kind, int redirectsLeft = 5);
    QString readReply(Request kind);
    void finishReply(Request kind, int redirectsLeft);
    void requestFailed(Request kind, const QString &error);
    void clearReply();
    void offerRelease(RemoteRelease release);
    void startDownload();
    void downloadPackage();
    void updateProgress();
    void closeProgress();
    void finishDownload();
    void saveToDownloads(const QString &path);
    void prepareInstallation(const QString &path);
    void applyWhenIdle();
    void reset(const QString &error = {});

    QWidget &window_;
    QAction *action_;
    const std::optional<TestConfig> test_;
    const bool portable_;
    const QString installerName_;
    QNetworkAccessManager *network_;
    QNetworkReply *reply_ = nullptr;
    QByteArray response_;
    RemoteRelease release_;
    QPointer<DesktopSession> session_;
    std::function<bool()> extraIdleCheck_;
    QPointer<ProgressDialog> progress_;
    std::unique_ptr<QTemporaryDir> stage_;
    std::unique_ptr<Download> download_;
    bool approved_ = false;
    bool handingOff_ = false;
};
}
