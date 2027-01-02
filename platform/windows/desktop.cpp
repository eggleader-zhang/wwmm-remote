#include "native_desktop.h"
#include "graphics_capture.h"
#include "display_target.h"
#include "pointer.h"
#include "software_video_frame.h"
#include "video_device.h"
#include "video_packets.h"
#include <windows.h>
#include <mmsystem.h>
#include <roapi.h>
#include <d3d11_1.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <QObject>
#include <QScopeGuard>
#include <QHash>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace wwmm
{
namespace
{
using Microsoft::WRL::ComPtr;
struct Failure {
    QString text;
};
void check(HRESULT hr, const char *where)
{
    if (FAILED(hr))
        throw Failure{
            QStringLiteral("%1（0x%2）").arg(QString::fromUtf8(where)).arg(quint32(hr), 8, 16, QChar('0'))};
}

struct Runtime {
    bool initialized = false;
    Runtime()
    {
        const auto init = RoInitialize(RO_INIT_MULTITHREADED);
        if (init != RPC_E_CHANGED_MODE)
            check(init, "Windows 运行时初始化失败");
        initialized = SUCCEEDED(init);
        auto hr = MFStartup(MF_VERSION);
        if (FAILED(hr)) {
            if (initialized)
                RoUninitialize();
            check(hr, "Media Foundation 启动失败");
        }
    }
    ~Runtime()
    {
        MFShutdown();
        if (initialized)
            RoUninitialize();
    }
};
class HighResTimerGuard
{
    const bool enabled_ = timeBeginPeriod(1) == TIMERR_NOERROR;

public:
    HighResTimerGuard() = default;
    HighResTimerGuard(const HighResTimerGuard &) = delete;
    HighResTimerGuard &operator=(const HighResTimerGuard &) = delete;
    ~HighResTimerGuard()
    {
        if (enabled_)
            timeEndPeriod(1);
    }
};
ComPtr<IMFMediaType> videoType(GUID subtype, QSize size, int fps = videoFps)
{
    ComPtr<IMFMediaType> mt;
    check(MFCreateMediaType(&mt), "创建视频格式失败");
    check(mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "设置视频格式失败");
    check(mt->SetGUID(MF_MT_SUBTYPE, subtype), "设置视频子类型失败");
    check(MFSetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, UINT32(size.width()), UINT32(size.height())), "设置视频尺寸失败");
    check(MFSetAttributeRatio(mt.Get(), MF_MT_FRAME_RATE, UINT32(fps), 1), "设置视频帧率失败");
    MFSetAttributeRatio(mt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    return mt;
}
void codecValue(IMFTransform *mft, const GUID &id, ULONG value, bool boolean = false)
{
    ComPtr<ICodecAPI> api;
    if (FAILED(mft->QueryInterface(IID_ICodecAPI, reinterpret_cast<void **>(api.GetAddressOf()))))
        return;
    VARIANT v{};
    if (boolean) {
        v.vt = VT_BOOL;
        v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    } else {
        v.vt = VT_UI4;
        v.ulVal = value;
    }
    api->SetValue(&id, &v);
}
constexpr UINT maxEncoderSurfaces = 8;

template <typename View>
struct SurfaceViews {
    struct Slot {
        ID3D11Texture2D *texture = nullptr; // The view retains its underlying texture.
        UINT slice = 0;
        ComPtr<View> view;
    };
    std::array<Slot, maxEncoderSurfaces> entries{};
    size_t next = 0;

    template <typename Create>
    View *get(ID3D11Texture2D *texture, UINT slice, Create create)
    {
        for (const auto &slot : entries) {
            if (slot.texture == texture && slot.slice == slice)
                return slot.view.Get();
        }
        auto &slot = entries[next];
        slot = {texture, slice, create()};
        next = (next + 1) % entries.size();
        return slot.view.Get();
    }
};

struct BlitViews {
    ID3D11Texture2D *source = nullptr;
    SurfaceViews<ID3D11VideoProcessorInputView> inputs;
    SurfaceViews<ID3D11VideoProcessorOutputView> outputs;
};

struct Gpu : D3DVideoDevice {
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGIOutput1> output;
    DXGI_OUTPUT_DESC screen{};
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11VideoProcessorEnumerator> modes;
    ComPtr<ID3D11VideoProcessor> processor;
    QSize inSize, outSize;
    int processorFps = 0;

    explicit Gpu(bool capturing, quint64 display = 0)
    {
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI 初始化失败");
        ComPtr<IDXGIAdapter> selected;
        if (capturing) {
            const auto monitor = display ? reinterpret_cast<HMONITOR>(quintptr(display))
                                         : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(monitor, &info))
                throw Failure{QStringLiteral("所选显示器已断开。")};
            screen.Monitor = monitor;
            screen.DesktopCoordinates = info.rcMonitor;
            lstrcpynW(screen.DeviceName, info.szDevice, ARRAYSIZE(screen.DeviceName));
            screen.Rotation = DXGI_MODE_ROTATION_IDENTITY;
            for (UINT a = 0; !selected; ++a) {
                ComPtr<IDXGIAdapter1> adapter;
                auto hr = factory->EnumAdapters1(a, &adapter);
                if (hr == DXGI_ERROR_NOT_FOUND)
                    break;
                check(hr, "枚举显示适配器失败");
                for (UINT i = 0;; ++i) {
                    ComPtr<IDXGIOutput> candidate;
                    hr = adapter->EnumOutputs(i, &candidate);
                    if (FAILED(hr))
                        break;
                    DXGI_OUTPUT_DESC desc{};
                    if (SUCCEEDED(candidate->GetDesc(&desc)) && desc.AttachedToDesktop &&
                        desc.Monitor == monitor) {
                        selected = adapter;
                        screen = desc;
                        // Desktop Duplication requires a video device on the output's own adapter.
                        if (SUCCEEDED(openOn(adapter.Get())))
                            candidate.As(&output);
                        break;
                    }
                }
            }
        }
        // Indirect displays can have a valid HMONITOR on a display-only adapter.
        // WGC captures that monitor using textures on a separate rendering GPU.
        if (!device)
            check(openHardware(factory.Get(), selected), "没有可用的 D3D11 硬件视频设备，请检查显卡驱动");
        if (!capturing) {
            ComPtr<IDXGIFactory2> adapterFactory;
            if (selected && SUCCEEDED(selected->GetParent(IID_PPV_ARGS(&adapterFactory))))
                factory = std::move(adapterFactory);
        }
        ComPtr<ID3D10Multithread> safe;
        check(device.As(&safe), "无法保护多线程 D3D11 设备");
        safe->SetMultithreadProtected(TRUE);
        UINT token = 0;
        check(MFCreateDXGIDeviceManager(&token, &manager), "创建硬件视频管理器失败");
        check(manager->ResetDevice(device.Get(), token), "初始化硬件视频管理器失败");
    }
    ComPtr<ID3D11Texture2D> texture(QSize size, DXGI_FORMAT format)
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = size.width();
        d.Height = size.height();
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = format;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> tex;
        check(device->CreateTexture2D(&d, nullptr, &tex), "创建 GPU 视频纹理失败");
        return tex;
    }
    void blit(BlitViews &views, ID3D11Texture2D *src, UINT slice, QSize input, ID3D11Texture2D *dst, QSize outputSize,
              bool encoding, DXGI_MODE_ROTATION rotation = DXGI_MODE_ROTATION_IDENTITY, UINT dstSlice = 0,
              VideoViewport viewport = {}, int fps = videoFps)
    {
        if (input != inSize || outputSize != outSize || fps != processorFps) {
            views = {};
            processor.Reset();
            modes.Reset();
            inSize = input;
            outSize = outputSize;
            processorFps = fps;
            D3D11_VIDEO_PROCESSOR_CONTENT_DESC d{};
            d.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
            d.InputFrameRate = {UINT(fps), 1};
            d.OutputFrameRate = d.InputFrameRate;
            d.InputWidth = input.width();
            d.InputHeight = input.height();
            d.OutputWidth = outSize.width();
            d.OutputHeight = outSize.height();
            d.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
            check(video->CreateVideoProcessorEnumerator(&d, &modes), "创建视频转换器失败");
            check(video->CreateVideoProcessor(modes.Get(), 0, &processor), "创建 GPU 色彩转换失败");
            vctx->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
            vctx->VideoProcessorSetStreamFrameFormat(processor.Get(), 0,
                                                     D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
            ComPtr<ID3D11VideoContext1> color;
            if (SUCCEEDED(vctx.As(&color))) {
                auto rgb = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
                     yuv = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
                color->VideoProcessorSetStreamColorSpace1(processor.Get(), 0, encoding ? rgb : yuv);
                color->VideoProcessorSetOutputColorSpace1(processor.Get(), encoding ? yuv : rgb);
            }
        }
        auto rot = D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY;
        if (rotation == DXGI_MODE_ROTATION_ROTATE90)
            rot = D3D11_VIDEO_PROCESSOR_ROTATION_90;
        if (rotation == DXGI_MODE_ROTATION_ROTATE180)
            rot = D3D11_VIDEO_PROCESSOR_ROTATION_180;
        if (rotation == DXGI_MODE_ROTATION_ROTATE270)
            rot = D3D11_VIDEO_PROCESSOR_ROTATION_270;
        vctx->VideoProcessorSetStreamRotation(processor.Get(), 0,
                                              rot != D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY, rot);
        // Cache slices of the current source without pinning older decoder textures.
        if (views.source != src) {
            views.inputs = {};
            views.source = src;
        }
        auto *iv = views.inputs.get(src, slice, [&] {
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
            id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            id.Texture2D.ArraySlice = slice;
            ComPtr<ID3D11VideoProcessorInputView> view;
            check(video->CreateVideoProcessorInputView(src, modes.Get(), &id, &view), "无法读取 GPU 视频面");
            return view;
        });
        auto *ov = views.outputs.get(dst, dstSlice, [&] {
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
            D3D11_TEXTURE2D_DESC target{};
            dst->GetDesc(&target);
            if (target.ArraySize > 1) {
                od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
                od.Texture2DArray.FirstArraySlice = dstSlice;
                od.Texture2DArray.ArraySize = 1;
            } else
                od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            ComPtr<ID3D11VideoProcessorOutputView> view;
            check(video->CreateVideoProcessorOutputView(dst, modes.Get(), &od, &view), "无法写入 GPU 视频面");
            return view;
        });
        const auto area = encoding ? VideoPlacement{QRect(QPoint{}, input), QRect(QPoint{}, outputSize)}
                                   : viewport.place(input, outputSize);
        auto rect = [](QRect r) -> RECT { return {r.x(), r.y(), r.x() + r.width(), r.y() + r.height()}; };
        const auto source = rect(area.source), dest = rect(area.destination);
        vctx->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &source);
        vctx->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &dest);
        D3D11_VIDEO_COLOR bg{};
        bg.RGBA.A = 1;
        vctx->VideoProcessorSetOutputBackgroundColor(processor.Get(), FALSE, &bg);
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = iv;
        check(vctx->VideoProcessorBlt(processor.Get(), ov, 0, 1, &stream), "GPU 视频转换失败");
    }
};
ComPtr<IMFSample> makeSample(IMFMediaBuffer *buf, LONGLONG time, int fps = videoFps)
{
    ComPtr<IMFSample> s;
    check(MFCreateSample(&s), "创建视频样本失败");
    check(s->AddBuffer(buf), "添加视频缓冲失败");
    check(s->SetSampleTime(time), "设置视频时间戳失败");
    check(s->SetSampleDuration(10000000 / fps), "设置视频时长失败");
    return s;
}
ComPtr<IMFSample> compressedSample(const QByteArray &data, LONGLONG time, int fps)
{
    const auto size = DWORD(data.size());
    ComPtr<IMFMediaBuffer> buffer;
    check(MFCreateMemoryBuffer(size, &buffer), "分配压缩数据缓冲失败");
    BYTE *ptr = nullptr;
    check(buffer->Lock(&ptr, nullptr, nullptr), "复制压缩数据失败");
    std::memcpy(ptr, data.constData(), size);
    check(buffer->Unlock(), "解锁压缩视频缓冲失败");
    check(buffer->SetCurrentLength(size), "设置压缩视频长度失败");
    return makeSample(buffer.Get(), time, fps);
}
struct Transform {
    ComPtr<IMFActivate> activation;
    ComPtr<IMFTransform> mft;
    ComPtr<IMFMediaEventGenerator> events;
    DWORD inID = 0, outID = 0;
    DWORD maxOutputBytes = 4 * 1024 * 1024;
    unsigned inputs = 0, outputs = 0;
    bool drainComplete = false;
    ~Transform()
    {
        if (activation)
            activation->ShutdownObject();
    }
    bool setup(IMFTransform *transform, IMFDXGIDeviceManager *manager, bool requireD3d11Aware = false)
    {
        mft = transform;
        ComPtr<IMFAttributes> attrs;
        const auto attributesResult = mft->GetAttributes(&attrs);
        if (requireD3d11Aware && (FAILED(attributesResult) || !attrs ||
                                 !MFGetAttributeUINT32(attrs.Get(), MF_SA_D3D11_AWARE, FALSE)))
            return false;
        if (SUCCEEDED(attributesResult) && attrs) {
            if (MFGetAttributeUINT32(attrs.Get(), MF_TRANSFORM_ASYNC, FALSE)) {
                check(attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE), "解锁异步硬件编解码器失败");
                check(mft.As(&events), "硬件编解码事件不可用");
            }
            attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        }
        if (manager)
            check(mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(static_cast<IUnknown *>(manager))),
                  "编解码器不接受 D3D11 设备");
        auto hr = mft->GetStreamIDs(1, &inID, 1, &outID);
        if (hr != E_NOTIMPL)
            check(hr, "获取编解码流编号失败");
        codecValue(mft.Get(), CODECAPI_AVLowLatencyMode, 1, true);
        return true;
    }
    void start()
    {
        check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "视频流启动失败");
        check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "视频会话启动失败");
    }
    void poll()
    {
        if (!events)
            return;
        for (unsigned i = 0; i < 32; ++i) {
            ComPtr<IMFMediaEvent> ev;
            auto hr = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
            if (hr == MF_E_NO_EVENTS_AVAILABLE)
                break;
            check(hr, "读取硬件视频事件失败");
            HRESULT result = S_OK;
            ev->GetStatus(&result);
            check(result, "硬件视频处理失败");
            MediaEventType event{};
            ev->GetType(&event);
            if (event == METransformNeedInput)
                ++inputs;
            else if (event == METransformHaveOutput)
                ++outputs;
            else if (event == METransformDrainComplete)
                drainComplete = true;
        }
    }
    bool inputReady() const { return !events || inputs; }
    bool submit(IMFSample *s)
    {
        auto hr = mft->ProcessInput(inID, s, 0);
        if (hr == MF_E_NOTACCEPTING)
            return false;
        check(hr, "编解码器拒绝输入");
        if (events && inputs)
            --inputs;
        return true;
    }
    // 返回 false 表示 MFT 需要更多输入。异步 MFT 每收到一个输出事件取一次输出。
    template <class Format, class Sink> bool drain(Format change, Sink consume, unsigned maxCalls = 32)
    {
        for (unsigned i = 0; i < maxCalls && (!events || outputs); ++i) {
            MFT_OUTPUT_STREAM_INFO info{};
            check(mft->GetOutputStreamInfo(outID, &info), "读取编解码输出格式失败");
            ComPtr<IMFSample> supplied;
            if (!(info.dwFlags &
                  (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                ComPtr<IMFMediaBuffer> buf;
                if (info.cbSize > maxOutputBytes)
                    throw Failure{QStringLiteral("编解码器要求的缓冲区过大。")};
                check(MFCreateAlignedMemoryBuffer(std::max<DWORD>(info.cbSize, 1024),
                                                  info.cbAlignment ? info.cbAlignment - 1 : 0, &buf),
                      "分配视频输出失败");
                check(MFCreateSample(&supplied), "创建视频输出失败");
                check(supplied->AddBuffer(buf.Get()), "添加视频输出缓冲失败");
            }
            MFT_OUTPUT_DATA_BUFFER out{};
            out.dwStreamID = outID;
            out.pSample = supplied.Get();
            DWORD flags = 0;
            auto hr = mft->ProcessOutput(0, 1, &out, &flags);
            if (out.pEvents)
                out.pEvents->Release();
            ComPtr<IMFSample> owned;
            if (out.pSample && out.pSample != supplied.Get())
                owned.Attach(out.pSample);
            if (events)
                --outputs;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                change();
                continue;
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
                return false;
            check(hr, "视频输出失败");
            // NO_SAMPLE 含有 STREAM_END 位，按位判断可同时排除两种状态。
            if (out.pSample && !(out.dwStatus & MFT_OUTPUT_DATA_BUFFER_STREAM_END))
                consume(out.pSample);
        }
        return true;
    }
};
QByteArray sampleBytes(IMFSample *sample)
{
    ComPtr<IMFMediaBuffer> buf;
    check(sample->ConvertToContiguousBuffer(&buf), "无法读取压缩视频");
    BYTE *ptr = nullptr;
    DWORD n = 0;
    check(buf->Lock(&ptr, nullptr, &n), "读取压缩视频失败");
    QByteArray data;
    if (n && n <= maxAccessUnit)
        data = QByteArray(reinterpret_cast<const char *>(ptr), n);
    buf->Unlock();
    return data;
}
constexpr char prefix[] = {0, 0, 0, 1};
QByteArray annexB(QByteArray bytes, int lengthSize)
{
    if (bytes.size() > maxAccessUnit)
        return {};
    const bool startCode = bytes.startsWith(QByteArrayView(prefix, 4)) || bytes.startsWith(QByteArrayView(prefix + 1, 3));
    if (!lengthSize && startCode)
        return bytes;
    // 长度为 256 至 511 的四字节长度前缀也以 00 00 01 起始，优先采用配置记录给出的长度。
    QByteArray out;
    if (appendLengthPrefixedNals(out, bytes, lengthSize ? lengthSize : 4))
        return out;
    return startCode ? bytes : QByteArray{};
}
QByteArray parameterSets(IMFTransform *mft, DWORD id, VideoCodec codec, int &lengthSize)
{
    ComPtr<IMFMediaType> mt;
    if (FAILED(mft->GetOutputCurrentType(id, &mt)))
        return {};
    UINT32 n = 0;
    if (FAILED(mt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &n)) || n < 4 || n > 65536)
        return {};
    QByteArray data(n, Qt::Uninitialized);
    if (FAILED(mt->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, reinterpret_cast<BYTE *>(data.data()), n, nullptr)))
        return {};
    return videoParameterSets(data, codec, lengthSize);
}

