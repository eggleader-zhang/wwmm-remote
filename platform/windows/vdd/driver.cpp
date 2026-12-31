#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <wdf.h>
#include <iddcx.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <utility>

#include "vdd_protocol.h"

namespace {
using Microsoft::WRL::ComPtr;

constexpr UINT connectorIndex = 0;
constexpr GUID monitorContainer{0xd9b4786d, 0xb7a5, 0x45f1, {0xb2, 0xe9, 0x2d, 0xce, 0x93, 0x07, 0x88, 0x76}};

struct Mode {
    UINT width;
    UINT height;
    UINT refresh;
    bool operator==(const Mode &) const = default;
};

constexpr Mode standardModes[] = {
    {1920, 1080, 60}, {1920, 1080, 120}, {2560, 1440, 60},
    {2560, 1440, 120}, {3840, 2160, 60}, {3840, 2160, 120},
    {1600, 900, 60}, {1600, 900, 120}, {1440, 900, 60},
    {1440, 900, 120}, {1680, 1050, 60}, {1680, 1050, 120},
    {1920, 1200, 60}, {1920, 1200, 120}, {3840, 2400, 60},
    {3840, 2400, 120}, {1600, 1200, 60}, {1600, 1200, 120},
    {2048, 1536, 60}, {2048, 1536, 120}, {2752, 2064, 60},
    {2752, 2064, 120}, {3200, 2400, 60}, {3200, 2400, 120},
};

// EDID 1.4，厂商 WWM、产品 0001，基础详细时序为 1920×1080 @ 60 Hz。
constexpr std::array<BYTE, 128> baseEdid{
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x5e, 0xed, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x24, 0x01, 0x04, 0x80, 0x34, 0x1d, 0x78, 0x06, 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26,
    0x0f, 0x50, 0x54, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c,
    0x45, 0x00, 0x08, 0x22, 0x21, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x57, 0x57, 0x4d,
    0x4d, 0x20, 0x56, 0x69, 0x72, 0x74, 0x75, 0x61, 0x6c, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
    0x07, 0x38, 0x04, 0x3c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7c,
};

// 解析回调没有监视器句柄，用厂商自定义描述符保存该监视器请求的模式。
constexpr size_t requestedModeOffset = 95;

constexpr BYTE edidSum(const std::array<BYTE, 128> &edid)
{
    unsigned sum = 0;
    for (const BYTE byte : edid)
        sum += byte;
    return static_cast<BYTE>(sum);
}
static_assert(edidSum(baseEdid) == 0);

Mode displayMode(UINT width, UINT height, UINT refresh)
{
    return {std::clamp(width, WWMM_VDD_MIN_WIDTH, WWMM_VDD_MAX_WIDTH),
            std::clamp(height, WWMM_VDD_MIN_HEIGHT, WWMM_VDD_MAX_HEIGHT),
            std::clamp(refresh, WWMM_VDD_MIN_REFRESH, WWMM_VDD_MAX_REFRESH)};
}

std::array<BYTE, 128> makeEdid(const Mode &mode)
{
    auto edid = baseEdid;
    edid[requestedModeOffset] = static_cast<BYTE>(mode.width);
    edid[requestedModeOffset + 1] = static_cast<BYTE>(mode.width >> 8);
    edid[requestedModeOffset + 2] = static_cast<BYTE>(mode.height);
    edid[requestedModeOffset + 3] = static_cast<BYTE>(mode.height >> 8);
    edid[requestedModeOffset + 4] = static_cast<BYTE>(mode.refresh);
    edid.back() = 0;
    edid.back() = static_cast<BYTE>(0u - edidSum(edid));
    return edid;
}

DISPLAYCONFIG_VIDEO_SIGNAL_INFO signalInfo(const Mode &mode, bool monitorMode)
{
    DISPLAYCONFIG_VIDEO_SIGNAL_INFO signal{};
    signal.activeSize = {mode.width, mode.height};
    if (mode.width == 1920 && mode.height == 1080) {
        signal.totalSize = {2200, 1125};
    } else {
        // 虚拟时序保留水平和垂直消隐，像素时钟按含消隐的总尺寸计算。
        const UINT horizontalBlanking = ((mode.width / 5 + 7) / 8) * 8;
        signal.totalSize = {mode.width + horizontalBlanking, mode.height + mode.height / 20 + 8};
    }
    signal.vSyncFreq = {mode.refresh, 1};
    signal.hSyncFreq = {signal.totalSize.cy * mode.refresh, 1};
    signal.pixelRate = static_cast<UINT64>(signal.totalSize.cx) * signal.hSyncFreq.Numerator;
    signal.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    signal.AdditionalSignalInfo.videoStandard = 255;
    signal.AdditionalSignalInfo.vSyncFreqDivider = monitorMode ? 0 : 1;
    return signal;
}

template<typename Item, typename MakeItem>
NTSTATUS writeModes(const Mode &preferred, UINT capacity, Item *items, UINT &count, MakeItem makeItem)
{
    count = 1;
    for (const auto &mode : standardModes)
        count += mode != preferred;
    if (!capacity)
        return STATUS_SUCCESS;
    if (capacity < count || !items)
        return STATUS_BUFFER_TOO_SMALL;
    UINT index = 0;
    items[index++] = makeItem(preferred);
    for (const auto &mode : standardModes) {
        if (mode != preferred)
            items[index++] = makeItem(mode);
    }
    return STATUS_SUCCESS;
}

IDDCX_MONITOR_MODE monitorMode(const Mode &mode, IDDCX_MONITOR_MODE_ORIGIN origin)
{
    IDDCX_MONITOR_MODE entry{};
    entry.Size = sizeof(entry);
    entry.Origin = origin;
    entry.MonitorVideoSignalInfo = signalInfo(mode, true);
    return entry;
}

LUID defaultRenderAdapter()
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return {};
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, &adapter)))
            return {};
        DXGI_ADAPTER_DESC1 description{};
        if (SUCCEEDED(adapter->GetDesc1(&description)) && !(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            return description.AdapterLuid;
    }
}

