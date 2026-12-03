#pragma once
#include "desktop_display.h"
#include <windows.h>

namespace wwmm {
DisplayOutput windowsTargetOutput(const DISPLAYCONFIG_PATH_TARGET_INFO &target);
}
