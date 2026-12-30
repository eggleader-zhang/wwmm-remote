#pragma once

#include <QPoint>
#include <deque>

namespace wwmm {

enum class WheelDevice { Unknown, Mouse, TouchPad };

// 只有系统未能识别来源时才采用 Qt 的设备类型。
inline bool isTouchPad(WheelDevice device, bool qtTouchPad)
{
    return device == WheelDevice::TouchPad || (device == WheelDevice::Unknown && qtTouchPad);
}

// Qt 可能先分发多条原生消息，再投递滚轮事件。按时间、轴和有符号增量逐条对应，
// 同一毫秒内相同的消息按先后顺序消费，不能让上一次触摸板手势影响下一次鼠标滚动。
class WheelMessages {
  public:
    void recordRaw(quint32 time, QPoint delta, bool hasDevice)
    {
        record(raw_, time, delta, hasDevice ? WheelDevice::Mouse : WheelDevice::TouchPad);
    }

    void recordWheel(quint32 time, QPoint native, WheelDevice device, bool alt, bool injected)
    {
        const auto raw = take(raw_, time, native);
        if (injected)
            device = WheelDevice::Unknown;
        else if (device == WheelDevice::Unknown)
            device = raw;
        // Qt Windows 后端对水平滚轮取反，Alt + 竖向滚轮只更换轴。
        const QPoint angle = native.x() ? -native : (alt ? QPoint(native.y(), 0) : native);
        record(wheels_, time, angle, device);
    }

    WheelDevice take(quint32 time, QPoint angle) { return take(wheels_, time, angle); }

  private:
    struct Message {
        quint32 time;
        QPoint delta;
        WheelDevice device;
    };
    using Queue = std::deque<Message>;
    Queue raw_, wheels_;

    static void record(Queue &queue, quint32 time, QPoint delta, WheelDevice device)
    {
        if (queue.size() >= 128)
            queue.pop_front();
        queue.push_back({time, delta, device});
    }

    static WheelDevice take(Queue &queue, quint32 time, QPoint delta)
    {
        for (auto it = queue.begin(); it != queue.end(); ++it) {
            if (it->time == time && it->delta == delta) {
                const auto device = it->device;
                queue.erase(it);
                return device;
            }
        }
        return WheelDevice::Unknown;
    }
};

#ifdef Q_OS_WIN
class WindowsWheelSource {
  public:
    explicit WindowsWheelSource(quintptr window);
    ~WindowsWheelSource();
    WindowsWheelSource(const WindowsWheelSource &) = delete;
    WindowsWheelSource &operator=(const WindowsWheelSource &) = delete;

    void observe(const void *message);
    WheelDevice take(quint32 time, QPoint angle) { return wheels_.take(time, angle); }
    static bool reversed();

  private:
    quintptr window_;
    bool registered_ = false, raw_ = false;
    WheelMessages wheels_;
};
#endif

} // 命名空间 wwmm
