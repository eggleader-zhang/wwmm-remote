#include "vdd/vdd_protocol.h"
#include <cfg.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <newdev.h>
#include <objbase.h>
#include <sddl.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <io.h>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Exit = WwmmVddSetupExit;

constexpr GUID displayClass{0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
constexpr wchar_t installKey[] = L"SOFTWARE\\WWMMRemoteVirtualDisplay";
constexpr wchar_t infName[] = L"WWMMVirtualDisplay.inf";
constexpr wchar_t dllName[] = L"WWMMVirtualDisplay.dll";
constexpr wchar_t catName[] = L"wwmmvdd.cat";
constexpr wchar_t cerName[] = L"wwmmvdd.cer";
constexpr const wchar_t *storeNames[]{L"Root", L"TrustedPublisher"};

// 发布签名前写入公钥指纹，将提权工具与同一份发布载荷绑定。
const volatile char certificatePin[] =
    "WWMM-VDD-SHA256=0000000000000000000000000000000000000000000000000000000000000000";

struct Failure {
    Exit code;
    std::wstring message;
    DWORD detail;
};

[[noreturn]] void fail(Exit code, std::wstring message, DWORD detail = 0)
{
    throw Failure{code, std::move(message), detail};
}

void report(const Failure &error)
{
    if (error.detail) {
        std::fwprintf(stderr, L"%ls（Windows 错误 0x%08lX）。\n", error.message.c_str(), error.detail);
    } else {
        std::fwprintf(stderr, L"%ls。\n", error.message.c_str());
    }
}

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;
using DeviceList = std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)>;
using Certificate = std::unique_ptr<const CERT_CONTEXT, decltype(&CertFreeCertificateContext)>;
struct CertStoreDeleter {
    void operator()(HCERTSTORE store) const { CertCloseStore(store, 0); }
};
using CertStore = std::unique_ptr<void, CertStoreDeleter>;
using Thumbprint = std::array<BYTE, 20>;

fs::path executableDirectory()
{
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size())
        fail(Exit::Internal, L"无法定位驱动安装工具", GetLastError());
    path.resize(length);
    return fs::path(path).parent_path();
}

fs::path systemDirectory(bool windows)
{
    wchar_t directory[MAX_PATH]{};
    const auto length = windows ? GetWindowsDirectoryW(directory, ARRAYSIZE(directory))
                                : GetSystemDirectoryW(directory, ARRAYSIZE(directory));
    if (!length || length >= ARRAYSIZE(directory))
        fail(Exit::Internal, L"无法定位 Windows 系统目录", GetLastError());
    return fs::path(directory);
}

class ProtectedPackage {
  public:
    explicit ProtectedPackage(const fs::path &source)
    {
        GUID id{};
        wchar_t name[40]{};
        const auto guidResult = CoCreateGuid(&id);
        if (FAILED(guidResult) || !StringFromGUID2(id, name, ARRAYSIZE(name)))
            fail(Exit::Internal, L"无法生成驱动包临时目录名称", static_cast<DWORD>(guidResult));
        directory_ = systemDirectory(true) / L"Temp" / (std::wstring(L"WWMM-VDD-") + name);
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr))
            fail(Exit::Internal, L"无法配置驱动包临时目录的权限", GetLastError());
        const std::unique_ptr<void, decltype(&LocalFree)> security(descriptor, LocalFree);
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
        if (!CreateDirectoryW(directory_.c_str(), &attributes))
            fail(Exit::Internal, L"无法创建驱动包临时目录", GetLastError());

        // 从用户目录复制后再校验及安装，避免校验后的文件被替换。
        try {
            for (const auto *name : {infName, dllName, catName, cerName}) {
                if (!CopyFileW((source / name).c_str(), (directory_ / name).c_str(), TRUE)) {
                    const auto error = GetLastError();
                    fail(Exit::MissingFiles, std::wstring(L"无法读取驱动包文件 ") + name, error);
                }
            }
        } catch (...) {
            remove();
            throw;
        }
    }

    ~ProtectedPackage() { remove(); }
    const fs::path &path() const { return directory_; }

  private:
    void remove() const noexcept
    {
        try {
            std::error_code error;
            fs::remove_all(directory_, error);
            if (error)
                std::fwprintf(stderr, L"无法删除驱动包临时目录（Windows 错误 %d）。\n", error.value());
        } catch (...) {
            std::fwprintf(stderr, L"无法删除驱动包临时目录。\n");
        }
    }

    fs::path directory_;
};

