#pragma once
#include "desktop_display.h"
#include <windows.h>
#include <vector>

namespace wwmm {
// Keeps the existing user's work area on the only active headless output.
// The temporary topology is never written to the Windows display database.
class HeadlessWorkspace {
  public:
    ~HeadlessWorkspace() { restore(); }
    bool select(const QList<DesktopDisplay> &screens, QString &error);
    void restore();
  private:
    std::vector<DISPLAYCONFIG_PATH_INFO> previous_;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes_;
};
}