void setRenderAdapter(IDDCX_ADAPTER adapter, LUID luid)
{
    if (IDD_IS_FUNCTION_AVAILABLE(IddCxAdapterSetRenderAdapter)) {
        IDARG_IN_ADAPTERSETRENDERADAPTER args{};
        args.PreferredRenderAdapter = luid;
        IddCxAdapterSetRenderAdapter(adapter, &args);
    }
}

ComPtr<ID3D11Device> createRenderDevice(LUID luid)
{
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D11Device> device;
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) &&
        SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, nullptr, 0,
                                    D3D11_SDK_VERSION, &device, nullptr, nullptr)))
        return device;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                    D3D11_SDK_VERSION, &device, nullptr, nullptr)))
        return device;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0,
                                    D3D11_SDK_VERSION, &device, nullptr, nullptr)))
        return device;
    return {};
}

class SwapChainProcessor {
  public:
    SwapChainProcessor(const IDARG_IN_SETSWAPCHAIN &args, ComPtr<IDXGIDevice> device)
        : swapChain_(args.hSwapChain), available_(args.hNextSurfaceAvailable), device_(std::move(device)) {}

    bool start()
    {
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stop_)
            thread_ = CreateThread(nullptr, 0, run, this, 0, nullptr);
        return thread_ != nullptr;
    }

    ~SwapChainProcessor()
    {
        if (thread_) {
            SetEvent(stop_);
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
        }
        if (stop_)
            CloseHandle(stop_);
    }

  private:
    static DWORD WINAPI run(void *context)
    {
        auto &processor = *static_cast<SwapChainProcessor *>(context);
        processor.consumeFrames();
        // 交还交换链所有权，允许系统在渲染错误后分配新链。
        WdfObjectDelete(reinterpret_cast<WDFOBJECT>(processor.swapChain_));
        return 0;
    }

    void consumeFrames()
    {
        IDARG_IN_SWAPCHAINSETDEVICE args{};
        args.pDevice = device_.Get();
        if (FAILED(IddCxSwapChainSetDevice(swapChain_, &args)))
            return;
        const HANDLE events[]{stop_, available_};
        while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
            IDARG_OUT_RELEASEANDACQUIREBUFFER frame{};
            const auto result = IddCxSwapChainReleaseAndAcquireBuffer(swapChain_, &frame);
            if (result == E_PENDING) {
                if (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
                    return;
                continue;
            }
            if (FAILED(result))
                return;
            if (frame.MetaData.pSurface)
                frame.MetaData.pSurface->Release();
            if (FAILED(IddCxSwapChainFinishedProcessingFrame(swapChain_)))
                return;
        }
    }

    IDDCX_SWAPCHAIN swapChain_;
    HANDLE available_;
    ComPtr<IDXGIDevice> device_;
    HANDLE stop_ = nullptr;
    HANDLE thread_ = nullptr;
};

