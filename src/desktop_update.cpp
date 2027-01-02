#include "desktop_update.h"
#include "desktop_session.h"
#include "desktop_tray.h"
#include "dialog_kit.h"
#include "release_version.h"
#include "transfer_bar.h"
#include "windows_portable.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QTimer>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <utility>

namespace wwmm {
namespace {
const auto repository = QStringLiteral("/eggleader-zhang/wwmm-remote");
constexpr auto portableName = "WWMM-Remote-Portable.exe";
constexpr auto portableProof = "WWMM-Remote-Portable.update.json";
constexpr auto sumsName = "SHA256SUMS.txt";
constexpr qint64 maxPackageSize = 512 * 1024 * 1024;
constexpr qint64 maxApiSize = 2 * 1024 * 1024;
constexpr qint64 maxSumsSize = 64 * 1024;
constexpr qint64 readSize = 64 * 1024;
constexpr int checkTimeout = 20000;
constexpr int downloadTimeout = 60000;

#ifdef Q_OS_MACOS
constexpr auto installerName = "WWMM-Remote.dmg";
const auto helperName = QStringLiteral("wwmm-update");
QString helper() { return QCoreApplication::applicationDirPath() + "/../Helpers/" + helperName; }
QString destination() { return QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../.."); }
#else
constexpr auto installerName = "WWMM-Remote-Setup.exe";
const auto helperName = QStringLiteral("wwmm-update.exe");
QString helper() { return QCoreApplication::applicationDirPath() + '/' + helperName; }
QString destination()
{
    return portableLauncher() ? portableLauncher().path : QCoreApplication::applicationDirPath();
}
#endif

QString failure(const QString &dir)
{
    QFile f(dir + "/error.txt");
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(3000)).trimmed() : QString{};
}

class UpdateProxyFactory final : public QNetworkProxyFactory {
public:
    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery &query) override
    {
        const auto proxies = systemProxyForQuery(query);
        return proxies.isEmpty() ? QList<QNetworkProxy>{QNetworkProxy(QNetworkProxy::NoProxy)} : proxies;
    }
};

bool hasCredentials(const QUrl &url) { return url.authority(QUrl::FullyEncoded).contains(u'@'); }

bool isLoopbackUrl(const QUrl &url)
{
    return url.isValid() && url.scheme() == "http" && !hasCredentials(url) &&
           (url.host() == "localhost" || QHostAddress(url.host()).isLoopback());
}

bool allowsReleaseUrl(const QUrl &url, const QUrl *testOrigin)
{
    if (!testOrigin) return isTrustedReleaseUrl(url);
    return isLoopbackUrl(*testOrigin) && isLoopbackUrl(url) &&
           url.host() == testOrigin->host() && url.port(80) == testOrigin->port(80);
}

std::optional<RemoteRelease> readReleaseJson(const QByteArray &json, const QString &assetName, const QUrl *testOrigin)
{
    static const QRegularExpression sha256(QStringLiteral(R"(\Asha256:([0-9a-fA-F]{64})\z)"));
    const auto document = QJsonDocument::fromJson(json);
    if (!document.isObject()) return {};
    const auto object = document.object();
    RemoteRelease release;
    release.tag = object["tag_name"].toString();
    release.pageUrl = QUrl(object["html_url"].toString(), QUrl::StrictMode);
    if (!parseReleaseTag(release.tag) || !allowsReleaseUrl(release.pageUrl, testOrigin)) return {};
    release.version = release.tag.startsWith(u'v') ? release.tag.mid(1) : release.tag;
    release.notes = object["body"].toString();
    for (const auto &value : object["assets"].toArray()) {
        const auto asset = value.toObject();
        const auto name = asset["name"].toString();
        if (name != assetName && name != sumsName) continue;
        const QUrl url(asset["browser_download_url"].toString(), QUrl::StrictMode);
        if (!allowsReleaseUrl(url, testOrigin)) return {};
        if (name == sumsName) {
            release.sumsUrl = url;
        } else {
            release.assetUrl = url;
            release.assetSize = qMax<qint64>(-1, asset["size"].toInteger(-1));
            release.sha256 = sha256.match(asset["digest"].toString()).captured(1).toLower();
        }
    }
    if (release.assetUrl.isEmpty() || (release.sha256.isEmpty() && release.sumsUrl.isEmpty())) return {};
    return release;
}

QString megabytes(qint64 bytes)
{
    return QLocale().toString(double(bytes) / (1024 * 1024), 'f', 1);
}

QString notesSummary(const QString &notes)
{
    auto content = notes.section(QStringLiteral("\n## 发布签名"), 0, 0);
    if (content.startsWith(QStringLiteral("[下载 Windows 安装程序](")))
        content = content.section(u'\n', 1);
    QTextDocument document;
    document.setMarkdown(content);
    const auto text = document.toPlainText().trimmed();
    return text.size() > 320 ? text.left(320) + u'…' : text;
}

MessageDialog *updateNotice(QWidget &parent, const QString &name, UnifiedDialog::Icon icon,
                            const QString &title, const QString &text)
{
    auto *dialog = new MessageDialog(&parent, title, text, icon);
    dialog->setObjectName(name);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->addAcceptButton(QObject::tr("确定"));
    return dialog;
}

bool openInstaller(const QString &path)
{
#ifdef Q_OS_MACOS
    return QProcess::startDetached(QStringLiteral("/usr/bin/open"), {path});
#else
    return QProcess::startDetached(path, {}) ||
           QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}
} // 匿名命名空间

