#pragma once

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "Protocol.h"

namespace dh {

inline constexpr const char* kAppVersion = "1.2.5";

// Modifier bitmasks shared by KeyBindingRule:
// Mac source mods:     1 = Cmd, 2 = Ctrl, 4 = Opt/Alt, 8 = Shift
// Windows target mods: 1 = Win, 2 = Ctrl, 4 = Alt,     8 = Shift
inline constexpr uint8_t kModMeta  = 1u << 0; // Mac Cmd / Win Key
inline constexpr uint8_t kModCtrl  = 1u << 1;
inline constexpr uint8_t kModAlt   = 1u << 2; // Mac Opt / Win Alt
inline constexpr uint8_t kModShift = 1u << 3;

struct KeyBindingRule {
    bool enabled = true;
    uint8_t srcMods = 0;          // Mac modifiers bitmask
    uint16_t srcHidUsage = 0;     // HID Usage Page 0x07 (e.g. 0x39=CapsLock, 0x14='Q', 0x2C=Space)
    std::string action = "remap"; // "remap" or "block"
    uint8_t dstMods = 0;          // Windows modifiers bitmask (when action == "remap")
    uint16_t dstHidUsage = 0;     // Target HID Usage (0 = modifier-only tap, e.g. bare Shift / Alt+Shift)
};

struct AppConfig {
    uint16_t udpDiscoveryPort = 53863;
    uint16_t tcpControlPort = 59620;
    uint16_t udpInputPort = 59621;        // High-frequency binary UDP channel for mouse move & smooth scroll
    std::string discoveryToken = "Remote Control is finding other computer";
    std::string deviceName;               // Empty -> use Windows COMPUTERNAME
    std::string macHost;                  // Optional direct Mac LAN IP or .local hostname (bypasses UDP broadcast issues under VPN)
    bool preferPhysicalLan = true;        // Bind LAN connections to physical Wi-Fi/Ethernet NIC to bypass VPN tunnels
    bool mouseMotionDiagnostics = false;  // Log aggregated UDP mouse timings
    double mouseSensitivity = 1.0;        // Relative movement scale factor
    double scrollSensitivity = 1.0;       // Scroll wheel multiplier
    bool invertScroll = false;            // Flip scroll direction if desired
    bool swapCommandAndControl = false;   // true: Mac Cmd -> Win Ctrl, Mac Ctrl -> Win Key
    bool capsLockSwitchesIME = false;     // true: Mac Caps Lock switches Windows Chinese/English IME (Shift+CapsLock still toggles real Caps Lock)
    std::string capsLockImeTrigger = "shift"; // "shift", "ctrl+space", "win+space", "alt+shift"
    bool blockShiftImeToggle = false;     // true: Suppress bare Shift tap from toggling Windows IME (Shift+Key & Shift+Click still work)
    std::vector<KeyBindingRule> keyBindings; // User-defined custom shortcut remap / block rules
    bool syncClipboardToWindows = true;   // Apply Mac clipboard on connect (Default desktop only)
    bool syncClipboardToMac = true;       // Push Windows clipboard changes back to Mac (Default desktop only)
    bool attachPngFileOnScreenshot = true; // Auto-attach PNG CF_HDROP alongside PNG/DIB on Windows screenshots
    bool enableCtrlAltDelSAS = true;      // Trigger Windows SAS on Ctrl+Alt+Delete when on Winlogon
    std::string githubRepo = "JasonWu314159/DynamicBridge"; // GitHub owner/repo for Releases auto-update
    bool autoCheckUpdates = true;         // Check GitHub Releases automatically on startup
};

namespace detail {

inline std::string trimWhitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

inline bool findJsonKeyValue(const std::string& json, const std::string& key, std::string& rawValueOut) {
    const std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json.size()) return false;

