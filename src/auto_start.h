#pragma once
#include <QByteArray>
#include <QString>

namespace wwmm {
bool isAutoStartEnabled();
bool setAutoStartEnabled(bool enabled, QString *error = nullptr);

QByteArray macAutoStartPlist(const QString &executablePath);
bool isValidMacAutoStartPlist(const QByteArray &plistData);
bool setMacAutoStartPlistAt(const QString &plistPath, const QString &executablePath, bool enabled,
                           QString *error = nullptr);
bool readMacAutoStartPlistAt(const QString &plistPath);

QString windowsAutoStartCommand(const QString &executablePath);
bool windowsAutoStartMatches(const QString &command, const QString &executablePath);
} // 命名空间 wwmm