Certificate loadCertificate(const fs::path &path, Exit code)
{
    std::array<BYTE, 16384> der{};
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char *>(der.data()), der.size());
    const auto size = static_cast<DWORD>(file.gcount());
    if (!file.eof() || !size)
        fail(code, L"无法读取 DER 公钥证书 wwmmvdd.cer");
    Certificate certificate(CertCreateCertificateContext(X509_ASN_ENCODING, der.data(), size),
                            CertFreeCertificateContext);
    if (!certificate)
        fail(code, L"无法解析 DER 公钥证书 wwmmvdd.cer", GetLastError());
    if (certificate->cbCertEncoded != size)
        fail(code, L"wwmmvdd.cer 含有多余的证书数据");

    constexpr auto prefixLength = std::string_view("WWMM-VDD-SHA256=").size();
    std::array<BYTE, 32> hash{};
    DWORD hashSize = static_cast<DWORD>(hash.size());
    if (!CertGetCertificateContextProperty(certificate.get(), CERT_SHA256_HASH_PROP_ID, hash.data(), &hashSize) ||
        hashSize != hash.size())
        fail(code, L"无法读取驱动证书 SHA-256 指纹", GetLastError());
    constexpr char digits[] = "0123456789abcdef";
    bool pinned = false, matches = true;
    for (size_t i = 0; i < hash.size(); ++i) {
        const auto high = certificatePin[prefixLength + 2 * i];
        const auto low = certificatePin[prefixLength + 2 * i + 1];
        pinned = pinned || high != '0' || low != '0';
        matches = matches && high == digits[hash[i] >> 4] && low == digits[hash[i] & 15];
    }
    if (pinned && !matches)
        fail(code, L"驱动证书与当前 WWMM Remote 安装工具不匹配");
    return certificate;
}

Thumbprint thumbprint(PCCERT_CONTEXT certificate, Exit code)
{
    Thumbprint value{};
    DWORD size = static_cast<DWORD>(value.size());
    if (!CertGetCertificateContextProperty(certificate, CERT_SHA1_HASH_PROP_ID, value.data(), &size) ||
        size != value.size())
        fail(code, L"无法读取驱动证书 SHA-1 指纹", GetLastError());
    return value;
}

void checkSigner(const fs::path &path, PCCERT_CONTEXT expected)
{
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(nullptr, &policy, &data);
    const auto provider = WTHelperProvDataFromStateData(data.hWVTStateData);
    const auto signer = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
    const auto cert = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
    const bool matches = cert && cert->pCert && cert->pCert->cbCertEncoded == expected->cbCertEncoded &&
        std::equal(expected->pbCertEncoded, expected->pbCertEncoded + expected->cbCertEncoded,
                   cert->pCert->pbCertEncoded);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &data);
    // 专用签名证书可以自签名，初次安装时根证书尚未受信任。
    if (!matches || (status != ERROR_SUCCESS && status != CERT_E_UNTRUSTEDROOT))
        fail(Exit::Certificate, L"驱动包签名校验失败 " + path.filename().wstring(), static_cast<DWORD>(status));
}

CertStore openStore(const wchar_t *name, Exit code)
{
    CertStore store(CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE, name));
    if (!store)
        fail(code, std::wstring(L"无法打开本机证书库 ") + name, GetLastError());
    return store;
}

PCCERT_CONTEXT findByHash(HCERTSTORE store, const Thumbprint &hash)
{
    CRYPT_HASH_BLOB blob{static_cast<DWORD>(hash.size()), const_cast<BYTE *>(hash.data())};
    return CertFindCertificateInStore(store, X509_ASN_ENCODING, 0, CERT_FIND_SHA1_HASH, &blob, nullptr);
}

bool addCertificate(HCERTSTORE store, PCCERT_CONTEXT cert, const Thumbprint &hash, const wchar_t *name)
{
    const Certificate previous(findByHash(store, hash), CertFreeCertificateContext);
    if (previous)
        return false;
    if (!CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, cert->pbCertEncoded, cert->cbCertEncoded,
                                          CERT_STORE_ADD_REPLACE_EXISTING, nullptr))
        fail(Exit::Certificate, std::wstring(L"无法导入驱动证书到本机证书库 ") + name, GetLastError());
    return true;
}

