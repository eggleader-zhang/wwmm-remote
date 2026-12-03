#pragma once
#include "desktop_display.h"
#include <CoreGraphics/CGDirectDisplay.h>

namespace wwmm {
DisplayOutput classifyMacDisplay(CGDirectDisplayID id, const QString &name);
} // 命名空间 wwmm
