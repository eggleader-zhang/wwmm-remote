#pragma once
#include <QList>
#include <QSize>
#include <QString>

namespace wwmm {
enum class DisplayOutput { Physical, WwmmVirtual, OtherVirtual, Remote, SignIn };

struct DesktopDisplay {
    quint64 id = 0;
    QString name;
    QSize pixels;
    bool primary = false;
    QString persistentId; // Local monitor identity. Only the session-scoped id crosses the network.
    DisplayOutput output = DisplayOutput::Physical;
    bool operator==(const DesktopDisplay &) const = default;
};

QList<DesktopDisplay> desktopDisplays();
} // namespace wwmm
