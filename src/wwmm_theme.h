#pragma once

namespace wwmm {

// 与 Penpot 两套画板的 Primitives 绑定对应。只给应用自绘区域取色，不覆盖系统菜单的调色板。
struct UiTheme {
    const char *window, *surface, *text, *secondary, *border, *divider;
    const char *button, *hover, *pressed, *accent, *primary;
    const char *danger, *dangerFill, *muted, *disabled, *selected, *selectedBorder;
};

inline constexpr UiTheme lightUiTheme{
    "#EFF3F9", "#FFFFFF", "#182842", "#4E6079", "#D9E2EE", "#D5DFEC",
    "#F8FAFE", "#DFE7F3", "#D8E3F3", "#205BCD", "#205BCD",
    "#A62C43", "#FFE9ED", "#627087", "#68768C", "#E7F0FF", "#79A5F3"};
inline constexpr UiTheme darkUiTheme{
    "#141E2F", "#202C40", "#F2F6FD", "#C9D8EF", "#394960", "#304057",
    "#27374F", "#31425C", "#394F70", "#96C4FF", "#3163CA",
    "#FFB6C4", "#4A2637", "#B3C2D8", "#93A5C0", "#223E64", "#578BD8"};

inline constexpr const UiTheme &uiTheme(bool dark)
{
    return dark ? darkUiTheme : lightUiTheme;
}

} // namespace wwmm
