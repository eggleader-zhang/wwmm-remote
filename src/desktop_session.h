#pragma once
#include "cursor_shape.h"
#include "discovery.h"
#include "desktop_display.h"
#include "session_data.h"
#include "audio_stream.h"
#include "video_packets.h"
#include "native_desktop.h"
#include "desktop_input.h"
#include "trusted_channel.h"
#include "session_transport.h"
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QTimer>
#include <functional>
#include <optional>

namespace wwmm {
class VideoLink;
struct ConnectionStats {
    QString tlsVersion, cipherSuite;
    Endpoint peer{};
    ConnectionInfo route;
    std::optional<double> tcpConnectMs, rttMs, jitterMs, lossPercent;
    qint64 mediaBytesPerSecond = 0, videoBitsPerSecond = 0;
    VideoQuality quality = VideoQuality::FullHD;
    int framesPerSecond = 0;
    int targetFrameRate = videoFps, frameRateLimit = videoFps;
    // 当前会话生效的手动视频码率上限，0 表示自动。
    int bitrateLimitMbps = 0;
    QSize frameSize;
    std::optional<DesktopOS> peerOS;
    bool audioEnabled = false;
    bool adaptiveReduced = false;
    VideoCodec codec = VideoCodec::H264;
    VideoChroma chroma = VideoChroma::YUV420;
};

class DesktopSession final : public QObject {
    Q_OBJECT
  public:
    enum State { Idle, Connecting, Waiting, Requested, Sharing, Viewing, Interrupted };

    DesktopSession(LanProbe &probe, DeviceStore &store, std::function<bool(QString &)> allowInput,
                   QObject *parent = nullptr, std::function<VideoCodecCapabilities()> probeCodecs = localVideoCapabilities,
                   DesktopOS platform = localOS(), bool acceptInbound = true);
    ~DesktopSession() override;

    State state() const { return state_; }
    void setHostScreenLocked(bool locked);
    bool inScreenTransition() const;
    static qint64 heartbeatTimeoutMs(bool interactive, NetworkScope scope, bool screenTransition);
    bool authorizedForLockScreen() const
    {
        return state_ == Sharing &&
               (usingDirectAccess_ || (!internet() && store_.allowsDirectAccess(selected_)));
    }
    bool canInstallUpdate() const { return state_ == Idle && !control_ && data_.fileState() == SessionData::NoFile; }
    bool reserveUpdate() { return installing_ = canInstallUpdate(); }
    void releaseUpdate() { installing_ = false; }

    QString peerName() const;
    DeviceStore &store() const { return store_; }
    // 当前登录账号的绑定设备解析回调：返回设备名称表示可信。
    void setAccountPeerResolver(std::function<std::optional<QString>(const QByteArray &key)> fn);
    // 账号访问验证回调：modeFn 返回本机策略，verifyFn 校验主控端提交的密码。
    void setAccountAccessPolicy(std::function<QString()> modeFn,
                                std::function<bool(const QString &mode, const QString &secret)> verifyFn);
    void submitAccessPassword(const QString &secret);
    ConnectionStats connectionStats() const;
    void view(const NearbyDevice &peer, bool withInput = false, bool fallback = false, bool force = false);
    void viewEndpoint(const QByteArray &peerKey, const Endpoint &endpoint, bool withInput = false, bool fallback = false, bool force = false);
    std::optional<Endpoint> reconnectEndpoint() const;

    bool beginInternet(const ConnectionInfo &info, bool force = false);
    bool isInstalling() const { return installing_; }
    void stopForTakeover(const QString &newPeerName);
    bool attachInternet(SessionTransport *transport);
    bool recovering() const { return retrying_; }
    bool recoveryPending() const { return recoverPending_; }
    bool recoveryCancelled() const { return recoverCancelled_; }
    void cancelInternetRecovery();
    void pauseInternetRecovery();
    bool internet() const { return route_.internet(); }
    const ConnectionInfo &route() const { return route_; }
    bool interactive() const { return interactive_; }

    bool extended() const { return extended_; }

    bool richMedia() const { return rich_; }
    bool supportsInitialMediaPrefs() const { return initialMediaPrefsProtocol_; }

