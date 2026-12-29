#pragma once

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include "Config.h"
#include "DesktopHelper.h"
#include "KeyBindingsDialog.h"
#include "LanHelper.h"
#include "OleDropHelper.h"
#include "ServiceHost.h"
#include "ShelfStore.h"
#include "ShelfWindow.h"
#include "ToastIPC.h"
#include "ToastOverlay.h"
#include "UpdateManager.h"

namespace dh {

class TrayUI {
public:
    static constexpr const wchar_t* kWindowClassName = L"DynamicHelperRemoteTrayWnd";
    static constexpr const wchar_t* kReloadEventName = L"Global\\DynamicHelperRemoteReloadConfig";
    static constexpr const wchar_t* kSingleInstanceMutex = L"Local\\DynamicHelperRemoteTrayUI_Singleton";

    static int run(const std::string& configPath, const std::string& stateDir,
                   const std::string& logPath, bool startHiddenInTray) {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

        // When user explicitly launches the app (e.g. via Desktop shortcut) after a full quit,
        // automatically restart the Windows Service if it is installed and currently stopped.
        if (!startHiddenInTray) {
            ServiceHost::startServiceIfStopped(true);
        }

        HANDLE hMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
        if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            // Bring existing window to front if user double-clicked again
            if (HWND existing = FindWindowW(kWindowClassName, nullptr)) {
                ShowWindow(existing, SW_SHOWNORMAL);
                SetForegroundWindow(existing);
            }
            CloseHandle(hMutex);
            return 0;
        }

        HRESULT oleHr = OleInitialize(nullptr);
        TrayUI ui(configPath, stateDir, logPath);
        int rc = ui.runLoop(startHiddenInTray);
        if (SUCCEEDED(oleHr)) {
            OleUninitialize();
        }

        if (hMutex) {
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);
        }
        return rc;
    }

