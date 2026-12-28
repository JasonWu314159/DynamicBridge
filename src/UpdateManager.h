#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <tuple>

#include "Config.h"
#include "Protocol.h"

namespace dh {

struct Semver {
    int major = 0;
    int minor = 0;
    int patch = 0;
    bool valid = false;
};

/// Parses version strings like "1.2.0", "v1.3.4", "win-v2.0.1-beta".
inline Semver parseSemver(const std::string& raw) {
    Semver v;
    size_t i = 0;
    while (i < raw.size() && !std::isdigit(static_cast<unsigned char>(raw[i]))) {
        ++i;
    }
    if (i >= raw.size()) return v;

    auto readInt = [&](int& out) -> bool {
        if (i >= raw.size() || !std::isdigit(static_cast<unsigned char>(raw[i]))) return false;
        int val = 0;
        while (i < raw.size() && std::isdigit(static_cast<unsigned char>(raw[i]))) {
            val = val * 10 + (raw[i] - '0');
            ++i;
        }
        out = val;
        return true;
    };

    if (!readInt(v.major)) return v;
    if (i < raw.size() && raw[i] == '.') {
        ++i;
        readInt(v.minor);
    }
    if (i < raw.size() && raw[i] == '.') {
        ++i;
        readInt(v.patch);
    }
    v.valid = true;
    return v;
}

inline bool isNewerVersion(const std::string& remoteTag, const std::string& currentVer) {
    Semver r = parseSemver(remoteTag);
    Semver c = parseSemver(currentVer);
    if (!r.valid || !c.valid) return false;
    return std::tie(r.major, r.minor, r.patch) > std::tie(c.major, c.minor, c.patch);
}

struct UpdateCheckResult {
    bool ok = false;
    bool hasUpdate = false;
    std::string latestTag;
    std::string releasePageUrl;
    std::string exeDownloadUrl;
    std::string errorMessage;
};

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

#include <filesystem>
#include <fstream>
#include <vector>

#include "DesktopHelper.h"

class UpdateManager {
public:
    static UpdateCheckResult checkLatestRelease(const std::string& repo) {
        UpdateCheckResult res;
        if (repo.empty() || repo.find('/') == std::string::npos) {
            res.errorMessage = "GitHub 倉庫格式錯誤（應為 owner/repo）";
            return res;
        }

        const std::wstring apiUrl = utf8ToWide("https://api.github.com/repos/" + repo + "/releases/latest");
        std::string body;
        DWORD statusCode = 0;
        if (!httpGetToString(apiUrl, body, statusCode)) {
            res.errorMessage = "無法連線至 GitHub（請檢查網路）";
            return res;
        }
        if (statusCode == 404) {
            res.ok = true;
            res.hasUpdate = false;
            res.errorMessage = "此倉庫尚未發佈 GitHub Release";
            return res;
        }
        if (statusCode != 200) {
            res.errorMessage = "GitHub 回傳狀態碼 " + std::to_string(statusCode);
            return res;
        }

        size_t valPos = 0;
        if (protocol::detail::locateKey(body, 0, body.size(), "tag_name", valPos)) {
            protocol::detail::parseStringAt(body, valPos, res.latestTag);
        }
        if (protocol::detail::locateKey(body, 0, body.size(), "html_url", valPos)) {
            protocol::detail::parseStringAt(body, valPos, res.releasePageUrl);
        }

        // Locate DynamicBridgeSetup.exe (preferred) or DynamicHelperRemote.exe inside "assets":[...]
        size_t assetsPos = 0;
        if (protocol::detail::locateKey(body, 0, body.size(), "assets", assetsPos) &&
            assetsPos < body.size() && body[assetsPos] == '[') {
            size_t p = assetsPos + 1;
            while (p < body.size()) {
                protocol::detail::skipWhitespace(body, p);
                if (p >= body.size() || body[p] == ']') break;
                size_t objBegin = 0, objEnd = 0;
                if (!protocol::detail::findObjectBounds(body, p, objBegin, objEnd)) break;

                std::string assetName;
                std::string dlUrl;
                size_t kPos = 0;
                if (protocol::detail::locateKey(body, objBegin, objEnd, "name", kPos)) {
                    protocol::detail::parseStringAt(body, kPos, assetName);
                }
                if (protocol::detail::locateKey(body, objBegin, objEnd, "browser_download_url", kPos)) {
                    protocol::detail::parseStringAt(body, kPos, dlUrl);
                }
                const std::string lowerName = protocol::toAsciiLower(assetName);
                if (!dlUrl.empty() &&
                    (lowerName == "dynamicbridgesetup.exe" || lowerName == "dynamichelperremote.exe")) {
                    res.exeDownloadUrl = dlUrl;
                    if (lowerName == "dynamicbridgesetup.exe") {
                        break;
                    }
                }

                p = objEnd;
                protocol::detail::skipWhitespace(body, p);
                if (p < body.size() && body[p] == ',') ++p;
            }
        }

        res.ok = true;
        res.hasUpdate = !res.latestTag.empty() && isNewerVersion(res.latestTag, kAppVersion);
        return res;
    }