    VideoQuality quality() const { return quality_; }
    VideoQuality qualityLimit() const { return qualityLimit_; }

    void chooseQuality(VideoQuality quality);
    bool reduceQuality();

    bool codecProtocol() const { return codecProtocol_; }
    bool supportsHevc() const { return formatLimit_ >= Hevc420; }
    bool supportsChroma444() const { return formatLimit_ >= Hevc444; }
    VideoCodec codec() const { return format_ == Avc420 ? VideoCodec::H264 : VideoCodec::HEVC; }
    VideoCodec preferredCodec() const { return preferredVideoFormat() == Avc420 ? VideoCodec::H264 : VideoCodec::HEVC; }
    VideoChroma chroma() const { return format_ == Hevc444 ? VideoChroma::YUV444 : VideoChroma::YUV420; }
    VideoChroma preferredChroma() const { return preferredVideoFormat() == Hevc444 ? VideoChroma::YUV444 : VideoChroma::YUV420; }
    void chooseVideoFormat(VideoCodec codec, VideoChroma chroma);
    bool reduceVideoFormat(const QString &reason = {});
    bool recoverVideo(const QString &reason = {});

    bool frameRateProtocol() const { return frameRateProtocol_; }
    int frameRate() const { return frameRate_; }
    int frameRateLimit() const { return frameRateLimit_; }
    void chooseFrameRate(int fps);
    bool reduceFrameRate(const QString &reason = {});
    void reportFrameRateFallback(int activeFps, const QString &reason = {});

    // 视频码率上限控制：仅对支持 O 扩展子指令的会话生效，0=自动，或 4/8/15/30 Mbps。
    int bitrateLimitMbps() const { return bitrateLimitMbps_; }
    int captureBitrate() const;
    bool supportsBitrateControl() const { return bitrateControlSupported_; }
    void setInitialBitrateLimitMbps(std::optional<int> mbps);
    void chooseBitrateLimitMbps(int mbps);

    bool localSound() const { return localSound_ != 0; }

    bool peerSound() const { return peerSound_ != 0; }

    std::shared_ptr<AudioStream> sound() const { return sound_; }

    void enableSound(bool enable);

    QByteArray peerKey() const { return selected_; }

    SessionData &dataLink() { return data_; }

    const QList<DesktopDisplay> &displays() const { return displays_; }

    quint64 displayId() const { return display_; }

    void updateHostDisplays(QList<DesktopDisplay> displays, bool restart = false, const QString &restoreScreen = {});
    void chooseDisplay(quint64 id);
    void picturePresented();

    DesktopOS peerOS() const { return peerOS_; }

    bool usesMacKeyboard() const { return state_ == Viewing && macKeyboardProtocol_ && autoMacKeys_; }
    bool supportsRttProbe() const { return rttProtocol_; }
    void setAutoMacKeys(bool enabled);
    bool canSetRemoteCursor() const { return cursorProtocol_ && !cursorUnavailable_; }
    bool supportsCursorShape() const { return cursorShapeProtocol_; }
    bool canSyncCursorShape() const { return cursorShapeProtocol_ && !cursorUnavailable_; }
    bool prefersRemoteCursor() const { return preferCursor_; }
    bool captureCursorVisible() const { return captureCursor_; }
    void setRemoteCursorVisible(bool visible, bool rememberPreference = true);
    void reportCursorUnavailable();
    void sendCursorShape(const CursorShape &shape);