    if (json[pos] == '"') {
        ++pos;
        std::string out;
        while (pos < json.size()) {
            char c = json[pos++];
            if (c == '\\' && pos < json.size()) {
                char esc = json[pos++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else if (c == '"') {
                rawValueOut = out;
                return true;
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    size_t end = pos;
    while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\n' && json[end] != '\r') {
        ++end;
    }
    rawValueOut = trimWhitespace(json.substr(pos, end - pos));
    return !rawValueOut.empty();
}

} // namespace detail

inline AppConfig loadConfigFromFile(const std::string& path) {
    AppConfig cfg;
    std::ifstream file(path);
    if (!file.is_open()) {
        return cfg;
    }
    std::ostringstream ss;
    ss << file.rdbuf();
    const std::string json = ss.str();

    std::string val;
    if (detail::findJsonKeyValue(json, "udpDiscoveryPort", val)) {
        try {
            int p = std::stoi(val);
            if (p > 0 && p <= 65535) cfg.udpDiscoveryPort = static_cast<uint16_t>(p);
        } catch (...) {}
    }
    if (detail::findJsonKeyValue(json, "tcpControlPort", val)) {
        try {
            int p = std::stoi(val);
            if (p > 0 && p <= 65535) cfg.tcpControlPort = static_cast<uint16_t>(p);
        } catch (...) {}
    }
    if (detail::findJsonKeyValue(json, "udpInputPort", val)) {
        try {
            int p = std::stoi(val);
            if (p > 0 && p <= 65535) cfg.udpInputPort = static_cast<uint16_t>(p);
        } catch (...) {}
    }
    if (detail::findJsonKeyValue(json, "deviceName", val)) {
        cfg.deviceName = detail::trimWhitespace(val);
    }
    if (detail::findJsonKeyValue(json, "macHost", val)) {
        cfg.macHost = detail::trimWhitespace(val);
    }
    if (detail::findJsonKeyValue(json, "preferPhysicalLan", val)) {
        cfg.preferPhysicalLan = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "mouseMotionDiagnostics", val)) {
        cfg.mouseMotionDiagnostics = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "mouseSensitivity", val)) {
        try {
            double v = std::stod(val);
            if (v >= 0.1 && v <= 10.0) cfg.mouseSensitivity = v;
        } catch (...) {}
    }
    if (detail::findJsonKeyValue(json, "scrollSensitivity", val)) {
        try {
            double v = std::stod(val);
            if (v >= 0.1 && v <= 10.0) cfg.scrollSensitivity = v;
        } catch (...) {}
    }
    if (detail::findJsonKeyValue(json, "invertScroll", val)) {
        cfg.invertScroll = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "swapCommandAndControl", val)) {
        cfg.swapCommandAndControl = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "capsLockSwitchesIME", val)) {
        cfg.capsLockSwitchesIME = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "capsLockImeTrigger", val)) {
        std::string t = detail::trimWhitespace(val);
        if (t == "shift" || t == "ctrl+space" || t == "win+space" || t == "alt+shift") {
            cfg.capsLockImeTrigger = t;
        }
    }
    if (detail::findJsonKeyValue(json, "blockShiftImeToggle", val)) {
        cfg.blockShiftImeToggle = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "syncClipboardToWindows", val)) {
        cfg.syncClipboardToWindows = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "syncClipboardToMac", val)) {
        cfg.syncClipboardToMac = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "attachPngFileOnScreenshot", val)) {
        cfg.attachPngFileOnScreenshot = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "enableCtrlAltDelSAS", val)) {
        cfg.enableCtrlAltDelSAS = (val == "true");
    }
    if (detail::findJsonKeyValue(json, "githubRepo", val)) {
        std::string r = detail::trimWhitespace(val);
        if (!r.empty()) cfg.githubRepo = r;
    }
    if (detail::findJsonKeyValue(json, "autoCheckUpdates", val)) {
        cfg.autoCheckUpdates = (val == "true");
    }

    // Parse optional custom keyBindings array
    size_t kbPos = 0;
    if (protocol::detail::locateKey(json, 0, json.size(), "keyBindings", kbPos) &&
        kbPos < json.size() && json[kbPos] == '[') {
        size_t p = kbPos + 1;
        while (p < json.size() && cfg.keyBindings.size() < 64) {
            protocol::detail::skipWhitespace(json, p);
            if (p >= json.size() || json[p] == ']') break;
            size_t objBegin = 0, objEnd = 0;
            if (!protocol::detail::findObjectBounds(json, p, objBegin, objEnd)) break;

            KeyBindingRule rule;
            size_t kPos = 0;
            double num = 0.0;
            std::string strVal;
            if (protocol::detail::locateKey(json, objBegin, objEnd, "enabled", kPos)) {
                rule.enabled = (json.compare(kPos, 4, "true") == 0);
            }
            if (protocol::detail::locateKey(json, objBegin, objEnd, "srcMods", kPos) &&
                protocol::detail::parseNumberAt(json, kPos, num) && num >= 0 && num <= 15) {
                rule.srcMods = static_cast<uint8_t>(num);
            }
            if (protocol::detail::locateKey(json, objBegin, objEnd, "srcHidUsage", kPos) &&
                protocol::detail::parseNumberAt(json, kPos, num) && num >= 0 && num <= 65535) {
                rule.srcHidUsage = static_cast<uint16_t>(num);
            }
            if (protocol::detail::locateKey(json, objBegin, objEnd, "action", kPos) &&
                protocol::detail::parseStringAt(json, kPos, strVal) &&
                (strVal == "remap" || strVal == "block")) {
                rule.action = strVal;
            }
            if (protocol::detail::locateKey(json, objBegin, objEnd, "dstMods", kPos) &&
                protocol::detail::parseNumberAt(json, kPos, num) && num >= 0 && num <= 15) {
                rule.dstMods = static_cast<uint8_t>(num);
            }
            if (protocol::detail::locateKey(json, objBegin, objEnd, "dstHidUsage", kPos) &&
                protocol::detail::parseNumberAt(json, kPos, num) && num >= 0 && num <= 65535) {
                rule.dstHidUsage = static_cast<uint16_t>(num);
            }
            if (rule.srcHidUsage != 0) {
                cfg.keyBindings.push_back(std::move(rule));
            }

            p = objEnd;
            protocol::detail::skipWhitespace(json, p);
            if (p < json.size() && json[p] == ',') ++p;
        }
    }

    return cfg;
}