constexpr UINT32 hardwareTransformFlags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
constexpr UINT32 hevcDxvaTransformFlags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT |
                                         MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER;

struct HardwareTransforms {
    IMFActivate **items = nullptr;
    UINT count = 0;
    HardwareTransforms(GUID category, const MFT_REGISTER_TYPE_INFO *input, const MFT_REGISTER_TYPE_INFO *output,
                       UINT32 flags = hardwareTransformFlags)
    {
        check(MFTEnumEx(category, flags, input, output, &items, &count), "枚举硬件编解码器失败");
    }
    HardwareTransforms(const HardwareTransforms &) = delete;
    HardwareTransforms &operator=(const HardwareTransforms &) = delete;
    ~HardwareTransforms()
    {
        for (UINT i = 0; i < count; ++i)
            items[i]->Release();
        CoTaskMemFree(items);
    }
    static bool hasCandidates(GUID category, const MFT_REGISTER_TYPE_INFO *input,
                              const MFT_REGISTER_TYPE_INFO *output, UINT32 flags = hardwareTransformFlags)
    {
        try {
            return HardwareTransforms(category, input, output, flags).count != 0;
        } catch (const Failure &) {
            return false;
        }
    }
    template<class Configure> std::unique_ptr<Transform> open(Gpu &gpu, Configure configure,
                                                             bool requireD3d11Aware = false) const
    {
        for (UINT i = 0; i < count; ++i) {
            auto t = std::make_unique<Transform>();
            ComPtr<IMFTransform> candidate;
            if (FAILED(items[i]->ActivateObject(IID_PPV_ARGS(&candidate))))
                continue;
            t->activation = items[i];
            try {
                if (!t->setup(candidate.Get(), gpu.manager.Get(), requireD3d11Aware))
                    continue;
                configure(*t);
                t->start();
                return t;
            } catch (const Failure &) {
                // 同一机器上的不同显卡可能只支持部分输入格式。
            }
        }
        throw Failure{QStringLiteral("当前显卡没有接受所选格式的 D3D11 硬件编解码器。")};
    }
};