    bool supportsCapsLockState() const { return capsLockProtocol_; }
    std::optional<bool> remoteCapsLock() const { return remoteCapsLock_; }
    void reportCapsLock(bool on);
    void sendInput(InputEvent event, bool useMacKeyboard = true);
    void reportFocus(InputFocus focus);
    void accept(bool rememberDevice = false);
    void stop(const QString &reason = {});
    void interrupt(const QString &reason);
    void sendFrame(QByteArray annexB, quint32 timestamp, bool keyframe);
    // 在会话线程获取，返回的回调可在编码线程调用，重启采集或结束共享后失效。
    EncodedFrame directFrameSender();
    void refreshVideo();
  signals:
    void changed();
    void reconnectAvailabilityChanged();
    void localUnreachable(const QByteArray &peer, bool control, bool force = false);
    void peerBusy(const QByteArray &peerKey, const QString &peerName, const QString &currentHolder,
                  bool interactive, bool internet);
    void preempted(const QString &reason);
    void retryInternet();
    void internetEnded(const QByteArray &sessionId, bool recover, bool lost, bool preempted = false);
    void ended(bool targetUnreachable);
    void displaysChanged();
    void displaySwitched(bool formatOnly);
    void beforePaste();
    void qualityChanged();
    void frameRateChanged();
    void bitrateLimitChanged();
    void soundChanged();
    void connectionStatsChanged();
    void notice(const QString &message);
    void frame(const QByteArray &annexB, quint32 timestamp);
    void keyframeNeeded();
    void bitrateChanged(int bitsPerSecond);
    void inputReceived(const wwmm::InputEvent &event);
    void focusReceived(wwmm::InputFocus focus);
    void macKeyboardChanged(bool enabled);
    void captureCursorChanged();
    void remoteCursorUnavailable();
    void cursorShapeReceived(const wwmm::CursorShape &shape);
    void capsLockReceived(bool on);
    void accessPasswordRequired(const QByteArray &peerKey, const QString &peerName,
                                const QString &mode, bool retryAfterError);