void deleteCertificate(HCERTSTORE store, const Thumbprint &hash)
{
    if (const auto cert = findByHash(store, hash)) {
        if (!CertDeleteCertificateFromStore(cert))
            fail(Exit::CertificateRemove, L"无法删除本机驱动证书", GetLastError());
    } else if (const auto error = GetLastError(); error != static_cast<DWORD>(CRYPT_E_NOT_FOUND)) {
        fail(Exit::CertificateRemove, L"无法按指纹查找本机驱动证书", error);
    }
}

void deleteCertificatesByName(HCERTSTORE store)
{
    std::vector<Thumbprint> matches;
    Certificate cert(nullptr, CertFreeCertificateContext);
    for (;;) {
        cert.reset(CertEnumCertificatesInStore(store, cert.release()));
        if (!cert)
            break;
        wchar_t subject[256]{};
        const auto length = CertGetNameStringW(cert.get(), CERT_NAME_ATTR_TYPE, 0,
                                               const_cast<char *>(szOID_COMMON_NAME), subject, ARRAYSIZE(subject));
        if (length > 1 && std::wstring_view(subject, length - 1) == WWMM_VDD_CERTIFICATE_NAME)
            matches.push_back(thumbprint(cert.get(), Exit::CertificateRemove));
    }
    if (const auto error = GetLastError(); error != static_cast<DWORD>(CRYPT_E_NOT_FOUND))
        fail(Exit::CertificateRemove, L"无法枚举本机驱动证书", error);
    for (const auto &hash : matches)
        deleteCertificate(store, hash);
}

bool hasHardwareId(HDEVINFO list, SP_DEVINFO_DATA &device)
{
    DWORD bytes = 0, type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(list, &device, SPDRP_HARDWAREID, &type, nullptr, 0, &bytes)) {
        const auto error = GetLastError();
        if (error == ERROR_INVALID_DATA || error == ERROR_NO_SUCH_DEVINST)
            return false;
        if (error != ERROR_INSUFFICIENT_BUFFER)
            fail(Exit::DeviceList, L"无法读取根设备的硬件 ID", error);
    }
    if (type != REG_MULTI_SZ || !bytes || bytes % sizeof(wchar_t))
        return false;
    std::vector<wchar_t> ids(bytes / sizeof(wchar_t));
    if (!SetupDiGetDeviceRegistryPropertyW(list, &device, SPDRP_HARDWAREID, &type,
                                           reinterpret_cast<BYTE *>(ids.data()), bytes, nullptr)) {
        const auto error = GetLastError();
        if (error == ERROR_INVALID_DATA || error == ERROR_NO_SUCH_DEVINST)
            return false;
        fail(Exit::DeviceList, L"无法读取根设备的硬件 ID", error);
    }
    auto first = ids.cbegin();
    while (first != ids.cend() && *first) {
        const auto end = std::find(first, ids.cend(), L'\0');
        if (end == ids.cend())
            break;
        if (CompareStringOrdinal(&*first, static_cast<int>(end - first), WWMM_VDD_HARDWARE_ID, -1, TRUE) == CSTR_EQUAL)
            return true;
        first = end + 1;
    }
    return false;
}

DeviceList rootDevices(DWORD flags = 0)
{
    const auto list = SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES | flags);
    if (list == INVALID_HANDLE_VALUE)
        fail(Exit::DeviceList, L"无法打开 Windows 根设备列表", GetLastError());
    return DeviceList(list, SetupDiDestroyDeviceInfoList);
}

std::vector<SP_DEVINFO_DATA> matchingDevices(HDEVINFO list)
{
    std::vector<SP_DEVINFO_DATA> devices;
    for (DWORD index = 0; ; ++index) {
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof(device);
        if (!SetupDiEnumDeviceInfo(list, index, &device)) {
            const auto error = GetLastError();
            if (error != ERROR_NO_MORE_ITEMS)
                fail(Exit::DeviceList, L"无法枚举 Windows 根设备", error);
            return devices;
        }
        if (hasHardwareId(list, device))
            devices.push_back(device);
    }
}