GUID rawSubtype(VideoChroma chroma)
{
    return chroma == VideoChroma::YUV444 ? MFVideoFormat_AYUV : MFVideoFormat_NV12;
}

UINT32 hevcProfile(VideoChroma chroma)
{
    // 旧版 SDK 未命名 Main_444_8，codecapi.h 为该配置保留的数值是 6。
    return chroma == VideoChroma::YUV444 ? 6u : UINT32(eAVEncH265VProfile_Main_420_8);
}

std::unique_ptr<Transform> hardwareEncoder(Gpu &gpu, QSize size, int bitrate, int fps, VideoCodec codec, VideoChroma chroma)
{
    if (codec != VideoCodec::HEVC && chroma == VideoChroma::YUV444)
        throw Failure{QStringLiteral("全色度编码需要 HEVC。")};
    MFT_REGISTER_TYPE_INFO input{MFMediaType_Video, rawSubtype(chroma)};
    MFT_REGISTER_TYPE_INFO output{MFMediaType_Video, codec == VideoCodec::HEVC ? MFVideoFormat_HEVC : MFVideoFormat_H264};
    HardwareTransforms candidates(MFT_CATEGORY_VIDEO_ENCODER, &input, &output);
    return candidates.open(gpu, [&](Transform &t) {
        auto compressed = videoType(output.guidSubtype, size, fps);
        check(compressed->SetUINT32(MF_MT_AVG_BITRATE, UINT32(bitrate)), "设置编码码率失败");
        const auto profile = codec == VideoCodec::HEVC ? hevcProfile(chroma) : UINT32(eAVEncH264VProfile_Main);
        check(compressed->SetUINT32(MF_MT_MPEG2_PROFILE, profile), "设置编码配置失败");
        auto raw = videoType(input.guidSubtype, size, fps);
        codecValue(t.mft.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        codecValue(t.mft.Get(), CODECAPI_AVEncMPVGOPSize, ULONG(fps * 10));
        check(t.mft->SetOutputType(t.outID, compressed.Get(), 0), "硬件编码输出格式不可用");
        check(t.mft->SetInputType(t.inID, raw.Get(), 0), "硬件编码输入格式不可用");
    });
}

ComPtr<IMFVideoSampleAllocatorEx> encoderSurfaces(Gpu &gpu, Transform &encoder, QSize size, int fps, VideoChroma chroma)
{
    ComPtr<IMFVideoSampleAllocatorEx> pool;
    check(MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&pool)), "创建编码纹理池失败");
    check(pool->SetDirectXManager(gpu.manager.Get()), "设置编码纹理池的 D3D11 设备失败");
    ComPtr<IMFAttributes> hints, attrs;
    UINT32 flags = 0;
    if (SUCCEEDED(encoder.mft->GetInputStreamAttributes(encoder.inID, &hints)))
        hints->GetUINT32(MF_SA_D3D11_BINDFLAGS, &flags);
    check(MFCreateAttributes(&attrs, 1), "创建编码纹理属性失败");
    check(attrs->SetUINT32(MF_SA_D3D11_BINDFLAGS, flags | D3D11_BIND_RENDER_TARGET), "设置编码纹理属性失败");
    auto raw = videoType(rawSubtype(chroma), size, fps);
    check(pool->InitializeSampleAllocatorEx(2, maxEncoderSurfaces, attrs.Get(), raw.Get()), "分配编码纹理失败");
    return pool;
}
class DesktopBitmap {
  public:
    explicit DesktopBitmap(RECT bounds) : rect_(bounds)
    {
        const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        dc_ = CreateCompatibleDC(nullptr);
        if (dc_)
            bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &pixels_, nullptr, 0);
        if (bitmap_)
            original_ = SelectObject(dc_, bitmap_);
    }
    DesktopBitmap(const DesktopBitmap &) = delete;
    DesktopBitmap &operator=(const DesktopBitmap &) = delete;
    ~DesktopBitmap()
    {
        if (original_ && original_ != HGDI_ERROR) SelectObject(dc_, original_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
    }
    bool valid() const { return original_ && original_ != HGDI_ERROR && pixels_; }
    HDC dc() const { return dc_; }
    QSize size() const { return {int(rect_.right - rect_.left), int(rect_.bottom - rect_.top)}; }
    std::span<quint8> pixels() const
    {
        return {static_cast<quint8 *>(pixels_), size_t(size().width()) * size().height() * 4};
    }
    // 锁屏桌面与 RDP 无帧回退路径使用位图把当前画面交给编码器。
    HRESULT copy(ID3D11DeviceContext *context, ID3D11Texture2D *texture, bool drawCursor = true)
    {
        if (!valid())
            return E_OUTOFMEMORY;
        const int width = rect_.right - rect_.left, height = rect_.bottom - rect_.top;
        HDC screen = GetDC(nullptr);
        const bool copied = screen && BitBlt(dc_, 0, 0, width, height, screen, rect_.left, rect_.top, SRCCOPY);
        CURSORINFO cursor{sizeof(cursor)};
        ICONINFO icon{};
        if (copied && drawCursor && GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING) &&
            GetIconInfo(cursor.hCursor, &icon)) {
            DrawIconEx(dc_, cursor.ptScreenPos.x - rect_.left - int(icon.xHotspot),
                       cursor.ptScreenPos.y - rect_.top - int(icon.yHotspot), cursor.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
            if (icon.hbmMask) DeleteObject(icon.hbmMask);
            if (icon.hbmColor) DeleteObject(icon.hbmColor);
        }
        if (screen) ReleaseDC(nullptr, screen);
        if (!copied || !GdiFlush())
            return E_ACCESSDENIED;
        context->UpdateSubresource(texture, 0, nullptr, pixels_, UINT(width * 4), 0);
        return S_OK;
    }
  private:
    RECT rect_{};
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ original_{};
    void *pixels_{};
};

class WinCapture final : public DesktopCapture
{
    struct State {
        const quint64 display;
        const VideoQuality quality;
        const VideoCodec codec;
        const VideoChroma chroma;
        const bool showCursor;
        const int fps;
        std::atomic_bool stopped{false}, refresh{true};
        std::atomic_int requestedRate{0};
        std::atomic<qint64> responsiveUntil{0};
        std::mutex mutex;
        std::condition_variable doneCv;
        bool finished = false;
        EncodedFrame output;
        MediaError failure;
        std::function<void()> cursorUnavailable;
        std::function<void(int, QString)> frameRateFallback;
        std::function<bool()> lockScreenActive;

        State(EncodedFrame output, MediaError failure, quint64 display, VideoQuality quality, bool showCursor,
              std::function<void()> cursorUnavailable, int fps, std::function<void(int, QString)> frameRateFallback,
              VideoCodec codec, VideoChroma chroma, int initialBitrate, std::function<bool()> lockScreenActive)
            : display(display), quality(quality), codec(codec), chroma(chroma), showCursor(showCursor),
              fps(validFrameRate(fps) ? fps : videoFps), requestedRate(initialBitrate),
              output(std::move(output)), failure(std::move(failure)),
              cursorUnavailable(std::move(cursorUnavailable)), frameRateFallback(std::move(frameRateFallback)),
              lockScreenActive(std::move(lockScreenActive))
        {
        }

        template <typename Callback>
        Callback callback(Callback State::*member)
        {
            const std::lock_guard lock(mutex);
            if (stopped.load(std::memory_order_acquire))
                return {};
            return this->*member;
        }
    };

    const std::shared_ptr<State> state_;
    std::thread thread_;

