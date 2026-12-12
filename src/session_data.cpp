#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include "session_data.h"
#include "session_transport.h"
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QNetworkProxy>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QTcpServer>
#include <QUuid>
#include <QtEndian>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <new>
#include <vector>
#else
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace wwmm {
namespace {
constexpr int chunk = 16 * 1024;
constexpr int maxDepth = 32;
constexpr int maxPathBytes = 512;
constexpr int maxItems = 20000;
const auto partSuffix = QStringLiteral(".wwmm-part");

template <class T> QByteArray number(T value)
{
    QByteArray bytes(sizeof(T), Qt::Uninitialized);
    qToBigEndian(value, bytes.data());
    return bytes;
}

template <class T> T field(const QByteArray &bytes, int offset)
{
    return qFromBigEndian<T>(bytes.constData() + offset);
}

QString safeName(QString name)
{
    name.replace(u'\\', u'/');
    name = name.section(u'/', -1);
    for (auto &c : name)
        if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format || c == u':')
            c = u'_';
    if (name.isEmpty() || name == "." || name == "..")
        return QStringLiteral("document");
    return name;
}

bool reservedDevice(const QString &segment)
{
    auto base = segment.section(u'.', 0, 0).toUpper();
    while (base.endsWith(u' '))
        base.chop(1);
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" ||
        base == "CONIN$" || base == "CONOUT$")
        return true;
    return base.size() == 4 && (base.startsWith("COM") || base.startsWith("LPT")) &&
           QStringLiteral("123456789¹²³").contains(base.back());
}
} // 匿名命名空间

std::optional<QString> sanitizeRelativeTransferPath(const QString &raw)
{
    if (raw.isEmpty() || raw.size() > maxPathBytes || !raw.isValidUtf16() || raw.toUtf8().size() > maxPathBytes)
        return std::nullopt;
    // 按码点判断类别，补充平面的格式控制符也必须拒绝。
    for (const auto c : raw.toUcs4()) {
        const auto category = QChar::category(c);
        if (c < 0x20 || c == 0x7f || category == QChar::Other_Control || category == QChar::Other_Format)
            return std::nullopt;
    }
    QString path = raw;
    path.replace(u'\\', u'/');
    const auto segments = path.split(u'/');
    if (segments.size() > maxDepth)
        return std::nullopt;
    for (const auto &segment : segments) {
        if (segment.isEmpty() || segment.endsWith(u' ') || segment.endsWith(u'.') || reservedDevice(segment))
            return std::nullopt;
        for (const auto c : segment)
            if (QStringLiteral("<>:\"|?*").contains(c))
                return std::nullopt;
    }
    return path;
}

