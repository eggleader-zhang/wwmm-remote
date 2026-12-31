import CoreVideo
import Foundation
import Metal
import MetalKit
import SwiftUI
import UIKit

/// 保存最新解码帧的线程安全容器，支持多播通知，供 Metal 渲染视图零拷贝读取。
final class VideoFrameStore {
    private let lock = NSLock()
    private var latestBuffer: CVPixelBuffer?
    private var width: Int = 0
    private var height: Int = 0
    private var nextToken: UInt64 = 0
    private var listeners: [UInt64: () -> Void] = [:]

    func addListener(_ handler: @escaping () -> Void) -> UInt64 {
        lock.lock()
        nextToken &+= 1
        let token = nextToken
        listeners[token] = handler
        lock.unlock()
        return token
    }

    func removeListener(_ token: UInt64) {
        lock.lock()
        listeners.removeValue(forKey: token)
        lock.unlock()
    }

    func update(_ buffer: CVPixelBuffer, width: Int, height: Int) {
        lock.lock()
        latestBuffer = buffer
        self.width = width
        self.height = height
        let callbacks = Array(listeners.values)
        lock.unlock()
        for cb in callbacks { cb() }
    }

    func current() -> (buffer: CVPixelBuffer?, width: Int, height: Int) {
        lock.lock()
        defer { lock.unlock() }
        return (latestBuffer, width, height)
    }

    func clear() {
        lock.lock()
        latestBuffer = nil
        width = 0
        height = 0
        let callbacks = Array(listeners.values)
        lock.unlock()
        for cb in callbacks { cb() }
    }
}

/// 计算视频画面在容器内按原始宽高比居中自适应（Aspect Fit）后的绘制区域。
func videoContentRect(containerSize: CGSize, videoWidth: Int, videoHeight: Int) -> CGRect {
    guard containerSize.width > 0, containerSize.height > 0, videoWidth > 0, videoHeight > 0 else {
        return CGRect(origin: .zero, size: containerSize)
    }
    let scale = min(containerSize.width / CGFloat(videoWidth), containerSize.height / CGFloat(videoHeight))
    let w = CGFloat(videoWidth) * scale
    let h = CGFloat(videoHeight) * scale
    return CGRect(
        x: (containerSize.width - w) * 0.5,
        y: (containerSize.height - h) * 0.5,
        width: w,
        height: h
    )
}

/// 基于 Metal + CVMetalTextureCache 的低延迟 NV12 画面渲染器（严格使用 BT.709 Video Range）。
/// - 监听前后台状态自动暂停 GPU 提交，防止退后台触发 kIOGPUCommandBufferCallbackErrorBackgroundExecutionNotPermitted；
/// - 每次绘制通过 addCompletedHandler 延长 CVMetalTexture 生命周期并定时 flush 纹理缓存防内存堆积。
final class MetalVideoRenderer: NSObject, MTKViewDelegate {
    private static let shaderSource = """
    #include <metal_stdlib>
    using namespace metal;

    struct VertexOut {
        float4 position [[position]];
        float2 texCoord;
    };

    vertex VertexOut vertexMain(uint vid [[vertex_id]], constant float4 *quad [[buffer(0)]]) {
        VertexOut out;
        float4 v = quad[vid];
        out.position = float4(v.xy, 0.0, 1.0);
        out.texCoord = v.zw;
        return out;
    }

    fragment float4 fragmentNV12(
        VertexOut in [[stage_in]],
        texture2d<float> yTex [[texture(0)]],
        texture2d<float> uvTex [[texture(1)]]
    ) {
        constexpr sampler s(address::clamp_to_edge, filter::linear);
        float l = 1.164384 * (yTex.sample(s, in.texCoord).r - (16.0 / 255.0));
        float2 c = uvTex.sample(s, in.texCoord).rg - (128.0 / 255.0);
        return float4(saturate(float3(
            l + 1.792741 * c.y,
            l - 0.213249 * c.x - 0.532909 * c.y,
            l + 2.112402 * c.x
        )), 1.0);
    }
    """

    private let device: MTLDevice
    private let commandQueue: MTLCommandQueue
    private let pipelineState: MTLRenderPipelineState
    private var textureCache: CVMetalTextureCache?
    private let frameStore: VideoFrameStore
    private var isBackgrounded = false
    private var lastVideoSize: CGSize = .zero
    private var frameCounter = 0
    private var drawableRetryCount = 0
    private static let maxDrawableRetries = 3