    static void run(State &state)
    {
        if (state.stopped.load(std::memory_order_acquire))
            return;
        HighResTimerGuard timer;
        Runtime runtime;
        Gpu gpu(true, state.display);
        int actualFps = state.fps;
        DEVMODEW mode{};
        mode.dmSize = WORD(sizeof(mode));
        if (actualFps > videoFps && EnumDisplaySettingsW(gpu.screen.DeviceName, ENUM_CURRENT_SETTINGS, &mode) &&
            mode.dmDisplayFrequency > 1 && mode.dmDisplayFrequency < 90) {
            actualFps = videoFps;
            if (const auto fallback = state.callback(&State::frameRateFallback))
                fallback(actualFps, QStringLiteral("当前显示器刷新率为 %1 Hz，已自动回退至 60 fps。")
                                        .arg(mode.dmDisplayFrequency));
        }
        ComPtr<IDXGIOutputDuplication> dup;
        GraphicsCapture wgc;
        ComPtr<ID3D11Texture2D> desktop;
        QSize inputSize;
        std::unique_ptr<DesktopBitmap> bitmap;
        const bool remoteSession = GetSystemMetrics(SM_REMOTESESSION) != 0;
        bool lockScreenBitmap = false;
        if (const auto active = state.callback(&State::lockScreenActive)) {
            check(active() ? S_OK : E_ACCESSDENIED, "Windows 锁屏已切换");
            const auto r = gpu.screen.DesktopCoordinates;
            inputSize = QSize(r.right - r.left, r.bottom - r.top);
            bitmap = std::make_unique<DesktopBitmap>(r);
            desktop = gpu.texture(inputSize, DXGI_FORMAT_B8G8R8A8_UNORM);
            lockScreenBitmap = true;
        } else if (state.stopped.load(std::memory_order_acquire)) {
            return;
        } else if (state.showCursor && gpu.output) {
            const auto hr = gpu.output->DuplicateOutput(gpu.device.Get(), &dup);
            if (hr != DXGI_ERROR_UNSUPPORTED && hr != E_NOTIMPL)
                check(hr, "无法复制当前用户的桌面");
        }
        if (!dup && !bitmap) {
            SIZE source{};
            const auto hr = wgc.start(gpu.device.Get(), gpu.screen.Monitor, state.showCursor, source);
            if (FAILED(hr) && remoteSession) {
                const auto r = gpu.screen.DesktopCoordinates;
                inputSize = QSize(r.right - r.left, r.bottom - r.top);
                bitmap = std::make_unique<DesktopBitmap>(r);
                desktop = gpu.texture(inputSize, DXGI_FORMAT_B8G8R8A8_UNORM);
            } else {
                if (!state.showCursor && (hr == E_NOTIMPL || hr == E_NOINTERFACE ||
                        hr == REGDB_E_CLASSNOTREG || hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED))) {
                    if (const auto unavailable = state.callback(&State::cursorUnavailable)) {
                        unavailable();
                        return;
                    }
                }
                check(hr, state.showCursor ? "无法使用 Windows 图形捕获采集所选显示器" : "无法采集无指针桌面");
                inputSize = {int(source.cx), int(source.cy)};
                desktop = gpu.texture(inputSize, DXGI_FORMAT_B8G8R8A8_UNORM);
            }
        }
        if (state.stopped.load(std::memory_order_acquire))
            return;
        auto rect = gpu.screen.DesktopCoordinates;
        const auto sourceSize = dup ? QSize(int(rect.right - rect.left), int(rect.bottom - rect.top)) : inputSize;
        const auto size = desktopSize(sourceSize, state.quality);
        DesktopPointer pointer(gpu.device.Get(), gpu.context.Get(), gpu.screen.Rotation);
        // 采集线程启动期间链路也可能更新目标码率，首帧直接使用最新值。
        int bitrate = state.requestedRate.exchange(0);
        if (bitrate <= 0)
            bitrate = qualityBitrate(state.quality, actualFps, state.codec, state.chroma);
        auto encoder = hardwareEncoder(gpu, size, bitrate, actualFps, state.codec, state.chroma);
        auto pool = encoderSurfaces(gpu, *encoder, size, actualFps, state.chroma);
        // Let the encoder discard queued samples while their D3D11 allocator is still alive.
        auto endStreaming = qScopeGuard([&] {
            encoder->mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            encoder->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
            encoder.reset();
        });
        BlitViews views;
        int lengthSize = 0;
        QByteArray params;
        bool firstSample = true;
        auto encoded = [&](IMFSample *sample) {
            if (firstSample) {
                params = parameterSets(encoder->mft.Get(), encoder->outID, state.codec, lengthSize);
                firstSample = false;
            }
            auto data = annexB(sampleBytes(sample), lengthSize);
            if (data.isEmpty())
                throw Failure{QStringLiteral("编码器返回了无效的压缩数据。")};
            const bool hevc = state.codec == VideoCodec::HEVC;
            bool idr = false, hasVps = !hevc, hasSps = false, hasPps = false;
            for (auto nal : nalUnits(data)) {
                int type = hevc ? (quint8(nal[0]) >> 1) & 63 : quint8(nal[0]) & 31;
                idr |= hevc ? type >= 19 && type <= 21 : type == 5;
                hasVps |= hevc && type == 32;
                hasSps |= type == (hevc ? 33 : 7);
                hasPps |= type == (hevc ? 34 : 8);
            }
            if (idr && (!hasVps || !hasSps || !hasPps)) {
                if (params.isEmpty())
                    params = parameterSets(encoder->mft.Get(), encoder->outID, state.codec, lengthSize);
                if (params.isEmpty())
                    throw Failure{QStringLiteral("硬件编码器没有返回参数集。")};
                data.prepend(params);
            }
            LONGLONG time = 0;
            if (FAILED(sample->GetSampleTime(&time)))
                time = videoClockUs() * 10;
            if (const auto output = state.callback(&State::output))
                output(std::move(data), rtpTime(time / 10), idr);
        };
        qint64 next = 0;
        const qint64 interval = 1000000 / actualFps;
        const qint64 wgcStartedUs = (!dup && !bitmap) ? videoClockUs() : 0;
        bool dirty = false, havePicture = false;
        while (!state.stopped.load(std::memory_order_acquire)) {
            if (int rate = state.requestedRate.exchange(0))
                codecValue(encoder->mft.Get(), CODECAPI_AVEncCommonMeanBitRate, ULONG(rate));
            encoder->poll();
            encoder->drain([] { throw Failure{QStringLiteral("硬件编码输出格式已变化，请重新共享。")}; },
                           encoded);
            if (state.stopped.load(std::memory_order_acquire))
                return;
            const bool idle = next && !dirty && !state.refresh.load() && videoClockUs() - next > 100000;
            const bool responding = videoClockUs() < state.responsiveUntil.load(std::memory_order_relaxed);
            const DWORD timeout = responding || (!idle && actualFps > videoFps) ? 1 : (idle ? 32 : 4);
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> resource;
            HRESULT hr;
            if (bitmap) {
                if (lockScreenBitmap) {
                    // 分段休眠以便解锁切回普通桌面时 20ms 内退出锁屏位图采集线程。
                    for (int i = 0; i < 5 && !state.stopped.load(std::memory_order_acquire); ++i)
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    if (state.stopped.load(std::memory_order_acquire))
                        return;
                    const auto active = state.callback(&State::lockScreenActive);
                    if (!active)
                        return;
                    check(active() ? S_OK : E_ACCESSDENIED, "Windows 锁屏已切换");
                    hr = bitmap->copy(gpu.context.Get(), desktop.Get(), true);
                } else {
                    const qint64 remainingUs = next ? (next - videoClockUs()) : 0;
                    if (remainingUs > 1000) {
                        const auto sleepMs = std::min<qint64>(16, remainingUs / 1000);
                        std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
                        continue;
                    }
                    hr = bitmap->copy(gpu.context.Get(), desktop.Get(), state.showCursor);
                }
            } else {
                hr = dup ? dup->AcquireNextFrame(timeout, &info, &resource)
                         : wgc.copyNext(gpu.context.Get(), desktop.Get(), timeout);
                // 活跃 RDP 会话中 WGC 采集 Microsoft Remote Display Adapter 可能长期不出首帧，
                // 超过 1.2 秒未出帧时平滑回退到 GDI 位图采集，避免主控端一直卡在等待第一帧。
                if (!dup && remoteSession && !havePicture && hr == DXGI_ERROR_WAIT_TIMEOUT &&
                    videoClockUs() - wgcStartedUs >= 1200000) {
                    wgc.stop();
                    const auto r = gpu.screen.DesktopCoordinates;
                    auto fallback = std::make_unique<DesktopBitmap>(r);
                    if (fallback->valid()) {
                        const auto fallbackSize = fallback->size();
                        if (fallbackSize != inputSize) {
                            inputSize = fallbackSize;
                            desktop = gpu.texture(inputSize, DXGI_FORMAT_B8G8R8A8_UNORM);
                        }
                        bitmap = std::move(fallback);
                        hr = bitmap->copy(gpu.context.Get(), desktop.Get(), state.showCursor);
                    }
                }
            }
            if (hr != DXGI_ERROR_WAIT_TIMEOUT) {
                check(hr, "当前桌面或显示器已改变，请重新共享");
                dirty = havePicture = true;
            }
            if (hr == S_OK && dup) {
                struct ReleaseFrame {
                    IDXGIOutputDuplication *dup;
                    ~ReleaseFrame() { dup->ReleaseFrame(); }
                } release{dup.Get()};
                check(pointer.update(dup.Get(), info), "无法更新桌面指针");
                ComPtr<ID3D11Texture2D> acquired;
                check(resource.As(&acquired), "DXGI 桌面纹理不可用");
                if (!desktop || info.LastPresentTime.QuadPart) {
                    if (!desktop) {
                        D3D11_TEXTURE2D_DESC d{};
                        acquired->GetDesc(&d);
                        inputSize = {int(d.Width), int(d.Height)};
                        desktop = gpu.texture(inputSize, d.Format);
                    }
                    // A pointer-only update reuses the retained desktop texture.
                    gpu.context->CopyResource(desktop.Get(), acquired.Get());
                }
            }
            const auto now = videoClockUs();
            if (!havePicture || (!dirty && !state.refresh.load()) || now < next || !encoder->inputReady())
                continue;
            ComPtr<IMFSample> sample;
            hr = pool->AllocateSample(&sample);
            if (hr == MF_E_SAMPLEALLOCATOR_EMPTY)
                continue;
            check(hr, "获取可用编码纹理失败");
            ComPtr<IMFMediaBuffer> buf;
            ComPtr<IMFDXGIBuffer> dx;
            ComPtr<ID3D11Texture2D> raw;
            UINT slice = 0;
            check(sample->GetBufferByIndex(0, &buf), "读取编码缓冲失败");
            check(buf.As(&dx), "编码纹理池未提供 GPU 表面");
            check(dx->GetResource(IID_PPV_ARGS(&raw)), "读取编码纹理失败");
            if (state.chroma == VideoChroma::YUV444) {
                D3D11_TEXTURE2D_DESC desc{};
                raw->GetDesc(&desc);
                if (desc.Format != DXGI_FORMAT_AYUV)
                    throw Failure{QStringLiteral("编码纹理池未提供 AYUV 全色度表面。")};
            }
            check(dx->GetSubresourceIndex(&slice), "读取编码纹理层失败");
            if (dup)
                check(pointer.draw(desktop.Get()), "绘制桌面指针失败");
            const auto rotation = dup ? gpu.screen.Rotation : DXGI_MODE_ROTATION_IDENTITY;
            gpu.blit(views, desktop.Get(), 0, inputSize, raw.Get(), size, true, rotation, slice, {}, actualFps);
            if (dup)
                pointer.restore(desktop.Get());
            const auto pixels = DWORD(size.width() * size.height());
            check(buf->SetCurrentLength(state.chroma == VideoChroma::YUV444 ? pixels * 4 : pixels * 3 / 2),
                  "设置编码视频长度失败");
            check(sample->SetSampleTime(now * 10), "设置视频时间失败");
            check(sample->SetSampleDuration(10000000 / actualFps), "设置视频时长失败");
            const bool key = state.refresh.exchange(false);
            if (key)
                codecValue(encoder->mft.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
            if (encoder->submit(sample.Get())) {
                next = next && now - next < interval ? next + interval : now + interval;
                dirty = false;
            } else if (key)
                state.refresh = true;
        }
    }

