#pragma once
#include <cstdint>

namespace wwmm {
enum class WindowsSessionState { Unknown, Unlocked, Locked, Disconnected };
enum class HostDesktop { Wait, User, Lock };

// The worker runs only on the physical console. Windows itself reconnects the
// existing user session after the user authenticates at the console sign-in screen.
inline HostDesktop hostDesktop(WindowsSessionState state)
{
    switch (state) {
    case WindowsSessionState::Unlocked: return HostDesktop::User;
    case WindowsSessionState::Locked:
    case WindowsSessionState::Disconnected: return HostDesktop::Lock;
    default: return HostDesktop::Wait;
    }
}

inline bool mayShowConsoleLock(WindowsSessionState owner, bool sameSession,
                               bool consoleVacant, bool soleSignedInUser, bool windowsSignInDesktop)
{
    if (!windowsSignInDesktop)
        return false;
    if (sameSession)
        return owner == WindowsSessionState::Locked || owner == WindowsSessionState::Disconnected;
    return owner == WindowsSessionState::Disconnected && consoleVacant && soleSignedInUser;
}
}
