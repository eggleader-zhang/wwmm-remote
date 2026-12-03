#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include "display_classify.h"
#include "presentation.h"
#include "video_decoder.h"
#include <atomic>
#include <mutex>

static NSArray<NSNotificationName> *windowPresentationNotifications()
{
    return @[NSWindowDidChangeOcclusionStateNotification, NSWindowDidMiniaturizeNotification,
             NSWindowDidDeminiaturizeNotification, NSWindowDidChangeScreenNotification];
}

@interface WWMMMetalView : NSView
- (BOOL)isPresentationOccluded;
- (BOOL)isOnVirtualDisplay;
- (void)setPresentationHandler:(std::function<void(bool, bool)>)handler;
@end
@implementation WWMMMetalView {
    __weak NSWindow *observedWindow_;
    std::function<void(bool, bool)> presentationChanged_;
}
- (NSView *)hitTest:(NSPoint)point
{
    return nil; // The hosting Qt window handles focused mouse, keyboard and IME events.
}
- (BOOL)isOpaque
{
    return YES;
}
- (CALayer *)makeBackingLayer
{
    return [CAMetalLayer layer];
}
- (BOOL)isPresentationOccluded
{
    NSWindow *window = self.window;
    return !window.screen || !window.isVisible || window.isMiniaturized ||
           !(window.occlusionState & NSWindowOcclusionStateVisible) || self.isHiddenOrHasHiddenAncestor;
}
- (BOOL)isOnVirtualDisplay
{
    NSScreen *screen = self.window.screen;
    CGDirectDisplayID displayId = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    return displayId && wwmm::classifyMacDisplay(displayId, QString::fromNSString(screen.localizedName)) !=
                            wwmm::DisplayOutput::Physical;
}
- (void)updatePresentation:(NSNotification *)notification
{
    if (presentationChanged_)
        presentationChanged_([self isPresentationOccluded], [self isOnVirtualDisplay]);
}
- (void)setPresentationHandler:(std::function<void(bool, bool)>)handler
{
    presentationChanged_ = std::move(handler);
    [self updatePresentation:nil];
}
- (void)stopObservingWindow
{
    if (NSWindow *window = observedWindow_) {
        for (NSNotificationName name in windowPresentationNotifications())
            [NSNotificationCenter.defaultCenter removeObserver:self name:name object:window];
        observedWindow_ = nil;
    }
}
- (void)viewWillMoveToWindow:(NSWindow *)newWindow
{
    [self stopObservingWindow];
    if (presentationChanged_)
        presentationChanged_(true, false);
    [super viewWillMoveToWindow:newWindow];
}
- (void)viewDidMoveToWindow
{
    [super viewDidMoveToWindow];
    if (NSWindow *window = self.window) {
        observedWindow_ = window;
        for (NSNotificationName name in windowPresentationNotifications())
            [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(updatePresentation:)
                                                       name:name object:window];
    }
    [self updatePresentation:nil];
}
- (void)viewDidHide
{
    [super viewDidHide];
    [self updatePresentation:nil];
}
- (void)viewDidUnhide
{
    [super viewDidUnhide];
    [self updatePresentation:nil];
}
- (void)dealloc
{
    [self stopObservingWindow];
}
- (void)renewGState
{
    [super renewGState];
    [self updateDrawable];
}
- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    [self updateDrawable];
}
- (void)viewDidChangeBackingProperties
{
    [super viewDidChangeBackingProperties];
    [self updateDrawable];
}
- (void)updateDrawable
{
    CAMetalLayer *metal = (CAMetalLayer *)self.layer;
    if ([metal isKindOfClass:[CAMetalLayer class]]) {
        NSSize size = [self convertSizeToBacking:self.bounds.size];
        metal.drawableSize = CGSizeMake(MAX(1, size.width), MAX(1, size.height));
    }
}
@end
namespace wwmm
{
namespace
{
struct Render {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> commands;
    id<MTLRenderPipelineState> pipeline, bgraPipeline;
    CAMetalLayer *layer;
    CVMetalTextureCacheRef textures = nullptr;
    dispatch_queue_t queue = dispatch_queue_create("dev.wwmm.present", DISPATCH_QUEUE_SERIAL);
    dispatch_semaphore_t drawablesAvailable = dispatch_semaphore_create(3);
    std::atomic_bool stopped{false};
    std::atomic_bool occluded{false};
    std::mutex callbackMutex;
    std::mutex pictureMutex;
    CVPixelBufferRef latest = nullptr;
    std::atomic_uint generation{0};
    unsigned pictureGeneration = 0, visibilityGeneration = 0;
    quint32 stamp = 0;
    VideoViewport viewport;
    bool dirty = false, scheduled = false, virtualDisplay = false;
    PresentedFrame presented;
    MediaError failure;
    void updateWindow(bool hidden, bool onVirtual)
    {
        // 持有 pictureMutex 时更新，防止旧的绘制结果覆盖新的窗口状态。
        ++visibilityGeneration;
        virtualDisplay = onVirtual;
        occluded.store(hidden, std::memory_order_relaxed);
    }
    ~Render()
    {
        if (latest)
            CVPixelBufferRelease(latest);
        if (textures)
            CFRelease(textures);
    }
    bool open()
    {
        if (!device || CVMetalTextureCacheCreate(nullptr, nullptr, device, nullptr, &textures))
            return false;
        commands = [device newCommandQueueWithMaxCommandBufferCount:3];
        NSString *code = @R"metal(
#include <metal_stdlib>
using namespace metal;
struct V {float4 pos [[position]];float2 uv;};
vertex V vs(uint id [[vertex_id]], constant float4 &crop [[buffer(0)]]) {
    float2 uv=float2((id<<1)&2,id&2);
    return {float4(uv.x*2-1,1-uv.y*2,0,1),crop.xy + uv * crop.zw};
}
fragment float4 fs(V v [[stage_in]],texture2d<float> y [[texture(0)]],texture2d<float> uv [[texture(1)]]) {
    constexpr sampler s(address::clamp_to_edge,filter::linear);
    float l=1.164384*(y.sample(s,v.uv).r-16.0/255.0);
    float2 c=uv.sample(s,v.uv).rg-128.0/255.0;
    return float4(l+1.792741*c.y,l-0.213249*c.x-0.532909*c.y,l+2.112402*c.x,1);
}
fragment float4 fsBgra(V v [[stage_in]],texture2d<float> image [[texture(0)]]) {
    constexpr sampler s(address::clamp_to_edge,filter::linear);
    return float4(image.sample(s,v.uv).rgb,1);
})metal";
        NSError *err = nil;
        auto lib = [device newLibraryWithSource:code options:nil error:&err];
        if (!lib)
            return false;
        auto desc = [MTLRenderPipelineDescriptor new];
        desc.vertexFunction = [lib newFunctionWithName:@"vs"];
        desc.fragmentFunction = [lib newFunctionWithName:@"fs"];
        desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&err];
        desc.fragmentFunction = [lib newFunctionWithName:@"fsBgra"];
        bgraPipeline = [device newRenderPipelineStateWithDescriptor:desc error:&err];
        return pipeline && bgraPipeline && commands;
    }
};
// 持有 pictureMutex 时调用，最多为最近解码的画面排队一次绘制。
void scheduleDisplay(std::shared_ptr<Render> r)
{
    if (!r->dirty || r->scheduled || !r->latest || r->stopped || r->occluded.load(std::memory_order_relaxed) ||
        dispatch_semaphore_wait(r->drawablesAvailable, DISPATCH_TIME_NOW))
        return;
    r->scheduled = true;
    dispatch_async(r->queue, ^{
      @autoreleasepool {
          CVPixelBufferRef image;
          quint32 stamp;
          unsigned generation, visibilityGeneration;
          bool onVirtual;
          VideoViewport viewport;
          {
              std::lock_guard guard(r->pictureMutex);
              r->scheduled = false;
              if (r->stopped || r->occluded.load(std::memory_order_relaxed)) {
                  dispatch_semaphore_signal(r->drawablesAvailable);
                  return;
              }
              image = CVPixelBufferRetain(r->latest);
              stamp = r->stamp;
              generation = r->pictureGeneration;
              visibilityGeneration = r->visibilityGeneration;
              onVirtual = r->virtualDisplay;
              viewport = r->viewport;
              r->dirty = false;
          }
          id<CAMetalDrawable> dst = [r->layer nextDrawable];
          if (!dst || r->stopped || r->occluded.load(std::memory_order_relaxed)) {
              CVPixelBufferRelease(image);
              dispatch_semaphore_signal(r->drawablesAvailable);
              std::lock_guard guard(r->pictureMutex);
              if (!dst && visibilityGeneration == r->visibilityGeneration)
                  r->occluded.store(true, std::memory_order_relaxed);
              r->dirty = true;
              scheduleDisplay(r);
              return;
          }
          CVMetalTextureRef y = nullptr, uv = nullptr;
          const OSType pixel = CVPixelBufferGetPixelFormatType(image);
          const bool bgra = pixel == kCVPixelFormatType_32BGRA;
          if (bgra) {
              CVMetalTextureCacheCreateTextureFromImage(nullptr, r->textures, image, nullptr, MTLPixelFormatBGRA8Unorm,
                  CVPixelBufferGetWidth(image), CVPixelBufferGetHeight(image), 0, &y);
          } else if (pixel == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
                     pixel == kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange) {
              CVMetalTextureCacheCreateTextureFromImage(
                  nullptr, r->textures, image, nullptr, MTLPixelFormatR8Unorm,
                  CVPixelBufferGetWidthOfPlane(image, 0), CVPixelBufferGetHeightOfPlane(image, 0), 0, &y);
              CVMetalTextureCacheCreateTextureFromImage(
                  nullptr, r->textures, image, nullptr, MTLPixelFormatRG8Unorm,
                  CVPixelBufferGetWidthOfPlane(image, 1), CVPixelBufferGetHeightOfPlane(image, 1), 1, &uv);
          }
          id<MTLCommandBuffer> cb = y && (bgra || uv) ? [r->commands commandBuffer] : nil;
          id<MTLRenderCommandEncoder> enc = nil;
          if (cb) {
              auto pass = [MTLRenderPassDescriptor renderPassDescriptor];
              pass.colorAttachments[0].texture = dst.texture;
              pass.colorAttachments[0].loadAction = MTLLoadActionClear;
              pass.colorAttachments[0].storeAction = MTLStoreActionStore;
              pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
              enc = [cb renderCommandEncoderWithDescriptor:pass];
          }
          // 只有实际提交的命令缓冲才会调用完成回调并归还信号量。
          if (enc) {
              QSize picture(int(CVPixelBufferGetWidth(image)), int(CVPixelBufferGetHeight(image)));
              const auto [source, dest] = viewport.place(picture, {int(dst.texture.width), int(dst.texture.height)});
              const float w = picture.width(), h = picture.height();
              const float crop[] = {source.x() / w, source.y() / h, source.width() / w, source.height() / h};
              [enc setViewport:MTLViewport{double(dest.x()), double(dest.y()), double(dest.width()),
                                           double(dest.height()), 0, 1}];
              [enc setVertexBytes:crop length:sizeof(crop) atIndex:0];
              [enc setRenderPipelineState:bgra ? r->bgraPipeline : r->pipeline];
              [enc setFragmentTexture:CVMetalTextureGetTexture(y) atIndex:0];
              if (uv)
                  [enc setFragmentTexture:CVMetalTextureGetTexture(uv) atIndex:1];
              [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
              [enc endEncoding];
              const auto confirm = [weak = std::weak_ptr<Render>(r), reported = std::make_shared<std::atomic_bool>(false),
                                    onVirtual, visibilityGeneration, generation, stamp](double presentedTime, bool completed) {
                  if (auto renderer = weak.lock()) {
                      std::lock_guard callback(renderer->callbackMutex);
                      if (renderer->stopped || generation != renderer->generation || !renderer->presented)
                          return;
                      {
                          std::lock_guard picture(renderer->pictureMutex);
                          const bool sameWindow = visibilityGeneration == renderer->visibilityGeneration;
                          const bool visible = sameWindow && !renderer->occluded.load(std::memory_order_relaxed);
                          if (!confirmsMetalPresentation(onVirtual, visible, presentedTime, completed) ||
                              reported->exchange(true))
                              return;
                          if (!onVirtual && sameWindow && renderer->occluded.exchange(false, std::memory_order_relaxed))
                              scheduleDisplay(renderer);
                      }
                      renderer->presented(stamp);
                  }
              };
              [dst addPresentedHandler:^(id<MTLDrawable> d) {
                const auto time = d.presentedTime;
                if (time > 0)
                    confirm(time, false);
              }];
              [cb addCompletedHandler:^(id<MTLCommandBuffer> command) {
                if (onVirtual && command.status == MTLCommandBufferStatusCompleted)
                    confirm(0, true);
                if (command.status == MTLCommandBufferStatusError && !r->stopped && generation == r->generation)
                    r->failure(QStringLiteral("Metal 无法呈现解码画面。"));
                CFRelease(y);
                if (uv)
                    CFRelease(uv);
                CVPixelBufferRelease(image);
                dispatch_semaphore_signal(r->drawablesAvailable);
                std::lock_guard guard(r->pictureMutex);
                scheduleDisplay(r);
              }];
              [cb presentDrawable:dst];
              [cb commit];
          } else {
              if (!r->stopped && generation == r->generation)
                  r->failure(QStringLiteral("Metal 无法准备解码画面的渲染资源。"));
              if (y)
                  CFRelease(y);
              if (uv)
                  CFRelease(uv);
              CVPixelBufferRelease(image);
              dispatch_semaphore_signal(r->drawablesAvailable);
              std::lock_guard guard(r->pictureMutex);
              scheduleDisplay(r);
          }
      }
    });
}
class MacPlayer final : public DesktopPlayer
{
    WWMMMetalView *view_ = nil;
    std::shared_ptr<Render> render_ = std::make_shared<Render>();
    std::unique_ptr<MacVideoDecoder> decoder_;
    MediaError failure_;
    VideoCodec codec_;
    VideoChroma chroma_;
    std::atomic_bool decoderFailed_{false};
    int fps_ = videoFps;

    void openDecoder()
    {
        decoder_ = std::make_unique<MacVideoDecoder>([r = render_, generation = render_->generation.load()](CVPixelBufferRef image, quint32 stamp) {
            std::lock_guard guard(r->pictureMutex);
            if (generation != r->generation)
                return;
            if (r->latest)
                CVPixelBufferRelease(r->latest);
            r->latest = CVPixelBufferRetain(image);
            r->stamp = stamp;
            r->pictureGeneration = generation;
            r->dirty = true;
            scheduleDisplay(r);
        }, [this](QString error) {
            if (!decoderFailed_.exchange(true))
                failure_(std::move(error));
        }, codec_, chroma_);
    }

  public:
    MacPlayer(quintptr native, PresentedFrame presented, MediaError error, VideoCodec codec, VideoChroma chroma)
        : failure_(std::move(error)), codec_(codec), chroma_(chroma)
    {
        auto *host = (__bridge NSView *)reinterpret_cast<void *>(native);
        auto r = render_;
        r->presented = std::move(presented);
        r->failure = failure_;
        if (!host || !r->open()) {
            failure_(QStringLiteral("无法创建 Metal 视频显示器。"));
            return;
        }
        view_ = [[WWMMMetalView alloc] initWithFrame:host.bounds];
        view_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        view_.wantsLayer = YES;
        [view_ setPresentationHandler:[weak = std::weak_ptr<Render>(r)](bool hidden, bool onVirtual) {
            if (auto renderer = weak.lock()) {
                std::lock_guard guard(renderer->pictureMutex);
                renderer->updateWindow(hidden, onVirtual);
                if (!hidden) {
                    renderer->dirty = true;
                    scheduleDisplay(renderer);
                }
            }
        }];
        [host addSubview:view_];
        r->layer = (CAMetalLayer *)view_.layer;
        r->layer.device = r->device;
        r->layer.opaque = YES;
        r->layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        r->layer.maximumDrawableCount = 3;
        r->layer.displaySyncEnabled = NO;
        r->layer.framebufferOnly = YES;
        r->layer.allowsNextDrawableTimeout = YES;
        [view_ updateDrawable];
        openDecoder();
    }
    bool presentationOccluded() const override { return render_->occluded.load(std::memory_order_relaxed); }
    bool setVideoFormat(VideoCodec codec, VideoChroma chroma) override
    {
        if (!decoder_)
            return false;
        {
            std::lock_guard guard(render_->callbackMutex);
            ++render_->generation;
        }
        decoder_.reset();
        codec_ = codec;
        chroma_ = chroma;
        decoderFailed_ = false;
        openDecoder();
        return true;
    }
    bool setFrameRate(int fps) override
    {
        if (!decoder_)
            return false;
        if (fps_ != fps && decoderFailed_)
            setVideoFormat(codec_, chroma_);
        fps_ = fps;
        return true;
    }

    void setViewport(VideoViewport viewport) override
    {
        const bool hidden = !view_ || [view_ isPresentationOccluded];
        const bool onVirtual = [view_ isOnVirtualDisplay];
        std::lock_guard guard(render_->pictureMutex);
        if (hidden || render_->occluded.load(std::memory_order_relaxed) || onVirtual != render_->virtualDisplay)
            render_->updateWindow(hidden, onVirtual);
        render_->viewport = viewport;
        render_->dirty = true;
        scheduleDisplay(render_);
    }
    void push(const QByteArray &frame, quint32 timestamp) override
    {
        if (decoder_)
            decoder_->push(frame, timestamp);
    }
    ~MacPlayer() override
    {
        {
            std::lock_guard guard(render_->callbackMutex);
            render_->stopped = true;
            render_->presented = {};
        }
        decoder_.reset();
        dispatch_sync(render_->queue, ^{
                      });
        [view_ removeFromSuperview];
    }
};
} // namespace
std::unique_ptr<DesktopPlayer> playDesktop(quintptr view, PresentedFrame present, MediaError error,
                                          VideoCodec codec, VideoChroma chroma)
{
    return std::make_unique<MacPlayer>(view, std::move(present), std::move(error), codec, chroma);
}
} // namespace wwmm
