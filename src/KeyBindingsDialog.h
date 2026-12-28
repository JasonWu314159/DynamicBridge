#pragma once

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

#include "Config.h"
#include "DesktopHelper.h"
#include "KeyBindings.h"

namespace dh {

/// Native Win32 dialog for configuring Mac-style IME switches (Caps Lock IME toggle,
/// blocking bare Shift IME toggle) and arbitrary custom shortcut remap / block rules.
class KeyBindingsDialog {
public:
    static constexpr const wchar_t* kClassName = L"DynamicHelperKeyBindingsDlg";

    using OnSavedCallback = std::function<void(const AppConfig&)>;

    static void show(HWND parent, const std::string& configPath, OnSavedCallback onSaved) {
        if (HWND existing = FindWindowW(kClassName, nullptr)) {
            ShowWindow(existing, SW_SHOWNORMAL);
            SetForegroundWindow(existing);
            return;
        }
        auto* dlg = new KeyBindingsDialog(configPath, std::move(onSaved));
        if (!dlg->createWindow(parent)) {
            delete dlg;
        }
    }

private:
    enum ControlId : int {
        IdChkCapsIme = 4001,
        IdComboCapsTrigger = 4002,
        IdChkBlockShift = 4003,
        IdChkSwapCmdCtrl = 4004,
        IdListRules = 4005,
        IdSrcCmd = 4010,
        IdSrcCtrl = 4011,
        IdSrcOpt = 4012,
        IdSrcShift = 4013,
        IdComboSrcKey = 4014,
        IdComboAction = 4015,
        IdDstWin = 4020,
        IdDstCtrl = 4021,
        IdDstAlt = 4022,
        IdDstShift = 4023,
        IdComboDstKey = 4024,
        IdBtnAddRule = 4030,
        IdBtnRemoveRule = 4031,
        IdBtnPresetCmdQ = 4032,
        IdBtnPresetCmdSpace = 4033,
        IdBtnSave = 4040,
        IdBtnClose = 4041
    };

    KeyBindingsDialog(std::string configPath, OnSavedCallback onSaved)
        : configPath_(std::move(configPath)), onSaved_(std::move(onSaved)) {
        cfg_ = loadConfigFromFile(configPath_);
    }

    ~KeyBindingsDialog() {
        if (uiFont_) DeleteObject(uiFont_);
        if (boldFont_) DeleteObject(boldFont_);
    }

    bool createWindow(HWND parent) {
        HINSTANCE hInst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wndProcStatic;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);

        const int w = 560;
        const int h = 550;
        const int sx = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
        const int sy = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

        hwnd_ = CreateWindowExW(
            WS_EX_DLGMODALFRAME,
            kClassName,
            L"鍵盤快捷鍵與輸入法自訂綁定",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            sx, sy, w, h,
            parent, nullptr, hInst, this);
        if (!hwnd_) return false;

        buildControls(hInst);
        populateFromConfig();
        ShowWindow(hwnd_, SW_SHOWNORMAL);
        UpdateWindow(hwnd_);
        return true;
    }