private:
    static constexpr UINT kTrayCallbackMsg = WM_APP + 1;
    static constexpr UINT kUpdateResultMsg = WM_APP + 2;
    static constexpr UINT kRefreshTimerId = 101;
    static constexpr UINT kAutoUpdateTimerId = 102;
    static constexpr UINT kTrayIconId = 1;

    enum ControlId : int {
        IdServiceLabel = 1001,
        IdConnLabel = 1002,
        IdLanLabel = 1003,
        IdMacHostEdit = 1004,
        IdPreferLanCheck = 1005,
        IdSwapCmdCtrlCheck = 1006,
        IdInvertScrollCheck = 1007,
        IdSyncClipboardCheck = 1008,
        IdMouseSensEdit = 1009,
        IdScrollSensEdit = 1010,
        IdSaveBtn = 1011,
        IdOpenLogBtn = 1012,
        IdHideToTrayBtn = 1013,
        IdNoticeLabel = 1014,
        IdCreateShortcutBtn = 1015,
        IdQuitAllBtn = 1016,
        IdDropZoneBox = 1017,
        IdKeyBindingsBtn = 1018,
        IdAutoUpdateCheck = 1019,
        IdCheckUpdateBtn = 1020,
        IdUninstallBtn = 1021,
        IdMouseDiagnosticsCheck = 1022,
        IdAttachPngOnScreenshotCheck = 1023,
        MenuOpenShelf = 2000,
        MenuOpenWindow = 2001,
        MenuOpenLog = 2002,
        MenuReload = 2003,
        MenuCreateShortcut = 2004,
        MenuExitTray = 2005,
        MenuQuitAll = 2006,
        MenuKeyBindings = 2007,
        MenuCheckUpdate = 2008,
        MenuUninstall = 2009
    };

    TrayUI(std::string configPath, std::string stateDir, std::string logPath)
        : configPath_(std::move(configPath)),
          stateDir_(std::move(stateDir)),
          logPath_(std::move(logPath)) {}

    ~TrayUI() {
        cleanupDropTargets();
        shelfWindow_.destroy();
        toastOverlay_.destroy();
        if (toastEvt_) {
            CloseHandle(toastEvt_);
            toastEvt_ = nullptr;
        }
        if (shelfEvt_) {
            CloseHandle(shelfEvt_);
            shelfEvt_ = nullptr;
        }
        removeTrayIcon();
        if (iconConnected_) DestroyIcon(iconConnected_);
        if (iconWaiting_) DestroyIcon(iconWaiting_);
        if (uiFont_) DeleteObject(uiFont_);
        if (boldFont_) DeleteObject(boldFont_);
    }

    int runLoop(bool startHiddenInTray) {
        HINSTANCE hInst = GetModuleHandleW(nullptr);

        iconConnected_ = createStatusDotIcon(RGB(46, 204, 113));  // Green
        iconWaiting_ = createStatusDotIcon(RGB(88, 166, 255));    // Blue

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wndProcStatic;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kWindowClassName;
        wc.hIcon = iconWaiting_;
        wc.hIconSm = iconWaiting_;
        RegisterClassExW(&wc);

        const int winW = 500;
        const int winH = 668;
        const int screenW = GetSystemMetrics(SM_CXSCREEN);
        const int screenH = GetSystemMetrics(SM_CYSCREEN);
        const int x = (screenW - winW) / 2;
        const int y = (screenH - winH) / 2;

        hwnd_ = CreateWindowExW(
            0,
            kWindowClassName,
            L"DynamicHelper Remote (Windows)",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
            x, y, winW, winH,
            nullptr, nullptr, hInst, this);
        if (!hwnd_) return 1;

        createControls(hInst);
        loadConfigIntoControls();
        addTrayIcon();

        // Create top-center floating capsule HUD + Dynamic Shelf drawer
        toastOverlay_.create(hInst);
        shelfWindow_.create(hInst, stateDir_, [this]() {
            refreshLiveStatus();
            ShowWindow(hwnd_, SW_SHOWNORMAL);
            SetForegroundWindow(hwnd_);
        });
        if (auto existingToast = ToastIPC::readLatestToast(stateDir_)) {
            lastToastSeq_ = existingToast->seq;
        }
        toastEvt_ = ToastIPC::openCrossSessionEvent(ToastIPC::kToastEventName);
        shelfEvt_ = ToastIPC::openCrossSessionEvent(ShelfStore::kShelfChangedEventName);

        // Register OLE drag-and-drop target on Settings window
        setupOleDropTargets();

        refreshLiveStatus();
        SetTimer(hwnd_, kRefreshTimerId, 1500, nullptr);
        if (loadConfigFromFile(configPath_).autoCheckUpdates) {
            SetTimer(hwnd_, kAutoUpdateTimerId, 8000, nullptr);
        }

        if (!startHiddenInTray) {
            ShowWindow(hwnd_, SW_SHOWNORMAL);
            UpdateWindow(hwnd_);
        }

        MSG msg{};
        while (true) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    return static_cast<int>(msg.wParam);
                }
                if (!IsDialogMessageW(hwnd_, &msg)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            HANDLE waitHandles[2]{};
            DWORD handleCount = 0;
            const DWORD toastIdx = toastEvt_ ? handleCount : 99;
            if (toastEvt_) waitHandles[handleCount++] = toastEvt_;
            const DWORD shelfIdx = shelfEvt_ ? handleCount : 99;
            if (shelfEvt_) waitHandles[handleCount++] = shelfEvt_;

            if (handleCount > 0) {
                DWORD waitRes = MsgWaitForMultipleObjects(handleCount, waitHandles, FALSE, INFINITE, QS_ALLINPUT);
                if (toastEvt_ && waitRes == WAIT_OBJECT_0 + toastIdx) {
                    checkAndShowToast();
                } else if (shelfEvt_ && waitRes == WAIT_OBJECT_0 + shelfIdx) {
                    shelfWindow_.reloadData();
                }
            } else {
                WaitMessage();
            }
        }
    }

    static HICON createStatusDotIcon(COLORREF fillColor) {
        const int sz = 16;
        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(bi);
        bi.bV5Width = sz;
        bi.bV5Height = -sz;
        bi.bV5Planes = 1;
        bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000;
        bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF;
        bi.bV5AlphaMask = 0xFF000000;

        void* bits = nullptr;
        HDC hdc = GetDC(nullptr);
        HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, hdc);
        if (!hColor || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

        auto* pixels = static_cast<uint32_t*>(bits);
        const uint8_t r = GetRValue(fillColor);
        const uint8_t g = GetGValue(fillColor);
        const uint8_t b = GetBValue(fillColor);

        const double cx = (sz - 1) / 2.0;
        const double cy = (sz - 1) / 2.0;
        for (int y = 0; y < sz; ++y) {
            for (int x = 0; x < sz; ++x) {
                double dx = x - cx;
                double dy = y - cy;
                double dist = dx * dx + dy * dy;
                if (dist <= 42.0) {
                    pixels[y * sz + x] = (0xFFu << 24) | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
                } else if (dist <= 56.0) {
                    pixels[y * sz + x] = 0xFF222222u; // Crisp dark ring
                } else {
                    pixels[y * sz + x] = 0x00000000u;
                }
            }
        }

        HBITMAP hMask = CreateBitmap(sz, sz, 1, 1, nullptr);
        ICONINFO ii{};
        ii.fIcon = TRUE;
        ii.hbmMask = hMask;
        ii.hbmColor = hColor;
        HICON icon = CreateIconIndirect(&ii);
        DeleteObject(hColor);
        DeleteObject(hMask);
        return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
    }

    void createControls(HINSTANCE hInst) {
        uiFont_ = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        boldFont_ = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

        auto makeCtrl = [&](const wchar_t* cls, const wchar_t* text, DWORD style,
                            int x, int y, int w, int h, int id, bool bold = false) -> HWND {
            HWND ctrl = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                                        x, y, w, h, hwnd_,
                                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst, nullptr);
            SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? boldFont_ : uiFont_), TRUE);
            return ctrl;
        };

        int y = 14;
        makeCtrl(L"STATIC", L"連線與服務狀態", SS_LEFT, 18, y, 440, 20, 0, true);
        y += 24;
        lblService_ = makeCtrl(L"STATIC", L"服務狀態：檢查中...", SS_LEFT, 24, y, 445, 20, IdServiceLabel);
        y += 22;
        lblConn_ = makeCtrl(L"STATIC", L"連線狀態：等待 Mac 連線", SS_LEFT, 24, y, 445, 20, IdConnLabel);
        y += 22;
        lblLan_ = makeCtrl(L"STATIC", L"本機實體區網 IP：偵測中...", SS_LEFT, 24, y, 445, 20, IdLanLabel);

        y += 32;
        makeCtrl(L"STATIC", L"VPN 與同路由器直連設定", SS_LEFT, 18, y, 440, 20, 0, true);
        y += 24;
        makeCtrl(L"STATIC", L"Mac 區網 IP 或 .local 主機名（開 VPN 時填入，如 192.168.1.10）：",
                 SS_LEFT, 24, y, 445, 20, 0);
        y += 22;
        editMacHost_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            24, y, 435, 26, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdMacHostEdit)), hInst, nullptr);
        SendMessageW(editMacHost_, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);

        y += 34;
        chkPreferLan_ = makeCtrl(L"BUTTON", L"優先綁定實體區網網卡（自動繞過 VPN 通道，需在 VPN 開啟允許區網）",
                                 BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, 450, 22, IdPreferLanCheck);

        y += 32;
        makeCtrl(L"STATIC", L"鍵鼠與剪貼簿設定", SS_LEFT, 18, y, 440, 20, 0, true);
        y += 24;
        chkSwapCmdCtrl_ = makeCtrl(L"BUTTON", L"交換 Command 與 Ctrl（讓 Mac 的 ⌘ 當 Windows Ctrl 使用）",
                                   BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, 445, 22, IdSwapCmdCtrlCheck);
        y += 24;
        chkInvertScroll_ = makeCtrl(L"BUTTON", L"反轉滾輪捲動方向",
                                    BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, 220, 22, IdInvertScrollCheck);
        chkSyncClip_ = makeCtrl(L"BUTTON", L"雙向同步剪貼簿",
                                BS_AUTOCHECKBOX | WS_TABSTOP, 250, y, 200, 22, IdSyncClipboardCheck);
        y += 24;
        chkAttachPngOnScreenshot_ = makeCtrl(
            L"BUTTON", L"截圖自動附帶 PNG 檔案（可在任何地方貼上 .png 並同步至 Mac）",
            BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, 450, 22, IdAttachPngOnScreenshotCheck);

        y += 30;
        makeCtrl(L"STATIC", L"滑鼠靈敏度：", SS_LEFT, 24, y + 3, 95, 20, 0);
        editMouseSens_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", L"1.0", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            120, y, 70, 24, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdMouseSensEdit)), hInst, nullptr);
        SendMessageW(editMouseSens_, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);

        makeCtrl(L"STATIC", L"滾輪倍率：", SS_LEFT, 220, y + 3, 80, 20, 0);
        editScrollSens_ = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", L"1.0", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            302, y, 70, 24, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdScrollSensEdit)), hInst, nullptr);
        SendMessageW(editScrollSens_, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);
        chkMouseDiagnostics_ = makeCtrl(L"BUTTON", L"滑鼠診斷",
                                        BS_AUTOCHECKBOX | WS_TABSTOP, 380, y + 1, 90, 22, IdMouseDiagnosticsCheck);

        y += 34;
        makeCtrl(L"BUTTON", L"鍵盤快捷鍵與輸入法自訂綁定（Caps Lock / 屏蔽 Shift / 組合鍵）...",
                 BS_PUSHBUTTON | WS_TABSTOP, 24, y, 434, 30, IdKeyBindingsBtn);

        y += 38;
        chkAutoUpdate_ = makeCtrl(L"BUTTON", L"啟動時自動檢查 GitHub 更新",
                                  BS_AUTOCHECKBOX | WS_TABSTOP, 24, y + 3, 250, 22, IdAutoUpdateCheck);
        std::wstring verBtnText = L"檢查更新 (v" + utf8ToWide(kAppVersion) + L")";
        makeCtrl(L"BUTTON", verBtnText.c_str(), BS_PUSHBUTTON | WS_TABSTOP, 290, y, 168, 28, IdCheckUpdateBtn);

        y += 38;
        lblDropZone_ = CreateWindowExW(
            WS_EX_STATICEDGE, L"STATIC",
            L"拖曳檔案或資料夾到此處（或上方膠囊）同步至 Mac 動態島（≤ 1024 檔 / 2 GiB）",
            WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
            24, y, 434, 38, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdDropZoneBox)), hInst, nullptr);
        SendMessageW(lblDropZone_, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);

        y += 48;
        makeCtrl(L"BUTTON", L"儲存並立即套用", BS_DEFPUSHBUTTON | WS_TABSTOP, 24, y, 145, 32, IdSaveBtn, true);
        makeCtrl(L"BUTTON", L"開啟連線日誌", BS_PUSHBUTTON | WS_TABSTOP, 182, y, 125, 32, IdOpenLogBtn);
        makeCtrl(L"BUTTON", L"縮小至系統列", BS_PUSHBUTTON | WS_TABSTOP, 320, y, 138, 32, IdHideToTrayBtn);

        y += 40;
        makeCtrl(L"BUTTON", L"建立桌面捷徑", BS_PUSHBUTTON | WS_TABSTOP, 24, y, 126, 32, IdCreateShortcutBtn);
        makeCtrl(L"BUTTON", L"完全退出程式", BS_PUSHBUTTON | WS_TABSTOP, 162, y, 142, 32, IdQuitAllBtn);
        makeCtrl(L"BUTTON", L"解除安裝程式...", BS_PUSHBUTTON | WS_TABSTOP, 316, y, 142, 32, IdUninstallBtn);

        y += 42;
        lblNotice_ = makeCtrl(L"STATIC", L"提示：按 X 縮小至系統列；「完全退出」停止服務；「解除安裝」移除整套程式。",
                              SS_LEFT, 24, y, 445, 22, IdNoticeLabel);
    }

    void addTrayIcon() {
        nid_ = {};
        nid_.cbSize = sizeof(nid_);
        nid_.hWnd = hwnd_;
        nid_.uID = kTrayIconId;
        nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid_.uCallbackMessage = kTrayCallbackMsg;
        nid_.hIcon = iconWaiting_;
        wcsncpy(nid_.szTip, L"DynamicHelper Remote - 等待連線", 127);
        Shell_NotifyIconW(NIM_ADD, &nid_);
        trayAdded_ = true;
    }

    void removeTrayIcon() {
        if (trayAdded_) {
            Shell_NotifyIconW(NIM_DELETE, &nid_);
            trayAdded_ = false;
        }
    }

    void updateTrayVisual(bool connected, const std::wstring& tip) {
        if (!trayAdded_) return;
        nid_.hIcon = connected ? iconConnected_ : iconWaiting_;
        wcsncpy(nid_.szTip, tip.c_str(), 127);
        nid_.szTip[127] = L'\0';
        Shell_NotifyIconW(NIM_MODIFY, &nid_);
    }

    static std::string getEditUtf8(HWND edit) {
        int len = GetWindowTextLengthW(edit);
        if (len <= 0) return {};
        std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
        int copied = GetWindowTextW(edit, buf.data(), len + 1);
        buf.resize(static_cast<size_t>(copied));
        return detail::trimWhitespace(wideToUtf8(buf));
    }

    void loadConfigIntoControls() {
        AppConfig cfg = loadConfigFromFile(configPath_);
        SetWindowTextW(editMacHost_, utf8ToWide(cfg.macHost).c_str());
        SendMessageW(chkPreferLan_, BM_SETCHECK, cfg.preferPhysicalLan ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkSwapCmdCtrl_, BM_SETCHECK, cfg.swapCommandAndControl ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkInvertScroll_, BM_SETCHECK, cfg.invertScroll ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkSyncClip_, BM_SETCHECK,
                     (cfg.syncClipboardToWindows || cfg.syncClipboardToMac) ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkAttachPngOnScreenshot_, BM_SETCHECK,
                     cfg.attachPngFileOnScreenshot ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkAutoUpdate_, BM_SETCHECK, cfg.autoCheckUpdates ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(chkMouseDiagnostics_, BM_SETCHECK, cfg.mouseMotionDiagnostics ? BST_CHECKED : BST_UNCHECKED, 0);

        char numBuf[32]{};
        std::snprintf(numBuf, sizeof(numBuf), "%.2g", cfg.mouseSensitivity);
        SetWindowTextW(editMouseSens_, utf8ToWide(numBuf).c_str());
        std::snprintf(numBuf, sizeof(numBuf), "%.2g", cfg.scrollSensitivity);
        SetWindowTextW(editScrollSens_, utf8ToWide(numBuf).c_str());
    }

    void saveAndNotifyService() {
        AppConfig cfg = loadConfigFromFile(configPath_);
        cfg.macHost = getEditUtf8(editMacHost_);
        cfg.preferPhysicalLan = (SendMessageW(chkPreferLan_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        cfg.swapCommandAndControl = (SendMessageW(chkSwapCmdCtrl_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        cfg.invertScroll = (SendMessageW(chkInvertScroll_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        bool syncClip = (SendMessageW(chkSyncClip_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        cfg.syncClipboardToWindows = syncClip;
        cfg.syncClipboardToMac = syncClip;
        cfg.attachPngFileOnScreenshot = (SendMessageW(chkAttachPngOnScreenshot_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        cfg.autoCheckUpdates = (SendMessageW(chkAutoUpdate_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        cfg.mouseMotionDiagnostics = (SendMessageW(chkMouseDiagnostics_, BM_GETCHECK, 0, 0) == BST_CHECKED);

        try {
            double ms = std::stod(getEditUtf8(editMouseSens_));
            if (ms >= 0.1 && ms <= 10.0) cfg.mouseSensitivity = ms;
        } catch (...) {}
        try {
            double ss = std::stod(getEditUtf8(editScrollSens_));
            if (ss >= 0.1 && ss <= 10.0) cfg.scrollSensitivity = ss;
        } catch (...) {}

        std::error_code ec;
        auto parent = std::filesystem::path(configPath_).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, ec);

        if (saveConfigToFile(configPath_, cfg)) {
            signalReloadEvent();
            SetWindowTextW(lblNotice_, L"已儲存並通知背景服務立即套用設定！");
        } else {
            SetWindowTextW(lblNotice_, L"儲存失敗：請確認 ProgramData\\DynamicHelperRemote 寫入權限。");
        }
    }

    static void signalReloadEvent() {
        HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, kReloadEventName);
        if (hEvt) {
            SetEvent(hEvt);
            CloseHandle(hEvt);
        }
    }

    std::wstring queryServiceStatusText() {
        SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (!scm) return L"服務狀態：無法查詢（權限不足）";
        SC_HANDLE svc = OpenServiceW(scm, L"DynamicHelperRemoteService", SERVICE_QUERY_STATUS);
        if (!svc) {
            CloseServiceHandle(scm);
            return L"服務狀態：尚未安裝（請執行 DynamicBridgeSetup.exe 安裝）";
        }
        SERVICE_STATUS_PROCESS ssp{};
        DWORD bytes = 0;
        std::wstring text = L"服務狀態：未知";
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes)) {
            switch (ssp.dwCurrentState) {
                case SERVICE_RUNNING:
                    text = L"服務狀態：運行中（支援開機登入畫面與 UAC）";
                    break;
                case SERVICE_STOPPED:
                    text = L"服務狀態：已停止";
                    break;
                case SERVICE_START_PENDING:
                    text = L"服務狀態：正在啟動...";
                    break;
                default:
                    text = L"服務狀態：切換中";
                    break;
            }
        }
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        return text;
    }

    void checkAndShowToast() {
        auto payload = ToastIPC::readLatestToast(stateDir_);
        if (!payload.has_value() || payload->seq == lastToastSeq_) return;
        lastToastSeq_ = payload->seq;
        toastOverlay_.show(*payload);
    }

    void setupOleDropTargets() {
        windowDropTarget_ = new FileDropTarget([this](const std::vector<std::wstring>& paths) {
            ShelfCommand cmd;
            cmd.kind = ShelfCommand::Kind::UploadFiles;
            cmd.paths = paths;
            if (ShelfStore::publishCommand(stateDir_, cmd)) {
                SetWindowTextW(lblNotice_, L"已加入檔案區並同步至 Mac 動態島！");
            } else {
                SetWindowTextW(lblNotice_, L"無法送出檔案同步請求，請確認服務狀態。");
            }
        });
        RegisterDragDrop(hwnd_, windowDropTarget_);
    }

    void cleanupDropTargets() {
        if (hwnd_ && windowDropTarget_) {
            RevokeDragDrop(hwnd_);
            windowDropTarget_->Release();
            windowDropTarget_ = nullptr;
        }
    }

    void refreshLiveStatus() {
        // Lazily attach to Global\ events once the SYSTEM agent is running
        if (!toastEvt_) {
            toastEvt_ = ToastIPC::openCrossSessionEvent(ToastIPC::kToastEventName);
        }
        if (!shelfEvt_) {
            shelfEvt_ = ToastIPC::openCrossSessionEvent(ShelfStore::kShelfChangedEventName);
        }
        checkAndShowToast();
        shelfWindow_.reloadData();
        SetWindowTextW(lblService_, queryServiceStatusText().c_str());

        bool connected = false;
        std::string connIP;
        std::string rememberedIP;
        std::string boundIP;
        std::string lanText = LanHelper::formatLocalLanSummary();

        const std::string statusPath = (std::filesystem::path(stateDir_) / "status.json").string();
        std::ifstream f(statusPath);
        if (f.is_open()) {
            std::ostringstream ss;
            ss << f.rdbuf();
            const std::string json = ss.str();
            std::string val;
            if (detail::findJsonKeyValue(json, "connected", val)) connected = (val == "true");
            if (detail::findJsonKeyValue(json, "connectedMacIP", val)) connIP = val;
            if (detail::findJsonKeyValue(json, "rememberedMacIP", val)) rememberedIP = val;
            if (detail::findJsonKeyValue(json, "boundLocalIP", val)) boundIP = val;
        }

        shelfWindow_.setConnected(connected);

        std::wstring connLine;
        std::wstring tip;
        if (connected && !connIP.empty()) {
            std::string line = "連線狀態：已連線至 Mac (" + connIP + ")";
            if (!boundIP.empty()) line += " · 實體區網 " + boundIP;
            connLine = utf8ToWide(line);
            tip = utf8ToWide("DynamicHelper Remote - 已連線 (" + connIP + ")");
        } else {
            std::string line = "連線狀態：等待 Mac 連線";
            if (!rememberedIP.empty()) line += "（記憶上次 Mac: " + rememberedIP + "）";
            connLine = utf8ToWide(line);
            tip = L"DynamicHelper Remote - 等待 Mac 連線";
        }

        SetWindowTextW(lblConn_, connLine.c_str());
        SetWindowTextW(lblLan_, utf8ToWide("本機實體區網 IP：" + lanText).c_str());
        updateTrayVisual(connected, tip);
    }

    void showTrayMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, MenuOpenShelf, L"開啟檔案拖曳區與剪貼簿");
        AppendMenuW(menu, MF_STRING, MenuKeyBindings, L"鍵盤快捷鍵與輸入法設定");
        AppendMenuW(menu, MF_STRING, MenuOpenWindow, L"開啟狀態與設定");
        AppendMenuW(menu, MF_STRING, MenuCheckUpdate, L"檢查 GitHub 更新");
        AppendMenuW(menu, MF_STRING, MenuOpenLog, L"開啟連線日誌");
        AppendMenuW(menu, MF_STRING, MenuReload, L"重新套用設定");
        AppendMenuW(menu, MF_STRING, MenuCreateShortcut, L"建立桌面捷徑");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, MenuExitTray, L"僅隱藏系統列圖示（保留背景服務）");
        AppendMenuW(menu, MF_STRING, MenuQuitAll, L"完全退出程式（停止背景服務）");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, MenuUninstall, L"解除安裝程式...");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd_);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
        PostMessageW(hwnd_, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void handleCreateShortcut() {
        const std::wstring exePath = ServiceHost::getExecutablePath();
        if (ServiceHost::createDesktopShortcut(exePath, false)) {
            SetWindowTextW(lblNotice_, L"已於桌面建立「DynamicHelper Remote」捷徑！");
        } else {
            SetWindowTextW(lblNotice_, L"建立桌面捷徑失敗，請檢查桌面資料夾權限。");
        }
    }

    void confirmAndQuitAll() {
        int res = MessageBoxW(
            hwnd_,
            L"確定要完全退出 DynamicHelper Remote 嗎？\n\n"
            L"這將會停止背景遠端控制服務並關閉系統列程式，Mac 將無法繼續操控此電腦。\n"
            L"之後可隨時雙擊桌面的「DynamicHelper Remote」捷徑重新啟動。",
            L"完全退出 DynamicHelper Remote",
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        if (res != IDYES) {
            return;
        }

        SetWindowTextW(lblNotice_, L"正在停止背景服務並完全退出...");
        UpdateWindow(hwnd_);

        if (ServiceHost::stopServiceIfRunning(true)) {
            DestroyWindow(hwnd_);
        } else {
            SetWindowTextW(lblNotice_, L"未能停止背景服務（需要系統管理員權限或已取消授權）。");
            refreshLiveStatus();
        }
    }

    void confirmAndUninstall() {
        if (ServiceHost::promptAndScheduleUninstall(hwnd_)) {
            SetWindowTextW(lblNotice_, L"正在解除安裝 DynamicBridge...");
            UpdateWindow(hwnd_);
            DestroyWindow(hwnd_);
        }
    }

    void openKeyBindingsDialog() {
        KeyBindingsDialog::show(hwnd_, configPath_, [this](const AppConfig& updated) {
            SendMessageW(chkSwapCmdCtrl_, BM_SETCHECK,
                         updated.swapCommandAndControl ? BST_CHECKED : BST_UNCHECKED, 0);
            signalReloadEvent();
            SetWindowTextW(lblNotice_, L"已套用自訂鍵盤快捷鍵與輸入法設定！");
        });
    }

    void triggerUpdateCheck(bool isManual) {
        if (updateCheckInFlight_) {
            if (isManual) SetWindowTextW(lblNotice_, L"正在檢查 GitHub 更新中，請稍候...");
            return;
        }
        updateCheckInFlight_ = true;
        if (isManual) SetWindowTextW(lblNotice_, L"正在向 GitHub 查詢最新版本...");

        const std::string repo = loadConfigFromFile(configPath_).githubRepo;
        HWND targetWnd = hwnd_;
        std::thread([repo, isManual, targetWnd]() {
            auto* result = new UpdateCheckResult(UpdateManager::checkLatestRelease(repo));
            if (!PostMessageW(targetWnd, kUpdateResultMsg, isManual ? 1 : 0, reinterpret_cast<LPARAM>(result))) {
                delete result;
            }
        }).detach();
    }

    void handleUpdateCheckResult(bool isManual, UpdateCheckResult* res) {
        updateCheckInFlight_ = false;
        if (!res) return;
        UpdateCheckResult r = *res;
        delete res;

        if (!r.ok) {
            if (isManual) {
                std::wstring msg = utf8ToWide("檢查更新失敗：" + r.errorMessage);
                SetWindowTextW(lblNotice_, msg.c_str());
                MessageBoxW(hwnd_, msg.c_str(), L"GitHub 更新檢查", MB_OK | MB_ICONWARNING);
            }
            return;
        }

        if (!r.hasUpdate) {
            if (isManual) {
                std::wstring msg = utf8ToWide(
                    r.errorMessage.empty()
                        ? (std::string("目前已是最新版本 (v") + kAppVersion + ")。")
                        : r.errorMessage);
                SetWindowTextW(lblNotice_, msg.c_str());
                MessageBoxW(hwnd_, msg.c_str(), L"GitHub 更新檢查", MB_OK | MB_ICONINFORMATION);
            }
            return;
        }

        std::wstring noticeW = utf8ToWide("發現新版本 " + r.latestTag + "（目前 v" + kAppVersion + "），點「檢查更新」可立即升級。");
        SetWindowTextW(lblNotice_, noticeW.c_str());

        if (!isManual) {
            ToastPayload tp;
            tp.seq = 1;
            tp.tone = ToastTone::Info;
            tp.title = "發現新版本 " + r.latestTag;
            tp.subtitle = "開啟設定或點系統列右鍵「檢查 GitHub 更新」立即升級";
            tp.durationMs = 4500;
            toastOverlay_.show(tp);
            return;
        }

        if (!r.exeDownloadUrl.empty()) {
            std::wstring prompt = utf8ToWide(
                "發現新版本 " + r.latestTag + "（目前版本 v" + kAppVersion + "）。\n\n"
                "是否立即下載並自動更新 DynamicHelper Remote？\n"
                "（更新過程會短暫重啟背景服務並自動重新開啟系統列程式）");
            if (MessageBoxW(hwnd_, prompt.c_str(), L"發現新版本", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                SetWindowTextW(lblNotice_, L"正在下載新版執行檔並套用更新...");
                UpdateWindow(hwnd_);
                std::string err;
                if (UpdateManager::downloadAndApplyUpdate(r.exeDownloadUrl, ServiceHost::getExecutablePath(), err)) {
                    DestroyWindow(hwnd_);
                } else {
                    std::wstring errW = utf8ToWide("更新失敗：" + err);
                    SetWindowTextW(lblNotice_, errW.c_str());
                    MessageBoxW(hwnd_, errW.c_str(), L"更新失敗", MB_OK | MB_ICONERROR);
                }
            }
        } else if (!r.releasePageUrl.empty()) {
            std::wstring prompt = utf8ToWide(
                "發現新版本 " + r.latestTag + "，但該 Release 尚未附帶 DynamicBridgeSetup.exe。\n是否開啟 GitHub 頁面查看？");
            if (MessageBoxW(hwnd_, prompt.c_str(), L"發現新版本", MB_YESNO | MB_ICONINFORMATION) == IDYES) {
                ShellExecuteW(hwnd_, L"open", utf8ToWide(r.releasePageUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        }
    }

    void openLogFile() {
        ShellExecuteW(hwnd_, L"open", utf8ToWide(logPath_).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    static LRESULT CALLBACK wndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        TrayUI* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<TrayUI*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        } else {
            self = reinterpret_cast<TrayUI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->handleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_TIMER:
                if (wParam == kRefreshTimerId) {
                    refreshLiveStatus();
                } else if (wParam == kAutoUpdateTimerId) {
                    KillTimer(hwnd_, kAutoUpdateTimerId);
                    triggerUpdateCheck(false);
                }
                return 0;

            case kUpdateResultMsg:
                handleUpdateCheckResult(wParam != 0, reinterpret_cast<UpdateCheckResult*>(lParam));
                return 0;

            case kTrayCallbackMsg:
                if (lParam == WM_LBUTTONUP) {
                    shelfWindow_.toggleDrawer();
                } else if (lParam == WM_LBUTTONDBLCLK) {
                    refreshLiveStatus();
                    ShowWindow(hwnd_, SW_SHOWNORMAL);
                    SetForegroundWindow(hwnd_);
                } else if (lParam == WM_RBUTTONUP) {
                    showTrayMenu();
                }
                return 0;

            case WM_COMMAND:
                switch (LOWORD(wParam)) {
                    case MenuOpenShelf:
                        shelfWindow_.toggleDrawer();
                        return 0;
                    case IdKeyBindingsBtn:
                    case MenuKeyBindings:
                        openKeyBindingsDialog();
                        return 0;
                    case IdCheckUpdateBtn:
                    case MenuCheckUpdate:
                        triggerUpdateCheck(true);
                        return 0;
                    case IdSaveBtn:
                        saveAndNotifyService();
                        return 0;
                    case IdOpenLogBtn:
                    case MenuOpenLog:
                        openLogFile();
                        return 0;
                    case IdHideToTrayBtn:
                        ShowWindow(hwnd_, SW_HIDE);
                        return 0;
                    case MenuOpenWindow:
                        refreshLiveStatus();
                        ShowWindow(hwnd_, SW_SHOWNORMAL);
                        SetForegroundWindow(hwnd_);
                        return 0;
                    case MenuReload:
                        signalReloadEvent();
                        return 0;
                    case IdCreateShortcutBtn:
                    case MenuCreateShortcut:
                        handleCreateShortcut();
                        return 0;
                    case IdQuitAllBtn:
                    case MenuQuitAll:
                        confirmAndQuitAll();
                        return 0;
                    case IdUninstallBtn:
                    case MenuUninstall:
                        confirmAndUninstall();
                        return 0;
                    case MenuExitTray:
                        DestroyWindow(hwnd_);
                        return 0;
                    default:
                        break;
                }
                break;

            case WM_CLOSE:
                // Closing the settings window minimizes to tray instead of quitting the tray icon
                ShowWindow(hwnd_, SW_HIDE);
                return 0;

            case WM_DESTROY:
                KillTimer(hwnd_, kRefreshTimerId);
                KillTimer(hwnd_, kAutoUpdateTimerId);
                cleanupDropTargets();
                shelfWindow_.destroy();
                toastOverlay_.destroy();
                removeTrayIcon();
                PostQuitMessage(0);
                return 0;

            default:
                break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    std::string configPath_;
    std::string stateDir_;
    std::string logPath_;

    HWND hwnd_ = nullptr;
    HWND lblService_ = nullptr;
    HWND lblConn_ = nullptr;
    HWND lblLan_ = nullptr;
    HWND editMacHost_ = nullptr;
    HWND chkPreferLan_ = nullptr;
    HWND chkSwapCmdCtrl_ = nullptr;
    HWND chkInvertScroll_ = nullptr;
    HWND chkSyncClip_ = nullptr;
    HWND chkAttachPngOnScreenshot_ = nullptr;
    HWND editMouseSens_ = nullptr;
    HWND editScrollSens_ = nullptr;
    HWND chkAutoUpdate_ = nullptr;
    HWND chkMouseDiagnostics_ = nullptr;
    HWND lblDropZone_ = nullptr;
    HWND lblNotice_ = nullptr;
    bool updateCheckInFlight_ = false;

    ToastOverlay toastOverlay_;
    ShelfWindow shelfWindow_;
    HANDLE toastEvt_ = nullptr;
    HANDLE shelfEvt_ = nullptr;
    uint64_t lastToastSeq_ = 0;

    FileDropTarget* windowDropTarget_ = nullptr;

    HFONT uiFont_ = nullptr;
    HFONT boldFont_ = nullptr;
    HICON iconConnected_ = nullptr;
    HICON iconWaiting_ = nullptr;
    NOTIFYICONDATAW nid_{};
    bool trayAdded_ = false;
};

} // namespace dh

#endif // _WIN32