  public:
    WinCapture(EncodedFrame output, MediaError failure, quint64 display, VideoQuality quality, bool showCursor,
               std::function<void()> cursorUnavailable, int fps, std::function<void(int, QString)> frameRateFallback,
               VideoCodec codec, VideoChroma chroma, int initialBitrate, std::function<bool()> lockScreenActive = {})
        : state_(std::make_shared<State>(std::move(output), std::move(failure), display, quality, showCursor,
                                         std::move(cursorUnavailable), fps, std::move(frameRateFallback),
                                         codec, chroma, initialBitrate, std::move(lockScreenActive))),
          thread_([state = state_] {
              const auto done = qScopeGuard([&state] {
                  {
                      const std::lock_guard lock(state->mutex);
                      state->finished = true;
                  }
                  state->doneCv.notify_all();
              });
              try {
                  run(*state);
              } catch (const Failure &failure) {
                  if (const auto report = state->callback(&State::failure))
                      report(failure.text);
              }
          })
    {
    }
    void setBitrate(int rate) override { state_->requestedRate = rate; }
    void refresh() override { state_->refresh = true; }

    void inputActivity() override
    {
        state_->responsiveUntil.store(videoClockUs() + 110000, std::memory_order_relaxed);
    }
    ~WinCapture() override
    {
        state_->stopped.store(true, std::memory_order_release);
        std::unique_lock lock(state_->mutex);
        state_->output = {};
        state_->failure = {};
        state_->cursorUnavailable = {};
        state_->frameRateFallback = {};
        state_->lockScreenActive = {};
        const bool finished = state_->doneCv.wait_for(lock, std::chrono::milliseconds(1000),
                                                      [&] { return state_->finished; });
        lock.unlock();
        if (finished)
            thread_.join();
        else
            thread_.detach();
    }
};

class ConsoleLockCapture final : public DesktopCapture
{
    struct Callbacks {
        std::mutex mutex;
        bool enabled = true;
    };
    const std::shared_ptr<Callbacks> callbacks_ = std::make_shared<Callbacks>();
    WinCapture capture_;

  public:
    ConsoleLockCapture(EncodedFrame output, MediaError error, quint64 display, VideoQuality quality,
                       VideoCodec codec, VideoChroma chroma, int initialBitrate, std::function<bool()> active)
        : capture_([callbacks = callbacks_, output = std::move(output)](QByteArray frame, quint32 stamp, bool key) {
              const std::lock_guard lock(callbacks->mutex);
              if (callbacks->enabled && output)
                  output(std::move(frame), stamp, key);
          }, [callbacks = callbacks_, error = std::move(error)](QString reason) {
              const std::lock_guard lock(callbacks->mutex);
              if (callbacks->enabled && error)
                  error(std::move(reason));
          }, display, quality, true, {}, videoFps, {}, codec, chroma, initialBitrate,
          [callbacks = callbacks_, active = std::move(active)] {
              const std::lock_guard lock(callbacks->mutex);
              return callbacks->enabled && active && active();
          })
    {
    }

    ~ConsoleLockCapture() override
    {
        // 独立的锁屏服务进程先等在途的管道回调退出，再销毁回调所访问的连接。
        const std::lock_guard lock(callbacks_->mutex);
        callbacks_->enabled = false;
    }

    void refresh() override { capture_.refresh(); }
    void inputActivity() override { capture_.inputActivity(); }
    void setBitrate(int rate) override { capture_.setBitrate(rate); }
};

void decoderOutput(Transform &decoder, VideoCodec codec, VideoChroma chroma)
{
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> mt;
        auto hr = decoder.mft->GetOutputAvailableType(decoder.outID, i, &mt);
        if (hr == MF_E_NO_MORE_TYPES)
            break;
        check(hr, "枚举 GPU 解码输出失败");
        GUID subtype{};
        check(mt->GetGUID(MF_MT_SUBTYPE, &subtype), "读取 GPU 解码输出格式失败");
        const bool usable = chroma == VideoChroma::YUV444 ? subtype == MFVideoFormat_AYUV :
            subtype == MFVideoFormat_NV12 || (codec == VideoCodec::HEVC &&
                (subtype == MFVideoFormat_P010 || subtype == MFVideoFormat_AYUV));
        if (usable && SUCCEEDED(decoder.mft->SetOutputType(decoder.outID, mt.Get(), 0)))
            return;
    }
    throw Failure{QStringLiteral("系统解码器没有所需色度的 GPU 输出。")};
}

ComPtr<IMFMediaType> decoderInput(QSize size, int fps, VideoCodec codec, VideoChroma chroma, const QByteArray &keyframe)
{
    const bool hevc = codec == VideoCodec::HEVC;
    auto input = videoType(hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264, size, fps);
    if (hevc)
        check(input->SetUINT32(MF_MT_MPEG2_PROFILE, hevcProfile(chroma)), "设置 HEVC 解码配置失败");
    QByteArray config;
    for (auto unit : nalUnits(keyframe)) {
        const int type = hevc ? (quint8(unit[0]) >> 1) & 63 : quint8(unit[0]) & 31;
        if (hevc ? type >= 32 && type <= 34 : type == 7 || type == 8)
            config.append(prefix, 4).append(unit);
    }
    check(input->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, reinterpret_cast<const BYTE *>(config.constData()),
                         UINT32(config.size())), "设置视频解码参数集失败");
    return input;
}

std::unique_ptr<Transform> systemH264Decoder(IMFDXGIDeviceManager *manager)
{
    auto decoder = std::make_unique<Transform>();
    ComPtr<IMFTransform> system;
    check(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&system)),
          "系统 H.264 解码器不可用");
    decoder->setup(system.Get(), manager);
    return decoder;
}

std::unique_ptr<Transform> hardwareDecoder(Gpu &gpu, QSize size, int fps, VideoCodec codec, VideoChroma chroma,
                                           const QByteArray &keyframe)
{
    const bool hevc = codec == VideoCodec::HEVC;
    if (!hevc && chroma == VideoChroma::YUV444)
        throw Failure{QStringLiteral("全色度解码需要 HEVC。")};
    MFT_REGISTER_TYPE_INFO compressed{MFMediaType_Video, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264};
    auto configure = [&](Transform &decoder) {
        auto input = decoderInput(size, fps, codec, chroma, keyframe);
        auto hr = decoder.mft->SetInputType(decoder.inID, input.Get(), 0);
        if (FAILED(hr) && hevc && chroma == VideoChroma::YUV420) {
            check(input->DeleteItem(MF_MT_MPEG2_PROFILE), "移除 HEVC 解码配置失败");
            hr = decoder.mft->SetInputType(decoder.inID, input.Get(), 0);
        }
        check(hr, "硬件解码输入格式不可用");
        decoderOutput(decoder, codec, chroma);
    };
    if (hevc) {
        try {
            return HardwareTransforms(MFT_CATEGORY_VIDEO_DECODER, &compressed, nullptr).open(gpu, configure);
        } catch (const Failure &) {
            // 微软 HEVC 视频扩展可能注册为同步 MFT，仍可通过 DXVA 使用硬件解码。
        }
        return HardwareTransforms(MFT_CATEGORY_VIDEO_DECODER, &compressed, nullptr, hevcDxvaTransformFlags)
            .open(gpu, configure, true);
    }
    auto decoder = systemH264Decoder(gpu.manager.Get());
    configure(*decoder);
    decoder->start();
    return decoder;
}

ComPtr<ID3D11Texture2D> decodedTexture(IMFSample *sample, VideoChroma chroma, UINT *slice = nullptr)
{
    ComPtr<IMFMediaBuffer> buffer;
    check(sample->GetBufferByIndex(0, &buffer), "读取解码纹理失败");
    ComPtr<IMFDXGIBuffer> dxgiBuffer;
    check(buffer.As(&dxgiBuffer), "当前驱动未提供 D3D11 硬件解码纹理");
    ComPtr<ID3D11Texture2D> texture;
    check(dxgiBuffer->GetResource(IID_PPV_ARGS(&texture)), "读取 GPU 视频纹理失败");
    if (chroma == VideoChroma::YUV444) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_AYUV)
            throw Failure{QStringLiteral("硬件解码器未输出 AYUV 全色度表面。")};
    }
    if (slice)
        check(dxgiBuffer->GetSubresourceIndex(slice), "读取解码纹理层失败");
    return texture;
}

