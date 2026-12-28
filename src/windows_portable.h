#pragma once
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

namespace wwmm {
struct PortableLauncher {
    QString path;
    QString digest;
    qint64 pid = 0;
    explicit operator bool() const { return !path.isEmpty(); }
};

inline const PortableLauncher &portableLauncher()
{
    // 启动器在全新的运行目录中写入本次入口信息，绝不根据下载文件名猜测版本。
    static const PortableLauncher current = []() -> PortableLauncher {
#ifdef Q_OS_WIN
        const auto dir = QCoreApplication::applicationDirPath();
        QFile marker(dir + "/wwmm-portable.json");
        if (QFileInfo::exists(dir + "/wwmm-install.id") || !marker.open(QIODevice::ReadOnly))
            return {};
        const auto json = QJsonDocument::fromJson(marker.read(256 * 1024)).object();
        const auto path = json["Path"].toString();
        const auto hash = json["SHA256"].toString();
        const auto pid = json["PID"].toInteger();
        if (QFileInfo(path).isAbsolute() && path.endsWith(".exe", Qt::CaseInsensitive) &&
            hash.size() == 64 && pid > 0)
            return {path, hash, pid};
#endif
        return {};
    }();
    return current;
}
} // 命名空间 wwmm