void registerDevice(HDEVINFO list, SP_DEVINFO_DATA &device)
{
    if (!SetupDiCreateDeviceInfoW(list, WWMM_VDD_SERVICE_NAME, &displayClass, WWMM_VDD_DISPLAY_NAME, nullptr,
                                 DICD_GENERATE_ID, &device))
        fail(Exit::DeviceCreate, L"无法创建虚拟显示器根设备", GetLastError());
    std::array<wchar_t, ARRAYSIZE(WWMM_VDD_HARDWARE_ID) + 1> ids{};
    std::copy_n(WWMM_VDD_HARDWARE_ID, ARRAYSIZE(WWMM_VDD_HARDWARE_ID), ids.begin());
    if (!SetupDiSetDeviceRegistryPropertyW(list, &device, SPDRP_HARDWAREID,
                                           reinterpret_cast<const BYTE *>(ids.data()), sizeof(ids)) ||
        !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, list, &device))
        fail(Exit::DeviceCreate, L"无法注册虚拟显示器根设备", GetLastError());
}

bool removeDevice(HDEVINFO list, SP_DEVINFO_DATA &device)
{
    SP_REMOVEDEVICE_PARAMS parameters{};
    parameters.ClassInstallHeader.cbSize = sizeof(parameters.ClassInstallHeader);
    parameters.ClassInstallHeader.InstallFunction = DIF_REMOVE;
    parameters.Scope = DI_REMOVEDEVICE_GLOBAL;
    return SetupDiSetClassInstallParamsW(list, &device, &parameters.ClassInstallHeader, sizeof(parameters)) &&
           SetupDiCallClassInstaller(DIF_REMOVE, list, &device);
}

bool markInstallation()
{
    HKEY key = nullptr;
    DWORD disposition = 0;
    const auto status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, installKey, 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY,
                                         nullptr, &key, &disposition);
    if (status != ERROR_SUCCESS)
        fail(Exit::Internal, L"无法记录虚拟显示器驱动安装状态", status);
    RegCloseKey(key);
    return disposition == REG_CREATED_NEW_KEY;
}

bool clearInstallation()
{
    const auto status = RegDeleteKeyExW(HKEY_LOCAL_MACHINE, installKey, KEY_WOW64_64KEY, 0);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
}

Exit install(const fs::path &source, bool quiet)
{
    const ProtectedPackage package(source);
    const auto certificate = loadCertificate(package.path() / cerName, Exit::Certificate);
    checkSigner(package.path() / dllName, certificate.get());
    checkSigner(package.path() / catName, certificate.get());
    const auto hash = thumbprint(certificate.get(), Exit::Certificate);
    const auto inf = package.path() / infName;
    const auto devices = rootDevices();
    const bool needsDevice = matchingDevices(devices.get()).empty();
    DeviceList createdList(nullptr, SetupDiDestroyDeviceInfoList);
    SP_DEVINFO_DATA created{};
    created.cbSize = sizeof(created);
    const std::array stores{openStore(storeNames[0], Exit::Certificate), openStore(storeNames[1], Exit::Certificate)};
    std::array<bool, ARRAYSIZE(storeNames)> imported{};
    wchar_t published[MAX_PATH]{};
    wchar_t *publishedName = nullptr;
    bool staged = false, registered = false;
    const bool newMarker = markInstallation();
    try {
        for (size_t i = 0; i < stores.size(); ++i)
            imported[i] = addCertificate(stores[i].get(), certificate.get(), hash, storeNames[i]);
        staged = SetupCopyOEMInfW(inf.c_str(), nullptr, SPOST_PATH, SP_COPY_NOOVERWRITE, published,
                                  ARRAYSIZE(published), nullptr, &publishedName);
        if (!staged && GetLastError() != ERROR_FILE_EXISTS)
            fail(Exit::Stage, L"无法将虚拟显示器驱动包导入 DriverStore", GetLastError());

        if (needsDevice) {
            const auto list = SetupDiCreateDeviceInfoList(&displayClass, nullptr);
            if (list == INVALID_HANDLE_VALUE)
                fail(Exit::DeviceCreate, L"无法打开虚拟显示器安装设备列表", GetLastError());
            createdList.reset(list);
            registerDevice(list, created);
            registered = true;
        }
        BOOL reboot = FALSE;
        const DWORD flags = INSTALLFLAG_FORCE | (quiet ? INSTALLFLAG_NONINTERACTIVE : 0);
        if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, WWMM_VDD_HARDWARE_ID, inf.c_str(), flags, &reboot))
            fail(Exit::DeviceUpdate, L"无法绑定或更新虚拟显示器驱动", GetLastError());
        return reboot ? Exit::RebootRequired : Exit::Success;
    } catch (...) {
        bool cleaned = !registered || removeDevice(createdList.get(), created);
        if (cleaned && staged)
            cleaned = publishedName && SetupUninstallOEMInfW(publishedName, 0, nullptr);
        if (cleaned) {
            for (size_t i = 0; i < stores.size(); ++i) {
                if (imported[i]) {
                    try {
                        deleteCertificate(stores[i].get(), hash);
                    } catch (const Failure &error) {
                        report(error);
                        cleaned = false;
                    }
                }
            }
        }
        if (cleaned && newMarker)
            cleaned = clearInstallation();
        if (!cleaned)
            std::fwprintf(stderr, L"驱动安装回滚未完成，可再次运行卸载命令清理。\n");
        throw;
    }
}