bool probeHardwareDecoder(Gpu &gpu, VideoChroma chroma, const QByteArray &probeFrame)
{
    try {
        const auto size = videoPictureSize(probeFrame, VideoCodec::HEVC);
        if (!size.isValid())
            return false;
        constexpr int fps = 30;
        auto decoder = hardwareDecoder(gpu, size, fps, VideoCodec::HEVC, chroma, probeFrame);
        auto sample = compressedSample(probeFrame, 0, fps);
        check(sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE), "设置解码探针同步点失败");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
        constexpr auto pollInterval = std::chrono::milliseconds(1);
        while (!decoder->inputReady() && std::chrono::steady_clock::now() < deadline) {
            decoder->poll();
            if (!decoder->inputReady())
                std::this_thread::sleep_for(pollInterval);
        }
        if (!decoder->inputReady() || !decoder->submit(sample.Get()))
            return false;
        const auto hr = decoder->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, decoder->inID);
        if (hr != E_NOTIMPL)
            check(hr, "通知解码探针输入结束失败");
        check(decoder->mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0), "刷新解码探针输出失败");

        bool decoded = false;
        auto selectOutput = [&] { decoderOutput(*decoder, VideoCodec::HEVC, chroma); };
        auto verifyOutput = [&](IMFSample *output) { decoded = bool(decodedTexture(output, chroma)); };
        while (std::chrono::steady_clock::now() < deadline) {
            decoder->poll();
            if (decoder->events && !decoder->outputs) {
                if (decoder->drainComplete)
                    break;
                std::this_thread::sleep_for(pollInterval);
                continue;
            }
            if (!decoder->drain(selectOutput, verifyOutput, 1) && !decoder->events)
                break;
            if (decoded)
                return true;
        }
    } catch (const Failure &) {
        // 仅在解码器实际返回所需的 GPU 纹理时公布解码能力。
    }
    return false;
}

struct HardwarePlayback {
    Gpu &gpu;
    ComPtr<IDXGISwapChain1> &swap;
    QSize &display;
    VideoCodec codec;
    VideoChroma chroma;
    BlitViews views;

    void selectOutput(Transform &decoder, QSize)
    {
        views = {};
        decoderOutput(decoder, codec, chroma);
    }
    std::unique_ptr<Transform> open(QSize picture, int fps, const QByteArray &keyframe)
    {
        views = {};
        return hardwareDecoder(gpu, picture, fps, codec, chroma, keyframe);
    }
    static bool accept(IMFSample *) { return true; }
    HRESULT draw(HWND view, IMFSample *sample, QSize picture, QSize output, VideoViewport viewport, int fps, bool occluded)
    {
        if (swap && occluded) {
            const auto hr = swap->Present(0, DXGI_PRESENT_TEST);
            if (hr == DXGI_STATUS_OCCLUDED || hr == DXGI_ERROR_WAS_STILL_DRAWING)
                return hr;
            check(hr, "D3D11 显示中断");
        }
        UINT slice = 0;
        auto tex = decodedTexture(sample, chroma, &slice);
        if (!swap) {
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = output.width();
            desc.Height = output.height();
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 3;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            check(gpu.factory->CreateSwapChainForHwnd(gpu.device.Get(), view, &desc, nullptr, nullptr, &swap),
                  "创建 D3D11 显示交换链失败");
        } else if (output != display) {
            // 调整交换链大小前，释放所有旧后备缓冲区的视图。
            views.outputs = {};
            check(swap->ResizeBuffers(0, output.width(), output.height(), DXGI_FORMAT_UNKNOWN, 0),
                  "调整视频显示大小失败");
        }
        display = output;
        ComPtr<ID3D11Texture2D> surface;
        check(swap->GetBuffer(0, IID_PPV_ARGS(&surface)), "无法获取显示面");
        gpu.blit(views, tex.Get(), slice, picture, surface.Get(), output, false, DXGI_MODE_ROTATION_IDENTITY, 0,
                 viewport, fps);
        return swap->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    }
};

SoftwareVideoFrame softwareFrameLayout(IMFMediaType *type, SoftwarePixelFormat format, QSize picture)
{
    UINT32 w = 0, h = 0;
    check(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h), "读取软件解码尺寸失败");
    if (!w || !h || w > 4096 || h > 4096)
        throw Failure{QStringLiteral("软件解码器返回了无效的画面尺寸。")};
    const QSize coded{int(w), int(h)};
    auto aperture = [&](const GUID &key) -> QRect {
        MFVideoArea area{};
        UINT32 bytes = 0;
        if (FAILED(type->GetBlob(key, reinterpret_cast<UINT8 *>(&area), sizeof(area), &bytes)) ||
            bytes != sizeof(area) || area.Area.cx <= 0 || area.Area.cx > coded.width() ||
            area.Area.cy <= 0 || area.Area.cy > coded.height())
            return {};
        const int x = area.OffsetX.value + (area.OffsetX.fract >= 32768);
        const int y = area.OffsetY.value + (area.OffsetY.fract >= 32768);
        return {x, y, int(area.Area.cx), int(area.Area.cy)};
    };
    const auto visible = softwareDisplayArea(coded, picture, aperture(MF_MT_MINIMUM_DISPLAY_APERTURE),
                                             aperture(MF_MT_GEOMETRIC_APERTURE));
    // 系统内存的 RGB 位图默认自底向上，NV12 每对色度样本占两个字节。
    const int packedStride = format == SoftwarePixelFormat::RGB32 ? -int(w) * 4 :
                             format == SoftwarePixelFormat::NV12 ? int((w + 1) & ~1u) : int(w);
    const auto stride = static_cast<INT32>(MFGetAttributeUINT32(type, MF_MT_DEFAULT_STRIDE, UINT32(packedStride)));
    return {format, coded, visible, stride};
}

struct SoftwarePlayback {
    SoftwareVideoFrame format{}, latestFormat{};
    std::optional<DesktopBitmap> bitmap;
    QSize display;
    bool dirty = false;

    void selectOutput(Transform &decoder, QSize picture)
    {
        for (const auto &wanted : {MFVideoFormat_NV12, MFVideoFormat_IYUV, MFVideoFormat_I420, MFVideoFormat_RGB32}) {
            for (DWORD i = 0;; ++i) {
                ComPtr<IMFMediaType> type;
                const auto hr = decoder.mft->GetOutputAvailableType(decoder.outID, i, &type);
                if (hr == MF_E_NO_MORE_TYPES)
                    break;
                check(hr, "枚举软件解码输出失败");
                GUID subtype{};
                check(type->GetGUID(MF_MT_SUBTYPE, &subtype), "读取软件解码像素格式失败");
                if (subtype != wanted || FAILED(decoder.mft->SetOutputType(decoder.outID, type.Get(), 0)))
                    continue;
                ComPtr<IMFMediaType> current;
                check(decoder.mft->GetOutputCurrentType(decoder.outID, &current), "读取软件解码输出格式失败");
                const auto pixel = subtype == MFVideoFormat_NV12 ? SoftwarePixelFormat::NV12 :
                    subtype == MFVideoFormat_RGB32 ? SoftwarePixelFormat::RGB32 : SoftwarePixelFormat::IYUV;
                format = softwareFrameLayout(current.Get(), pixel, picture);
                return;
            }
        }
        throw Failure{QStringLiteral("系统 H.264 软件解码器没有可用的像素格式。")};
    }
    std::unique_ptr<Transform> open(QSize picture, int fps, const QByteArray &keyframe)
    {
        bool key = false;
        if (!validAccessUnit(keyframe, key, VideoCodec::H264, VideoChroma::YUV420) || !key)
            return {};
        auto decoder = systemH264Decoder(nullptr);
        // 4K 未压缩输出可能超过压缩样本的 4 MiB 上限。
        decoder->maxOutputBytes = 64 * 1024 * 1024;
        auto input = decoderInput(picture, fps, VideoCodec::H264, VideoChroma::YUV420, keyframe);
        check(decoder->mft->SetInputType(decoder->inID, input.Get(), 0), "设置 H.264 软件解码输入失败");
        selectOutput(*decoder, picture);
        decoder->start();
        return decoder;
    }
    bool accept(IMFSample *sample)
    {
        DWORD bytes = 0;
        check(sample->GetTotalLength(&bytes), "读取软件解码样本长度失败");
        if (!bytes)
            return false;
        latestFormat = format;
        dirty = true;
        return true;
    }
    HRESULT draw(HWND view, IMFSample *sample, QSize, QSize output, VideoViewport viewport, int, bool)
    {
        const auto picture = latestFormat.visible.size();
        if (!bitmap || bitmap->size() != picture || display != output) {
            bitmap.emplace(RECT{0, 0, picture.width(), picture.height()});
            if (!bitmap->valid())
                throw Failure{QStringLiteral("无法创建 GDI 视频位图。")};
            display = output;
            dirty = true;
        }
        if (dirty) {
            ComPtr<IMFMediaBuffer> buffer;
            check(sample->ConvertToContiguousBuffer(&buffer), "读取软件解码缓冲失败");
            BYTE *data = nullptr;
            DWORD length = 0;
            check(buffer->Lock(&data, nullptr, &length), "锁定软件解码缓冲失败");
            auto unlock = qScopeGuard([&] { buffer->Unlock(); });
            if (!data || !latestFormat.copyBgra({data, length}, bitmap->pixels()))
                throw Failure{QStringLiteral("软件解码缓冲的长度或步长与画面尺寸不符。")};
            dirty = false;
        }
        HDC dc = GetDC(view);
        if (!dc)
            throw Failure{QStringLiteral("无法获取 GDI 视频窗口。")};
        auto release = qScopeGuard([&] { ReleaseDC(view, dc); });
        const auto [src, dest] = viewport.place(picture, output);
        const LONG left = dest.x(), top = dest.y(), right = left + dest.width(), bottom = top + dest.height();
        const RECT borders[] = {{0, 0, output.width(), top}, {0, bottom, output.width(), output.height()},
                                {0, top, left, bottom}, {right, top, output.width(), bottom}};
        for (const RECT &border : borders)
            if (!IsRectEmpty(&border) && !FillRect(dc, &border, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))))
                throw Failure{QStringLiteral("清除 GDI 视频黑边失败。")};
        if (!SetStretchBltMode(dc, HALFTONE) || !SetBrushOrgEx(dc, 0, 0, nullptr) ||
            !StretchBlt(dc, left, top, dest.width(), dest.height(), bitmap->dc(),
                        src.x(), src.y(), src.width(), src.height(), SRCCOPY) || !GdiFlush())
            throw Failure{QStringLiteral("GDI 无法呈现软件解码画面。")};
        return S_OK;
    }
};