std::optional<ReleaseVersion> parseReleaseTag(const QString &tag)
{
    static const QRegularExpression pattern(QStringLiteral(R"(\Av?([0-9]+)\.([0-9]+)\.([0-9]+)(?:-r([0-9]+))?\z)"));
    const auto match = pattern.match(tag);
    if (!match.hasMatch()) return {};
    bool majorOk, minorOk, patchOk, revisionOk = true;
    ReleaseVersion version;
    version.major = match.capturedView(1).toInt(&majorOk);
    version.minor = match.capturedView(2).toInt(&minorOk);
    version.patch = match.capturedView(3).toInt(&patchOk);
    if (match.hasCaptured(4))
        version.revision = match.capturedView(4).toInt(&revisionOk);
    if (!majorOk || !minorOk || !patchOk || !revisionOk) return {};
    return version;
}

bool isNewerRelease(const QString &candidateTag, const QString &currentVersion)
{
    const auto candidate = parseReleaseTag(candidateTag);
    const auto current = parseReleaseTag(currentVersion);
    return candidate && current && *candidate > *current;
}

bool isTrustedReleaseUrl(const QUrl &url)
{
    if (!url.isValid() || url.scheme() != "https" || hasCredentials(url)) return false;
    const auto host = url.host();
    const auto subdomainOf = [&host](QLatin1StringView suffix) {
        return host.size() > suffix.size() && host.endsWith(suffix);
    };
    return host == "github.com" || subdomainOf(QLatin1StringView(".github.com")) ||
           subdomainOf(QLatin1StringView(".githubusercontent.com"));
}

std::optional<RemoteRelease> parseGitHubReleaseJson(const QByteArray &json, const QString &assetName)
{
    return readReleaseJson(json, assetName, nullptr);
}

std::optional<QString> parseReleaseRedirectTag(const QUrl &url)
{
    auto prefix = QStringLiteral("/releases/tag/");
    if (!isLoopbackUrl(url)) {
        if (!isTrustedReleaseUrl(url) || url.host() != "github.com") return {};
        prefix.prepend(repository);
    }
    const auto path = url.path(QUrl::FullyEncoded);
    if (!path.startsWith(prefix)) return {};
    const auto tag = path.mid(prefix.size());
    if (!parseReleaseTag(tag)) return {};
    return tag;
}

std::optional<QString> parseSha256Sums(const QByteArray &data, const QString &assetName)
{
    static const QRegularExpression pattern(QStringLiteral(R"(\A([0-9a-fA-F]{64})[ \t]+\*?(.+)\z)"));
    std::optional<QString> expected;
    for (const auto &line : data.split('\n')) {
        auto text = QString::fromUtf8(line);
        if (text.endsWith(u'\r')) text.chop(1);
        const auto match = pattern.match(text);
        if (!match.hasMatch() || match.capturedView(2) != assetName) continue;
        const auto digest = match.captured(1).toLower();
        if (expected && *expected != digest) return {};
        expected = digest;
    }
    return expected;
}