    init?(frameStore: VideoFrameStore) {
        self.frameStore = frameStore
        guard let dev = MTLCreateSystemDefaultDevice(),
              let queue = dev.makeCommandQueue(),
              let library = try? dev.makeLibrary(source: Self.shaderSource, options: nil),
              let vs = library.makeFunction(name: "vertexMain"),
              let fs = library.makeFunction(name: "fragmentNV12") else {
            return nil
        }
        let desc = MTLRenderPipelineDescriptor()
        desc.vertexFunction = vs
        desc.fragmentFunction = fs
        desc.colorAttachments[0].pixelFormat = .bgra8Unorm
        guard let pso = try? dev.makeRenderPipelineState(descriptor: desc) else { return nil }
        self.device = dev
        self.commandQueue = queue
        self.pipelineState = pso
        super.init()
        var cache: CVMetalTextureCache?
        CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, dev, nil, &cache)
        self.textureCache = cache
    }

    func setBackgrounded(_ backgrounded: Bool, view: MTKView?) {
        isBackgrounded = backgrounded
        drawableRetryCount = 0
        // 保持按需渲染（isPaused = true），回前台仅补刷一帧避免 CADisplayLink 启停抖动。
        view?.isPaused = true
        if backgrounded, let cache = textureCache {
            CVMetalTextureCacheFlush(cache, 0)
        } else if !backgrounded {
            view?.setNeedsDisplay()
        }
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {
        if !isBackgrounded && size.width > 0 && size.height > 0 {
            drawableRetryCount = 0
            view.setNeedsDisplay()
        }
    }

    func draw(in view: MTKView) {
        guard !isBackgrounded,
              view.window != nil,
              view.drawableSize.width > 0,
              view.drawableSize.height > 0 else { return }
        guard let drawable = view.currentDrawable,
              let rpd = view.currentRenderPassDescriptor,
              let cmd = commandQueue.makeCommandBuffer() else {
            // 静态画面偶发取不到 drawable 时带退避与上限补刷，防止主线程死循环。
            if drawableRetryCount < Self.maxDrawableRetries {
                drawableRetryCount += 1
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.016) { [weak self, weak view] in
                    guard let self = self, !self.isBackgrounded, let view = view, view.window != nil else { return }
                    view.setNeedsDisplay()
                }
            }
            return
        }
        drawableRetryCount = 0

        rpd.colorAttachments[0].clearColor = MTLClearColor(red: 0.05, green: 0.07, blue: 0.11, alpha: 1.0)
        rpd.colorAttachments[0].loadAction = .clear

        var heldBuffer: CVPixelBuffer?
        var heldY: CVMetalTexture?
        var heldUV: CVMetalTexture?

        guard let encoder = cmd.makeRenderCommandEncoder(descriptor: rpd) else { return }
        let snap = frameStore.current()
        if let pb = snap.buffer, let cache = textureCache {
            let fmt = CVPixelBufferGetPixelFormatType(pb)
            if fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
                || fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange {
                let yW = CVPixelBufferGetWidthOfPlane(pb, 0)
                let yH = CVPixelBufferGetHeightOfPlane(pb, 0)
                let uvW = CVPixelBufferGetWidthOfPlane(pb, 1)
                let uvH = CVPixelBufferGetHeightOfPlane(pb, 1)
                let currentSize = CGSize(width: yW, height: yH)
                if currentSize != lastVideoSize {
                    lastVideoSize = currentSize
                    CVMetalTextureCacheFlush(cache, 0)
                }
                var yCV: CVMetalTexture?
                var uvCV: CVMetalTexture?
                let yOk = CVMetalTextureCacheCreateTextureFromImage(
                    kCFAllocatorDefault, cache, pb, nil, .r8Unorm, yW, yH, 0, &yCV
                )
                let uvOk = CVMetalTextureCacheCreateTextureFromImage(
                    kCFAllocatorDefault, cache, pb, nil, .rg8Unorm, uvW, uvH, 1, &uvCV
                )
                if yOk == kCVReturnSuccess, uvOk == kCVReturnSuccess,
                   let yT = yCV.flatMap(CVMetalTextureGetTexture),
                   let uvT = uvCV.flatMap(CVMetalTextureGetTexture) {
                    heldBuffer = pb
                    heldY = yCV
                    heldUV = uvCV
                    let rect = videoContentRect(containerSize: view.drawableSize, videoWidth: yW, videoHeight: yH)
                    let cw = max(1, view.drawableSize.width)
                    let ch = max(1, view.drawableSize.height)
                    let x0 = Float((rect.minX / cw) * 2 - 1)
                    let x1 = Float((rect.maxX / cw) * 2 - 1)
                    let y0 = Float(1 - (rect.maxY / ch) * 2)
                    let y1 = Float(1 - (rect.minY / ch) * 2)
                    let quad: [SIMD4<Float>] = [
                        SIMD4(x0, y0, 0, 1),
                        SIMD4(x1, y0, 1, 1),
                        SIMD4(x0, y1, 0, 0),
                        SIMD4(x1, y1, 1, 0)
                    ]
                    encoder.setRenderPipelineState(pipelineState)
                    encoder.setVertexBytes(quad, length: MemoryLayout<SIMD4<Float>>.stride * quad.count, index: 0)
                    encoder.setFragmentTexture(yT, index: 0)
                    encoder.setFragmentTexture(uvT, index: 1)
                    encoder.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4)
                }
            }
        }
        encoder.endEncoding()
        cmd.addCompletedHandler { [heldBuffer, heldY, heldUV] _ in
            // 显式捕获纹理与 CVPixelBuffer，确保 GPU 采样完毕后再释放引用。
            _ = heldBuffer
            _ = heldY
            _ = heldUV
        }
        cmd.present(drawable)
        cmd.commit()

        frameCounter += 1
        if frameCounter >= 120, let cache = textureCache {
            frameCounter = 0
            CVMetalTextureCacheFlush(cache, 0)
        }
    }
}

