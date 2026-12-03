#pragma once

namespace wwmm {
constexpr bool confirmsMetalPresentation(bool virtualDisplay, bool stillVisible, double presentedTime, bool completed)
{
    if (virtualDisplay)
        return stillVisible && (presentedTime > 0 || completed);
    return presentedTime > 0;
}
}