bool triggerCheckForUpdates(QWidget *context)
{
    for (auto *widget = context; widget; widget = widget->parentWidget()) {
        if (auto *update = widget->findChild<DesktopUpdate *>()) {
            update->checkForUpdates();
            return true;
        }
    }
    return false;
}

struct DesktopUpdate::Download {
    Download(const QString &path, qint64 size) : file(path), total(size) {}
    QSaveFile file;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    qint64 received = 0;
    qint64 total;
};

DesktopUpdate::DesktopUpdate(QMenu &menu, QWidget &window, QObject *parent, std::optional<TestConfig> test)
    : QObject(parent), window_(window), action_(menu.addAction(tr("检查更新…"))), test_(std::move(test)),
      portable_(test_ ? test_->portable : bool(portableLauncher())),
      installerName_(QString::fromLatin1(portable_ ? portableName : installerName)),
      network_(new QNetworkAccessManager(this))
{
    action_->setObjectName("checkForUpdates");
    action_->setMenuRole(QAction::NoRole);
    connect(action_, &QAction::triggered, this, [this] {
        if (approved_) reset();
        else checkForUpdates();
    });

    // 系统代理只用于在线更新，局域网连接继续使用原有设置。
    if (test_)
        network_->setProxy(QNetworkProxy::NoProxy);
    else
        network_->setProxyFactory(new UpdateProxyFactory);

    if (!test_) {
        QTimer::singleShot(2500, this, [this] {
            QSettings settings;
            const auto old = settings.value("updates/stage").toString();
            if (old.isEmpty() || QFileInfo(old).absolutePath() != cacheDirectory() || QFileInfo(old).isSymLink())
                return;
            const auto error = failure(old);
            if (!error.isEmpty())
                updateNotice(window_, QStringLiteral("updateErrorDialog"), UnifiedDialog::Icon::Error,
                             tr("更新未完成"), error)->exec();
            if (!QFileInfo::exists(old) || QDir(old).removeRecursively()) settings.remove("updates/stage");
        });
    }
}

DesktopUpdate::~DesktopUpdate()
{
    clearReply();
    closeProgress();
}

void DesktopUpdate::watch(DesktopSession &session)
{
    session_ = &session;
    if (handingOff_) session.reserveUpdate();
    connect(&session, &DesktopSession::changed, this, &DesktopUpdate::applyWhenIdle);
    connect(&session.dataLink(), &SessionData::changed, this, &DesktopUpdate::applyWhenIdle);
    applyWhenIdle();
}

void DesktopUpdate::setExtraIdleCheck(std::function<bool()> check)
{
    extraIdleCheck_ = std::move(check);
    applyWhenIdle();
}

void DesktopUpdate::checkIdle()
{
    applyWhenIdle();
}

QString DesktopUpdate::cacheDirectory() const
{
    const auto root = test_ ? test_->directory : QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    return root.isEmpty() ? QString{} : QDir(root).filePath("updates");
}

QUrl DesktopUpdate::releasesUrl(const QString &path) const
{
    const auto route = QStringLiteral("/releases/") + path;
    if (test_) return test_->origin.resolved(QUrl(route));
    return QUrl(QStringLiteral("https://github.com") + repository + route);
}

const QUrl *DesktopUpdate::testOrigin() const { return test_ ? &test_->origin : nullptr; }

void DesktopUpdate::checkForUpdates()
{
    if (!action_->isEnabled() || approved_ || handingOff_) return;
    action_->setEnabled(false);
    action_->setText(tr("正在检查更新…"));
    showDevicesWindow(window_);
    const auto path = QStringLiteral("/repos") + repository + "/releases/latest";
    get(test_ ? test_->origin.resolved(QUrl(path)) : QUrl(QStringLiteral("https://api.github.com") + path),
        Request::Api);
}