QSize visibleClientSize(HWND view)
{
    RECT bounds{};
    const auto root = GetAncestor(view, GA_ROOT);
    if ((root && IsIconic(root)) || !IsWindowVisible(view) ||
        !GetClientRect(view, &bounds) || bounds.right < 1 || bounds.bottom < 1)
        return {};
    return {int(bounds.right), int(bounds.bottom)};
}

class WinPlayer final : public QObject, public DesktopPlayer
{
    struct Frame {
        QByteArray data;
        quint32 stamp;
    };
    HWND view_;
    PresentedFrame presented_;
    MediaError failure_;
    std::mutex mutex_;
    std::condition_variable available_;
    std::deque<Frame> queue_;
    bool stopped_ = false, needIdr_ = true;
    bool repaint_ = false;
    VideoCodec codec_;
    VideoChroma chroma_;
    quint64 generation_ = 0;
    std::atomic_int fps_{videoFps};
    std::atomic_bool failed_{false};
    std::atomic_bool occluded_{false};
    VideoViewport viewport_;
    HWND gdiWindow_ = nullptr;
    bool gdiWindowReady_ = false;
    std::thread thread_;

    static LRESULT CALLBACK gdiWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_NCCREATE) {
            const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        } else if (message == WM_NCDESTROY) {
            if (auto *player = reinterpret_cast<WinPlayer *>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
                std::lock_guard lock(player->mutex_);
                player->gdiWindow_ = nullptr;
            }
        } else if (message == WM_NCHITTEST) {
            return HTTRANSPARENT;
        } else if (message == WM_PAINT) {
            ValidateRect(window, nullptr);
            if (auto *player = reinterpret_cast<WinPlayer *>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
                std::lock_guard lock(player->mutex_);
                player->repaint_ = true;
                player->available_.notify_one();
            }
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }
    void resizeGdiWindow(HWND window)
    {
        RECT bounds{};
        if (GetClientRect(view_, &bounds))
            SetWindowPos(window, nullptr, 0, 0, bounds.right, bounds.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    HWND softwareWindow(quint64 generation)
    {
        // 翻转交换链用过的 HWND 无法再直接画 GDI。只在回退时由界面线程创建子窗口。
        std::unique_lock lock(mutex_);
        if (stopped_ || generation != generation_)
            return nullptr;
        gdiWindowReady_ = false;
        QMetaObject::invokeMethod(this, [this, generation] {
            {
                std::lock_guard guard(mutex_);
                if (stopped_ || generation != generation_)
                    return;
            }
            if (!gdiWindow_) {
                static const auto registered = [] {
                    WNDCLASSW wc{};
                    wc.lpfnWndProc = gdiWindowProc;
                    wc.hInstance = GetModuleHandleW(nullptr);
                    wc.lpszClassName = L"WWMMSoftwareVideo";
                    return RegisterClassW(&wc);
                }();
                if (registered)
                    gdiWindow_ = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"WWMMSoftwareVideo", L"",
                        WS_CHILD | WS_DISABLED, 0, 0, 0, 0, view_, nullptr, GetModuleHandleW(nullptr), this);
            }
            if (gdiWindow_) {
                resizeGdiWindow(gdiWindow_);
                ShowWindow(gdiWindow_, SW_SHOWNOACTIVATE);
                occluded_.store(visibleClientSize(gdiWindow_).isEmpty(), std::memory_order_relaxed);
            }
            std::lock_guard guard(mutex_);
            gdiWindowReady_ = true;
            available_.notify_one();
        }, Qt::QueuedConnection);
        available_.wait(lock, [&] { return stopped_ || generation != generation_ || gdiWindowReady_; });
        if (stopped_ || generation != generation_)
            return nullptr;
        if (!gdiWindow_)
            throw Failure{QStringLiteral("无法创建 GDI 视频窗口。")};
        return gdiWindow_;
    }
    void run()
    {
        HighResTimerGuard timer;
        Runtime runtime;
        std::optional<Gpu> gpu;
        QString gpuError;
        try {
            gpu.emplace(false);
        } catch (const Failure &error) {
            gpuError = error.text;
        }
        QSize display;
        ComPtr<IDXGISwapChain1> swap;
        std::optional<quint64> softwareGeneration;
        std::optional<quint64> hardwareRetriedGeneration;
        for (;;) {
            std::unique_lock lock(mutex_);
            if (stopped_)
                return;
            const auto generation = generation_;
            const auto codec = codec_;
            const auto chroma = chroma_;
            int decoderFps = fps_.load();
            lock.unlock();
            try {
                std::optional<Frame> pending;
                const bool canUseSoftware = codec == VideoCodec::H264 && chroma == VideoChroma::YUV420;
                if (gpu && softwareGeneration != generation) {
                    try {
                        HardwarePlayback output{*gpu, swap, display, codec, chroma, {}};
                        decode(output, view_, pending, decoderFps, codec, generation);
                        continue;
                    } catch (const Failure &) {
                        swap.Reset();
                        // 解锁切屏瞬间可能引发瞬态 DXGI/D3D11 波动，同代先重建设备重试一次硬解再回退软解。
                        if (hardwareRetriedGeneration != generation) {
                            hardwareRetriedGeneration = generation;
                            if (!gpu || FAILED(gpu->device->GetDeviceRemovedReason())) {
                                try {
                                    gpu.emplace(false);
                                } catch (const Failure &error) {
                                    gpu.reset();
                                    gpuError = error.text;
                                }
                            }
                            if (gpu)
                                continue;
                        }
                        if (!canUseSoftware)
                            throw;
                        softwareGeneration = generation;
                    }
                } else if (!canUseSoftware) {
                    throw Failure{gpuError};
                }
                if (HWND window = softwareWindow(generation)) {
                    SoftwarePlayback output;
                    decode(output, window, pending, decoderFps, codec, generation);
                }
            } catch (const Failure &error) {
                lock.lock();
                if (!stopped_ && decoderFps == fps_ && generation == generation_) {
                    lock.unlock();
                    failure_(error.text);
                    lock.lock();
                }
                // 销毁失败的解码器后等待新的协商参数。
                available_.wait(lock, [&] { return stopped_ || fps_ != decoderFps || generation != generation_; });
            }
        }
    }
    template<class Output>
    void decode(Output &output, HWND view, std::optional<Frame> &pending, int &decoderFps,
                VideoCodec codec, quint64 generation)
    {
        std::unique_ptr<Transform> decoder;
        QSize picture;
        auto selectOutput = [&] { output.selectOutput(*decoder, picture); };
        VideoViewport viewport;
        bool redraw = false;
        ComPtr<IMFSample> latest;
        auto draw = [&](IMFSample *sample) {
            redraw = false;
            const auto size = visibleClientSize(view);
            if (size.isEmpty()) {
                occluded_.store(true, std::memory_order_relaxed);
                return;
            }
            const auto hr = output.draw(view, sample, picture, size, viewport, decoderFps,
                                        occluded_.load(std::memory_order_relaxed));
            if (hr == DXGI_STATUS_OCCLUDED) {
                occluded_.store(true, std::memory_order_relaxed);
                return;
            }
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
                return;
            check(hr, "D3D11 显示中断");
            occluded_.store(false, std::memory_order_relaxed);
            LONGLONG stamp = 0;
            if (SUCCEEDED(sample->GetSampleTime(&stamp))) {
                std::lock_guard lock(mutex_);
                // 只用当前解码格式的画面确认呈现。
                if (!stopped_ && generation == generation_)
                    presented_(quint32(stamp * 9 / 1000));
            }
        };
        auto decoded = [&](IMFSample *sample) {
            if (output.accept(sample)) {
                latest = sample;
                draw(sample);
            }
        };
        while (true) {
            {
                std::unique_lock lock(mutex_);
                if (!pending && queue_.empty() && !stopped_ && !repaint_ && generation == generation_) {
                    if (decoder && decoder->events)
                        available_.wait_for(lock, std::chrono::milliseconds(1));
                    else
                        available_.wait(lock, [&] { return stopped_ || !queue_.empty() || repaint_ || generation != generation_; });
                }
                if (stopped_ || generation != generation_)
                    break;
                viewport = viewport_;
                redraw = repaint_;
                repaint_ = false;
                if (!pending && !queue_.empty()) {
                    pending = std::move(queue_.front());
                    queue_.pop_front();
                }
            }
            if (decoder) {
                decoder->poll();
                decoder->drain(selectOutput, decoded);
                if (redraw && latest)
                    draw(latest.Get());
            }
            if (!pending)
                continue;
            if (decoder && !decoder->inputReady()) {
                std::unique_lock lock(mutex_);
                available_.wait_for(lock, std::chrono::milliseconds(1), [&] { return stopped_; });
                continue;
            }
            auto size = videoPictureSize(pending->data, codec);
            const int fps = fps_.load();
            if (size.isValid() && (size != picture || fps != decoderFps)) {
                // 只在新关键帧处重建解码器，回退时跳过缺少参考帧的预测帧。
                decoderFps = fps;
                latest.Reset();
                decoder.reset();
                decoder = output.open(size, decoderFps, pending->data);
                picture = decoder ? size : QSize{};
                if (decoder)
                    decoder->poll();
            }
            if (!picture.isValid()) {
                pending.reset();
                continue;
            }
            if (!decoder->inputReady())
                continue;
            // 将 90 kHz 的 RTP 时间戳换算为 Media Foundation 的 100 纳秒单位。
            auto sample = compressedSample(pending->data, (LONGLONG(pending->stamp) * 1000 + 8) / 9, decoderFps);
            const bool submitted = decoder->submit(sample.Get());
            decoder->poll();
            decoder->drain(selectOutput, decoded);
            // 此次输出也成功后才消费输入，硬解在首帧失败时可原样重投 IDR。
            if (submitted)
                pending.reset();
        }
    }

  public:
    WinPlayer(quintptr view, PresentedFrame present, MediaError failure, VideoCodec codec, VideoChroma chroma)
        : view_(reinterpret_cast<HWND>(view)), presented_(std::move(present)), failure_(std::move(failure)),
          codec_(codec), chroma_(chroma), thread_([this] {
              try {
                  run();
              } catch (const Failure &e) {
                  failed_ = true;
                  failure_(e.text);
              }
          })
    {
    }
    bool presentationOccluded() const override { return occluded_.load(std::memory_order_relaxed); }
    bool setFrameRate(int fps) override
    {
        std::lock_guard lock(mutex_);
        fps_ = fps;
        available_.notify_one();
        return !failed_;
    }
    bool setVideoFormat(VideoCodec codec, VideoChroma chroma) override
    {
        {
            std::lock_guard lock(mutex_);
            codec_ = codec;
            chroma_ = chroma;
            ++generation_;
            queue_.clear();
            needIdr_ = true;
            available_.notify_one();
        }
        if (gdiWindow_)
            ShowWindow(gdiWindow_, SW_HIDE);
        return !failed_;
    }
    void setViewport(VideoViewport viewport) override
    {
        if (gdiWindow_) {
            resizeGdiWindow(gdiWindow_);
            // 软解可能还在等关键帧，恢复窗口后也要允许上层请求刷新。
            if (IsWindowVisible(gdiWindow_))
                occluded_.store(visibleClientSize(gdiWindow_).isEmpty(), std::memory_order_relaxed);
        }
        std::lock_guard guard(mutex_);
        viewport_ = viewport;
        repaint_ = true;
        available_.notify_one();
    }
    void push(const QByteArray &data, quint32 stamp) override
    {
        std::lock_guard lock(mutex_);
        if (queue_.size() >= 3) {
            queue_.clear();
            needIdr_ = true;
        }
        if (needIdr_) {
            bool key = false;
            if (!validAccessUnit(data, key, codec_, chroma_) || !key)
                return;
            needIdr_ = false;
        }
        queue_.push_back({data, stamp});
        available_.notify_one();
    }
    ~WinPlayer() override
    {
        {
            std::lock_guard lock(mutex_);
            stopped_ = true;
        }
        available_.notify_one();
        if (thread_.joinable())
            thread_.join();
        if (gdiWindow_)
            DestroyWindow(gdiWindow_);
    }
};
} // namespace

