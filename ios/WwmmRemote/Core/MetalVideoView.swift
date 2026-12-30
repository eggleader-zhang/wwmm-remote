import CoreVideo
import Foundation
import Metal
import MetalKit
import SwiftUI

/// 保存最新解码帧的线程安全容器，供 Metal 渲染视图零拷贝读取。
final class VideoFrameStore {
    private let lock = NSLock()
    private var latestBuffer: CVPixelBuffer?
    private(set) var width: Int = 0
    private(set) var height: Int = 0

    func update(_ buffer: CVPixelBuffer, width: Int, height: Int) {
        lock.lock()
        latestBuffer = buffer
        self.width = width
        self.height = height
        lock.unlock()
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
        lock.unlock()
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

/// 基于 Metal + CVMetalTextureCache 的低延迟 NV12 画面渲染器。
/// 使用运行时源码编译 MSL Shader，确保真机与模拟器无需额外预编译管线。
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
        constexpr sampler s(mag_filter::linear, min_filter::linear);
        float y = yTex.sample(s, in.texCoord).r - (16.0 / 255.0);
        float2 uv = uvTex.sample(s, in.texCoord).rg - float2(0.5, 0.5);
        float r = 1.164383 * y + 1.596027 * uv.y;
        float g = 1.164383 * y - 0.391762 * uv.x - 0.812968 * uv.y;
        float b = 1.164383 * y + 2.017232 * uv.x;
        return float4(saturate(float3(r, g, b)), 1.0);
    }
    """

    private let device: MTLDevice
    private let commandQueue: MTLCommandQueue
    private let pipelineState: MTLRenderPipelineState
    private var textureCache: CVMetalTextureCache?
    private let frameStore: VideoFrameStore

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

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {}

    func draw(in view: MTKView) {
        guard let drawable = view.currentDrawable,
              let rpd = view.currentRenderPassDescriptor,
              let cmd = commandQueue.makeCommandBuffer() else { return }

        rpd.colorAttachments[0].clearColor = MTLClearColor(red: 0.05, green: 0.07, blue: 0.11, alpha: 1.0)
        rpd.colorAttachments[0].loadAction = .clear

        guard let encoder = cmd.makeRenderCommandEncoder(descriptor: rpd) else { return }
        let snap = frameStore.current()
        if let pb = snap.buffer, let cache = textureCache {
            let vw = CVPixelBufferGetWidth(pb)
            let vh = CVPixelBufferGetHeight(pb)
            var yCV: CVMetalTexture?
            var uvCV: CVMetalTexture?
            let yOk = CVMetalTextureCacheCreateTextureFromImage(
                kCFAllocatorDefault, cache, pb, nil, .r8Unorm, vw, vh, 0, &yCV
            )
            let uvOk = CVMetalTextureCacheCreateTextureFromImage(
                kCFAllocatorDefault, cache, pb, nil, .rg8Unorm, vw / 2, vh / 2, 1, &uvCV
            )
            if yOk == kCVReturnSuccess, uvOk == kCVReturnSuccess,
               let yT = yCV.flatMap(CVMetalTextureGetTexture),
               let uvT = uvCV.flatMap(CVMetalTextureGetTexture) {
                let rect = videoContentRect(containerSize: view.drawableSize, videoWidth: vw, videoHeight: vh)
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
        encoder.endEncoding()
        cmd.present(drawable)
        cmd.commit()
    }
}

/// SwiftUI 可嵌入的 Metal 远程画面视图（无 Metal 设备环境自动退回纯色背景）。
struct MetalVideoView: UIViewRepresentable {
    let frameStore: VideoFrameStore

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
        view.preferredFramesPerSecond = 60
        view.isOpaque = true
        view.backgroundColor = UIColor(red: 0.05, green: 0.07, blue: 0.11, alpha: 1.0)
        view.delegate = renderer
        return view
    }

    func updateUIView(_ uiView: UIView, context: Context) {}

    final class Coordinator {
        let renderer: MetalVideoRenderer?
        init(frameStore: VideoFrameStore) {
            self.renderer = MetalVideoRenderer(frameStore: frameStore)
        }
    }
}