void DesktopUpdate::get(const QUrl &url, Request kind, int redirectsLeft)
{
    if (!allowsReleaseUrl(url, testOrigin()))
        return requestFailed(kind, tr("更新地址不受信任。"));
    const bool checking = kind == Request::Api || kind == Request::Latest;
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("User-Agent", "WWMM-Remote/" WWMM_VERSION_STRING);
    request.setTransferTimeout(checking ? checkTimeout : downloadTimeout);
    if (kind == Request::Api)
        request.setRawHeader("Accept", "application/vnd.github+json");
    if (kind == Request::Package)
        request.setRawHeader("Accept-Encoding", "identity");

    reply_ = network_->get(request);
    reply_->setReadBufferSize(2 * readSize);
    connect(reply_, &QNetworkReply::readyRead, this, [this, kind] {
        const auto error = readReply(kind);
        if (!error.isEmpty()) requestFailed(kind, error);
    });
    connect(reply_, &QNetworkReply::finished, this, [this, kind, redirectsLeft] {
        finishReply(kind, redirectsLeft);
    });
    if (checking) {
        QTimer::singleShot(checkTimeout, reply_, [reply = reply_] {
            if (!reply->isFinished()) reply->abort();
        });
    }
}

QString DesktopUpdate::readReply(Request kind)
{
    const auto status = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200 || kind == Request::Latest) {
        reply_->readAll();
        return {};
    }
    if (kind != Request::Package) {
        const auto limit = kind == Request::Sums ? maxSumsSize : maxApiSize;
        if (reply_->bytesAvailable() > limit - response_.size()) return tr("发布信息超过大小限制。");
        response_.append(reply_->readAll());
        return {};
    }

    auto &download = *download_;
    bool hasLength = false;
    const auto length = reply_->header(QNetworkRequest::ContentLengthHeader).toLongLong(&hasLength);
    if (hasLength) {
        if (length > maxPackageSize) return tr("安装包超过 512 MB 大小限制。");
        if (download.total >= 0 && download.total != length) return tr("安装包大小与发布信息不一致。");
        download.total = length;
    }
    while (reply_->bytesAvailable() > 0) {
        const auto bytes = reply_->read(readSize);
        if (bytes.isEmpty()) break;
        if (bytes.size() > maxPackageSize - download.received) return tr("安装包超过 512 MB 大小限制。");
        if (download.total >= 0 && bytes.size() > download.total - download.received)
            return tr("安装包大小与发布信息不一致。");
        if (download.file.write(bytes) != bytes.size()) return tr("无法写入下载的安装包。");
        download.hash.addData(bytes);
        download.received += bytes.size();
    }
    updateProgress();
    return {};
}

void DesktopUpdate::finishReply(Request kind, int redirectsLeft)
{
    const auto url = reply_->url();
    if (!allowsReleaseUrl(url, testOrigin()))
        return requestFailed(kind, tr("更新地址不受信任。"));

    const auto status = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto target = reply_->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
    const bool success = reply_->error() == QNetworkReply::NoError;
    if (success && status >= 300 && status < 400 && !target.isEmpty()) {
        const auto next = url.resolved(target);
        if (!allowsReleaseUrl(next, testOrigin()))
            return requestFailed(kind, tr("更新重定向地址不受信任。"));
        if (!redirectsLeft) return requestFailed(kind, tr("更新请求的重定向次数过多。"));
        clearReply();
        // 最新发布页的跳转已给出版本号，无需下载页面内容。
        if (kind == Request::Latest) {
            if (const auto tag = parseReleaseRedirectTag(next)) {
                const auto version = tag->startsWith(u'v') ? tag->mid(1) : *tag;
                const auto path = QStringLiteral("download/") + *tag + '/';
                return offerRelease({*tag, version, {}, {}, next, releasesUrl(path + installerName_),
                                     releasesUrl(path + sumsName)});
            }
        }
        return get(next, kind, redirectsLeft - 1);
    }
    if (!success || status != 200 || kind == Request::Latest) {
        if (kind == Request::Sums) return requestFailed(kind, tr("无法下载 SHA-256 校验清单。"));
        if (kind == Request::Package) return requestFailed(kind, tr("安装包下载失败，请重试。"));
        return requestFailed(kind, tr("无法检查更新，请检查与 GitHub 的连接后重试。"));
    }
    if (const auto error = readReply(kind); !error.isEmpty())
        return requestFailed(kind, error);

    const auto data = std::move(response_);
    clearReply();
    switch (kind) {
    case Request::Api:
        if (auto release = readReleaseJson(data, installerName_, testOrigin()))
            return offerRelease(std::move(*release));
        return requestFailed(kind, tr("无法读取发布信息。"));
    case Request::Sums:
        if (const auto digest = parseSha256Sums(data, installerName_)) {
            release_.sha256 = *digest;
            return downloadPackage();
        }
        return requestFailed(kind, tr("SHA-256 校验清单缺少有效的安装包摘要。"));
    case Request::PortableProof: {
        QSaveFile proof(stage_->filePath(QString::fromLatin1(portableProof)));
        if (data.isEmpty() || !proof.open(QIODevice::WriteOnly) || proof.write(data) != data.size() || !proof.commit())
            return reset(tr("安装包签名校验失败。"));
        return downloadPackage();
    }
    case Request::Package:
        return finishDownload();
    case Request::Latest:
        return;
    }
}

