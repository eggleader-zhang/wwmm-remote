#pragma once
#include <QtTypes>
#include <optional>

namespace wwmm {
// Zero means that this process's own desktop is active and unlocked. A port
// means Windows sign-in is needed. An unknown state must not complete sign-in.
std::optional<quint16> windowsDesktopSignInPort();
}
