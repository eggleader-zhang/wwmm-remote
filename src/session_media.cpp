#include "desktop_session.h"
#include <QRandomGenerator>
#include <QtEndian>
#include <utility>

namespace wwmm {
void DesktopSession::appendMediaOptions(QByteArray &message) const
{
    if (initialMediaPrefsProtocol_) {
        message.append(char(stopReasonProtocol_ ? 23 : 22)).append(char(captureCursor_)).append(char(formatLimit_))
            .append(char(preferredFormat_)).append(char(qualityLimit_)).append(char(frameRateLimit_));
    } else if (codecProtocol_) {
        message.append(char(capsLockProtocol_ ? 21 : cursorShapeProtocol_ ? 20 : 19)).append(char(captureCursor_))
            .append(char(formatLimit_)).append(char(preferredFormat_));
    } else if (cursorProtocol_) {
        message.append(char(frameRateProtocol_ ? 18 : rttProtocol_ ? 17 : 16));
        message.append(char(captureCursor_));
    } else if (rich_) {
        message.append(char(macKeyboardProtocol_ ? 15 : adaptive_ ? 14 : 13));
    }
}

DesktopSession::Format DesktopSession::localFormatLimit(bool encoding) const
{
    if (!capabilityProbe_.isFinished())
        return Avc420;
    const auto caps = capabilityProbe_.result();
    if (!(encoding ? caps.hevcEncode : caps.hevcDecode))
        return Avc420;
    return (encoding ? caps.hevc444Encode : caps.hevc444Decode) ? Hevc444 : Hevc420;
}

DesktopSession::Format DesktopSession::preferredVideoFormat() const
{
    // 查看端保留用户选择，协商上限只约束实际使用的格式。
    return state_ == Viewing ? initialFormat_.value_or(preferredFormat_) : preferredFormat_;
}

void DesktopSession::chooseVideoFormat(VideoCodec codec, VideoChroma chroma)
{
    if ((codec != VideoCodec::H264 && codec != VideoCodec::HEVC) ||
        (chroma != VideoChroma::YUV420 && (codec != VideoCodec::HEVC || chroma != VideoChroma::YUV444)))
        return;
    const auto choice = codec == VideoCodec::H264 ? Avc420 : chroma == VideoChroma::YUV444 ? Hevc444 : Hevc420;
    if (state_ == Idle || state_ == Interrupted || state_ == Connecting) {
        initialFormat_ = choice;
        preferredFormat_ = choice;
        return;
    }
    if (!codecProtocol_ || choice > formatLimit_)
        return;
    if (state_ == Sharing)
        applyVideoFormat(choice, choice);
    else if (state_ == Viewing) {
        initialFormat_ = choice;
        if (!control_->send(QByteArray("E") + char(choice)))
            interrupt(tr("视频格式设置连接已断开。"));
    }
}

void DesktopSession::applyVideoFormat(Format active, Format preferred)
{
    const bool changed = format_ != active;
    format_ = active;
    preferredFormat_ = preferred;
    formatFallbackPending_ = false;
    if (state_ == Sharing) {
        if (!control_->send(QByteArray("e") + char(active) + char(preferred)))
            return interrupt(tr("视频格式设置连接已断开。"));
        if (changed) {
            updateVideoBitrate();
            if (display_)
                startDisplay(display_, displayReady_);
        }
    } else if (changed) {
        // 控制消息先于切换边界到达时，暂缓将旧代画面送往播放器。
        awaitFormatBoundary_ = true;
    }
    emit connectionStatsChanged();
}

bool DesktopSession::reduceVideoFormat(const QString &reason)
{
    if (!codecProtocol_ || format_ == Avc420 || (state_ != Sharing && state_ != Viewing))
        return false;
    if (state_ == Sharing)
        applyVideoFormat(Format(int(format_) - 1), preferredFormat_);
    else {
        if (formatFallbackPending_)
            return true;
        formatFallbackPending_ = true;
        if (!control_->send(QByteArray("j") + char(format_))) {
            interrupt(tr("视频格式设置连接已断开。"));
            return true;
        }
    }
    emit notice(reason.isEmpty() ? tr("正在切换到兼容的视频格式。") : reason);
    return true;
}

bool DesktopSession::recoverVideo(const QString &reason)
{
    if (extended_ && !display_)
        return false;
    if (reduceFrameRate() || reduceVideoFormat(reason) || reduceQuality())
        return true;
    if (!codecProtocol_ || (state_ != Sharing && state_ != Viewing))
        return false;
    // 最低档也可能遇到驱动暂时繁忙。保留控制通道，退避后在同一档重新创建媒体会话。
    if (!retryVideo_.isActive()) {
        retryVideo_.start(retryVideoDelay_);
        retryVideoDelay_ = qMin(retryVideoDelay_ * 2, 5000);
        if (!reason.isEmpty())
            emit notice(reason);
    }
    return true;
}

void DesktopSession::probeRtt()
{
    if (state_ != Viewing || !rttProtocol_ || !control_)
        return;
    const auto token = ++rttSequence_;
    QByteArray message(5, 'k');
    qToBigEndian(token, message.data() + 1);
    pendingRttToken_ = token;
    rttClock_.start();
    if (!control_->send(message))
        interrupt(tr("桌面连接已断开。"));
}

void DesktopSession::setRemoteCursorVisible(bool visible, bool rememberPreference)
{
    if (rememberPreference)
        preferCursor_ = visible;
    if (state_ != Viewing || !canSetRemoteCursor() || captureCursor_ == visible)
        return;
    if (!control_->send(QByteArray("P") + char(visible)))
        return interrupt(tr("鼠标显示设置连接已断开。"));
    captureCursor_ = visible;
}

void DesktopSession::reportCursorUnavailable()
{
    if (state_ != Sharing || !canSetRemoteCursor() || captureCursor_)
        return;
    if (!control_->send("p"))
        return interrupt(tr("鼠标显示设置连接已断开。"));
    cursorUnavailable_ = captureCursor_ = true;
    resetCursorShapes();
    emit captureCursorChanged();
}

void DesktopSession::sendCursorShape(const CursorShape &shape)
{
    if (state_ != Sharing || !interactive_ || !canSyncCursorShape() || !shape.isValid())
        return;
    pendingCursorShape_ = shape;
    if (!cursorSendTimer_.isActive())
        flushCursorShape();
}

void DesktopSession::flushCursorShape()
{
    while (pendingCursorShape_ || !cursorFrames_.isEmpty()) {
        // 为输入和会话控制留出缓冲空间。当前定义发完后只发送最新的待发送样式。
        if (control_->pendingBytes() > 16 * 1024) {
            cursorSendTimer_.start();
            return;
        }
        if (cursorFrames_.isEmpty()) {
            const auto shape = std::exchange(pendingCursorShape_, std::nullopt);
            const bool cached = shape->visible && sentCursorShapes_.find(shape->hash);
            cursorFrames_ = encodeCursorShape(*shape, cached);
            if (cursorFrames_.isEmpty())
                continue;
            if (shape->visible)
                cursorSendHash_ = shape->hash;
        }

        auto *channel = control_;
        if (!channel->send(cursorFrames_.takeFirst())) {
            if (control_ == channel)
                interrupt(tr("光标同步连接已断开。"));
            return;
        }
        if (control_ != channel)
            return;
        if (cursorFrames_.isEmpty() && cursorSendHash_) {
            sentCursorShapes_.insert(*cursorSendHash_, true);
            cursorSendHash_.reset();
        }
    }
}

void DesktopSession::resetCursorShapes()
{
    cursorSendTimer_.stop();
    cursorFrames_.clear();
    cursorSendHash_.reset();
    pendingCursorShape_.reset();
    sentCursorShapes_.clear();
    receivedCursorShapes_.clear();
}

void DesktopSession::chooseQuality(VideoQuality quality)
{
    if (quality < VideoQuality::HD || quality > VideoQuality::UHD)
        return;
    if (state_ == Idle || state_ == Interrupted || state_ == Connecting) {
        initialQuality_ = quality;
        return;
    }
    if (!rich_ || state_ != Viewing || !display_ || quality == qualityLimit_)
        return;
    if (interactive_ && !adaptive_)
        sendInput(InputEvent{});
    if (!control_)
        return;
    if (!adaptive_)
        displayReady_ = false;
    if (!control_->send(QByteArray("Q") + char(quality)))
        interrupt(tr("无法切换远端画质。"));
}

bool DesktopSession::reduceQuality()
{
    if (!rich_ || quality_ <= (adaptive_ ? VideoQuality::HD : VideoQuality::FullHD) ||
        (state_ != Sharing && state_ != Viewing))
        return false;
    const auto next = VideoQuality(int(quality_) - 1);
    if (state_ == Sharing) {
        hardwareLimit_ = next;
        if (!adaptive_)
            qualityLimit_ = next;
        resolution_ = {};
        applyQuality(next);
    } else if (adaptive_) {
        if (!control_->send(QByteArray("H") + char(quality_)))
            interrupt(tr("画质连接已断开。"));
    } else
        chooseQuality(next);
    emit notice(tr("当前硬件或连接无法维持所选画质，已请求较低分辨率。"));
    return true;
}

void DesktopSession::chooseFrameRate(int fps)
{
    if (!validFrameRate(fps))
        return;
    if (state_ == Idle || state_ == Interrupted || state_ == Connecting) {
        initialFrameRate_ = fps;
        return;
    }
    if (state_ == Viewing && frameRateProtocol_ && !control_->send(QByteArray("G") + char(fps)))
        interrupt(tr("帧率设置连接已断开。"));
}

void DesktopSession::setInitialBitrateLimitMbps(std::optional<int> mbps)
{
    // 非法档位直接忽略，避免把不可识别的偏好发送给对端。
    initialBitrateLimitMbps_ = mbps && validBitrateLimitMbps(*mbps) ? mbps : std::nullopt;
}

void DesktopSession::chooseBitrateLimitMbps(int mbps)
{
    if (!validBitrateLimitMbps(mbps))
        return;
    // 仅在查看端会话已建立且对端通告支持码率控制后发送 3 字节 O 扩展帧。
    if (state_ != Viewing || !bitrateControlSupported_)
        return;
    if (!control_ || !control_->send(QByteArray("OM") + char(mbps)))
        interrupt(tr("码率设置连接已断开。"));
}

void DesktopSession::applyFrameRate(int fps, bool restartCapture)
{
    const int active = qMin(fps, hardwareFrameRateLimit_);
    const bool changed = active != frameRate_;
    frameRate_ = active;
    if (!control_->send(QByteArray("g") + char(active) + char(frameRateLimit_)))
        return interrupt(tr("帧率设置连接已断开。"));
    if (changed)
        updateVideoBitrate();
    emit frameRateChanged();
    emit connectionStatsChanged();
    if (changed && restartCapture && display_)
        startDisplay(display_, adaptive_ && displayReady_);
}

bool DesktopSession::reduceFrameRate(const QString &reason)
{
    if (!frameRateProtocol_ || frameRate_ <= videoFps || (state_ != Sharing && state_ != Viewing))
        return false;
    if (state_ == Sharing) {
        hardwareFrameRateLimit_ = videoFps;
        applyFrameRate(videoFps);
        if (state_ == Sharing)
            emit notice(reason.isEmpty() ? tr("当前硬件或显示器不支持 120 fps，已自动回退至 60 fps。") : reason);
    } else if (!frameRateFallbackPending_) {
        frameRateFallbackPending_ = true;
        stateClock_.restart();
        if (!control_->send(QByteArray("h") + char(frameRate_)))
            interrupt(tr("帧率设置连接已断开。"));
        else
            emit notice(reason.isEmpty() ? tr("当前硬件无法显示 120 fps，已请求回退至 60 fps。") : reason);
    }
    return true;
}

void DesktopSession::reportFrameRateFallback(int activeFps, const QString &reason)
{
    if (state_ != Sharing || !frameRateProtocol_ || !validFrameRate(activeFps) || activeFps >= frameRate_)
        return;
    const int previous = frameRate_;
    hardwareFrameRateLimit_ = activeFps;
    applyFrameRate(activeFps, false);
    if (state_ == Sharing)
        emit notice(reason.isEmpty() ? tr("当前硬件或显示器不支持 %1 fps，已自动回退至 %2 fps。")
                                          .arg(previous).arg(activeFps) : reason);
}

void DesktopSession::enableSound(bool enable)
{
    if (!rich_ || (state_ != Viewing && state_ != Sharing) || enable == localSound())
        return;
    localSound_ = enable ? (QRandomGenerator::system()->generate() | 1u) : 0;
    QByteArray msg(5, 'U');
    qToBigEndian(localSound_, msg.data() + 1);
    if (!control_->send(msg))
        return interrupt(tr("声音控制连接已断开。"));
    syncSound();
}

void DesktopSession::syncSound()
{
    if (localSound_ && peerSound_) {
        const quint64 host = host_ ? localSound_ : peerSound_;
        const quint64 viewer = host_ ? peerSound_ : localSound_;
        const auto generation = (host << 32) | viewer;
        if (!sound_ || sound_->generation() != generation)
            sound_ = AudioStream::create(host_, generation);
        if (!sound_) {
            enableSound(false);
            emit notice(tr("无法打开低延迟声音编解码器。"));
            return;
        }
    } else
        sound_.reset();
    attachSound();
    emit soundChanged();
}

bool DesktopSession::mediaMessage(const QByteArray &data)
{
    if (cursorShapeProtocol_ && isCursorShapeFrame(data)) {
        if (state_ == Viewing && interactive_ && !cursorUnavailable_) {
            if (const auto shape = receivedCursorShapes_.receive(data))
                emit cursorShapeReceived(*shape);
        }
        return true;
    }
    if (codecProtocol_ && state_ == Sharing && data.size() == 5 && data[0] == 'z') {
        if (display_ && format_ == Avc420 && quality_ == VideoQuality::HD && frameRate_ <= videoFps &&
            qFromBigEndian<quint32>(data.constData() + 1) == boundary_)
            recoverVideo();
        return true;
    }
    if (codecProtocol_ && data.size() >= 2 && quint8(data[1]) <= formatLimit_) {
        const auto requested = Format(quint8(data[1]));
        if (state_ == Sharing && data.size() == 2 && data[0] == 'E') {
            applyVideoFormat(requested, requested);
            return true;
        }
        if (state_ == Sharing && data.size() == 2 && data[0] == 'j') {
            if (requested == format_)
                reduceVideoFormat();
            return true;
        }
        if (state_ == Viewing && data.size() == 3 && data[0] == 'e' &&
            quint8(data[2]) >= requested && quint8(data[2]) <= formatLimit_) {
            applyVideoFormat(requested, Format(quint8(data[2])));
            return true;
        }
    }
    if (frameRateProtocol_ && data.size() >= 2) {
        const int fps = quint8(data[1]);
        if (state_ == Sharing && data.size() == 2 && validFrameRate(fps)) {
            if (data[0] == 'G') {
                hardwareFrameRateLimit_ = 120;
                frameRateLimit_ = fps;
                applyFrameRate(fps);
                return true;
            }
            if (data[0] == 'h') {
                if (fps == frameRate_)
                    reduceFrameRate();
                return true;
            }
        }
        if (state_ == Viewing && data.size() == 3 && data[0] == 'g') {
            const int limit = quint8(data[2]);
            if (!validFrameRate(fps) || !validFrameRate(limit) || fps > limit)
                return false;
            const bool fallback = fps < limit && !frameRateFallbackPending_ &&
                                  (fps != frameRate_ || limit != frameRateLimit_);
            if (fps != frameRate_ && !received_)
                stateClock_.restart();
            frameRate_ = fps;
            frameRateLimit_ = limit;
            if (fps <= videoFps)
                frameRateFallbackPending_ = false;
            emit frameRateChanged();
            emit connectionStatsChanged();
            if (fallback)
                emit notice(tr("已自动回退至 %1 fps。").arg(fps));
            return true;
        }
    }
    if (rttProtocol_ && data.size() == 5) {
        if (state_ == Sharing && data[0] == 'k') {
            auto reply = data;
            reply[0] = 'r';
            if (!control_->send(reply))
                interrupt(tr("桌面连接已断开。"));
            return true;
        }
        if (state_ == Viewing && data[0] == 'r') {
            if (pendingRttToken_ == qFromBigEndian<quint32>(data.constData() + 1)) {
                stats_.rttMs = double(rttClock_.nsecsElapsed()) / 1000000.0;
                pendingRttToken_.reset();
                emit connectionStatsChanged();
            }
            return true;
        }
    }
    if (cursorProtocol_ && state_ == Sharing && data.size() == 2 && data[0] == 'P' && quint8(data[1]) <= 1) {
        const bool visible = data[1] != 0;
        if (!cursorUnavailable_ && captureCursor_ != visible) {
            captureCursor_ = visible;
            emit captureCursorChanged();
        }
        return true;
    }
    if (cursorProtocol_ && state_ == Viewing && data == "p") {
        if (!cursorUnavailable_) {
            cursorUnavailable_ = captureCursor_ = true;
            resetCursorShapes();
            emit remoteCursorUnavailable();
        }
        return true;
    }
    if (data.size() == 5 && data[0] == 'U') {
        peerSound_ = qFromBigEndian<quint32>(data.constData() + 1);
        syncSound();
        return true;
    }
    if (data.size() < 2 || data.size() > 3)
        return false;
    const auto quality = VideoQuality(qint8(data[1]));
    if (quality < (adaptive_ ? VideoQuality::HD : VideoQuality::FullHD) || quality > VideoQuality::UHD)
        return false;
    if (state_ == Sharing && display_ && data.size() == 2 && data[0] == 'H' && adaptive_) {
        if (quality == quality_ && !reduceQuality())
            stop(tr("远端硬件无法显示最低画质。"));
        return true;
    }
    if (state_ == Sharing && data.size() == 2 && data[0] == 'Q' && display_ &&
        quality >= (adaptive_ ? VideoQuality::HD : VideoQuality::FullHD)) {
        qualityLimit_ = quality;
        hardwareLimit_ = VideoQuality::UHD;
        resolution_ = {};
        applyQuality(quality);
        return true;
    }
    if (state_ == Viewing && data[0] == 'q' && data.size() == (adaptive_ ? 3 : 2)) {
        auto limit = adaptive_ ? VideoQuality(qint8(data[2])) : quality;
        if (limit < (adaptive_ ? VideoQuality::HD : VideoQuality::FullHD) ||
            limit > VideoQuality::UHD || quality > limit)
            return false;
        qualityLimit_ = limit;
        quality_ = quality;
        emit qualityChanged();
        emit connectionStatsChanged();
        return true;
    }
    return false;
}
} // namespace wwmm