namespace {
struct WindowsMonitorList {
    QList<DesktopDisplay> displays;
    QHash<QString, DisplayOutput> outputs;
};

QHash<QString, DisplayOutput> displaySources()
{
    QHash<QString, DisplayOutput> result;
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS)
        return result;
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr) != ERROR_SUCCESS)
        return result;
    for (UINT32 i = 0; i < paths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                         path[i].sourceInfo.adapterId, path[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
        const auto name = QString::fromWCharArray(source.viewGdiDeviceName);
        const auto kind = windowsTargetOutput(path[i].targetInfo);
        if (!result.contains(name) || kind == DisplayOutput::Physical ||
            (result.value(name) == DisplayOutput::OtherVirtual && kind == DisplayOutput::WwmmVirtual))
            result.insert(name, kind);
    }
    return result;
}

BOOL CALLBACK collectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM param)
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) {
        // A disconnected RDP session exposes WinDisc even when no desktop output is attached.
        // Skip it before counting screens so a headless host can create its virtual display.
        if (lstrcmpiW(info.szDevice, L"WinDisc") == 0 || lstrcmpiW(info.szDevice, LR"(\\.\WinDisc)") == 0)
            return TRUE;
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        auto name = QString::fromWCharArray(info.szDevice);
        QString persistent;
        for (DWORD i = 0; EnumDisplayDevicesW(info.szDevice, i, &device, EDD_GET_DEVICE_INTERFACE_NAME); ++i) {
            if (device.StateFlags & DISPLAY_DEVICE_ACTIVE) {
                if (device.DeviceString[0])
                    name = QString::fromWCharArray(device.DeviceString);
                persistent = QString::fromWCharArray(device.DeviceID);
                break;
            }
        }
        auto &list = *reinterpret_cast<WindowsMonitorList *>(param);
        const auto source = QString::fromWCharArray(info.szDevice);
        auto output = list.outputs.value(source, DisplayOutput::Physical);
        if (!list.outputs.contains(source)) {
            for (DWORD i = 0; ; ++i) {
                DISPLAY_DEVICEW adapter{};
                adapter.cb = sizeof(adapter);
                if (!EnumDisplayDevicesW(nullptr, i, &adapter, 0))
                    break;
                if (lstrcmpiW(adapter.DeviceName, info.szDevice) != 0)
                    continue;
                const auto description = QString::fromWCharArray(adapter.DeviceString);
                const auto hardware = QString::fromWCharArray(adapter.DeviceID);
                if (hardware.contains(QStringLiteral("WWMMVirtualDisplay"), Qt::CaseInsensitive) ||
                    description == QStringLiteral("WWMM Virtual Display"))
                    output = DisplayOutput::WwmmVirtual;
                else if (description.contains(QStringLiteral("Remote Display Adapter"), Qt::CaseInsensitive) ||
                         hardware.contains(QStringLiteral("RDPIDD"), Qt::CaseInsensitive))
                    output = DisplayOutput::Remote;
                else if (description.contains(QStringLiteral("Virtual Display"), Qt::CaseInsensitive))
                    output = DisplayOutput::OtherVirtual;
                break;
            }
            if (persistent.contains(QStringLiteral("DISPLAY#WWM0001#"), Qt::CaseInsensitive))
                output = DisplayOutput::WwmmVirtual;
        }
        auto r = info.rcMonitor;
        list.displays.append(
            {quintptr(monitor), name, QSize(int(r.right - r.left), int(r.bottom - r.top)),
             bool(info.dwFlags & MONITORINFOF_PRIMARY), persistent, output});
    }
    return TRUE;
}
} // namespace

QList<DesktopDisplay> desktopDisplays()
{
    WindowsMonitorList list{{}, displaySources()};
    EnumDisplayMonitors(nullptr, nullptr, collectMonitor, reinterpret_cast<LPARAM>(&list));
    return list.displays;
}

VideoCodecCapabilities localVideoCapabilities()
{
    static const auto caps = [] {
        VideoCodecCapabilities found;
        try {
            Runtime runtime;
            MFT_REGISTER_TYPE_INFO hevc{MFMediaType_Video, MFVideoFormat_HEVC};
            MFT_REGISTER_TYPE_INFO nv12{MFMediaType_Video, MFVideoFormat_NV12};
            found.hevcEncode = HardwareTransforms::hasCandidates(MFT_CATEGORY_VIDEO_ENCODER, &nv12, &hevc);
            if (found.hevcEncode || HardwareTransforms::hasCandidates(MFT_CATEGORY_VIDEO_DECODER, &hevc, nullptr) ||
                HardwareTransforms::hasCandidates(MFT_CATEGORY_VIDEO_DECODER, &hevc, nullptr, hevcDxvaTransformFlags)) {
                Gpu gpu(false);
                if (found.hevcEncode) {
                    try {
                        auto encoder = hardwareEncoder(gpu, {1280, 720}, videoBitrate, videoFps,
                                                       VideoCodec::HEVC, VideoChroma::YUV444);
                        found.hevc444Encode = bool(encoderSurfaces(gpu, *encoder, {1280, 720}, videoFps, VideoChroma::YUV444));
                    } catch (const Failure &) {
                        // 仅接受 NV12 的驱动仍能编码普通 HEVC。
                    }
                }
                found.hevcDecode = probeHardwareDecoder(gpu, VideoChroma::YUV420, hevc420ProbeFrame());
                if (found.hevcDecode)
                    found.hevc444Decode = probeHardwareDecoder(gpu, VideoChroma::YUV444, hevc444ProbeFrame());
            }
        } catch (const Failure &) {
            // 保留已验证的方向和格式。
        }
        return found;
    }();
    return caps;
}

std::unique_ptr<DesktopCapture> captureDesktop(EncodedFrame output, MediaError error, quint64 display,
                                               VideoQuality quality, bool showCursor, std::function<void()> cursorUnavailable,
                                               int fps, std::function<void(int, QString)> frameRateFallback,
                                               VideoCodec codec, VideoChroma chroma, int initialBitrate)
{
    return std::make_unique<WinCapture>(std::move(output), std::move(error), display, quality, showCursor,
                                        std::move(cursorUnavailable), fps, std::move(frameRateFallback), codec, chroma,
                                        initialBitrate);
}
std::unique_ptr<DesktopPlayer> playDesktop(quintptr view, PresentedFrame present, MediaError failure,
                                          VideoCodec codec, VideoChroma chroma)
{
    return std::make_unique<WinPlayer>(view, std::move(present), std::move(failure), codec, chroma);
}

std::unique_ptr<DesktopCapture> captureConsoleLock(EncodedFrame output, MediaError error, quint64 display,
                                                  VideoQuality quality, VideoCodec codec, VideoChroma chroma, int initialBitrate,
                                                  std::function<bool()> active)
{
    return std::make_unique<ConsoleLockCapture>(std::move(output), std::move(error), display, quality,
                                                codec, chroma, initialBitrate, std::move(active));
}
} // namespace wwmm