void DesktopUpdate::requestFailed(Request kind, const QString &error)
{
    clearReply();
    if (kind == Request::Api) return get(releasesUrl(QStringLiteral("latest")), Request::Latest);
    reset(error);
}

void DesktopUpdate::clearReply()
{
    response_.clear();
    if (auto *reply = std::exchange(reply_, nullptr)) {
        disconnect(reply, nullptr, this, nullptr);
        if (!reply->isFinished()) reply->abort();
        reply->deleteLater();
    }
}

void DesktopUpdate::offerRelease(RemoteRelease release)
{
    const auto current = QStringLiteral(WWMM_VERSION_STRING);
    if (!isNewerRelease(release.tag, current)) {
        updateNotice(window_, QStringLiteral("updateCurrentDialog"), UnifiedDialog::Icon::Info,
                     tr("检查更新"), tr("当前已是最新版本（WWMM Remote v%1）。").arg(current))->exec();
        return reset();
    }
    release_ = std::move(release);
    auto text = tr("当前版本：v%1").arg(current);
    if (release_.assetSize >= 0)
        text += tr("\n安装包大小：%1 MB").arg(megabytes(release_.assetSize));
    if (const auto notes = notesSummary(release_.notes); !notes.isEmpty())
        text += QStringLiteral("\n\n") + notes;

    auto *dialog = new MessageDialog(&window_, tr("发现新版本"), text, UnifiedDialog::Icon::App,
                                     UnifiedDialog::Width::Standard, {}, QStringLiteral("v%1").arg(release_.version));
    dialog->setObjectName("updateReleaseDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->addCancelButton(tr("取消"));
    auto *download = dialog->addAcceptButton(tr("下载并更新"));
    download->setObjectName("downloadUpdate");
    constexpr int openReleasePage = QDialog::Accepted + 1;
    auto *page = dialog->addFooterButton(tr("打开发布页"), UnifiedDialog::ButtonRole::Secondary, UnifiedDialog::Side::Left);
    connect(page, &QPushButton::clicked, dialog, [dialog] { dialog->done(openReleasePage); });
    connect(dialog, &QDialog::finished, this, [this](int result) {
        if (result == QDialog::Accepted) return startDownload();
        if (result == openReleasePage && !QDesktopServices::openUrl(release_.pageUrl))
            return reset(tr("无法打开发布页。"));
        reset();
    });
    download->setFocus();
    dialog->open();
}

void DesktopUpdate::startDownload()
{
    if (release_.assetSize > maxPackageSize) return reset(tr("安装包超过 512 MB 大小限制。"));
    const auto cache = cacheDirectory();
    if (cache.isEmpty() || !QDir().mkpath(cache)) return reset(tr("无法创建本地更新目录。"));
    stage_ = std::make_unique<QTemporaryDir>(QDir(cache).filePath("release-XXXXXX"));
    if (!stage_->isValid()) return reset(tr("无法准备更新文件。"));

    action_->setText(tr("正在下载更新…"));
    auto *dialog = new ProgressDialog(&window_, release_.version);
    progress_ = dialog;
    connect(dialog, &ProgressDialog::canceled, this, [this] { reset(); });
    if (release_.sha256.isEmpty()) {
        dialog->show();
        return get(release_.sumsUrl, Request::Sums);
    }
    downloadPackage();
    if (progress_) progress_->show();
}

void DesktopUpdate::downloadPackage()
{
    // 证明与下载文件来自同一版本。缺少证明时不能退回安装版，也不执行未验签的 EXE。
    if (portable_ && !QFileInfo::exists(stage_->filePath(QString::fromLatin1(portableProof)))) {
        const auto path = QStringLiteral("download/") + release_.tag + '/' + portableProof;
        return get(releasesUrl(path), Request::PortableProof);
    }
    download_ = std::make_unique<Download>(stage_->filePath(installerName_), release_.assetSize);
    if (!download_->file.open(QIODevice::WriteOnly)) return reset(tr("无法创建安装包文件。"));
    updateProgress();
    get(release_.assetUrl, Request::Package);
}

void DesktopUpdate::updateProgress()
{
    if (!progress_) return;
    const auto &download = *download_;
    if (download.total > 0) {
        const auto percent = int(download.received * 100 / download.total);
        progress_->setDownloadProgress(tr("已下载 %1 MB / %2 MB")
                                           .arg(megabytes(download.received), megabytes(download.total)), percent);
    } else {
        progress_->setDownloadProgress(tr("已下载 %1 MB").arg(megabytes(download.received)));
    }
}

void DesktopUpdate::closeProgress()
{
    if (auto *dialog = progress_.data()) {
        progress_.clear();
        disconnect(dialog, nullptr, this, nullptr);
        dialog->close();
        dialog->deleteLater();
    }
}

void DesktopUpdate::finishDownload()
{
    const auto &download = *download_;
    if (!download.received || (download.total >= 0 && download.received != download.total))
        return reset(tr("安装包大小不完整，请重新下载。"));
    if (download.hash.result().toHex() != release_.sha256.toLatin1())
        return reset(tr("安装包的 SHA-256 校验失败，请重新下载。"));
    const auto path = download.file.fileName();
    if (!download_->file.commit()) return reset(tr("无法保存下载的安装包。"));
    download_.reset();
    closeProgress();

    if (test_ || (!portable_ && !QFileInfo::exists(helper()))) return saveToDownloads(path);
    prepareInstallation(path);
}

void DesktopUpdate::saveToDownloads(const QString &path)
{
    const auto dir = test_ ? QDir(test_->directory).filePath("Downloads")
                           : QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (dir.isEmpty() || !QDir().mkpath(dir)) return reset(tr("无法创建「下载」目录。"));
    const QFileInfo installer{installerName_};
    const auto name = QStringLiteral("%1-v%2.%3").arg(installer.completeBaseName(), release_.version, installer.suffix());
    const auto saved = uniqueDownloadPath(dir, name);
    if (!QFile::rename(path, saved)) {
        if (!QFile::copy(path, saved)) {
            QFile::remove(saved);
            return reset(tr("无法将安装包保存到「下载」目录。"));
        }
        QFile::remove(path);
    }
    stage_.reset();

    auto *dialog = new MessageDialog(&window_, tr("安装包下载完成"), QDir::toNativeSeparators(saved),
                                     UnifiedDialog::Icon::Success, UnifiedDialog::Width::Compact,
                                     tr("安装包已通过 SHA-256 校验，保存到："));
    dialog->setObjectName("updateSavedDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->useMonospaceText();
    dialog->addCancelButton(tr("取消"));
    auto *open = dialog->addAcceptButton(tr("立即打开安装包"));
    connect(dialog, &QDialog::finished, this, [this, saved](int result) {
        if (result == QDialog::Accepted && !openInstaller(saved)) return reset(tr("无法打开安装包。"));
        reset();
    });
    open->setFocus();
    dialog->open();
}

void DesktopUpdate::prepareInstallation(const QString &path)
{
    action_->setText(tr("正在校验发布签名…"));
    auto *job = new QProcess(this);
    connect(job, &QProcess::errorOccurred, this, [this, job](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            job->deleteLater();
            reset(tr("无法启动更新组件，请使用发布页的完整安装包。"));
        }
    });
    connect(job, &QProcess::finished, this, [this, job, path](int result, QProcess::ExitStatus status) {
        job->deleteLater();
        const auto info = QJsonDocument::fromJson(job->readAllStandardOutput()).object();
        if (result != 0 || status != QProcess::NormalExit || info["Version"].toString().isEmpty()) {
            const auto why = QString::fromUtf8(job->readAllStandardError()).trimmed();
            return reset(why.isEmpty() ? tr("安装包签名校验失败。") : why.left(3000));
        }
        if (info["Version"].toString() != release_.version.section(u'-', 0, 0))
            return reset(tr("已签名的安装包版本与发布版本不一致。"));
        // 安装版在校验前已提取内层安装包，便携版则直接保留经签名验证的完整 EXE。
        if (!portable_) QFile::remove(path);
        approved_ = true;
        action_->setText(tr("等待空闲后更新（点击取消）"));
        action_->setEnabled(true);
        applyWhenIdle();
        if (approved_) {
            updateNotice(window_, QStringLiteral("updateQueuedDialog"), UnifiedDialog::Icon::Success, tr("更新已就绪"),
                         tr("WWMM Remote v%1 已下载并通过发布签名校验，将在当前会话结束后自动更新并重启。")
                             .arg(release_.version))->open();
        }
    });
    QStringList args{portable_ ? "prepare-portable" : "prepare", path, stage_->path(),
                     QString::number(WWMM_BUILD_NUMBER), destination()};
    if (portable_) args << portableLauncher().digest;
    job->start(helper(), args);
}

void DesktopUpdate::reset(const QString &error)
{
    clearReply();
    closeProgress();
    approved_ = false;
    download_.reset();
    stage_.reset();
    release_ = {};
    action_->setText(tr("检查更新…"));
    action_->setEnabled(true);
    if (!error.isEmpty())
        updateNotice(window_, QStringLiteral("updateErrorDialog"), UnifiedDialog::Icon::Error,
                     tr("更新未完成"), error)->open();
}

void DesktopUpdate::applyWhenIdle()
{
    if (!approved_ || (extraIdleCheck_ && !extraIdleCheck_()) || (session_ && !session_->reserveUpdate())) return;
    approved_ = false;
    handingOff_ = true;
    action_->setText(tr("正在准备重启…"));
    action_->setEnabled(false);
    const auto dir = stage_->path();
    const auto copy = dir + '/' + helperName;
    // 外层启动器等待 Qt 进程退出并清理运行目录。等它退出后才能安全替换磁盘上的文件。
    const auto pid = portable_ ? portableLauncher().pid : qApp->applicationPid();
    QStringList args{portable_ ? "apply-portable" : "apply", destination(), dir,
                     QString::number(WWMM_BUILD_NUMBER), QString::number(pid), "restart"};
    if (portable_) args << portableLauncher().digest;
    if (!QFile::copy(helper(), copy) || !QProcess::startDetached(copy, args, dir)) {
        handingOff_ = false;
        if (session_) session_->releaseUpdate();
        return reset(tr("无法启动安装程序。"));
    }
    stage_->setAutoRemove(false);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this, timer, dir, deadline = QDeadlineTimer(120000)] {
        auto error = failure(dir);
        if (deadline.hasExpired()) error = tr("准备安装超时，请重试。");
        if (error.isEmpty() && QFileInfo::exists(dir + "/ready")) {
            QSaveFile commit(dir + "/commit");
            if (commit.open(QIODevice::WriteOnly) && commit.write("install") == 7 && commit.commit()) {
                timer->stop();
                QSettings().setValue("updates/stage", dir);
                qApp->quit();
                return;
            }
            error = tr("无法确认安装，原版本可继续使用。");
        }
        if (!error.isEmpty()) {
            timer->stop();
            timer->deleteLater();
            handingOff_ = false;
            if (session_) session_->releaseUpdate();
            stage_->setAutoRemove(true);
            return reset(error);
        }
    });
    timer->start(120);
}
} // wwmm 命名空间
