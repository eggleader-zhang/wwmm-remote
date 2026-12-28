#include "auto_start.h"
#include "windows_portable.h"
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <QScopeGuard>
#include <cwchar>
#include <vector>
#endif
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStringView>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace wwmm {
namespace {
constexpr QStringView macAutoStartLabel = u"dev.wwmm.remote";
constexpr QStringView backgroundArgument = u"--background";

bool autoStartError(QString *error, const QString &message)
{
    if (error)
        *error = message;
    return false;
}

bool readNextPlistElement(QXmlStreamReader &xml)
{
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement)
            return true;
        if (token == QXmlStreamReader::EndElement)
            return false;
        if (token == QXmlStreamReader::Characters && !xml.isWhitespace()) {
            xml.raiseError();
            return false;
        }
    }
    return false;
}

QString windowsExecutablePath(const QString &executablePath)
{
    auto path = executablePath.trimmed();
    while (path.size() >= 2 && path.startsWith(u'"') && path.endsWith(u'"'))
        path = path.mid(1, path.size() - 2).trimmed();
    if (path.contains(u'"') || path.contains(u'\0'))
        return {};
    // 在所有平台上均按 Windows 规则处理路径分隔符。
    return path.replace(u'/', u'\\');
}

#ifdef Q_OS_MACOS
QString macAutoStartPath()
{
    return QDir::home().filePath(QStringLiteral("Library/LaunchAgents/dev.wwmm.remote.plist"));
}
#elif defined(Q_OS_WIN)
constexpr auto windowsRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t *windowsRunValue()
{
    return portableLauncher() ? L"WWMM Remote Portable" : L"WWMM Remote";
}

QString windowsStartPath()
{
    // 运行目录会在退出后清除，用户启用自启动时始终指向外层便携文件。
    return portableLauncher() ? portableLauncher().path : QCoreApplication::applicationFilePath();
}

QString readWindowsAutoStartCommand()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, windowsRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return {};
    const auto closeKey = qScopeGuard([key] { RegCloseKey(key); });

    DWORD type = 0, bytes = 0;
    if (RegQueryValueExW(key, windowsRunValue(), nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        type != REG_SZ || bytes <= sizeof(wchar_t) || bytes % sizeof(wchar_t) != 0)
        return {};
    std::vector<wchar_t> value(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, windowsRunValue(), nullptr, &type, reinterpret_cast<BYTE *>(value.data()), &bytes) !=
        ERROR_SUCCESS)
        return {};
    // 再次核对实际类型和长度，注册表读取成功时也可能缺少终止符。
    const auto characters = bytes / sizeof(wchar_t);
    if (type != REG_SZ || bytes % sizeof(wchar_t) != 0 || characters < 2 || characters >= value.size() ||
        value[characters - 1] != L'\0' || std::wmemchr(value.data(), L'\0', characters - 1))
        return {};
    return QString::fromWCharArray(value.data(), qsizetype(characters - 1));
}
#endif
} // 匿名命名空间

QByteArray macAutoStartPlist(const QString &executablePath)
{
    QByteArray data;
    QXmlStreamWriter xml(&data);
    xml.setAutoFormatting(true);
    xml.writeStartDocument();
    xml.writeDTD(u"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                 u"\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">");
    xml.writeStartElement(u"plist");
    xml.writeAttribute(u"version", u"1.0");
    xml.writeStartElement(u"dict");
    xml.writeTextElement(u"key", u"Label");
    xml.writeTextElement(u"string", macAutoStartLabel);
    xml.writeTextElement(u"key", u"AssociatedBundleIdentifiers");
    xml.writeStartElement(u"array");
    xml.writeTextElement(u"string", macAutoStartLabel);
    xml.writeEndElement();
    xml.writeTextElement(u"key", u"ProgramArguments");
    xml.writeStartElement(u"array");
    xml.writeTextElement(u"string", executablePath);
    xml.writeTextElement(u"string", backgroundArgument);
    xml.writeEndElement();
    xml.writeTextElement(u"key", u"RunAtLoad");
    xml.writeEmptyElement(u"true");
    xml.writeTextElement(u"key", u"ProcessType");
    xml.writeTextElement(u"string", u"Interactive");
    xml.writeTextElement(u"key", u"LimitLoadToSessionType");
    xml.writeTextElement(u"string", u"Aqua");
    xml.writeEndElement();
    xml.writeEndElement();
    xml.writeEndDocument();
    return xml.hasError() ? QByteArray{} : data;
}

bool isValidMacAutoStartPlist(const QByteArray &plistData)
{
    QXmlStreamReader xml(plistData);
    if (!readNextPlistElement(xml) || xml.name() != u"plist" ||
        !readNextPlistElement(xml) || xml.name() != u"dict")
        return false;

    bool hasLabel = false, hasRunAtLoad = false, hasProgram = false;
    while (readNextPlistElement(xml)) {
        if (xml.name() != u"key")
            return false;
        const auto key = xml.readElementText();
        if (!readNextPlistElement(xml) || xml.name() == u"key")
            return false;
        if (key == u"Label") {
            if (hasLabel || xml.name() != u"string" || xml.readElementText() != macAutoStartLabel)
                return false;
            hasLabel = true;
        } else if (key == u"RunAtLoad") {
            if (hasRunAtLoad || xml.name() != u"true" || !xml.readElementText().isEmpty())
                return false;
            hasRunAtLoad = true;
        } else if (key == u"ProgramArguments") {
            if (hasProgram || xml.name() != u"array" || !readNextPlistElement(xml) ||
                xml.name() != u"string" || xml.readElementText().trimmed().isEmpty())
                return false;
            while (readNextPlistElement(xml)) {
                if (xml.name() != u"string")
                    return false;
                xml.readElementText();
            }
            hasProgram = true;
        } else {
            xml.skipCurrentElement();
        }
    }
    if (readNextPlistElement(xml))
        return false;
    while (!xml.atEnd())
        xml.readNext();
    return !xml.hasError() && hasLabel && hasRunAtLoad && hasProgram;
}