    static bool downloadAndApplyUpdate(const std::string& downloadUrl,
                                       const std::wstring& targetExePath,
                                       std::string& errorOut) {
        if (downloadUrl.empty()) {
            errorOut = "此 Release 未附帶 DynamicBridgeSetup.exe";
            return false;
        }

        wchar_t tempDirBuf[MAX_PATH]{};
        DWORD len = GetTempPathW(MAX_PATH, tempDirBuf);
        if (len == 0 || len >= MAX_PATH) {
            errorOut = "無法取得暫存目錄";
            return false;
        }
        std::wstring tempDir(tempDirBuf, len);
        std::wstring newExePath = tempDir + L"DynamicHelperRemote_update.exe";
        std::wstring batPath = tempDir + L"DynamicHelperRemote_apply_update.bat";

        DWORD statusCode = 0;
        if (!httpDownloadToFile(utf8ToWide(downloadUrl), newExePath, statusCode) || statusCode != 200) {
            DeleteFileW(newExePath.c_str());
            errorOut = "下載更新檔失敗 (HTTP " + std::to_string(statusCode) + ")";
            return false;
        }

        // Verify downloaded binary is a valid Windows PE file (starts with "MZ" and >= 64 KiB)
        {
            std::ifstream check(std::filesystem::path(newExePath), std::ios::binary | std::ios::ate);
            if (!check.is_open() || check.tellg() < 65536) {
                check.close();
                DeleteFileW(newExePath.c_str());
                errorOut = "下載的檔案不完整";
                return false;
            }
            check.seekg(0);
            char magic[2]{};
            check.read(magic, 2);
            if (magic[0] != 'M' || magic[1] != 'Z') {
                check.close();
                DeleteFileW(newExePath.c_str());
                errorOut = "下載的檔案不是有效的 Windows 執行檔";
                return false;
            }
        }

        // Write self-cleaning elevated update batch script (CRLF)
        {
            std::ofstream bat(std::filesystem::path(batPath), std::ios::binary | std::ios::trunc);
            if (!bat.is_open()) {
                errorOut = "無法建立更新腳本";
                return false;
            }
            const std::string srcUtf8 = wideToUtf8(newExePath);
            const std::string dstUtf8 = wideToUtf8(targetExePath);
            bat << "@echo off\r\n"
                << "chcp 65001 >nul\r\n"
                << "timeout /t 1 /nobreak >nul\r\n"
                << "sc stop DynamicHelperRemoteService >nul 2>&1\r\n"
                << "timeout /t 2 /nobreak >nul\r\n"
                << "taskkill /F /IM DynamicHelperRemote.exe >nul 2>&1\r\n"
                << "timeout /t 1 /nobreak >nul\r\n"
                << "copy /Y \"" << srcUtf8 << "\" \"" << dstUtf8 << "\" >nul\r\n"
                << "if errorlevel 1 (\r\n"
                << "  timeout /t 2 /nobreak >nul\r\n"
                << "  copy /Y \"" << srcUtf8 << "\" \"" << dstUtf8 << "\" >nul\r\n"
                << ")\r\n"
                << "\"" << dstUtf8 << "\" --install >nul 2>&1\r\n"
                << "sc start DynamicHelperRemoteService >nul 2>&1\r\n"
                << "start \"\" \"" << dstUtf8 << "\" --tray\r\n"
                << "del /F /Q \"" << srcUtf8 << "\" >nul 2>&1\r\n"
                << "del /F /Q \"%~f0\" >nul 2>&1\r\n";
        }

        std::wstring params = L"/C \"" + batPath + L"\"";
        HINSTANCE execRes = ShellExecuteW(nullptr, L"runas", L"cmd.exe", params.c_str(), nullptr, SW_HIDE);
        if (reinterpret_cast<INT_PTR>(execRes) <= 32) {
            errorOut = "需要系統管理員權限以套用更新（已取消授權）";
            return false;
        }
        return true;
    }

private:
    static bool openHttpRequest(const std::wstring& url,
                                HINTERNET& hSession,
                                HINTERNET& hConnect,
                                HINTERNET& hRequest) {
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t hostBuf[256]{};
        wchar_t pathBuf[2048]{};
        uc.lpszHostName = hostBuf;
        uc.dwHostNameLength = 256;
        uc.lpszUrlPath = pathBuf;
        uc.dwUrlPathLength = 2048;

        if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
            return false;
        }