bool isDriverInf(const fs::path &path)
{
    const auto name = path.filename().wstring();
    if (name.size() < 8 || name.size() > 32 || _wcsnicmp(name.c_str(), L"oem", 3) != 0 ||
        _wcsicmp(name.c_str() + name.size() - 4, L".inf") != 0 ||
        !std::all_of(name.cbegin() + 3, name.cend() - 4, [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
        return false;
    const auto inf = SetupOpenInfFileW(path.c_str(), L"Display", INF_STYLE_WIN4, nullptr);
    if (inf == INVALID_HANDLE_VALUE)
        return false;
    INFCONTEXT context{};
    wchar_t catalog[MAX_PATH]{}, hardwareId[MAX_PATH]{};
    const bool matches =
        SetupFindFirstLineW(inf, L"Version", L"CatalogFile", &context) &&
        SetupGetStringFieldW(&context, 1, catalog, ARRAYSIZE(catalog), nullptr) && _wcsicmp(catalog, catName) == 0 &&
        SetupFindFirstLineW(inf, L"Models.NTamd64.10.0...18362", nullptr, &context) &&
        SetupGetStringFieldW(&context, 2, hardwareId, ARRAYSIZE(hardwareId), nullptr) &&
        _wcsicmp(hardwareId, WWMM_VDD_HARDWARE_ID) == 0;
    SetupCloseInfFile(inf);
    return matches;
}

DWORD deleteDriverPackage(const fs::path &tool, const fs::path &inf)
{
    std::wstring command = L"\"" + tool.wstring() + L"\" /delete-driver " + inf.filename().wstring() +
                           L" /uninstall /force";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(tool.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &startup, &process))
        return GetLastError();
    const Handle running(process.hProcess), thread(process.hThread);
    DWORD code = 0;
    if (WaitForSingleObject(running.get(), INFINITE) != WAIT_OBJECT_0 || !GetExitCodeProcess(running.get(), &code))
        return GetLastError();
    return code;
}

Exit uninstall(const fs::path &source)
{
    std::optional<Thumbprint> hash;
    const auto cer = source / cerName;
    const auto attributes = GetFileAttributesW(cer.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        hash = thumbprint(loadCertificate(cer, Exit::CertificateRemove).get(), Exit::CertificateRemove);
    } else if (const auto error = GetLastError(); error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
        fail(Exit::CertificateRemove, L"无法访问 wwmmvdd.cer", error);
    }

    const auto list = rootDevices();
    DWORD removalError = ERROR_SUCCESS;
    bool reboot = false;
    for (auto device : matchingDevices(list.get())) {
        if (!removeDevice(list.get(), device)) {
            const auto error = GetLastError();
            if (error != ERROR_NO_SUCH_DEVINST)
                removalError = error;
            continue;
        }
        SP_DEVINSTALL_PARAMS_W parameters{};
        parameters.cbSize = sizeof(parameters);
        if (SetupDiGetDeviceInstallParamsW(list.get(), &device, &parameters))
            reboot = reboot || (parameters.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART));
    }
    if (removalError != ERROR_SUCCESS)
        fail(Exit::DeviceRemove, L"无法移除所有虚拟显示器根设备", removalError);

    const auto pnputil = systemDirectory(false) / L"pnputil.exe";
    std::vector<fs::path> packages;
    for (const auto &entry : fs::directory_iterator(systemDirectory(true) / L"INF")) {
        if (isDriverInf(entry.path()))
            packages.push_back(entry.path());
    }
    for (const auto &path : packages) {
        const auto code = deleteDriverPackage(pnputil, path);
        if (code == ERROR_SUCCESS_REBOOT_REQUIRED) {
            reboot = true;
        } else if (code != ERROR_SUCCESS && code != ERROR_FILE_NOT_FOUND) {
            fail(Exit::PackageRemove, L"无法从 DriverStore 移除 " + path.filename().wstring(), code);
        }
    }

    for (const auto *name : storeNames) {
        const auto store = openStore(name, Exit::CertificateRemove);
        if (hash)
            deleteCertificate(store.get(), *hash);
        else
            deleteCertificatesByName(store.get());
    }
    if (!clearInstallation())
        fail(Exit::Internal, L"无法清除虚拟显示器驱动安装状态");
    return reboot ? Exit::RebootRequired : Exit::Success;
}

Exit status()
{
    const auto list = rootDevices(DIGCF_PRESENT);
    for (const auto &device : matchingDevices(list.get())) {
        ULONG state = 0, problem = 0;
        if (CM_Get_DevNode_Status(&state, &problem, device.DevInst, 0) == CR_SUCCESS &&
            (state & DN_STARTED) && !(state & DN_HAS_PROBLEM)) {
            std::fwprintf(stdout, L"虚拟显示器驱动已就绪。\n");
            return Exit::Success;
        }
    }
    const auto installed = rootDevices();
    if (matchingDevices(installed.get()).empty())
        fail(Exit::NotInstalled, L"未安装虚拟显示器驱动");
    fail(Exit::NotReady, L"虚拟显示器驱动存在异常，请检查设备管理器或重新安装驱动");
}
} // 匿名命名空间