bool setMacAutoStartPlistAt(const QString &plistPath, const QString &executablePath, bool enabled, QString *error)
{
    if (plistPath.trimmed().isEmpty() || plistPath.contains(u'\0'))
        return autoStartError(error, QObject::tr("开机自动启动配置文件路径无效。"));
    if (!enabled) {
        QFile file(plistPath);
        if (file.remove())
            return true;
        const QFileInfo info(plistPath);
        if (!info.exists() && !info.isSymbolicLink())
            return true;
        return autoStartError(error, QObject::tr("无法删除开机自动启动配置：%1").arg(file.errorString()));
    }
    if (executablePath.trimmed().isEmpty() || executablePath.contains(u'\0'))
        return autoStartError(error, QObject::tr("开机自动启动的程序路径无效。"));
    const auto data = macAutoStartPlist(executablePath);
    if (data.isEmpty())
        return autoStartError(error, QObject::tr("无法生成开机自动启动配置。"));

    const auto directory = QFileInfo(plistPath).absolutePath();
    if (!QDir().mkpath(directory))
        return autoStartError(error, QObject::tr("无法创建开机自动启动配置目录：%1").arg(directory));
    QSaveFile file(plistPath);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return autoStartError(error, QObject::tr("无法保存开机自动启动配置：%1").arg(file.errorString()));
    return true;
}

bool readMacAutoStartPlistAt(const QString &plistPath)
{
    QFile file(plistPath);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const auto data = file.readAll();
    return file.error() == QFileDevice::NoError && isValidMacAutoStartPlist(data);
}

QString windowsAutoStartCommand(const QString &executablePath)
{
    const auto path = windowsExecutablePath(executablePath);
    return path.isEmpty() ? QString{} : QStringLiteral("\"%1\" %2").arg(path, backgroundArgument);
}

bool windowsAutoStartMatches(const QString &command, const QString &executablePath)
{
    const auto text = QStringView(command).trimmed();
    if (text.isEmpty())
        return false;
    qsizetype end = 0;
    if (text.startsWith(u'"')) {
        end = text.indexOf(u'"', 1) + 1;
    } else {
        while (end < text.size() && text[end] != u' ' && text[end] != u'\t')
            ++end;
    }
    if (end == 0 || end == text.size() || (text[end] != u' ' && text[end] != u'\t') ||
        text.sliced(end).trimmed() != backgroundArgument)
        return false;
    const auto expected = windowsExecutablePath(executablePath);
    const auto actual = windowsExecutablePath(text.first(end).toString());
    return !expected.isEmpty() && actual.compare(expected, Qt::CaseInsensitive) == 0;
}

bool isAutoStartEnabled()
{
#ifdef Q_OS_MACOS
    return readMacAutoStartPlistAt(macAutoStartPath());
#elif defined(Q_OS_WIN)
    return windowsAutoStartMatches(readWindowsAutoStartCommand(), windowsStartPath());
#else
    return false;
#endif
}

bool setAutoStartEnabled(bool enabled, QString *error)
{
#ifdef Q_OS_MACOS
    return setMacAutoStartPlistAt(macAutoStartPath(), QCoreApplication::applicationFilePath(), enabled, error);
#elif defined(Q_OS_WIN)
    const auto command = enabled ? windowsAutoStartCommand(windowsStartPath()) : QString{};
    if (enabled && command.isEmpty())
        return autoStartError(error, QObject::tr("开机自动启动的程序路径无效。"));
    HKEY key = nullptr;
    const LSTATUS status = enabled ? RegCreateKeyExW(HKEY_CURRENT_USER, windowsRunKey, 0, nullptr, 0,
                                                     KEY_SET_VALUE, nullptr, &key, nullptr)
                                   : RegOpenKeyExW(HKEY_CURRENT_USER, windowsRunKey, 0, KEY_SET_VALUE, &key);
    if (!enabled && (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND))
        return true;
    if (status != ERROR_SUCCESS)
        return autoStartError(error, QObject::tr("无法打开 Windows 开机自动启动注册表项（错误码 %1）。").arg(status));
    const auto closeKey = qScopeGuard([key] { RegCloseKey(key); });

    if (enabled) {
        const auto value = command.toStdWString();
        const auto bytes = DWORD((value.size() + 1) * sizeof(wchar_t));
        const LSTATUS result = RegSetValueExW(key, windowsRunValue(), 0, REG_SZ,
                                              reinterpret_cast<const BYTE *>(value.c_str()), bytes);
        if (result == ERROR_SUCCESS)
            return true;
        return autoStartError(error, QObject::tr("无法写入 Windows 开机自动启动设置（错误码 %1）。").arg(result));
    }
    const LSTATUS result = RegDeleteValueW(key, windowsRunValue());
    if (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND)
        return true;
    return autoStartError(error, QObject::tr("无法删除 Windows 开机自动启动设置（错误码 %1）。").arg(result));
#else
    Q_UNUSED(enabled);
    return autoStartError(error, QObject::tr("当前系统不支持开机自动启动。"));
#endif
}
} // 命名空间 wwmm
