#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Config.h"

namespace dh {
namespace keybindings {

struct KeyOption {
    uint16_t hidUsage;
    const char* label;
};

/// Human-friendly HID Usage Page 0x07 catalog for the Key Bindings UI dropdowns.
inline const std::vector<KeyOption>& keyCatalog() {
    static const std::vector<KeyOption> kCatalog = {
        { 0x00, "(僅修飾鍵)" },
        { 0x39, "Caps Lock" },
        { 0x2C, "Space" },
        { 0x2B, "Tab" },
        { 0x28, "Enter" },
        { 0x29, "Esc" },
        { 0x2A, "Backspace" },
        { 0x4C, "Delete" },
        { 0x04, "A" }, { 0x05, "B" }, { 0x06, "C" }, { 0x07, "D" },
        { 0x08, "E" }, { 0x09, "F" }, { 0x0A, "G" }, { 0x0B, "H" },
        { 0x0C, "I" }, { 0x0D, "J" }, { 0x0E, "K" }, { 0x0F, "L" },
        { 0x10, "M" }, { 0x11, "N" }, { 0x12, "O" }, { 0x13, "P" },
        { 0x14, "Q" }, { 0x15, "R" }, { 0x16, "S" }, { 0x17, "T" },
        { 0x18, "U" }, { 0x19, "V" }, { 0x1A, "W" }, { 0x1B, "X" },
        { 0x1C, "Y" }, { 0x1D, "Z" },
        { 0x1E, "1" }, { 0x1F, "2" }, { 0x20, "3" }, { 0x21, "4" }, { 0x22, "5" },
        { 0x23, "6" }, { 0x24, "7" }, { 0x25, "8" }, { 0x26, "9" }, { 0x27, "0" },
        { 0x3A, "F1" },  { 0x3B, "F2" },  { 0x3C, "F3" },  { 0x3D, "F4" },
        { 0x3E, "F5" },  { 0x3F, "F6" },  { 0x40, "F7" },  { 0x41, "F8" },
        { 0x42, "F9" },  { 0x43, "F10" }, { 0x44, "F11" }, { 0x45, "F12" },
        { 0x52, "Up" }, { 0x51, "Down" }, { 0x50, "Left" }, { 0x4F, "Right" },
        { 0x4A, "Home" }, { 0x4D, "End" }, { 0x4B, "Page Up" }, { 0x4E, "Page Down" },
        { 0x35, "` (~)" }, { 0x2D, "-" }, { 0x2E, "=" }, { 0x2F, "[" }, { 0x30, "]" },
        { 0x31, "\\" }, { 0x33, ";" }, { 0x34, "'" }, { 0x36, "," }, { 0x37, "." }, { 0x38, "/" }
    };
    return kCatalog;
}

inline std::string keyNameForHid(uint16_t hidUsage) {
    for (const auto& opt : keyCatalog()) {
        if (opt.hidUsage == hidUsage) return opt.label;
    }
    char buf[24]{};
    std::snprintf(buf, sizeof(buf), "HID 0x%02X", static_cast<unsigned>(hidUsage));
    return buf;
}

inline std::string formatCombo(uint8_t mods, uint16_t hidUsage, bool isMacStyle) {
    std::string out;
    auto addMod = [&](const char* name) {
        if (!out.empty()) out += " + ";
        out += name;
    };
    if (mods & kModMeta)  addMod(isMacStyle ? "⌘" : "Win");
    if (mods & kModCtrl)  addMod(isMacStyle ? "⌃" : "Ctrl");
    if (mods & kModAlt)   addMod(isMacStyle ? "⌥" : "Alt");
    if (mods & kModShift) addMod(isMacStyle ? "⇧" : "Shift");
    if (hidUsage != 0) {
        if (!out.empty()) out += " + ";
        out += keyNameForHid(hidUsage);
    } else if (out.empty()) {
        out = "(無)";
    }
    return out;
}

inline std::string formatRuleDisplay(const KeyBindingRule& r) {
    std::string left = formatCombo(r.srcMods, r.srcHidUsage, true);
    if (r.action == "block") {
        return "[Mac] " + left + "   →   🚫 屏蔽";
    }
    std::string right = formatCombo(r.dstMods, r.dstHidUsage, false);
    return "[Mac] " + left + "   →   [Win] " + right;
}

} // namespace keybindings
} // namespace dh
