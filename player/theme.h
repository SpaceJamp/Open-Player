// Fonts, colours and icon codepoints for the player UI.
#pragma once
#include <string>

#include "imgui.h"

bool load_theme(const std::string& font_dir);      // after CreateContext, before the first frame
bool theme_loaded();

// Tabler icons (codepoints from tabler-icons-webfont 3.31.0): CP_<name> and ICON_<name>, its UTF-8 string. Adding
// one here is all it takes: the font loads every icon listed, and the selftest checks the font has it.
#define TABLER_ICONS(ICON) \
    ICON(PLAY, 0xed46) \
    ICON(PAUSE, 0xed45) \
    ICON(VOLUME, 0xeb51) \
    ICON(VOLUME_OFF, 0xf1c3) \
    ICON(FOLDER, 0xeaad) \
    ICON(MAXIMIZE, 0xeaea) \
    ICON(MINIMIZE, 0xeaf1) \
    ICON(SPARKLES, 0xf6d7) \
    ICON(FORWARD_5, 0xfac7) \
    ICON(BACKWARD_5, 0xfabf) \
    ICON(INFO, 0xeac5) \
    ICON(X, 0xeb55) \
    ICON(CLOCK, 0xea70) \
    ICON(SETTINGS, 0xeb20) \
    ICON(DESKTOP, 0xea89) \
    ICON(CPU, 0xef8e) \
    ICON(ADJUSTMENTS, 0xea03) \
    ICON(BADGE_CC, 0xf55a)

// a codepoint in 0x800..0xFFFF (all of these) as its three UTF-8 bytes
struct Utf8Icon {
    char s[4];
    constexpr explicit Utf8Icon(unsigned cp)
        : s{char(0xE0 | cp >> 12), char(0x80 | (cp >> 6 & 0x3F)), char(0x80 | (cp & 0x3F)), 0} {}
};
#define TABLER_ICON_CONSTANTS(name, cp)                \
    inline constexpr ImWchar CP_##name = cp;              \
    inline constexpr Utf8Icon ICON_##name##_UTF8{cp};     \
    inline constexpr const char* ICON_##name = ICON_##name##_UTF8.s;
TABLER_ICONS(TABLER_ICON_CONSTANTS)
#undef TABLER_ICON_CONSTANTS

inline constexpr ImU32 COL_CAPSULE = IM_COL32(20, 22, 30, 184);   // rgba(20,22,30,0.72)
inline constexpr ImU32 COL_TRACK = IM_COL32(255, 255, 255, 64);   // rgba(255,255,255,0.25)
inline constexpr ImU32 COL_PLAYED = IM_COL32(0x3f, 0xd0, 0xe0, 255);
inline constexpr ImU32 COL_VSR_ON = IM_COL32(0x5b, 0x4f, 0xd6, 255);
inline constexpr ImU32 COL_VSR_OFF = IM_COL32(120, 124, 136, 255);
inline constexpr ImU32 COL_TEXT = IM_COL32(240, 242, 248, 255);
inline constexpr ImU32 COL_DIM = IM_COL32(240, 242, 248, 150);     // secondary text
inline constexpr ImU32 COL_SUBTLE = IM_COL32(255, 255, 255, 20);   // a card's dividers and wells
inline constexpr ImU32 COL_CARD = IM_COL32(20, 22, 30, 235);       // the capsule's colour, opaque enough to read over video
inline constexpr ImU32 COL_HOVER = IM_COL32(255, 255, 255, 30);    // under a hovered button (pressed: COL_PRESSED)
inline constexpr ImU32 COL_PRESSED = IM_COL32(255, 255, 255, 52);
inline constexpr ImU32 COL_ACCENT_HOVER = IM_COL32(0x3f, 0xd0, 0xe0, 48);  // COL_PLAYED, faint: a hovered choice