namespace {
bool safeLeaf(const QString &name)
{
    const auto clean = sanitizeRelativeTransferPath(name);
    return clean && !clean->contains(u'/');
}

std::optional<QString> wirePath(const QByteArray &frame, qsizetype start)
{
    if (frame.size() <= start || frame.size() - start > maxPathBytes)
        return std::nullopt;
    const QByteArrayView bytes = QByteArrayView(frame).sliced(start);
    const auto path = QString::fromUtf8(bytes);
    return path.toUtf8() == bytes ? sanitizeRelativeTransferPath(path) : std::nullopt;
}

#ifdef Q_OS_WIN
std::wstring nativePath(const QString &path)
{
    const auto native = QDir::toNativeSeparators(path);
    if (native.startsWith(QStringLiteral("\\\\?\\")))
        return native.toStdWString();
    if (native.startsWith(QStringLiteral("\\\\")))
        return (QStringLiteral("\\\\?\\UNC\\") + native.mid(2)).toStdWString();
    return (QStringLiteral("\\\\?\\") + native).toStdWString();
}
#endif

bool isLink(const QFileInfo &info)
{
    if (info.isSymLink() || info.isJunction())
        return true;
#ifdef Q_OS_WIN
    const DWORD attrs = GetFileAttributesW(nativePath(info.absoluteFilePath()).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}

// 逐级绑定目录。POSIX 的子项操作相对于目录描述符，Windows 的父链句柄禁止重命名。
struct TransferDirectory {
    QString path;
#ifdef Q_OS_WIN
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::shared_ptr<TransferDirectory> parent;
    ~TransferDirectory()
    {
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }
#else
    int fd = -1;
    ~TransferDirectory()
    {
        if (fd >= 0)
            ::close(fd);
    }
#endif

    bool atPath() const
    {
        const QFileInfo info(path);
        if (isLink(info) || info.canonicalFilePath() != path)
            return false;
#ifndef Q_OS_WIN
        struct stat held{}, named{};
        return ::fstat(fd, &held) == 0 && ::lstat(QFile::encodeName(path).constData(), &named) == 0 &&
               held.st_dev == named.st_dev && held.st_ino == named.st_ino;
#else
        return true;
#endif
    }

    bool contains(const QFileInfo &child) const
    {
        if (!atPath() || isLink(child))
            return false;
        // 缺失的末段接在已经验证的规范父目录上；已存在的末段也核对实际父目录。
        const auto resolved = child.exists() ? child.canonicalFilePath() : child.absoluteFilePath();
        return !resolved.isEmpty() && QDir(QFileInfo(resolved).absolutePath()) == QDir(path);
    }
};
using Directory = std::shared_ptr<TransferDirectory>;

Directory openDirectory(const Directory &parent, const QString &name, bool create)
{
    QFileInfo info(parent ? QDir(parent->path).filePath(name) : name);
    if (parent && !parent->contains(info))
        return {};
    if (!info.exists() && create && parent) {
#ifdef Q_OS_WIN
        QDir(parent->path).mkdir(name);
#else
        ::mkdirat(parent->fd, QFile::encodeName(name).constData(), 0700);
#endif
        info.refresh();
    }
    if (isLink(info) || !info.isDir())
        return {};
    auto dir = std::make_shared<TransferDirectory>();
    dir->path = info.canonicalFilePath();
    if (dir->path.isEmpty() || (parent && !parent->contains(info)))
        return {};
#ifdef Q_OS_WIN
    dir->parent = parent;
    // 系统在提交文件时还要以写权限打开目标目录。允许目录写入，仍禁止删除或重命名父链。
    dir->handle = CreateFileW(nativePath(info.absoluteFilePath()).c_str(), FILE_TRAVERSE | FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION attributes{};
    if (dir->handle == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(dir->handle, &attributes) ||
        (attributes.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !(attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return {};
#else
    dir->fd = ::openat(parent ? parent->fd : AT_FDCWD, QFile::encodeName(name).constData(),
                       O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir->fd < 0)
        return {};
#endif
    return dir->atPath() ? dir : Directory{};
}

Directory localDirectory(const QString &path, bool create)
{
    if (path.isEmpty() || QDir::fromNativeSeparators(path).split(u'/').contains(QStringLiteral("..")))
        return {};
    QFileInfo info(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    QStringList segments;
    while (!info.isRoot() && info.absolutePath() != info.absoluteFilePath()) {
#ifdef Q_OS_WIN
        const auto absolute = info.absoluteFilePath();
        if (absolute.startsWith(QStringLiteral("//")) && absolute.count(u'/') == 3)
            break; // 网络共享以共享目录为卷根。
#endif
        segments.prepend(info.fileName());
        info.setFile(info.absolutePath());
    }
    auto dir = openDirectory({}, info.absoluteFilePath(), false);
    for (const auto &segment : segments) {
        if (!dir)
            return {};
        dir = openDirectory(dir, segment, create);
    }
    return dir;
}

Directory entryParent(Directory root, const QString &relative, bool create)
{
    const auto parts = relative.split(u'/');
    for (qsizetype i = 0; root && i + 1 < parts.size(); ++i)
        root = openDirectory(root, parts[i], create);
    return root;
}

std::unique_ptr<QFile> openRegular(const Directory &parent, const QString &name, bool writable)
{
    const QFileInfo info(QDir(parent->path).filePath(name));
    if (!parent->contains(info) || (info.exists() && !info.isFile()))
        return {};
#ifdef Q_OS_WIN
    const HANDLE handle = CreateFileW(nativePath(info.filePath()).c_str(),
        writable ? GENERIC_READ | GENERIC_WRITE | DELETE : GENERIC_READ, FILE_SHARE_READ, nullptr,
        writable ? OPEN_ALWAYS : OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    BY_HANDLE_FILE_INFORMATION attributes{};
    if (!GetFileInformationByHandle(handle, &attributes) || GetFileType(handle) != FILE_TYPE_DISK ||
        (attributes.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        (writable && attributes.nNumberOfLinks != 1)) {
        CloseHandle(handle);
        return {};
    }
    // 转换成功后由 CRT 接管句柄，QFile 再接管描述符。
    const int fd = _open_osfhandle(reinterpret_cast<std::intptr_t>(handle),
                                   _O_BINARY | _O_NOINHERIT | (writable ? _O_RDWR : _O_RDONLY));
    if (fd < 0) {
        CloseHandle(handle);
        return {};
    }
#else
    const int flags = (writable ? O_RDWR | O_CREAT : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
    const int fd = ::openat(parent->fd, QFile::encodeName(name).constData(), flags, 0600);
    if (fd < 0)
        return {};
    struct stat attributes{};
    if (::fstat(fd, &attributes) || !S_ISREG(attributes.st_mode) ||
        (writable && (attributes.st_nlink != 1 || ::flock(fd, LOCK_EX | LOCK_NB)))) {
        ::close(fd);
        return {};
    }
#endif
    auto file = std::make_unique<QFile>();
    const auto mode = writable ? QIODevice::ReadWrite | QIODevice::Unbuffered : QIODevice::ReadOnly;
    if (file->open(fd, mode, QFileDevice::AutoCloseHandle))
        return file;
#ifdef Q_OS_WIN
    _close(fd);
#else
    ::close(fd);
#endif
    return {};
}

#ifndef Q_OS_WIN
bool atomicReplace(const Directory &parent, const QString &from, const QString &to)
{
    const auto source = QFile::encodeName(from), target = QFile::encodeName(to);
    // 用目录标识寻址，避免在检查和改名之间重新跟随可变的父路径。
    struct stat held{}, named{};
    if (::fstat(parent->fd, &held) != 0)
        return false;
#ifdef Q_OS_MACOS
    const auto anchor = QByteArray("/.vol/") + QByteArray::number(quint64(held.st_dev)) + '/' +
                        QByteArray::number(quint64(held.st_ino)) + '/';
#else
    const auto anchor = QByteArray("/dev/fd/") + QByteArray::number(parent->fd) + '/';
#endif
    if (::stat(anchor.constData(), &named) == 0 && held.st_dev == named.st_dev && held.st_ino == named.st_ino &&
        ::rename((anchor + source).constData(), (anchor + target).constData()) == 0)
        return true;
    // 未公开目录标识路径的文件系统直接使用同一目录描述符。
    return ::renameat(parent->fd, source.constData(), parent->fd, target.constData()) == 0;
}
#endif

struct DirectoryItem {
    QString path;
    QString sourcePath;
    qint64 size;
    bool directory;
};
} // 匿名命名空间

struct SessionData::Disk {
    std::unique_ptr<QFile> source;
    std::unique_ptr<QSaveFile> target;
    std::unique_ptr<QFile> part;
    Directory root, parent;
    QString targetName;
    QList<DirectoryItem> entries;
    QSet<QString> entryNames;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    std::atomic_bool cancelled{false};

    bool scan(const Directory &dir, const QString &prefix, qint64 &total);
    bool recordEntry(const QString &relative);
    QByteArray hashPrefix(QFile &file, qint64 size);
    DiskResult prepare(const QString &path, qint64 size);
    bool ownsPart() const;
    void closePart(bool discard);
    bool commit(const QByteArray &digest, qint64 size);
};

bool SessionData::Disk::recordEntry(const QString &relative)
{
    if (entryNames.contains(relative))
        return false;
    entryNames.insert(relative);
    return true;
}

bool SessionData::Disk::scan(const Directory &dir, const QString &prefix, qint64 &total)
{
    if (!dir->atPath())
        return false;
    std::error_code error;
    using Iterator = std::filesystem::directory_iterator;
    for (Iterator it(QFileInfo(dir->path).filesystemFilePath(), error); !error && it != Iterator{}; it.increment(error)) {
        if (cancelled)
            return false;
        const QFileInfo info(it->path());
        const auto leaf = info.fileName();
        const auto sourcePath = prefix + leaf;
        const auto relative = sanitizeRelativeTransferPath(sourcePath);
        if (isLink(info) || !relative || (!info.isDir() && !info.isFile()))
            continue;
        if (entries.size() >= maxItems || !dir->contains(info) || !recordEntry(*relative))
            return false;
        const bool directory = info.isDir();
        const qint64 size = directory ? 0 : info.size();
        if (size < 0 || size > std::numeric_limits<qint64>::max() - total)
            return false;
        total += size;
        // POSIX 文件名可以含反斜杠，读源文件时保留原名，线上使用清洗后的相对路径。
        entries.append({*relative, sourcePath, size, directory});
        if (directory && relative->count(u'/') + 1 < maxDepth) {
            const auto child = openDirectory(dir, leaf, false);
            if (!child || !scan(child, sourcePath + u'/', total))
                return false;
        }
    }
    return !error && !cancelled && dir->atPath();
}

QByteArray SessionData::Disk::hashPrefix(QFile &file, qint64 size)
{
    QCryptographicHash prefix(QCryptographicHash::Sha256);
    hash.reset();
    if (!file.seek(0))
        return {};
    while (size > 0 && !cancelled) {
        const auto data = file.read(qMin<qint64>(size, 64 * 1024));
        if (data.isEmpty())
            return {};
        prefix.addData(data);
        hash.addData(data);
        size -= data.size();
    }
    return cancelled ? QByteArray{} : prefix.result();
}

SessionData::DiskResult SessionData::Disk::prepare(const QString &path, qint64 size)
{
    if (root && (!recordEntry(path) || entryNames.contains(path + partSuffix)))
        return {false, {}};
    const QFileInfo targetInfo(path);
    targetName = targetInfo.fileName();
    if (!safeLeaf(targetName))
        return {false, {}};
    parent = root ? entryParent(root, path, true) : localDirectory(targetInfo.path(), true);
    if (!parent)
        return {false, {}};
    const QFileInfo final(QDir(parent->path).filePath(targetName));
    if (!parent->contains(final) || (final.exists() && !final.isFile()))
        return {false, {}};
    part = openRegular(parent, targetName + partSuffix, true);
    if (!part || !ownsPart())
        return {false, {}};
    hash.reset();
    const auto offset = part->size();
    if (offset > 0 && offset < size) {
        const auto digest = hashPrefix(*part, offset);
        return {!digest.isEmpty(), digest, offset};
    }
    return {offset >= 0 && part->resize(0) && part->seek(0), {}};
}

bool SessionData::Disk::ownsPart() const
{
    const auto name = targetName + partSuffix;
    const QFileInfo info(QDir(parent->path).filePath(name));
    if (!part || !parent->contains(info) || !info.isFile())
        return false;
#ifdef Q_OS_WIN
    // 写句柄独占写入和删除权限，关闭前名称仍指向原文件。
    return true;
#else
    struct stat held{}, named{};
    return ::fstat(part->handle(), &held) == 0 && held.st_nlink == 1 &&
           ::fstatat(parent->fd, QFile::encodeName(name).constData(), &named, AT_SYMLINK_NOFOLLOW) == 0 &&
           held.st_dev == named.st_dev && held.st_ino == named.st_ino;
#endif
}

void SessionData::Disk::closePart(bool discard)
{
    if (part && discard && ownsPart()) {
#ifdef Q_OS_WIN
        FILE_DISPOSITION_INFO disposition{TRUE};
        const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(part->handle()));
        SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, DWORD(sizeof(disposition)));
#else
        ::unlinkat(parent->fd, QFile::encodeName(targetName + partSuffix).constData(), 0);
#endif
    }
    part.reset();
}

bool SessionData::Disk::commit(const QByteArray &digest, qint64 size)
{
    if (cancelled)
        return false;
    if (hash.result() != digest) {
        closePart(true);
        return false;
    }
    if (target)
        return target->commit();
    const QFileInfo final(QDir(parent->path).filePath(targetName));
    if (!ownsPart() || !parent->contains(final) || (final.exists() && !final.isFile()) ||
        !part->flush() || part->size() != size || cancelled)
        return false;
#ifdef Q_OS_WIN
    // 持有源文件和父目录链的句柄，直到原子替换完成。Win32 在部分版本上会拒绝
    // RootDirectory 与相对名称的组合，所以直接使用已核验的规范父目录和目标末段。
    const auto absolute = final.absoluteFilePath();
    const auto path = absolute.size() < MAX_PATH ? QDir::toNativeSeparators(absolute).toStdWString()
                                                 : nativePath(absolute);
    if (path.size() > 32767)
        return false;
    const auto bytes = path.size() * sizeof(wchar_t);
    std::vector<std::byte> storage(sizeof(FILE_RENAME_INFO) + bytes);
    auto *rename = new (storage.data()) FILE_RENAME_INFO{};
    rename->ReplaceIfExists = TRUE;
    rename->RootDirectory = nullptr;
    rename->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(storage.data() + offsetof(FILE_RENAME_INFO, FileName), path.data(), bytes);
    const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(part->handle()));
    if (!SetFileInformationByHandle(handle, FileRenameInfo, rename, static_cast<DWORD>(storage.size()))) {
        const auto error = GetLastError();
        qWarning() << "FileRenameInfo" << error;
        return false;
    }
    part.reset();
    return true;
#else
    // 关闭文件流后仍持有排他锁，避免另一会话在原子替换之前接手续传文件。
    const int lock = ::fcntl(part->handle(), F_DUPFD_CLOEXEC, 0);
    if (lock < 0)
        return false;
    const auto unlock = qScopeGuard([lock] { ::close(lock); });
    closePart(false);
    return atomicReplace(parent, targetName + partSuffix, targetName);
#endif
}

SessionData::SessionData(DeviceStore &store, QObject *parent) : QObject(parent), store_(store)
{
    pump_.setSingleShot(true);
    pump_.setTimerType(Qt::PreciseTimer);
    pump_.setInterval(8);
    connect(&pump_, &QTimer::timeout, this, &SessionData::tick);
    bindTimer_.setSingleShot(true);
    bindTimer_.setInterval(8000);
    connect(&bindTimer_, &QTimer::timeout, this, &SessionData::failed);
}

SessionData::~SessionData()
{
    reset();
}

QByteArray SessionData::listen(const LanAddress &link, QHostAddress peer, QByteArray key, bool rich,
                               NetworkScope scope, bool enhanced)
{
    reset();
    if (!isAllowedBindAddress(link.address, scope) || !isAllowedPeer(peer, link, scope))
        return {};
    rich_ = rich;
    enhanced_ = enhanced;
    link_ = link;
    remote_ = std::move(peer);
    peer_ = std::move(key);
    host_ = true;
    server_ = new QTcpServer(this);
    server_->setProxy(QNetworkProxy::NoProxy);
    server_->setMaxPendingConnections(1);
    if (!server_->listen(socketAddress(link.address, link), 0) ||
        !pinToLink(server_->socketDescriptor(), link, scope)) {
        failed();
        return {};
    }
    token_ = QUuid::createUuid().toRfc4122();
    connect(server_, &QTcpServer::newConnection, this, [this, scope] {
        while (server_ && server_->hasPendingConnections()) {
            auto *socket = server_->nextPendingConnection();
            const auto source = socket->peerAddress();
            if (channel_ || (scope == NetworkScope::DirectLinkOnly && source != remote_) ||
                !isAllowedPeer(source, link_, scope) || !pinToLink(socket->socketDescriptor(), link_, scope)) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            attach(socket, true);
            channel_->start();
        }
    });
    bindTimer_.start();
    return QByteArray("B") + number(server_->serverPort()) + token_;
}

void SessionData::join(const LanAddress &link, QHostAddress peer, QByteArray key, const QByteArray &offer,
                       bool rich, NetworkScope scope, bool enhanced)
{
    if (offer.size() != 19 || offer[0] != 'B' || !isAllowedPeer(peer, link, scope) || !field<quint16>(offer, 1) ||
        channel_ || bound_)
        return;
    reset();
    rich_ = rich;
    enhanced_ = enhanced;
    peer_ = std::move(key);
    remote_ = std::move(peer);
    link_ = link;
    token_ = offer.mid(3);
    auto *socket = new QTcpSocket(this);
    if (!bindLanClient(*socket, link, scope)) {
        socket->deleteLater();
        return failed();
    }
    attach(socket, false);
    connect(socket, &QTcpSocket::connected, channel_, &TrustedChannel::start);
    bindTimer_.start();
    socket->connectToHost(socketAddress(remote_, link), field<quint16>(offer, 1));
}

bool SessionData::bindInternet(SessionTransport &transport, const QByteArray &token)
{
    const auto info = transport.info();
    if (!info.control || !info.internet() || token.size() != 16 || info.binding.size() != 32 ||
        !store_.peers().contains(info.peerKey))
        return false;
    reset();
    auto *stream = transport.openData(token);
    if (!stream)
        return false;
    internet_ = rich_ = enhanced_ = true;
    peer_ = info.peerKey;
    host_ = info.host;
    token_ = token;
    const auto context = QCryptographicHash::hash("wan/data/" + info.binding + token, QCryptographicHash::Sha256);
    attach(stream, host_, context);
    bindTimer_.start();
    channel_->start();
    return channel_ != nullptr;
}

void SessionData::attach(QIODevice *socket, bool server, const QByteArray &binding)
{
    channel_ =
        new TrustedChannel(socket, store_, peer_, this,
                           server ? TrustedChannel::Mode::DataServer : TrustedChannel::Mode::DataClient, binding, server);
    connect(channel_, &TrustedChannel::closed, this, &SessionData::failed);
    connect(channel_, &TrustedChannel::message, this, &SessionData::handle);
    connect(channel_, &TrustedChannel::authenticated, this, [this] {
        if (!host_)
            send("h" + token_);
    });
}

bool SessionData::send(const QByteArray &frame)
{
    if (channel_ && channel_->send(frame))
        return true;
    failed();
    return false;
}

void SessionData::failed()
{
    reset();
    emit notice(tr("剪贴板与文件连接已中断。重新连接桌面可恢复。"));
}

void SessionData::reset()
{
    pump_.stop();
    bindTimer_.stop();
    if (server_) {
        server_->close();
        server_->deleteLater();
        server_ = nullptr;
    }
    if (channel_) {
        auto *old = std::exchange(channel_, nullptr);
        old->disconnect(this);
        old->stop({});
        old->deleteLater();
    }
    internet_ = bound_ = host_ = localClip_ = peerClip_ = rich_ = enhanced_ = false;
    clearClipboard();
    clearFile();
    if (diskWorker_) {
        // 等已排队的关闭操作完成后再退出事件循环，下一连接按需重建磁盘线程。
        QMetaObject::invokeMethod(diskWorker_, [] {}, Qt::BlockingQueuedConnection);
        diskThread_.quit();
        diskThread_.wait();
        diskWorker_ = nullptr;
    }
    activity_.invalidate();
    resumedBytes_ = 0;
    itemCount_ = completed_ = 0;
    token_.clear();
    peer_.clear();
    revision_ = 0;
    writer_.clear();
    emit changed();
}

void SessionData::clearClipboard()
{
    incomingClip_.clear();
    outgoingClip_.clear();
    startClip_ = inImage_ = outImage_ = false;
    clipOffset_ = expectedClipBytes_ = 0;
    receivingClip_ = pendingClip_ = 0;
    emit clipboardSettled();
}

void SessionData::enableClipboard(bool enable)
{
    if (!bound_ || enable == localClip_)
        return;
    localClip_ = enable;
    if (!enable)
        clearClipboard();
    if (send(enable ? "E" : "e"))
        emit changed();
}

void SessionData::copyText(const QString &text)
{
    if (!clipboardEnabled())
        return;
    auto bytes = text.size() <= maxTextBytes ? text.toUtf8() : QByteArray{};
    if (text.size() > maxTextBytes || bytes.size() > maxTextBytes) {
        discardLocalCopy();
        emit notice(tr("文字超过 1 MiB，可保存成文件发送。"));
        return;
    }
    if (!beginCopy(false))
        return;
    outgoingClip_ = std::move(bytes);
    startClip_ = true;
    tick();
}

quint64 SessionData::beginCopy(bool image)
{
    if (!clipboardEnabled())
        return 0;
    if (pendingClip_ && rich_ && !send("w" + number(pendingClip_)))
        return 0;
    if (receivingClip_ && rich_ && !send("x" + number(receivingClip_)))
        return 0;
    writer_ = store_.publicKey();
    receivingClip_ = 0;
    incomingClip_.clear();
    outgoingClip_.clear();
    startClip_ = false;
    outImage_ = image;
    inImage_ = false;
    clipOffset_ = 0;
    pendingClip_ = ++revision_;
    return pendingClip_;
}

void SessionData::discardLocalCopy()
{
    if (pendingClip_ && rich_)
        send("w" + number(pendingClip_));
    if (receivingClip_ && rich_)
        send("x" + number(receivingClip_));
    emit clipboardRejected();
    clearClipboard();
}

quint64 SessionData::beginImage()
{
    const auto rev = rich_ ? beginCopy(true) : 0;
    if (rev)
        emit changed();
    return rev;
}

void SessionData::encodedImage(quint64 rev, QByteArray png)
{
    if (!rev || rev != pendingClip_ || !outImage_ || !clipboardEnabled())
        return;
    if (png.isEmpty() || png.size() > maxImageBytes) {
        discardLocalCopy();
        emit notice(tr("截图超出限制或无法编码，可作为文件发送。"));
        return;
    }
    outgoingClip_ = std::move(png);
    startClip_ = true;
    tick();
}

void SessionData::finishImage(quint64 rev, bool applied)
{
    if (!expectsImage(rev))
        return;
    receivingClip_ = 0;
    if (!applied)
        emit clipboardRejected();
    send((applied ? QByteArray("k") : QByteArray("x")) + number(rev));
    emit clipboardSettled();
    if (!applied)
        emit notice(tr("未能将收到的截图写入剪贴板。"));
}

void SessionData::handle(const QByteArray &f)
{
    if (f.isEmpty() || f.size() > TrustedChannel::maxDataFrame)
        return failed();
    if (!bound_) {
        if (token_.size() != 16 || f != "h" + token_)
            return failed();
        if (host_ && !send(f))
            return;
        bound_ = true;
        bindTimer_.stop();
        if (server_)
            server_->close();
        token_.clear();
        emit changed();
        return;
    }
    if (f == "E" || f == "e") {
        peerClip_ = f == "E";
        if (!peerClip_)
            clearClipboard();
        emit changed();
        return;
    }
    const char op = f[0];
    if (op == 'b' || op == 't' || op == 'k' || (rich_ && (op == 'g' || op == 'x' || op == 'w')))
        return handleClipboard(f);
    handleFile(f);
}

void SessionData::handleClipboard(const QByteArray &f)
{
    if (!clipboardEnabled())
        return;
    if (f.size() < 9)
        return failed();
    const char op = f[0];
    const auto rev = field<quint64>(f, 1);
    if (op == 'k' || op == 'x' || op == 'w') {
        if (f.size() != 9 || !rev)
            return failed();
        if (op == 'w') {
            if (receivingClip_ != rev)
                return;
            receivingClip_ = 0;
            incomingClip_.clear();
            emit clipboardRejected();
        } else {
            if (pendingClip_ != rev)
                return;
            pendingClip_ = 0;
            outgoingClip_.clear();
            startClip_ = false;
            if (op == 'x')
                emit clipboardRejected();
        }
        emit clipboardSettled();
        return;
    }
    if (op == 'b' || op == 'g') {
        const bool image = op == 'g';
        if (f.size() != 13 || !rev || rev == std::numeric_limits<quint64>::max())
            return failed();
        const auto size = field<quint32>(f, 9);
        if (size > quint32(image ? maxImageBytes : maxTextBytes) || (image && !size))
            return failed();
        if (rev < revision_ || (rev == revision_ && peer_ <= writer_))
            return;
        if (pendingClip_)
            emit clipboardRejected();
        pendingClip_ = 0;
        startClip_ = false;
        outgoingClip_.clear();
        writer_ = peer_;
        revision_ = receivingClip_ = rev;
        inImage_ = image;
        incomingClip_.clear();
        expectedClipBytes_ = int(size);
        incomingClip_.reserve(expectedClipBytes_);
        if (image)
            emit changed();
    } else {
        if (rev != receivingClip_ || !receivingClip_)
            return;
        if (f.size() <= 9 || f.size() - 9 > expectedClipBytes_ - incomingClip_.size())
            return failed();
        incomingClip_.append(f.constData() + 9, f.size() - 9);
    }
    if (incomingClip_.size() != expectedClipBytes_)
        return;
    auto content = std::exchange(incomingClip_, {});
    expectedClipBytes_ = 0;
    if (inImage_) {
        emit clipboardImage(rev, content);
        return; // The receiver acknowledges only after decoding and installing the image.
    }
    const auto value = QString::fromUtf8(content);
    if (value.toUtf8() != content)
        return failed();
    receivingClip_ = 0;
    emit clipboardText(value);
    send("k" + number(rev));
    emit clipboardSettled();
}

void SessionData::disk(Operation work, std::function<void(DiskResult)> finish)
{
    if (!diskWorker_) {
        diskWorker_ = new QObject;
        diskWorker_->moveToThread(&diskThread_);
        connect(&diskThread_, &QThread::finished, diskWorker_, &QObject::deleteLater);
        diskThread_.start(QThread::LowPriority);
    }
    auto job = file_;
    diskBusy_ = true;
    QMetaObject::invokeMethod(
        diskWorker_,
        [this, job, work = std::move(work), finish = std::move(finish)] {
            if (job->cancelled)
                return;
            auto result = work(*job);
            QMetaObject::invokeMethod(
                this,
                [this, job, result = std::move(result), finish]() mutable {
                    if (job != file_ || job->cancelled)
                        return;
                    diskBusy_ = false;
                    finish(std::move(result));
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

void SessionData::beginTransfer(FileState state, QByteArray id, bool directory)
{
    file_ = std::make_shared<Disk>();
    fileState_ = state;
    id_ = std::move(id);
    directory_ = directory;
    phase_ = Phase::Offer;
    resumedBytes_ = 0;
    itemCount_ = completed_ = 0;
}

void SessionData::clearFile(bool discardPart)
{
    if (file_) {
        file_->cancelled = true;
        auto old = std::exchange(file_, {});
        if (diskWorker_)
            QMetaObject::invokeMethod(
                diskWorker_,
                [old, discardPart] {
                    old->closePart(discardPart);
                    old->source.reset();
                    old->target.reset();
                    old->parent.reset();
                    old->root.reset();
                },
                Qt::QueuedConnection);
    }
    fileState_ = NoFile;
    phase_ = Phase::Offer;
    id_.clear();
    name_.clear();
    entryPath_.clear();
    afterResume_.clear();
    total_ = progress_ = awaiting_ = 0;
    entryBase_ = entrySize_ = requestedOffset_ = 0;
    diskBusy_ = directory_ = false;
    // 完成后的条目数与续传字节数可供查询，下次提议时清零。
}

void SessionData::cancelFile()
{
    if (fileState_ == NoFile)
        return;
    auto id = id_;
    clearFile(true);
    if (bound_)
        send("X" + id);
    emit changed();
}

void SessionData::fileError(const QString &reason)
{
    cancelFile();
    emit notice(reason);
}

void SessionData::offerFile(const QString &path)
{
    if (!bound_ || fileState_ != NoFile || path.isEmpty())
        return;
    const auto leaf = QFileInfo(path).fileName();
    if (enhanced_ && !safeLeaf(leaf)) {
        emit notice(tr("文件名不适合跨平台传输。"));
        return;
    }
    beginTransfer(Offering, QUuid::createUuid().toRfc4122(), false);
    name_ = enhanced_ ? leaf : safeName(leaf);
    disk(
        [path](Disk &d) -> DiskResult {
            d.source = std::make_unique<QFile>(path);
            const bool ok =
                QFileInfo(path).isFile() && d.source->open(QIODevice::ReadOnly) && !d.source->isSequential();
            return {ok, {}, ok ? d.source->size() : -1};
        },
        [this](DiskResult r) {
            if (!r.ok || r.size < 0)
                return fileError(tr("无法读取所选文件。"));
            total_ = entrySize_ = r.size;
            send("O" + id_ + number(total_) + name_.toUtf8());
            emit changed();
        });
    emit changed();
}

void SessionData::offerDirectory(const QString &directoryPath)
{
    if (!bound_ || fileState_ != NoFile || directoryPath.isEmpty())
        return;
    if (!enhanced_) {
        emit notice(tr("对方的协议版本不支持文件夹传输。"));
        return;
    }
    const QFileInfo info(QDir::cleanPath(QFileInfo(directoryPath).absoluteFilePath()));
    if (!safeLeaf(info.fileName())) {
        emit notice(tr("文件夹名称不适合跨平台传输。"));
        return;
    }
    beginTransfer(Offering, QUuid::createUuid().toRfc4122(), true);
    name_ = info.fileName();
    disk(
        [info](Disk &d) -> DiskResult {
            const auto parent = localDirectory(info.dir().canonicalPath(), false);
            d.root = parent ? openDirectory(parent, info.fileName(), false) : Directory{};
            qint64 total = 0;
            if (!d.root || !d.scan(d.root, {}, total))
                return {false, {}};
            std::sort(d.entries.begin(), d.entries.end(),
                      [](const DirectoryItem &a, const DirectoryItem &b) { return a.path < b.path; });
            return {true, {}, total};
        },
        [this](DiskResult r) {
            if (!r.ok)
                return fileError(tr("无法安全读取文件夹，或条目数超过限制。"));
            total_ = r.size;
            itemCount_ = int(file_->entries.size());
            send("F" + id_ + number(total_) + number(quint32(itemCount_)) + name_.toUtf8());
            emit changed();
        });
    emit changed();
}

void SessionData::acceptFile(const QString &path)
{
    if (fileState_ != Offered || directory_ || diskBusy_ || path.isEmpty())
        return;
    if (enhanced_)
        return prepareTarget(path);
    disk(
        [path](Disk &d) -> DiskResult {
            d.target = std::make_unique<QSaveFile>(path);
            d.target->setDirectWriteFallback(false);
            return {d.target->open(QIODevice::WriteOnly), {}};
        },
        [this](DiskResult r) {
            if (!r.ok)
                return fileError(tr("无法在所选位置保存文件。"));
            fileState_ = Receiving;
            phase_ = Phase::Data;
            send("A" + id_);
            emit changed();
        });
}

void SessionData::acceptDirectory(const QString &targetDirectoryPath)
{
    if (fileState_ != Offered || !directory_ || diskBusy_ || targetDirectoryPath.isEmpty())
        return;
    disk(
        [targetDirectoryPath](Disk &d) -> DiskResult {
            d.root = localDirectory(targetDirectoryPath, true);
            return {bool(d.root), {}};
        },
        [this](DiskResult r) {
            if (!r.ok)
                return fileError(tr("无法安全创建目标文件夹。"));
            fileState_ = Receiving;
            phase_ = Phase::Entries;
            send("A" + id_);
            emit changed();
        });
}

void SessionData::prepareTarget(const QString &path)
{
    disk(
        [path, size = entrySize_](Disk &d) { return d.prepare(path, size); },
        [this](DiskResult r) {
            if (!r.ok)
                return fileError(tr("无法在所选位置安全保存文件。"));
            fileState_ = Receiving;
            requestedOffset_ = r.size;
            phase_ = r.size ? Phase::ResumeReply : Phase::Data;
            if (r.size)
                send("R" + id_ + number(quint64(r.size)) + r.data);
            else
                send("A" + id_);
            emit changed();
        });
}

void SessionData::receiveOffer(const QByteArray &f)
{
    const bool directory = f[0] == 'F';
    const auto id = f.mid(1, 16);
    if (fileState_ != NoFile || (directory && !enhanced_)) {
        if (enhanced_ && id == id_)
            return fileError(tr("收到重复的传输提议。"));
        send("X" + id);
        return;
    }
    if (!enhanced_ && (f.size() < 26 || f.size() > 1049 || field<qint64>(f, 17) < 0))
        return failed();
    beginTransfer(Offered, id, directory);
    if (enhanced_) {
        const auto name = wirePath(f, directory ? 29 : 25);
        if (!name || name->contains(u'/') || field<qint64>(f, 17) < 0)
            return fileError(tr("文件提议含有无效的名称或大小。"));
        name_ = *name;
        if (directory) {
            const auto count = field<quint32>(f, 25);
            if (count > maxItems || (!count && field<qint64>(f, 17) != 0))
                return fileError(tr("文件夹条目数与传输大小无效。"));
            itemCount_ = int(count);
        }
    } else {
        name_ = safeName(QString::fromUtf8(f.mid(25)));
    }
    total_ = field<qint64>(f, 17);
    entrySize_ = directory ? 0 : total_;
    emit changed();
}

void SessionData::nextEntry()
{
    if (completed_ == itemCount_) {
        phase_ = Phase::FinishAck;
        send("Y" + id_ + number(quint32(itemCount_)));
        return;
    }
    // 清单在后台排序完成后只读；每次只打开当前子文件。
    const auto item = file_->entries.at(completed_);
    entryPath_ = item.path;
    entryBase_ = progress_;
    entrySize_ = item.size;
    if (item.directory) {
        phase_ = Phase::DirectoryAck;
        send("M" + id_ + entryPath_.toUtf8());
    } else {
        phase_ = Phase::FileAccept;
        disk(
            [item](Disk &d) -> DiskResult {
                const auto parent = entryParent(d.root, item.sourcePath, false);
                d.source = parent ? openRegular(parent, item.sourcePath.section(u'/', -1), false) : nullptr;
                d.hash.reset();
                return {d.source && d.source->size() == item.size, {}};
            },
            [this](DiskResult r) {
                if (!r.ok)
                    return fileError(tr("源文件已改变或无法安全读取。"));
                send("N" + id_ + number(entrySize_) + entryPath_.toUtf8());
            });
    }
}

void SessionData::receiveEntry(const QByteArray &f)
{
    const bool directory = f[0] == 'M';
    const auto path = wirePath(f, directory ? 17 : 25);
    if (!path || completed_ >= itemCount_)
        return fileError(tr("文件夹条目路径或数量无效。"));
    entryPath_ = *path;
    entryBase_ = progress_;
    if (directory) {
        disk(
            [relative = *path](Disk &d) -> DiskResult {
                if (!d.recordEntry(relative))
                    return {false, {}};
                const auto parent = entryParent(d.root, relative, true);
                return {parent && openDirectory(parent, relative.section(u'/', -1), true), {}};
            },
            [this](DiskResult r) {
                if (!r.ok)
                    return fileError(tr("无法安全创建子目录。"));
                ++completed_;
                send("m" + id_);
                emit changed();
            });
    } else {
        const auto size = field<quint64>(f, 17);
        if (size > quint64(total_ - progress_))
            return fileError(tr("子文件大小超过文件夹剩余字节数。"));
        entrySize_ = qint64(size);
        prepareTarget(*path);
    }
    emit changed();
}

void SessionData::acceptOffset(quint64 offset, const QByteArray &digest)
{
    if (!offset || offset >= quint64(entrySize_))
        return fileError(tr("对方请求的续传位置超出文件范围。"));
    disk(
        [offset, digest](Disk &d) -> DiskResult {
            const auto actual = d.hashPrefix(*d.source, qint64(offset));
            if (actual.isEmpty())
                return {false, {}};
            if (actual == digest)
                return {true, {}, qint64(offset)};
            d.hash.reset();
            return {d.source->seek(0), {}};
        },
        [this](DiskResult r) {
            if (!r.ok)
                return fileError(tr("无法校验源文件的续传前缀。"));
            fileState_ = Sending;
            phase_ = Phase::Data;
            progress_ = awaiting_ = entryBase_ + r.size;
            resumedBytes_ += r.size;
            if (send("r" + id_ + number(quint64(r.size)))) {
                pump_.start();
                emit progressChanged();
                emit changed();
            }
        });
}

void SessionData::applyOffset(quint64 offset)
{
    if (offset != 0 && offset != quint64(requestedOffset_))
        return fileError(tr("对方确认的续传位置无效。"));
    phase_ = Phase::Positioning;
    disk(
        [size = qint64(offset)](Disk &d) -> DiskResult {
            if (!size)
                d.hash.reset();
            return {d.ownsPart() && d.part->size() >= size && d.part->resize(size) && d.part->seek(size), {}, size};
        },
        [this](DiskResult r) {
            if (!r.ok)
                return fileError(tr("无法定位续传文件。"));
            progress_ = entryBase_ + r.size;
            resumedBytes_ += r.size;
            requestedOffset_ = 0;
            phase_ = Phase::Data;
            auto next = std::exchange(afterResume_, {});
            emit progressChanged();
            if (!next.isEmpty())
                handleFile(next);
        });
}

void SessionData::completeTransfer()
{
    const bool received = fileState_ == Receiving;
    const auto message = (received ? tr("已校验并保存 %1。") : tr("对方已校验并保存 %1。")).arg(name_);
    if (received && !send("H" + id_))
        return;
    clearFile();
    emit changed();
    emit notice(message);
}

void SessionData::handleFile(const QByteArray &f)
{
    if (f.size() < 17)
        return failed();
    const char op = f[0];
    if (op == 'O' || op == 'F')
        return receiveOffer(f);
    if (fileState_ == NoFile || f.mid(1, 16) != id_)
        return; // 取消后仍可能收到已经排队的旧帧。
    if (op == 'X' && f.size() == 17) {
        clearFile(true);
        emit changed();
        emit notice(tr("对方已取消文件传输。"));
        return;
    }
    // 确认偏移和第一个数据块可能在同一次网络读取中抵达。停等协议最多允许暂存一帧。
    if (phase_ == Phase::Positioning && afterResume_.isEmpty() &&
        ((op == 'D' && f.size() > 17 && f.size() <= 17 + chunk) || (op == 'Z' && f.size() == 49))) {
        afterResume_ = f;
        return;
    }
    if (diskBusy_)
        return fileError(tr("文件传输状态无效，已取消。"));
    const bool offer = fileState_ == Offering && phase_ == Phase::Offer;
    const bool entry = fileState_ == Sending && phase_ == Phase::FileAccept;
    if (op == 'A' && f.size() == 17 && (offer || entry)) {
        fileState_ = Sending;
        if (offer && directory_)
            nextEntry();
        else {
            phase_ = Phase::Data;
            pump_.start();
        }
        emit changed();
    } else if (op == 'R' && enhanced_ && f.size() == 57 && ((offer && !directory_) || entry)) {
        acceptOffset(field<quint64>(f, 17), f.mid(25));
    } else if (op == 'r' && f.size() == 25 && phase_ == Phase::ResumeReply) {
        applyOffset(field<quint64>(f, 17));
    } else if ((op == 'N' || op == 'M') && phase_ == Phase::Entries) {
        receiveEntry(f);
    } else if (((op == 'm' && phase_ == Phase::DirectoryAck) || (op == 'h' && phase_ == Phase::FileAck)) &&
               f.size() == 17) {
        ++completed_;
        nextEntry();
        emit changed();
    } else if (op == 'Y' && f.size() == 21 && phase_ == Phase::Entries && completed_ == itemCount_ &&
               field<quint32>(f, 17) == quint32(completed_) && progress_ == total_) {
        completeTransfer();
    } else if (op == 'P' && f.size() == 25 && fileState_ == Sending && phase_ == Phase::Data &&
               awaiting_ > progress_ && field<qint64>(f, 17) == awaiting_) {
        progress_ = awaiting_;
        pump_.start();
        emit progressChanged();
    } else if (op == 'D' && fileState_ == Receiving && phase_ == Phase::Data && f.size() > 17 &&
               f.size() - 17 <= qMin<qint64>(chunk, entryBase_ + entrySize_ - progress_)) {
        disk(
            [data = f.mid(17)](Disk &d) -> DiskResult {
                QFileDevice *out = d.part ? static_cast<QFileDevice *>(d.part.get()) : d.target.get();
                if (out->write(data) != data.size())
                    return {false, {}};
                d.hash.addData(data);
                return {true, {}, data.size()};
            },
            [this](DiskResult r) {
                if (!r.ok)
                    return fileError(tr("写入文件失败。"));
                progress_ += r.size;
                if (send("P" + id_ + number(progress_)))
                    emit progressChanged();
            });
    } else if (op == 'Z' && f.size() == 49 && fileState_ == Receiving && phase_ == Phase::Data &&
               progress_ == entryBase_ + entrySize_) {
        disk(
            [digest = f.mid(17), size = entrySize_](Disk &d) -> DiskResult { return {d.commit(digest, size), {}}; },
            [this](DiskResult r) {
                if (!r.ok)
                    return fileError(tr("文件校验或保存失败。"));
                if (!directory_)
                    return completeTransfer();
                ++completed_;
                phase_ = Phase::Entries;
                send("h" + id_);
                emit changed();
            });
    } else if (op == 'H' && f.size() == 17 && phase_ == Phase::FinishAck) {
        completeTransfer();
    } else {
        fileError(tr("文件传输状态无效，已取消。"));
    }
}

void SessionData::tick()
{
    if (!bound_)
        return;
    if (channel_->pendingBytes() > chunk) {
        pump_.start();
        return;
    }
    if (startClip_) {
        startClip_ = false;
        if (!send((outImage_ ? QByteArray("g") : QByteArray("b")) + number(pendingClip_) +
                  number(quint32(outgoingClip_.size()))))
            return;
    }
    if (clipOffset_ < outgoingClip_.size()) {
        const auto part = outgoingClip_.mid(clipOffset_, chunk);
        if (!send("t" + number(pendingClip_) + part))
            return;
        clipOffset_ += int(part.size());
        if (clipOffset_ == outgoingClip_.size())
            outgoingClip_.clear();
        pump_.start();
        return;
    }
    if (fileState_ != Sending || phase_ != Phase::Data || diskBusy_ || awaiting_ != progress_)
        return;
    const bool busy = activity_.isValid() && activity_.elapsed() < 400;
    const auto size = qMin<qint64>(busy ? chunk / 4 : chunk, entryBase_ + entrySize_ - progress_);
    disk(
        [size](Disk &d) -> DiskResult {
            if (!size)
                return {d.source->atEnd(), d.hash.result()};
            auto data = d.source->read(size);
            if (data.size() != size)
                return {false, {}};
            d.hash.addData(data);
            return {true, std::move(data)};
        },
        [this, size](DiskResult r) {
            if (!r.ok)
                return fileError(tr("源文件已改变或无法继续读取。"));
            if (!size) {
                phase_ = directory_ ? Phase::FileAck : Phase::FinishAck;
                send("Z" + id_ + r.data);
            } else {
                awaiting_ = progress_ + r.data.size();
                send("D" + id_ + r.data);
            }
        });
}
} // namespace wwmm