inline bool saveConfigToFile(const std::string& path, const AppConfig& cfg) {
    std::ofstream file(path, std::ios::out | std::ios::trunc);
    if (!file.is_open()) return false;
    file << "{\n"
         << "  \"udpDiscoveryPort\": " << cfg.udpDiscoveryPort << ",\n"
         << "  \"tcpControlPort\": " << cfg.tcpControlPort << ",\n"
         << "  \"udpInputPort\": " << cfg.udpInputPort << ",\n"
         << "  \"deviceName\": \"" << protocol::escapeJsonString(cfg.deviceName) << "\",\n"
         << "  \"macHost\": \"" << protocol::escapeJsonString(cfg.macHost) << "\",\n"
         << "  \"preferPhysicalLan\": " << (cfg.preferPhysicalLan ? "true" : "false") << ",\n"
         << "  \"mouseMotionDiagnostics\": " << (cfg.mouseMotionDiagnostics ? "true" : "false") << ",\n"
         << "  \"mouseSensitivity\": " << cfg.mouseSensitivity << ",\n"
         << "  \"scrollSensitivity\": " << cfg.scrollSensitivity << ",\n"
         << "  \"invertScroll\": " << (cfg.invertScroll ? "true" : "false") << ",\n"
         << "  \"swapCommandAndControl\": " << (cfg.swapCommandAndControl ? "true" : "false") << ",\n"
         << "  \"capsLockSwitchesIME\": " << (cfg.capsLockSwitchesIME ? "true" : "false") << ",\n"
         << "  \"capsLockImeTrigger\": \"" << protocol::escapeJsonString(cfg.capsLockImeTrigger) << "\",\n"
         << "  \"blockShiftImeToggle\": " << (cfg.blockShiftImeToggle ? "true" : "false") << ",\n"
         << "  \"syncClipboardToWindows\": " << (cfg.syncClipboardToWindows ? "true" : "false") << ",\n"
         << "  \"syncClipboardToMac\": " << (cfg.syncClipboardToMac ? "true" : "false") << ",\n"
         << "  \"attachPngFileOnScreenshot\": " << (cfg.attachPngFileOnScreenshot ? "true" : "false") << ",\n"
         << "  \"enableCtrlAltDelSAS\": " << (cfg.enableCtrlAltDelSAS ? "true" : "false") << ",\n"
         << "  \"githubRepo\": \"" << protocol::escapeJsonString(cfg.githubRepo) << "\",\n"
         << "  \"autoCheckUpdates\": " << (cfg.autoCheckUpdates ? "true" : "false") << ",\n"
         << "  \"keyBindings\": [\n";
    for (size_t i = 0; i < cfg.keyBindings.size(); ++i) {
        const auto& r = cfg.keyBindings[i];
        file << "    {\"enabled\":" << (r.enabled ? "true" : "false")
             << ",\"srcMods\":" << static_cast<int>(r.srcMods)
             << ",\"srcHidUsage\":" << r.srcHidUsage
             << ",\"action\":\"" << protocol::escapeJsonString(r.action) << "\""
             << ",\"dstMods\":" << static_cast<int>(r.dstMods)
             << ",\"dstHidUsage\":" << r.dstHidUsage << "}"
             << (i + 1 < cfg.keyBindings.size() ? "," : "") << "\n";
    }
    file << "  ]\n}\n";
    return file.good();
}

} // namespace dh