  private:
    friend struct DesktopTransportTest;
    struct Network;
    using MediaFactory = std::function<VideoLink *(bool, QObject *)>;
    MediaFactory mediaFactory_;
    // v19 的格式按保真度排列，同一数值也是协议中的单字节标识。
    enum Format : quint8 { Avc420, Hevc420, Hevc444 };
    Format preferredVideoFormat() const;
    Format localFormatLimit(bool encoding) const;
    void startControl();
    void requestView(const NearbyDevice &peer, bool withInput, bool queryEndpoint, bool fallback, bool force = false);
    void setPeerProtocol(DesktopOS os, int version, bool withInput);
    void applyVideoFormat(Format active, Format preferred);
    void attach(QTcpSocket *socket, const LanAddress &link, QByteArray expected, bool withInput = false);
    void attachStream(QIODevice *socket, const LanAddress *link, QByteArray expected, bool withInput,
                      TrustedChannel *authenticated = nullptr);
    void acceptPending(QTcpSocket *socket, const LanAddress &link);
    QSet<TrustedChannel *> pendingInbound_;
    bool forceTakeover_ = false, takingOver_ = false;
    QString pendingAuthMode_;
    bool prepareNetwork();
    bool startNetwork();
    bool displayMessage(const QByteArray &data);
    bool mediaMessage(const QByteArray &data);
    void appendMediaOptions(QByteArray &message) const;
    void flushCursorShape();
    void resetCursorShapes();
    void probeRtt();
    void applyQuality(VideoQuality quality, bool keepEstimate = false);
    void updateVideoBitrate(bool keepEstimate = false);
    void applyFrameRate(int fps, bool restartCapture = true);
    void retryDisplayFrameRate(bool formatOnly);
    void syncSound();
    void attachSound();
    void startDisplay(quint64 id, bool formatOnly = false);
    void drainPaste();
    void handle(const QByteArray &data);
    void handleFrame(const QByteArray &data, bool verified);
    void startSharing(bool rememberDevice);
    void setState(State state);
    void check();
    void checkStillFrame();
    void finishSession(const QString &reason, bool transportLost);
    void receiveInput(const InputEvent &event);
    bool isTrustedPeer(const QByteArray &key) const;
    bool isAccountPeer(const QByteArray &key) const;
    QString trustedPeerName(const QByteArray &key) const;
    const DesktopOS platform_;
    LanProbe &probe_;
    DeviceStore &store_;
    std::function<bool(QString &)> allowInput_;
    SessionData data_;
    TrustedChannel *control_ = nullptr;
    ConnectionInfo route_;
    QPointer<SessionTransport> transport_;
    std::unique_ptr<Network> network_;
    State state_ = Idle;
    bool installing_ = false;
    LanAddress link_;
    Endpoint remote_;
    QByteArray selected_;
    QString peerName_;
    std::function<std::optional<QString>(const QByteArray &key)> accountPeerResolver_;
    std::function<QString()> accountMode_;
    std::function<bool(const QString &mode, const QString &secret)> accountVerify_;
    QString hostAuthMode_;
    bool awaitingAccessAuth_ = false;
    int authFailures_ = 0;
    ConnectionStats stats_;
    bool localFallback_ = false, recoverPending_ = false, recoverCancelled_ = false;
    bool host_ = false, received_ = false, rich_ = false, adaptive_ = false, retrying_ = false;
    bool usingDirectAccess_ = false;
    bool hostScreenLocked_ = false, signInDisplay_ = false;
    QElapsedTimer screenTransition_;
    void offerHostData();
    bool initialMediaPrefsProtocol_ = false;
    bool stopReasonProtocol_ = false;
    std::optional<VideoQuality> initialQuality_;
    std::optional<int> initialFrameRate_;
    VideoQuality quality_ = VideoQuality::FullHD, qualityLimit_ = VideoQuality::FullHD;
    VideoQuality hardwareLimit_ = VideoQuality::UHD;
    AdaptiveResolution resolution_;
    quint32 localSound_ = 0, peerSound_ = 0;
    std::shared_ptr<AudioStream> sound_;
    bool interactive_ = false, extended_ = false, displayReady_ = false, needDisplayIdr_ = false;
    bool macKeyboardProtocol_ = false, autoMacKeys_ = true;
    bool cursorProtocol_ = false, cursorShapeProtocol_ = false, cursorUnavailable_ = false;
    bool capsLockProtocol_ = false;
    std::optional<bool> remoteCapsLock_;
    bool preferCursor_ = true, captureCursor_ = true;
    CursorShapeCache<quint64, bool> sentCursorShapes_;
    CursorShapeReceiver receivedCursorShapes_;
    std::optional<CursorShape> pendingCursorShape_;
    QList<QByteArray> cursorFrames_;
    std::optional<quint64> cursorSendHash_;
    QTimer cursorSendTimer_;
    bool rttProtocol_ = false;
    bool frameRateProtocol_ = false, frameRateFallbackPending_ = false;
    // 码率上限状态在会话/流重置时清空，避免旧连接档位泄漏到下一次会话。
    int bitrateLimitMbps_ = 0;
    int targetBitrate_ = 0;
    bool bitrateControlSupported_ = false;
    // 连接建立前由桌面控制界面写入的每设备偏好，收到首个能力通告后自动下发。
    std::optional<int> initialBitrateLimitMbps_;
    bool codecProtocol_ = false, formatFallbackPending_ = false, awaitFormatBoundary_ = false;
    Format format_ = Avc420, preferredFormat_ = Avc420, formatLimit_ = Avc420;
    std::optional<Format> initialFormat_;
    QFutureWatcher<VideoCodecCapabilities> capabilityProbe_;
    QTimer firstVideoFrame_, retryVideo_;
    int retryVideoDelay_ = 350;
    int frameRate_ = videoFps, frameRateLimit_ = videoFps, hardwareFrameRateLimit_ = 120;
    DesktopDisplay frameRateDisplay_;
    QTimer rttTimer_;
    QElapsedTimer rttClock_;
    std::optional<quint32> pendingRttToken_;
    quint32 rttSequence_ = 0;
    QList<DesktopDisplay> displays_, announced_;
    quint64 display_ = 0;
    QString rememberOnPresent_;
    quint32 boundary_ = 0;
    bool listing_ = false;
    QList<InputEvent> afterPaste_;
    std::optional<InputEvent> imagePaste_;
    quint8 imagePasteHeldMods_ = 0;
    quint64 pasteRevision_ = 0;
    DesktopOS peerOS_ = DesktopOS::macOS;
    quint32 pointerSequence_ = 0, pointerFence_ = 0, lastPosition_ = 0;
    QTimer settlePointer_;
    std::optional<InputEvent> latestPosition_;
    quint64 epoch_ = 0;
    QTimer timer_, stillFrame_, pasteTimer_;
    std::optional<quint32> lastSent_, lastReceived_, wanted_;
    QElapsedTimer missingSince_;
    QElapsedTimer stateClock_, lastSeen_, keepalive_;
};
} // namespace wwmm