int wmain(int argc, wchar_t **argv)
{
    _setmode(_fileno(stdout), _O_U8TEXT);
    _setmode(_fileno(stderr), _O_U8TEXT);
    try {
        if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32))
            fail(Exit::Internal, L"无法配置驱动安装工具的系统 DLL 搜索路径", GetLastError());
        if (argc == 2 && std::wstring_view(argv[1]) == L"status")
            return static_cast<int>(status());
        if (argc < 2 || argc > 3 || (argc == 3 && std::wstring_view(argv[2]) != L"--quiet"))
            fail(Exit::Usage, L"用法：wwmm-vdd-setup.exe install [--quiet]、uninstall [--quiet] 或 status");
        const std::wstring_view operation(argv[1]);
        if (operation != L"install" && operation != L"uninstall")
            fail(Exit::Usage, L"未知命令，请使用 install、uninstall 或 status");
        const bool quiet = argc == 3;
        const Handle mutex(CreateMutexW(nullptr, FALSE, L"Global\\WWMMRemoteVirtualDisplaySetup-989F10EB"));
        if (!mutex)
            fail(Exit::Internal, L"无法锁定驱动安装操作", GetLastError());
        const auto wait = WaitForSingleObject(mutex.get(), INFINITE);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
            fail(Exit::Internal, L"等待其他驱动安装操作失败", GetLastError());
        struct ReleaseMutexOnExit {
            HANDLE mutex;
            ~ReleaseMutexOnExit() { ReleaseMutex(mutex); }
        } unlock{mutex.get()};
        const auto package = executableDirectory() / L"vdd";
        const auto result = operation == L"install" ? install(package, quiet) : uninstall(package);
        if (result == Exit::RebootRequired)
            std::fwprintf(stdout, L"驱动操作已完成，请重启 Windows 以使变更生效。\n");
        else if (!quiet)
            std::fwprintf(stdout, L"%ls\n", operation == L"install" ? L"虚拟显示器驱动已安装。" : L"虚拟显示器驱动已卸载。");
        return static_cast<int>(result);
    } catch (const Failure &error) {
        report(error);
        return static_cast<int>(error.code);
    } catch (const fs::filesystem_error &error) {
        std::fwprintf(stderr, L"无法访问驱动包或系统文件（错误 %d）。\n", error.code().value());
        return static_cast<int>(Exit::Internal);
    } catch (...) {
        std::fwprintf(stderr, L"驱动安装工具遇到内部错误。\n");
        return static_cast<int>(Exit::Internal);
    }
}