        const std::wstring ua = utf8ToWide(std::string("DynamicHelperRemote/") + kAppVersion);
        hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession) return false;

        WinHttpSetTimeouts(hSession, 8000, 8000, 15000, 30000);
        DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols));

        hConnect = WinHttpConnect(hSession, uc.lpszHostName, uc.nPort, 0);
        if (!hConnect) {
            WinHttpCloseHandle(hSession);
            hSession = nullptr;
            return false;
        }

        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        hRequest = WinHttpOpenRequest(hConnect, L"GET", uc.lpszUrlPath, nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!hRequest) {
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            hConnect = nullptr;
            hSession = nullptr;
            return false;
        }

        WinHttpAddRequestHeaders(hRequest, L"Accept: application/vnd.github+json\r\n",
                                 static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
        if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(hRequest, nullptr)) {
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            hRequest = nullptr;
            hConnect = nullptr;
            hSession = nullptr;
            return false;
        }
        return true;
    }

    static bool httpGetToString(const std::wstring& url, std::string& outBody, DWORD& outStatus) {
        outBody.clear();
        outStatus = 0;
        HINTERNET hSession = nullptr, hConnect = nullptr, hRequest = nullptr;
        if (!openHttpRequest(url, hSession, hConnect, hRequest)) return false;

        DWORD statusSize = sizeof(outStatus);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &outStatus, &statusSize, WINHTTP_NO_HEADER_INDEX);

        char buf[8192];
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
            DWORD toRead = (avail < sizeof(buf)) ? avail : static_cast<DWORD>(sizeof(buf));
            DWORD readBytes = 0;
            if (!WinHttpReadData(hRequest, buf, toRead, &readBytes) || readBytes == 0) break;
            if (outBody.size() + readBytes > 2 * 1024 * 1024) break;
            outBody.append(buf, readBytes);
        }

        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return true;
    }

    static bool httpDownloadToFile(const std::wstring& url, const std::wstring& destPath, DWORD& outStatus) {
        outStatus = 0;
        HINTERNET hSession = nullptr, hConnect = nullptr, hRequest = nullptr;
        if (!openHttpRequest(url, hSession, hConnect, hRequest)) return false;

        DWORD statusSize = sizeof(outStatus);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &outStatus, &statusSize, WINHTTP_NO_HEADER_INDEX);

        bool ok = false;
        if (outStatus == 200) {
            std::ofstream out(std::filesystem::path(destPath), std::ios::binary | std::ios::trunc);
            if (out.is_open()) {
                std::vector<char> buf(65536);
                DWORD avail = 0;
                ok = true;
                while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                    DWORD toRead = (avail < buf.size()) ? avail : static_cast<DWORD>(buf.size());
                    DWORD readBytes = 0;
                    if (!WinHttpReadData(hRequest, buf.data(), toRead, &readBytes) || readBytes == 0) break;
                    out.write(buf.data(), static_cast<std::streamsize>(readBytes));
                    if (!out.good()) { ok = false; break; }
                }
            }
        }

        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return ok;
    }
};

#endif // _WIN32

} // namespace dh