/// SwiftUI 可嵌入的 Metal 远程画面视图（支持 ProMotion 120Hz 与前后台安全暂停）。
struct MetalVideoView: UIViewRepresentable {
    let frameStore: VideoFrameStore
    var targetFrameRate: Int = 60

    func makeCoordinator() -> Coordinator {
        Coordinator(frameStore: frameStore)
    }

    func makeUIView(context: Context) -> UIView {
        guard let renderer = context.coordinator.renderer,
              let device = MTLCreateSystemDefaultDevice() else {
            let fallback = UIView()
            fallback.backgroundColor = UIColor(red: 0.05, green: 0.07, blue: 0.11, alpha: 1.0)
            return fallback
        }
        let view = MTKView(frame: .zero, device: device)
        view.framebufferOnly = true
        view.colorPixelFormat = .bgra8Unorm
        view.preferredFramesPerSecond = max(30, min(120, targetFrameRate))
        view.enableSetNeedsDisplay = true
        view.isPaused = true
        view.isOpaque = true
        view.backgroundColor = UIColor(red: 0.05, green: 0.07, blue: 0.11, alpha: 1.0)
        view.delegate = renderer
        context.coordinator.attach(mtkView: view)
        return view
    }

    func updateUIView(_ uiView: UIView, context: Context) {
        guard let view = uiView as? MTKView else { return }
        let maxScreenFps = view.window?.windowScene?.screen.maximumFramesPerSecond ?? 120
        let desired = max(30, min(maxScreenFps, targetFrameRate))
        if view.preferredFramesPerSecond != desired {
            view.preferredFramesPerSecond = desired
        }
        if !context.coordinator.backgrounded && view.drawableSize.width > 0 && view.drawableSize.height > 0 {
            view.setNeedsDisplay()
        }
    }

    final class Coordinator {
        let renderer: MetalVideoRenderer?
        let frameStore: VideoFrameStore
        private weak var mtkView: MTKView?
        private var observers: [NSObjectProtocol] = []
        private var listenerToken: UInt64?
        fileprivate var backgrounded = false

        init(frameStore: VideoFrameStore) {
            self.frameStore = frameStore
            self.renderer = MetalVideoRenderer(frameStore: frameStore)
        }

        deinit {
            for token in observers {
                NotificationCenter.default.removeObserver(token)
            }
            if let listenerToken {
                frameStore.removeListener(listenerToken)
            }
        }

        func attach(mtkView: MTKView) {
            self.mtkView = mtkView
            let nc = NotificationCenter.default
            observers.append(nc.addObserver(forName: UIApplication.willResignActiveNotification, object: nil, queue: .main) { [weak self] _ in
                self?.backgrounded = true
                self?.renderer?.setBackgrounded(true, view: self?.mtkView)
            })
            observers.append(nc.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { [weak self] _ in
                self?.backgrounded = true
                self?.renderer?.setBackgrounded(true, view: self?.mtkView)
            })
            observers.append(nc.addObserver(forName: UIApplication.didBecomeActiveNotification, object: nil, queue: .main) { [weak self] _ in
                self?.backgrounded = false
                self?.renderer?.setBackgrounded(false, view: self?.mtkView)
            })

            // 使用多播监听：视图转场期间多个 MetalVideoView 并存时互不覆盖、互不误清。
            listenerToken = frameStore.addListener { [weak self] in
                DispatchQueue.main.async {
                    guard let self = self, !self.backgrounded, let view = self.mtkView else { return }
                    view.setNeedsDisplay()
                }
            }
            mtkView.setNeedsDisplay()
        }
    }
}
