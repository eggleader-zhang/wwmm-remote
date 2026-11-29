#include "device_store.h"
#include <QScopeGuard>
#include <Security/Security.h>

namespace wwmm
{
namespace
{
CFMutableDictionaryRef item(const QString &account)
{
    auto query = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
    if (!query)
        return nullptr;
    const auto label = account.toCFString();
    if (!label) {
        CFRelease(query);
        return nullptr;
    }
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("dev.wwmm.remote.pairing.v1"));
    CFDictionarySetValue(query, kSecAttrAccount, label);
    CFRelease(label);
    return query;
}
bool check(OSStatus status, QString &error)
{
    if (status == errSecSuccess)
        return true;
    error = QObject::tr("系统钥匙串不可用（%1）。").arg(status);
    return false;
}
} // namespace
VaultIO systemVault(const QString &, const QString &account)
{
    return {[account](QByteArray &out, QString &error) {
                auto query = item(account);
                if (!query)
                    return check(errSecAllocate, error);
                CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
                CFTypeRef value = nullptr;
                const auto status = SecItemCopyMatching(query, &value);
                CFRelease(query);
                const auto releaseValue = qScopeGuard([value] {
                    if (value)
                        CFRelease(value);
                });
                if (status == errSecItemNotFound) {
                    out.clear();
                    return true;
                }
                if (!check(status, error))
                    return false;
                if (!value || CFGetTypeID(value) != CFDataGetTypeID())
                    return check(errSecDecode, error);
                auto data = static_cast<CFDataRef>(value);
                out =
                    QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(data)), CFDataGetLength(data));
                if (out.isEmpty()) {
                    error = QObject::tr("钥匙串设备记录为空。");
                    return false;
                }
                return true;
            },
            [account](const QByteArray &in, QString &error) {
                auto query = item(account);
                if (!query)
                    return check(errSecAllocate, error);
                const auto releaseQuery = qScopeGuard([query] { CFRelease(query); });
                auto data = CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(in.constData()), in.size());
                if (!data)
                    return check(errSecAllocate, error);
                const auto releaseData = qScopeGuard([data] { CFRelease(data); });
                const void *keys[]{kSecValueData};
                const void *values[]{data};
                auto changes = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
                if (!changes)
                    return check(errSecAllocate, error);
                auto status = SecItemUpdate(query, changes);
                CFRelease(changes);
                if (status == errSecItemNotFound) {
                    CFDictionarySetValue(query, kSecValueData, data);
                    CFDictionarySetValue(query, kSecAttrLabel, CFSTR("WWMM Remote"));
                    status = SecItemAdd(query, nullptr);
                }
                return check(status, error);
            }};
}
} // namespace wwmm