struct MonitorContext {
    Mode preferred;
    SwapChainProcessor *processor;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MonitorContext, monitorContext);

struct FileContext {
    bool closing;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FileContext, fileContext);

struct DeviceContext {
    IDDCX_ADAPTER adapter;
    IDDCX_MONITOR monitor;
    WDFFILEOBJECT owner;
    std::array<BYTE, 128> edid;
    bool powered;
    bool adapterReady;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DeviceContext, deviceContext);

struct AdapterContext {
    DeviceContext *device;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AdapterContext, adapterContext);

// 同一把锁覆盖句柄清理、电源切换和 IOCTL。监视器回调只读取自身上下文。
SRWLOCK deviceStateLock = SRWLOCK_INIT;

class DeviceStateGuard {
  public:
    DeviceStateGuard() { AcquireSRWLockExclusive(&deviceStateLock); }
    ~DeviceStateGuard() { ReleaseSRWLockExclusive(&deviceStateLock); }
    DeviceStateGuard(const DeviceStateGuard &) = delete;
    DeviceStateGuard &operator=(const DeviceStateGuard &) = delete;
};

void stopSwapChain(IDDCX_MONITOR monitor)
{
    delete std::exchange(monitorContext(monitor)->processor, nullptr);
}

void monitorCleanup(WDFOBJECT object)
{
    stopSwapChain(reinterpret_cast<IDDCX_MONITOR>(object));
}

NTSTATUS depart(DeviceContext &state)
{
    if (!state.monitor)
        return STATUS_SUCCESS;
    const auto status = IddCxMonitorDeparture(state.monitor);
    if (NT_SUCCESS(status)) {
        // IddCx 销毁已到达的监视器并调用其清理回调。
        state.monitor = nullptr;
        state.owner = nullptr;
    }
    return status;
}

NTSTATUS attach(DeviceContext &state, WDFFILEOBJECT file, const WwmmVddAttach &request)
{
    if (state.owner)
        return STATUS_DEVICE_BUSY;
    const auto departed = depart(state);
    if (!NT_SUCCESS(departed))
        return departed;

    const auto preferred = displayMode(request.width, request.height, request.refreshHz);
    setRenderAdapter(state.adapter, request.hasAdapterLuid ? request.adapterLuid : LUID{});
    state.edid = makeEdid(preferred);
    IDDCX_MONITOR_INFO info{};
    info.Size = sizeof(info);
    info.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    info.ConnectorIndex = connectorIndex;
    info.MonitorContainerId = monitorContainer;
    info.MonitorDescription.Size = sizeof(info.MonitorDescription);
    info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
    info.MonitorDescription.DataSize = static_cast<UINT>(state.edid.size());
    info.MonitorDescription.pData = state.edid.data();

    WDF_OBJECT_ATTRIBUTES attributes{};
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MonitorContext);
    attributes.EvtCleanupCallback = monitorCleanup;
    IDARG_IN_MONITORCREATE input{};
    input.ObjectAttributes = &attributes;
    input.pMonitorInfo = &info;
    IDARG_OUT_MONITORCREATE created{};
    const auto status = IddCxMonitorCreate(state.adapter, &input, &created);
    if (!NT_SUCCESS(status))
        return status;
    monitorContext(created.MonitorObject)->preferred = preferred;
    IDARG_OUT_MONITORARRIVAL arrived{};
    const auto arrival = IddCxMonitorArrival(created.MonitorObject, &arrived);
    if (!NT_SUCCESS(arrival)) {
        WdfObjectDelete(reinterpret_cast<WDFOBJECT>(created.MonitorObject));
        return arrival;
    }
    state.monitor = created.MonitorObject;
    state.owner = file;
    return STATUS_SUCCESS;
}