    void buildControls(HINSTANCE hInst) {
        uiFont_ = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        boldFont_ = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

        auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style,
                        int x, int y, int w, int h, int id, bool bold = false) -> HWND {
            HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                                     x, y, w, h, hwnd_,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? boldFont_ : uiFont_), TRUE);
            return c;
        };

        int y = 14;
        make(L"STATIC", L"Mac 習慣與輸入法切換（中／英）", SS_LEFT, 18, y, 500, 20, 0, true);
        y += 24;
        chkCapsIme_ = make(L"BUTTON", L"按 Caps Lock 切換中／英輸入法（按住 Shift + Caps Lock 仍可切大小寫）",
                           BS_AUTOCHECKBOX | WS_TABSTOP, 22, y, 510, 22, IdChkCapsIme);
        y += 26;
        make(L"STATIC", L"Caps Lock 觸發的 Windows 切換鍵：", SS_LEFT, 42, y + 3, 215, 20, 0);
        comboCapsTrigger_ = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                 260, y, 255, 160, IdComboCapsTrigger);
        SendMessageW(comboCapsTrigger_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"單按 Shift（微軟注音預設中英切換）"));
        SendMessageW(comboCapsTrigger_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ctrl + Space（切換中英／輸入法）"));
        SendMessageW(comboCapsTrigger_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Win + Space（切換系統輸入語言）"));
        SendMessageW(comboCapsTrigger_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Alt + Shift（切換輸入語言）"));

        y += 30;
        chkBlockShift_ = make(L"BUTTON", L"屏蔽單按 Shift 切換中英輸入法（不影響 Shift+字母大寫 與 Shift+點擊）",
                              BS_AUTOCHECKBOX | WS_TABSTOP, 22, y, 510, 22, IdChkBlockShift);
        y += 24;
        chkSwapCmdCtrl_ = make(L"BUTTON", L"交換 Command 與 Ctrl（Mac ⌘ → Windows Ctrl）",
                               BS_AUTOCHECKBOX | WS_TABSTOP, 22, y, 420, 22, IdChkSwapCmdCtrl);

        y += 34;
        make(L"STATIC", L"自訂快捷鍵綁定清單（優先於預設按鍵行為）", SS_LEFT, 18, y, 500, 20, 0, true);
        y += 22;
        listRules_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY,
            22, y, 502, 132, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdListRules)), hInst, nullptr);
        SendMessageW(listRules_, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);

        y += 140;
        make(L"STATIC", L"新增自訂規則：", SS_LEFT, 18, y, 160, 20, 0, true);
        make(L"BUTTON", L"+ ⌘Q → Alt+F4", BS_PUSHBUTTON | WS_TABSTOP, 240, y - 3, 130, 24, IdBtnPresetCmdQ);
        make(L"BUTTON", L"+ ⌘Space → Win+Space", BS_PUSHBUTTON | WS_TABSTOP, 378, y - 3, 146, 24, IdBtnPresetCmdSpace);

        y += 26;
        make(L"STATIC", L"來源 (Mac)：", SS_LEFT, 22, y + 3, 86, 20, 0);
        chkSrcCmd_   = make(L"BUTTON", L"⌘", BS_AUTOCHECKBOX | WS_TABSTOP, 110, y + 1, 42, 22, IdSrcCmd);
        chkSrcCtrl_  = make(L"BUTTON", L"⌃", BS_AUTOCHECKBOX | WS_TABSTOP, 154, y + 1, 42, 22, IdSrcCtrl);
        chkSrcOpt_   = make(L"BUTTON", L"⌥", BS_AUTOCHECKBOX | WS_TABSTOP, 198, y + 1, 42, 22, IdSrcOpt);
        chkSrcShift_ = make(L"BUTTON", L"⇧", BS_AUTOCHECKBOX | WS_TABSTOP, 242, y + 1, 42, 22, IdSrcShift);
        comboSrcKey_ = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                            290, y, 234, 220, IdComboSrcKey);

        y += 30;
        make(L"STATIC", L"執行動作：", SS_LEFT, 22, y + 3, 86, 20, 0);
        comboAction_ = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 110, y, 414, 100, IdComboAction);
        SendMessageW(comboAction_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"映射為下方指定的 Windows 快捷鍵"));
        SendMessageW(comboAction_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"完全屏蔽此按鍵／組合鍵（不送至 Windows）"));
        SendMessageW(comboAction_, CB_SETCURSEL, 0, 0);

        y += 30;
        make(L"STATIC", L"目標 (Win)：", SS_LEFT, 22, y + 3, 86, 20, 0);
        chkDstWin_   = make(L"BUTTON", L"Win",   BS_AUTOCHECKBOX | WS_TABSTOP, 110, y + 1, 46, 22, IdDstWin);
        chkDstCtrl_  = make(L"BUTTON", L"Ctrl",  BS_AUTOCHECKBOX | WS_TABSTOP, 158, y + 1, 46, 22, IdDstCtrl);
        chkDstAlt_   = make(L"BUTTON", L"Alt",   BS_AUTOCHECKBOX | WS_TABSTOP, 206, y + 1, 42, 22, IdDstAlt);
        chkDstShift_ = make(L"BUTTON", L"Shift", BS_AUTOCHECKBOX | WS_TABSTOP, 250, y + 1, 50, 22, IdDstShift);
        comboDstKey_ = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                            304, y, 220, 220, IdComboDstKey);

        const auto& catalog = keybindings::keyCatalog();
        for (size_t i = 0; i < catalog.size(); ++i) {
            std::wstring labelW = utf8ToWide(catalog[i].label);
            if (catalog[i].hidUsage != 0) {
                SendMessageW(comboSrcKey_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(labelW.c_str()));
            }
            SendMessageW(comboDstKey_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(labelW.c_str()));
        }
        SendMessageW(comboSrcKey_, CB_SETCURSEL, 0, 0); // Caps Lock
        SendMessageW(comboDstKey_, CB_SETCURSEL, 0, 0); // (僅修飾鍵)

        y += 34;
        make(L"BUTTON", L"新增此規則", BS_PUSHBUTTON | WS_TABSTOP, 22, y, 130, 28, IdBtnAddRule);
        make(L"BUTTON", L"刪除選取規則", BS_PUSHBUTTON | WS_TABSTOP, 162, y, 130, 28, IdBtnRemoveRule);

        y += 42;
        make(L"BUTTON", L"儲存並立即套用", BS_DEFPUSHBUTTON | WS_TABSTOP, 22, y, 170, 34, IdBtnSave, true);
        make(L"BUTTON", L"關閉", BS_PUSHBUTTON | WS_TABSTOP, 424, y, 100, 34, IdBtnClose);
    }

    void populateFromConfig() {
        SendMessageW(chkCapsIme_, BM_SETCHECK, cfg_.capsLockSwitchesIME ? BST_CHECKED : BST_UNCHECKED, 0);
        int trigIdx = 0;
        if (cfg_.capsLockImeTrigger == "ctrl+space") trigIdx = 1;
        else if (cfg_.capsLockImeTrigger == "win+space") trigIdx = 2;
        else if (cfg_.capsLockImeTrigger == "alt+shift") trigIdx = 3;
        SendMessageW(comboCapsTrigger_, CB_SETCURSEL, trigIdx, 0);

        SendMessageW(chkBlockShift_, BM_SETCHECK, cfg_.blockShiftImeToggle ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkSwapCmdCtrl_, BM_SETCHECK, cfg_.swapCommandAndControl ? BST_CHECKED : BST_UNCHECKED, 0);
        refreshRulesListBox();
    }

    void refreshRulesListBox() {
        SendMessageW(listRules_, LB_RESETCONTENT, 0, 0);
        for (const auto& rule : cfg_.keyBindings) {
            std::wstring text = utf8ToWide(keybindings::formatRuleDisplay(rule));
            SendMessageW(listRules_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        }
    }

    void addRuleFromInputs() {
        const auto& catalog = keybindings::keyCatalog();
        int srcIdx = static_cast<int>(SendMessageW(comboSrcKey_, CB_GETCURSEL, 0, 0));
        // comboSrcKey_ skips catalog[0] (hidUsage == 0)
        if (srcIdx < 0 || static_cast<size_t>(srcIdx + 1) >= catalog.size()) return;

        KeyBindingRule rule;
        rule.enabled = true;
        rule.srcMods = 0;
        if (SendMessageW(chkSrcCmd_,   BM_GETCHECK, 0, 0) == BST_CHECKED) rule.srcMods |= kModMeta;
        if (SendMessageW(chkSrcCtrl_,  BM_GETCHECK, 0, 0) == BST_CHECKED) rule.srcMods |= kModCtrl;
        if (SendMessageW(chkSrcOpt_,   BM_GETCHECK, 0, 0) == BST_CHECKED) rule.srcMods |= kModAlt;
        if (SendMessageW(chkSrcShift_, BM_GETCHECK, 0, 0) == BST_CHECKED) rule.srcMods |= kModShift;
        rule.srcHidUsage = catalog[static_cast<size_t>(srcIdx + 1)].hidUsage;

        int actIdx = static_cast<int>(SendMessageW(comboAction_, CB_GETCURSEL, 0, 0));
        rule.action = (actIdx == 1) ? "block" : "remap";

        if (rule.action == "remap") {
            if (SendMessageW(chkDstWin_,   BM_GETCHECK, 0, 0) == BST_CHECKED) rule.dstMods |= kModMeta;
            if (SendMessageW(chkDstCtrl_,  BM_GETCHECK, 0, 0) == BST_CHECKED) rule.dstMods |= kModCtrl;
            if (SendMessageW(chkDstAlt_,   BM_GETCHECK, 0, 0) == BST_CHECKED) rule.dstMods |= kModAlt;
            if (SendMessageW(chkDstShift_, BM_GETCHECK, 0, 0) == BST_CHECKED) rule.dstMods |= kModShift;
            int dstIdx = static_cast<int>(SendMessageW(comboDstKey_, CB_GETCURSEL, 0, 0));
            if (dstIdx >= 0 && static_cast<size_t>(dstIdx) < catalog.size()) {
                rule.dstHidUsage = catalog[static_cast<size_t>(dstIdx)].hidUsage;
            }
            if (rule.dstMods == 0 && rule.dstHidUsage == 0) {
                MessageBoxW(hwnd_, L"請至少選擇一個目標修飾鍵或目標按鍵。", L"提示", MB_OK | MB_ICONINFORMATION);
                return;
            }
        }

        upsertRule(rule);
    }

    void upsertRule(const KeyBindingRule& rule) {
        for (auto& existing : cfg_.keyBindings) {
            if (existing.srcMods == rule.srcMods && existing.srcHidUsage == rule.srcHidUsage) {
                existing = rule;
                refreshRulesListBox();
                return;
            }
        }
        cfg_.keyBindings.push_back(rule);
        refreshRulesListBox();
    }

    void saveAndApply() {
        // Reload latest unrelated fields first so we don't clobber macHost / sensitivity
        AppConfig latest = loadConfigFromFile(configPath_);
        latest.capsLockSwitchesIME = (SendMessageW(chkCapsIme_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        int trigIdx = static_cast<int>(SendMessageW(comboCapsTrigger_, CB_GETCURSEL, 0, 0));
        switch (trigIdx) {
            case 1:  latest.capsLockImeTrigger = "ctrl+space"; break;
            case 2:  latest.capsLockImeTrigger = "win+space"; break;
            case 3:  latest.capsLockImeTrigger = "alt+shift"; break;
            default: latest.capsLockImeTrigger = "shift"; break;
        }
        latest.blockShiftImeToggle = (SendMessageW(chkBlockShift_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        latest.swapCommandAndControl = (SendMessageW(chkSwapCmdCtrl_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        latest.keyBindings = cfg_.keyBindings;

        if (saveConfigToFile(configPath_, latest)) {
            cfg_ = latest;
            if (onSaved_) onSaved_(latest);
            MessageBoxW(hwnd_, L"鍵盤快捷鍵設定已儲存並立即生效！", L"DynamicHelper Remote", MB_OK | MB_ICONINFORMATION);
        } else {
            MessageBoxW(hwnd_, L"儲存失敗，請確認設定檔寫入權限。", L"錯誤", MB_OK | MB_ICONERROR);
        }
    }

    static LRESULT CALLBACK wndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        KeyBindingsDialog* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<KeyBindingsDialog*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        } else {
            self = reinterpret_cast<KeyBindingsDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->handleMsg(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT handleMsg(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_COMMAND:
                switch (LOWORD(wParam)) {
                    case IdBtnAddRule:
                        addRuleFromInputs();
                        return 0;
                    case IdBtnRemoveRule: {
                        int sel = static_cast<int>(SendMessageW(listRules_, LB_GETCURSEL, 0, 0));
                        if (sel >= 0 && static_cast<size_t>(sel) < cfg_.keyBindings.size()) {
                            cfg_.keyBindings.erase(cfg_.keyBindings.begin() + sel);
                            refreshRulesListBox();
                        }
                        return 0;
                    }
                    case IdBtnPresetCmdQ: {
                        KeyBindingRule r;
                        r.srcMods = kModMeta;
                        r.srcHidUsage = 0x14; // Q
                        r.action = "remap";
                        r.dstMods = kModAlt;
                        r.dstHidUsage = 0x3D; // F4
                        upsertRule(r);
                        return 0;
                    }
                    case IdBtnPresetCmdSpace: {
                        KeyBindingRule r;
                        r.srcMods = kModMeta;
                        r.srcHidUsage = 0x2C; // Space
                        r.action = "remap";
                        r.dstMods = kModMeta;
                        r.dstHidUsage = 0x2C; // Win + Space
                        upsertRule(r);
                        return 0;
                    }
                    case IdBtnSave:
                        saveAndApply();
                        return 0;
                    case IdBtnClose:
                        DestroyWindow(hwnd_);
                        return 0;
                    default:
                        break;
                }
                break;

            case WM_CLOSE:
                DestroyWindow(hwnd_);
                return 0;

            case WM_NCDESTROY:
                SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
                delete this;
                return 0;

            default:
                break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    std::string configPath_;
    OnSavedCallback onSaved_;
    AppConfig cfg_;

    HWND hwnd_ = nullptr;
    HWND chkCapsIme_ = nullptr;
    HWND comboCapsTrigger_ = nullptr;
    HWND chkBlockShift_ = nullptr;
    HWND chkSwapCmdCtrl_ = nullptr;
    HWND listRules_ = nullptr;
    HWND chkSrcCmd_ = nullptr;
    HWND chkSrcCtrl_ = nullptr;
    HWND chkSrcOpt_ = nullptr;
    HWND chkSrcShift_ = nullptr;
    HWND comboSrcKey_ = nullptr;
    HWND comboAction_ = nullptr;
    HWND chkDstWin_ = nullptr;
    HWND chkDstCtrl_ = nullptr;
    HWND chkDstAlt_ = nullptr;
    HWND chkDstShift_ = nullptr;
    HWND comboDstKey_ = nullptr;
    HFONT uiFont_ = nullptr;
    HFONT boldFont_ = nullptr;
};

} // namespace dh

#endif // _WIN32