NTSTATUS processControl(DeviceContext &state, WDFREQUEST request, ULONG code, ULONG_PTR &written)
{
    if (!state.powered || !state.adapterReady)
        return STATUS_DEVICE_NOT_READY;
    const auto file = WdfRequestGetFileObject(request);
    if (!file || fileContext(file)->closing)
        return STATUS_FILE_CLOSED;
    switch (code) {
    case IOCTL_WWMM_VDD_GET_VERSION: {
        void *output = nullptr;
        const auto status = WdfRequestRetrieveOutputBuffer(request, sizeof(uint32_t), &output, nullptr);
        if (!NT_SUCCESS(status))
            return status;
        std::memcpy(output, &WWMM_VDD_PROTOCOL_VERSION, sizeof(uint32_t));
        written = sizeof(uint32_t);
        return STATUS_SUCCESS;
    }
    case IOCTL_WWMM_VDD_ATTACH: {
        void *input = nullptr;
        auto status = WdfRequestRetrieveInputBuffer(request, sizeof(WwmmVddAttach), &input, nullptr);
        if (!NT_SUCCESS(status))
            return status;
        WwmmVddAttach config{};
        std::memcpy(&config, input, sizeof(config));
        void *output = nullptr;
        status = WdfRequestRetrieveOutputBuffer(request, sizeof(WwmmVddMonitor), &output, nullptr);
        if (!NT_SUCCESS(status))
            return status;
        status = attach(state, file, config);
        if (!NT_SUCCESS(status))
            return status;
        const WwmmVddMonitor monitor{connectorIndex};
        std::memcpy(output, &monitor, sizeof(monitor));
        written = sizeof(monitor);
        return STATUS_SUCCESS;
    }
    case IOCTL_WWMM_VDD_DETACH:
        return file == state.owner ? depart(state) : STATUS_SUCCESS;
    case IOCTL_WWMM_VDD_PING:
        return file == state.owner ? STATUS_SUCCESS : STATUS_DEVICE_NOT_CONNECTED;
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

void finishFile(WDFFILEOBJECT file, bool closing)
{
    const auto device = WdfFileObjectGetDevice(file);
    bool restart = false;
    {
        const DeviceStateGuard lock;
        fileContext(file)->closing = true;
        auto &state = *deviceContext(device);
        if (state.owner != file || NT_SUCCESS(depart(state)))
            return;
        if (closing) {
            // 清理和关闭都失败时让 PnP 回收适配器，避免遗留无人持有的监视器。
            state.owner = nullptr;
            state.adapterReady = false;
            restart = state.powered;
        }
    }
    if (restart)
        WdfDeviceSetFailed(device, WdfDeviceFailedAttemptRestart);
}

void fileCleanup(WDFFILEOBJECT file)
{
    finishFile(file, false);
}

void fileClose(WDFFILEOBJECT file)
{
    finishFile(file, true);
}

void handleDeviceIoControl(WDFDEVICE device, WDFREQUEST request, ULONG code)
{
    ULONG_PTR written = 0;
    NTSTATUS status = STATUS_UNSUCCESSFUL;
    {
        const DeviceStateGuard lock;
        status = processControl(*deviceContext(device), request, code, written);
    }
    WdfRequestCompleteWithInformation(request, status, written);
}

void iddDeviceIoControl(WDFDEVICE device, WDFREQUEST request, size_t, size_t, ULONG code)
{
    // IddCx 通过内部队列分派自定义 IOCTL。
    handleDeviceIoControl(device, request, code);
}

NTSTATUS adapterInitFinished(IDDCX_ADAPTER adapter, const IDARG_IN_ADAPTER_INIT_FINISHED *args)
{
    const DeviceStateGuard lock;
    auto &state = *adapterContext(adapter)->device;
    if (state.adapter != adapter)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(args->AdapterInitStatus)) {
        state.adapter = nullptr;
        return args->AdapterInitStatus;
    }
    setRenderAdapter(adapter, defaultRenderAdapter());
    state.adapterReady = true;
    return STATUS_SUCCESS;
}

NTSTATUS adapterCommitModes(IDDCX_ADAPTER, const IDARG_IN_COMMITMODES *)
{
    return STATUS_SUCCESS;
}

NTSTATUS parseMonitorDescription(const IDARG_IN_PARSEMONITORDESCRIPTION *input,
                                 IDARG_OUT_PARSEMONITORDESCRIPTION *output)
{
    const auto &description = input->MonitorDescription;
    if (description.Type != IDDCX_MONITOR_DESCRIPTION_TYPE_EDID ||
        description.DataSize != baseEdid.size() || !description.pData)
        return STATUS_INVALID_PARAMETER;

    std::array<BYTE, 128> edid{};
    std::memcpy(edid.data(), description.pData, edid.size());
    if (edidSum(edid) || !std::equal(baseEdid.begin(), baseEdid.begin() + requestedModeOffset, edid.begin()))
        return STATUS_INVALID_PARAMETER;

    const auto *mode = edid.data() + requestedModeOffset;
    const auto preferred = displayMode(mode[0] | (UINT(mode[1]) << 8), mode[2] | (UINT(mode[3]) << 8), mode[4]);
    output->PreferredMonitorModeIdx = 0;
    return writeModes(preferred, input->MonitorModeBufferInputCount, input->pMonitorModes,
                      output->MonitorModeBufferOutputCount, [](const Mode &mode) {
        return monitorMode(mode, IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR);
    });
}

NTSTATUS defaultMonitorModes(IDDCX_MONITOR monitor, const IDARG_IN_GETDEFAULTDESCRIPTIONMODES *input,
                             IDARG_OUT_GETDEFAULTDESCRIPTIONMODES *output)
{
    output->PreferredMonitorModeIdx = 0;
    return writeModes(monitorContext(monitor)->preferred, input->DefaultMonitorModeBufferInputCount,
                      input->pDefaultMonitorModes, output->DefaultMonitorModeBufferOutputCount, [](const Mode &mode) {
        return monitorMode(mode, IDDCX_MONITOR_MODE_ORIGIN_DRIVER);
    });
}

NTSTATUS queryTargetModes(IDDCX_MONITOR monitor, const IDARG_IN_QUERYTARGETMODES *input,
                          IDARG_OUT_QUERYTARGETMODES *output)
{
    return writeModes(monitorContext(monitor)->preferred, input->TargetModeBufferInputCount,
                      input->pTargetModes, output->TargetModeBufferOutputCount, [](const Mode &mode) {
        IDDCX_TARGET_MODE target{};
        target.Size = sizeof(target);
        target.TargetVideoSignalInfo.targetVideoSignalInfo = signalInfo(mode, false);
        return target;
    });
}

NTSTATUS assignSwapChain(IDDCX_MONITOR monitor, const IDARG_IN_SETSWAPCHAIN *input)
{
    stopSwapChain(monitor);
    const auto d3d = createRenderDevice(input->RenderAdapterLuid);
    ComPtr<IDXGIDevice> dxgi;
    if (!d3d || FAILED(d3d.As(&dxgi)))
        return STATUS_GRAPHICS_INDIRECT_DISPLAY_ABANDON_SWAPCHAIN;
    auto *processor = new (std::nothrow) SwapChainProcessor(*input, std::move(dxgi));
    if (!processor || !processor->start()) {
        delete processor;
        return STATUS_GRAPHICS_INDIRECT_DISPLAY_ABANDON_SWAPCHAIN;
    }
    monitorContext(monitor)->processor = processor;
    return STATUS_SUCCESS;
}

NTSTATUS unassignSwapChain(IDDCX_MONITOR monitor)
{
    stopSwapChain(monitor);
    return STATUS_SUCCESS;
}

NTSTATUS deviceD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE)
{
    const DeviceStateGuard lock;
    auto &state = *deviceContext(device);
    if (state.adapter) {
        const auto status = depart(state);
        state.powered = NT_SUCCESS(status);
        return status;
    }

    IDDCX_ENDPOINT_VERSION version{};
    version.Size = sizeof(version);
    version.MajorVer = WWMM_VDD_PROTOCOL_VERSION;
    IDDCX_ADAPTER_CAPS caps{};
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = 1;
    caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
    caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_OTHER;
    caps.EndPointDiagnostics.pEndPointFriendlyName = WWMM_VDD_DISPLAY_NAME;
    caps.EndPointDiagnostics.pEndPointManufacturerName = L"WWMM Remote";
    caps.EndPointDiagnostics.pEndPointModelName = WWMM_VDD_SERVICE_NAME;
    caps.EndPointDiagnostics.pFirmwareVersion = &version;
    caps.EndPointDiagnostics.pHardwareVersion = &version;

    WDF_OBJECT_ATTRIBUTES attributes{};
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AdapterContext);
    IDARG_IN_ADAPTER_INIT input{};
    input.WdfDevice = device;
    input.pCaps = &caps;
    input.ObjectAttributes = &attributes;
    IDARG_OUT_ADAPTER_INIT output{};
    const auto status = IddCxAdapterInitAsync(&input, &output);
    if (NT_SUCCESS(status)) {
        adapterContext(output.AdapterObject)->device = &state;
        state.adapter = output.AdapterObject;
        state.powered = true;
    }
    return status;
}

NTSTATUS deviceD0Exit(WDFDEVICE device, WDF_POWER_DEVICE_STATE targetState)
{
    const DeviceStateGuard lock;
    auto &state = *deviceContext(device);
    state.powered = false;
    if (!NT_SUCCESS(depart(state)))
        OutputDebugStringW(L"WWMM 虚拟显示器未能在电源切换前拔出。\n");
    state.owner = nullptr;
    if (targetState == WdfPowerDeviceD3Final) {
        // PnP 停止时由 IddCx 销毁适配器及仍挂在适配器下的对象。
        state.adapter = nullptr;
        state.adapterReady = false;
        state.monitor = nullptr;
    }
    return STATUS_SUCCESS;
}

NTSTATUS deviceAdd(WDFDRIVER, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS power{};
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Entry = deviceD0Entry;
    power.EvtDeviceD0Exit = deviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);

    WDF_FILEOBJECT_CONFIG files{};
    WDF_FILEOBJECT_CONFIG_INIT(&files, WDF_NO_EVENT_CALLBACK, fileClose, fileCleanup);
    WDF_OBJECT_ATTRIBUTES fileAttributes{};
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&fileAttributes, FileContext);
    WdfDeviceInitSetFileObjectConfig(init, &files, &fileAttributes);

    IDD_CX_CLIENT_CONFIG idd{};
    IDD_CX_CLIENT_CONFIG_INIT(&idd);
    idd.EvtIddCxDeviceIoControl = iddDeviceIoControl;
    idd.EvtIddCxAdapterInitFinished = adapterInitFinished;
    idd.EvtIddCxAdapterCommitModes = adapterCommitModes;
    idd.EvtIddCxParseMonitorDescription = parseMonitorDescription;
    idd.EvtIddCxMonitorGetDefaultDescriptionModes = defaultMonitorModes;
    idd.EvtIddCxMonitorQueryTargetModes = queryTargetModes;
    idd.EvtIddCxMonitorAssignSwapChain = assignSwapChain;
    idd.EvtIddCxMonitorUnassignSwapChain = unassignSwapChain;
    auto status = IddCxDeviceInitConfig(init, &idd);
    if (!NT_SUCCESS(status))
        return status;

    WDF_OBJECT_ATTRIBUTES deviceAttributes{};
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes, DeviceContext);
    WDFDEVICE device = nullptr;
    status = WdfDeviceCreate(&init, &deviceAttributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    status = IddCxDeviceInitialize(device);
    if (!NT_SUCCESS(status))
        return status;
    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_WWMM_VDD, nullptr);
}
} // 匿名命名空间

extern "C" DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG config{};
    WDF_DRIVER_CONFIG_INIT(&config, deviceAdd);
    return WdfDriverCreate(driver, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
