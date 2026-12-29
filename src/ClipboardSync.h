#pragma once

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "DesktopHelper.h"
#include "Protocol.h"

namespace dh {

struct ValidatedLocalFile {
    std::wstring fullPath;
    std::string relPathUtf8; // Relative POSIX path ("foo.pdf" or "MyFolder/sub/bar.png")
    uint64_t size = 0;
    bool isDir = false;
};

struct ValidatedUploadBatch {
    std::vector<ValidatedLocalFile> entries;      // Flattened manifest entries (files + empty dirs)
    std::vector<ValidatedLocalFile> topLevelRoots; // Top-level user-selected files/folders for shelf display
    uint64_t totalBytes = 0;
};

struct ImageFingerprint {
    uint64_t h1 = 0;
    uint64_t h2 = 0;
    uint64_t size = 0;

    bool valid() const { return size > 0; }
    bool operator==(const ImageFingerprint& o) const {
        return size == o.size && h1 == o.h1 && h2 == o.h2;
    }
};

struct CapturedClipboardImage {
    ValidatedLocalFile file;
    std::vector<uint8_t> pngBytes;
    std::vector<uint8_t> dibBytes;
    ImageFingerprint pngFingerprint;
    ImageFingerprint dibFingerprint;
};

class ClipboardSync {
public:
    /// Writes UTF-8 text into the current desktop's Windows clipboard (CF_UNICODETEXT).
    /// Must only be called when attached to the Default desktop (not Winlogon).
    static bool writeUtf8Text(const std::string& utf8, HWND ownerHwnd = nullptr) {
        const std::wstring wide = utf8ToWide(utf8);
        if (!openClipboardWithRetry(ownerHwnd)) {
            return false;
        }

        struct ClipboardCloser {
            ~ClipboardCloser() { CloseClipboard(); }
        } closer;

        if (!EmptyClipboard()) {
            return false;
        }

        const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!hMem) {
            return false;
        }

        void* ptr = GlobalLock(hMem);
        if (!ptr) {
            GlobalFree(hMem);
            return false;
        }
        std::memcpy(ptr, wide.c_str(), bytes);
        GlobalUnlock(hMem);

        if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
            GlobalFree(hMem);
            return false;
        }
        // System now owns hMem
        return true;
    }

    /// Writes absolute Windows file paths into CF_HDROP (multi-file Explorer clipboard).
    /// Must only be called when attached to the Default desktop (not Winlogon).
    /// If `expectedSeq` is provided and the user has copied newer content in the meantime,
    /// leaves the user's newer clipboard untouched and returns false.
    static bool writeFileList(const std::vector<std::wstring>& paths,
                              std::optional<DWORD> expectedSeq = std::nullopt,
                              HWND ownerHwnd = nullptr) {
        if (paths.empty()) return false;
        if (expectedSeq.has_value() && GetClipboardSequenceNumber() != *expectedSeq) {
            return false;
        }

        if (!openClipboardWithRetry(ownerHwnd)) {
            return false;
        }

        struct ClipboardCloser {
            ~ClipboardCloser() { CloseClipboard(); }
        } closer;

        // Re-check sequence number after acquiring clipboard lock
        if (expectedSeq.has_value() && GetClipboardSequenceNumber() != *expectedSeq) {
            return false;
        }

        // Calculate double-NUL-terminated UTF-16LE buffer size after DROPFILES header
        size_t wcharCount = 1; // Final terminating NUL
        for (const auto& p : paths) {
            wcharCount += p.size() + 1;
        }
        const size_t totalBytes = sizeof(DROPFILES) + wcharCount * sizeof(wchar_t);

        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, totalBytes);
        if (!hMem) {
            return false;
        }

        auto* base = static_cast<uint8_t*>(GlobalLock(hMem));
        if (!base) {
            GlobalFree(hMem);
            return false;
        }

        auto* df = reinterpret_cast<DROPFILES*>(base);
        df->pFiles = sizeof(DROPFILES);
        df->pt.x = 0;
        df->pt.y = 0;
        df->fNC = FALSE;
        df->fWide = TRUE;

        auto* cursor = reinterpret_cast<wchar_t*>(base + sizeof(DROPFILES));
        for (const auto& p : paths) {
            std::memcpy(cursor, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
            cursor += p.size() + 1;
        }
        *cursor = L'\0'; // Double-NUL terminator

        GlobalUnlock(hMem);

        if (!EmptyClipboard()) {
            GlobalFree(hMem);
            return false;
        }

        if (!SetClipboardData(CF_HDROP, hMem)) {
            GlobalFree(hMem);
            return false;
        }
        // System now owns hMem
        return true;
    }

    static bool hasFileList() {
        return IsClipboardFormatAvailable(CF_HDROP) != FALSE;
    }

    static bool isAllowedCloudReparseTag(DWORD tag) {
        // Allow Windows Cloud Files Filter tags (OneDrive, iCloud, Dropbox, Google Drive)
        // while strictly rejecting symlinks (0xA000000C), mount points/junctions (0xA0000003), etc.
        return ((tag & 0xFFFF0FFFu) == 0x9000001Au) || (tag == 0x80000021u);
    }

    static bool queryReparseTag(const std::wstring& path, DWORD& outTag) {
        outTag = 0;
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW(path.c_str(), &fd);
        if (hFind == INVALID_HANDLE_VALUE) return false;
        FindClose(hFind);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            outTag = fd.dwReserved0;
        }
        return true;
    }

    /// Opens a regular local file or a verified Cloud Filter file for reading without ever following symlinks/junctions.
    /// If `forStreaming` is false (metadata check only), keeps the handle lightweight without forcing cloud hydration.
    static HANDLE openSafeReadableFile(const std::wstring& path,
                                       bool forStreaming,
                                       uint64_t& outSize,
                                       std::string* outReason = nullptr) {
        outSize = 0;
        DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | (forStreaming ? FILE_FLAG_SEQUENTIAL_SCAN : 0);
        HANDLE h = CreateFileW(
            path.c_str(),
            forStreaming ? GENERIC_READ : FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            flags,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (outReason) *outReason = "open_failed(err=" + std::to_string(GetLastError()) + ")";
            return INVALID_HANDLE_VALUE;
        }

        BY_HANDLE_FILE_INFORMATION info{};
        FILE_ATTRIBUTE_TAG_INFO tagInfo{};
        const bool gotInfo = GetFileInformationByHandle(h, &info) != FALSE;
        const bool gotTag = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tagInfo, sizeof(tagInfo)) != FALSE;
        if (!gotInfo || !gotTag) {
            const DWORD err = GetLastError();
            CloseHandle(h);
            if (outReason) *outReason = "stat_failed(err=" + std::to_string(err) + ")";
            return INVALID_HANDLE_VALUE;
        }
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_DEVICE) != 0) {
            CloseHandle(h);
            if (outReason) *outReason = "not_regular_file";
            return INVALID_HANDLE_VALUE;
        }

        const bool isReparse = (tagInfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (isReparse) {
            if (!isAllowedCloudReparseTag(tagInfo.ReparseTag)) {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "blocked_reparse(tag=0x%08lX)",
                              static_cast<unsigned long>(tagInfo.ReparseTag));
                CloseHandle(h);
                if (outReason) *outReason = buf;
                return INVALID_HANDLE_VALUE;
            }
            if (forStreaming) {
                // Re-open without FILE_FLAG_OPEN_REPARSE_POINT so Windows Cloud Filter serves file bytes cleanly
                CloseHandle(h);
                h = CreateFileW(
                    path.c_str(),
                    GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr,
                    OPEN_EXISTING,
                    FILE_FLAG_SEQUENTIAL_SCAN,
                    nullptr);
                if (h == INVALID_HANDLE_VALUE) {
                    if (outReason) *outReason = "cloud_reopen_failed(err=" + std::to_string(GetLastError()) + ")";
                    return INVALID_HANDLE_VALUE;
                }
                BY_HANDLE_FILE_INFORMATION info2{};
                FILE_ATTRIBUTE_TAG_INFO tagInfo2{};
                if (!GetFileInformationByHandle(h, &info2) ||
                    !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tagInfo2, sizeof(tagInfo2)) ||
                    (info2.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0 ||
                    ((tagInfo2.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                     !isAllowedCloudReparseTag(tagInfo2.ReparseTag))) {
                    CloseHandle(h);
                    if (outReason) *outReason = "cloud_reverify_failed";
                    return INVALID_HANDLE_VALUE;
                }
                info = info2;
            }
        }

        outSize = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | static_cast<uint64_t>(info.nFileSizeLow);
        return h;
    }

    static bool hasImage() {
        static const UINT pngFmt = RegisterClipboardFormatW(L"PNG");
        return (pngFmt != 0 && IsClipboardFormatAvailable(pngFmt) != FALSE) ||
               IsClipboardFormatAvailable(CF_DIB) != FALSE ||
               IsClipboardFormatAvailable(CF_DIBV5) != FALSE ||
               IsClipboardFormatAvailable(CF_BITMAP) != FALSE;
    }

    static ImageFingerprint computeFingerprint(const std::vector<uint8_t>& data) {
        if (data.empty()) return {};
        uint64_t h1 = 14695981039346656037ULL;
        uint64_t h2 = 1099511628211ULL ^ 0x9E3779B97F4A7C15ULL;
        for (uint8_t b : data) {
            h1 ^= b;
            h1 *= 1099511628211ULL;
            h2 ^= b;
            h2 *= 1099511628211ULL;
        }
        return ImageFingerprint{ h1, h2, static_cast<uint64_t>(data.size()) };
    }

    /// Captures a clipboard image ("PNG" / CF_DIB / CF_BITMAP) to a PNG file under `<stateDir>/ClipboardImages`
    /// and returns the saved file metadata along with raw PNG and DIB bytes for multi-format clipboard re-write.
    /// If `prevPngFp` or `prevDibFp` matches the captured image bytes, sets `*outIsDuplicate = true` and skips creating a new file.
    static std::optional<CapturedClipboardImage> captureClipboardImage(
        const std::string& stateDir,
        std::string* outFailReason = nullptr,
        const ImageFingerprint* prevPngFp = nullptr,
        const ImageFingerprint* prevDibFp = nullptr,
        bool* outIsDuplicate = nullptr) {
        if (outIsDuplicate) *outIsDuplicate = false;
        if (stateDir.empty()) {
            if (outFailReason) *outFailReason = "empty_state_dir";
            return std::nullopt;
        }

        std::error_code ec;
        const std::filesystem::path imgDir = std::filesystem::path(stateDir) / "ClipboardImages";
        std::filesystem::create_directories(imgDir, ec);
        if (ec) {
            if (outFailReason) *outFailReason = "mkdir_failed";
            return std::nullopt;
        }

        if (!openClipboardWithRetry()) {
            if (outFailReason) *outFailReason = "open_clipboard_failed";
            return std::nullopt;
        }

        static const UINT pngFmt = RegisterClipboardFormatW(L"PNG");
        constexpr SIZE_T kMaxImageBytes = 64u * 1024u * 1024u;
        CapturedClipboardImage result;
        std::unique_ptr<Gdiplus::Bitmap> wrappedBmp;

        // 1. Read raw PNG bytes if present
        if (pngFmt != 0 && IsClipboardFormatAvailable(pngFmt)) {
            HANDLE hPng = GetClipboardData(pngFmt);
            if (hPng) {
                const SIZE_T sz = GlobalSize(hPng);
                if (sz >= 8 && sz <= kMaxImageBytes) {
                    const void* ptr = GlobalLock(hPng);
                    if (ptr) {
                        const auto* bytes = static_cast<const uint8_t*>(ptr);
                        static constexpr uint8_t kPngSig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
                        if (std::memcmp(bytes, kPngSig, sizeof(kPngSig)) == 0) {
                            result.pngBytes.assign(bytes, bytes + sz);
                        }
                        GlobalUnlock(hPng);
                    }
                }
            }
        }

        // 2. Read raw CF_DIB bytes if present so classic Win32 apps keep exact DIB fidelity
        if (IsClipboardFormatAvailable(CF_DIB)) {
            HANDLE hDib = GetClipboardData(CF_DIB);
            if (hDib) {
                const SIZE_T sz = GlobalSize(hDib);
                if (sz >= sizeof(BITMAPINFOHEADER) && sz <= kMaxImageBytes) {
                    const void* ptr = GlobalLock(hDib);
                    if (ptr) {
                        const auto* bytes = static_cast<const uint8_t*>(ptr);
                        result.dibBytes.assign(bytes, bytes + sz);
                        GlobalUnlock(hDib);
                    }
                }
            }
        }

        // 3. Fallback: wrap CF_BITMAP when clipboard did not supply raw PNG bytes
        if (result.pngBytes.empty() && IsClipboardFormatAvailable(CF_BITMAP)) {
            if (ensureGdiplusStarted()) {
                HBITMAP hBmp = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
                if (hBmp) {
                    wrappedBmp.reset(Gdiplus::Bitmap::FromHBITMAP(hBmp, nullptr));
                }
            }
        }

        CloseClipboard();

        result.pngFingerprint = computeFingerprint(result.pngBytes);
        result.dibFingerprint = computeFingerprint(result.dibBytes);
        const bool matchedRawDib = prevDibFp && prevDibFp->valid() &&
                                   result.dibFingerprint.valid() &&
                                   result.dibFingerprint == *prevDibFp;
        const bool matchedRawPng = prevPngFp && prevPngFp->valid() &&
                                   result.pngFingerprint.valid() &&
                                   result.pngFingerprint == *prevPngFp;
        if (matchedRawDib || matchedRawPng) {
            if (outIsDuplicate) *outIsDuplicate = true;
            return result;
        }

        pruneOldTempImages(imgDir, 16);

        SYSTEMTIME st{};
        GetLocalTime(&st);
        char nameBuf[96]{};
        std::snprintf(
            nameBuf, sizeof(nameBuf),
            "Screenshot_%04u%02u%02u_%02u%02u%02u_%03u.png",
            static_cast<unsigned>(st.wYear),
            static_cast<unsigned>(st.wMonth),
            static_cast<unsigned>(st.wDay),
            static_cast<unsigned>(st.wHour),
            static_cast<unsigned>(st.wMinute),
            static_cast<unsigned>(st.wSecond),
            static_cast<unsigned>(st.wMilliseconds));
        const std::string fileNameUtf8(nameBuf);
        const std::filesystem::path outPath = imgDir / utf8ToWide(fileNameUtf8);

        if (!result.pngBytes.empty()) {
            std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) {
                if (outFailReason) *outFailReason = "write_png_failed";
                return std::nullopt;
            }
            ofs.write(reinterpret_cast<const char*>(result.pngBytes.data()),
                      static_cast<std::streamsize>(result.pngBytes.size()));
            ofs.close();
            if (!ofs) {
                std::filesystem::remove(outPath, ec);
                if (outFailReason) *outFailReason = "flush_png_failed";
                return std::nullopt;
            }
        } else if (wrappedBmp && wrappedBmp->GetLastStatus() == Gdiplus::Ok) {
            CLSID pngClsid{};
            if (!getPngEncoderClsid(pngClsid)) {
                if (outFailReason) *outFailReason = "png_encoder_missing";
                return std::nullopt;
            }
            const Gdiplus::Status stSave = wrappedBmp->Save(outPath.wstring().c_str(), &pngClsid, nullptr);
            if (stSave != Gdiplus::Ok) {
                std::filesystem::remove(outPath, ec);
                if (outFailReason) {
                    *outFailReason = "gdiplus_save_failed(status=" + std::to_string(static_cast<int>(stSave)) + ")";
                }
                return std::nullopt;
            }
            std::ifstream ifs(outPath, std::ios::binary | std::ios::ate);
            if (ifs.is_open()) {
                const auto endPos = ifs.tellg();
                if (endPos > 0 && static_cast<uint64_t>(endPos) <= kMaxImageBytes) {
                    result.pngBytes.resize(static_cast<size_t>(endPos));
                    ifs.seekg(0, std::ios::beg);
                    ifs.read(reinterpret_cast<char*>(result.pngBytes.data()),
                             static_cast<std::streamsize>(result.pngBytes.size()));
                    if (!ifs) {
                        result.pngBytes.clear();
                    }
                }
            }
            result.pngFingerprint = computeFingerprint(result.pngBytes);
            if (prevPngFp && prevPngFp->valid() &&
                result.pngFingerprint.valid() &&
                result.pngFingerprint == *prevPngFp) {
                std::filesystem::remove(outPath, ec);
                if (outIsDuplicate) *outIsDuplicate = true;
                return result;
            }
        } else {
            if (outFailReason) *outFailReason = "no_supported_image_format";
            return std::nullopt;
        }

        const uint64_t fileSize = static_cast<uint64_t>(std::filesystem::file_size(outPath, ec));
        if (ec || fileSize == 0 || fileSize > protocol::kMaxFileTransferTotalBytes || result.pngBytes.empty()) {
            std::filesystem::remove(outPath, ec);
            if (outFailReason) *outFailReason = "invalid_png_size";
            return std::nullopt;
        }

        result.file = ValidatedLocalFile{ outPath.wstring(), fileNameUtf8, fileSize, false };
        return result;
    }

    /// Atomically writes CF_HDROP (PNG file) + "PNG" + CF_DIB into Windows clipboard in a single transaction,
    /// allowing screenshots to be pasted as a .png file in Explorer/upload dialogs AND as an image in chat/editor apps.
    /// If `expectedSeq` changed in the meantime, leaves the newer clipboard untouched and returns false.
    static bool writeImageAndFile(const std::wstring& pngPath,
                                  const std::vector<uint8_t>& pngBytes,
                                  const std::vector<uint8_t>& dibBytes,
                                  std::optional<DWORD> expectedSeq = std::nullopt,
                                  HWND ownerHwnd = nullptr) {
        if (pngPath.empty() || pngBytes.empty()) return false;
        if (expectedSeq.has_value() && GetClipboardSequenceNumber() != *expectedSeq) {
            return false;
        }

        if (!openClipboardWithRetry(ownerHwnd)) {
            return false;
        }

        struct ClipboardCloser {
            ~ClipboardCloser() { CloseClipboard(); }
        } closer;

        if (expectedSeq.has_value() && GetClipboardSequenceNumber() != *expectedSeq) {
            return false;
        }

        auto allocGlobalCopy = [](const void* src, size_t byteSize) -> HGLOBAL {
            HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, byteSize);
            if (!hMem) return nullptr;
            void* dst = GlobalLock(hMem);
            if (!dst) {
                GlobalFree(hMem);
                return nullptr;
            }
            std::memcpy(dst, src, byteSize);
            GlobalUnlock(hMem);
            return hMem;
        };

        // 1. Prepare CF_HDROP (double-NUL-terminated UTF-16LE path after DROPFILES header)
        const size_t wcharCount = pngPath.size() + 2; // string + NUL + final NUL
        const size_t dropBytes = sizeof(DROPFILES) + wcharCount * sizeof(wchar_t);
        HGLOBAL hDropMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, dropBytes);
        if (!hDropMem) return false;
        auto* dropBase = static_cast<uint8_t*>(GlobalLock(hDropMem));
        if (!dropBase) {
            GlobalFree(hDropMem);
            return false;
        }
        auto* df = reinterpret_cast<DROPFILES*>(dropBase);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        auto* cursor = reinterpret_cast<wchar_t*>(dropBase + sizeof(DROPFILES));
        std::memcpy(cursor, pngPath.c_str(), (pngPath.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(hDropMem);

        // 2. Prepare registered "PNG" format bytes
        static const UINT pngFmt = RegisterClipboardFormatW(L"PNG");
        HGLOBAL hPngMem = (pngFmt != 0) ? allocGlobalCopy(pngBytes.data(), pngBytes.size()) : nullptr;

        // 3. Prepare CF_DIB bytes (or fallback HBITMAP if original clipboard had no CF_DIB)
        HGLOBAL hDibMem = (!dibBytes.empty()) ? allocGlobalCopy(dibBytes.data(), dibBytes.size()) : nullptr;
        HBITMAP hFallbackBmp = nullptr;
        if (!hDibMem && ensureGdiplusStarted()) {
            std::unique_ptr<Gdiplus::Bitmap> loaded(Gdiplus::Bitmap::FromFile(pngPath.c_str()));
            if (loaded && loaded->GetLastStatus() == Gdiplus::Ok) {
                loaded->GetHBITMAP(Gdiplus::Color::White, &hFallbackBmp);
            }
        }

        if (!EmptyClipboard()) {
            GlobalFree(hDropMem);
            if (hPngMem) GlobalFree(hPngMem);
            if (hDibMem) GlobalFree(hDibMem);
            if (hFallbackBmp) DeleteObject(hFallbackBmp);
            return false;
        }

        bool dropOk = false;
        if (SetClipboardData(CF_HDROP, hDropMem)) {
            dropOk = true; // System now owns hDropMem
        } else {
            GlobalFree(hDropMem);
        }

        bool pngOk = false;
        if (hPngMem) {
            if (SetClipboardData(pngFmt, hPngMem)) {
                pngOk = true; // System now owns hPngMem
            } else {
                GlobalFree(hPngMem);
            }
        }

        bool dibOk = false;
        if (hDibMem) {
            if (SetClipboardData(CF_DIB, hDibMem)) {
                dibOk = true; // System now owns hDibMem
            } else {
                GlobalFree(hDibMem);
            }
        } else if (hFallbackBmp) {
            if (SetClipboardData(CF_BITMAP, hFallbackBmp)) {
                dibOk = true; // System now owns hFallbackBmp
            } else {
                DeleteObject(hFallbackBmp);
            }
        }

        return dropOk && (pngOk || dibOk);
    }

    /// Extracts file paths from an HDROP handle (usable for both CF_HDROP clipboard & OLE IDropTarget).
    static std::vector<std::wstring> extractPathsFromHDrop(HDROP hDrop) {
        std::vector<std::wstring> out;
        if (!hDrop) return out;
        UINT count = DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0);
        if (count == 0) return out;
        // Read up to limit + 1 so callers can detect oversized batches and reject cleanly
        const UINT cap = static_cast<UINT>(protocol::kMaxFileTransferCount + 1);
        const UINT toRead = (count > cap) ? cap : count;
        out.reserve(toRead);
        for (UINT i = 0; i < toRead; ++i) {
            UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
            if (len == 0 || len > 32767) continue;
            std::wstring path(len, L'\0');
            if (DragQueryFileW(hDrop, i, path.data(), len + 1) > 0) {
                out.push_back(std::move(path));
            }
        }
        return out;
    }

    /// Reads CF_HDROP file paths from the current desktop's Windows clipboard.
    static std::optional<std::vector<std::wstring>> readFileList(DWORD* outSequenceNumber = nullptr) {
        if (outSequenceNumber) {
            *outSequenceNumber = GetClipboardSequenceNumber();
        }
        if (!IsClipboardFormatAvailable(CF_HDROP)) {
            return std::nullopt;
        }
        if (!openClipboardWithRetry()) {
            return std::nullopt;
        }

        struct ClipboardCloser {
            ~ClipboardCloser() { CloseClipboard(); }
        } closer;

        HANDLE hData = GetClipboardData(CF_HDROP);
        if (!hData) {
            return std::nullopt;
        }
        auto* hDrop = static_cast<HDROP>(GlobalLock(hData));
        if (!hDrop) {
            return std::nullopt;
        }
        std::vector<std::wstring> paths = extractPathsFromHDrop(hDrop);
        GlobalUnlock(hData);
        if (paths.empty()) {
            return std::nullopt;
        }
        return paths;
    }

    /// Validates local Windows files AND folders (recursively) for upload:
    /// regular readable files & directories (including empty subdirectories and Cloud Filter files),
    /// strictly rejecting symlinks / junctions / mount points at every level,
    /// <= 1024 entries, <= 2 GiB total, valid unique relative paths.
    static std::optional<ValidatedUploadBatch> validateLocalUploadBatch(
        const std::vector<std::wstring>& paths,
        std::string* outFailReason = nullptr) {
        if (paths.empty()) {
            if (outFailReason) *outFailReason = "empty_paths";
            return std::nullopt;
        }
        if (paths.size() > protocol::kMaxFileTransferCount) {
            if (outFailReason) *outFailReason = "too_many_root_items";
            return std::nullopt;
        }

        ValidatedUploadBatch batch;
        std::set<std::string> seenLowerRelPaths;
        std::set<std::string> seenLowerRoots;

        std::function<bool(const std::wstring&, const std::string&, size_t, uint64_t&)> walkDir;
        walkDir = [&](const std::wstring& dirPath, const std::string& relPrefix, size_t depth, uint64_t& dirBytesOut) -> bool {
            if (depth > protocol::kMaxFolderDepth) {
                if (outFailReason) *outFailReason = "folder_too_deep";
                return false;
            }
            std::wstring pattern = dirPath + L"\\*";
            WIN32_FIND_DATAW fd{};
            HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
            if (hFind == INVALID_HANDLE_VALUE) {
                if (outFailReason) *outFailReason = "find_dir_failed(err=" + std::to_string(GetLastError()) + ")";
                return false;
            }
            bool hadChild = false;
            bool ok = true;
            do {
                if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) {
                    continue;
                }
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DEVICE) != 0) {
                    if (outFailReason) *outFailReason = "device_entry_not_allowed";
                    ok = false;
                    break;
                }
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                    !isAllowedCloudReparseTag(fd.dwReserved0)) {
                    if (outFailReason) {
                        char buf[64]{};
                        std::snprintf(buf, sizeof(buf), "blocked_reparse_child(tag=0x%08lX)",
                                      static_cast<unsigned long>(fd.dwReserved0));
                        *outFailReason = buf;
                    }
                    ok = false;
                    break;
                }
                std::string childName = wideToUtf8(fd.cFileName);
                if (!protocol::isValidTransferBasename(childName)) {
                    if (outFailReason) *outFailReason = "invalid_child_basename";
                    ok = false;
                    break;
                }
                std::string childRel = relPrefix + "/" + childName;
                if (!protocol::isValidTransferRelativePath(childRel)) {
                    if (outFailReason) *outFailReason = "invalid_child_relpath";
                    ok = false;
                    break;
                }
                std::wstring childFull = dirPath + L"\\" + fd.cFileName;
                hadChild = true;

                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    uint64_t subBytes = 0;
                    if (!walkDir(childFull, childRel, depth + 1, subBytes)) {
                        ok = false;
                        break;
                    }
                    dirBytesOut += subBytes;
                } else {
                    if (batch.entries.size() >= protocol::kMaxFileTransferCount) {
                        if (outFailReason) *outFailReason = "too_many_entries";
                        ok = false;
                        break;
                    }
                    uint64_t fileSize = 0;
                    HANDLE hFile = openSafeReadableFile(childFull, false, fileSize, outFailReason);
                    if (hFile == INVALID_HANDLE_VALUE) {
                        ok = false;
                        break;
                    }
                    CloseHandle(hFile);
                    if (fileSize > protocol::kMaxFileTransferTotalBytes ||
                        batch.totalBytes > protocol::kMaxFileTransferTotalBytes - fileSize) {
                        if (outFailReason) *outFailReason = "batch_exceeds_size_limit";
                        ok = false;
                        break;
                    }
                    if (!seenLowerRelPaths.insert(protocol::toAsciiLower(childRel)).second) {
                        if (outFailReason) *outFailReason = "duplicate_child_relpath";
                        ok = false;
                        break;
                    }
                    batch.totalBytes += fileSize;
                    dirBytesOut += fileSize;
                    batch.entries.push_back(ValidatedLocalFile{ childFull, std::move(childRel), fileSize, false });
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);

            if (!ok) return false;
            if (!hadChild) {
                // Preserve empty directory explicitly in manifest
                if (batch.entries.size() >= protocol::kMaxFileTransferCount) {
                    if (outFailReason) *outFailReason = "too_many_entries";
                    return false;
                }
                if (!seenLowerRelPaths.insert(protocol::toAsciiLower(relPrefix)).second) {
                    if (outFailReason) *outFailReason = "duplicate_empty_dir";
                    return false;
                }
                batch.entries.push_back(ValidatedLocalFile{ dirPath, relPrefix, 0, true });
            }
            return true;
        };

        for (const auto& rawPath : paths) {
            if (rawPath.empty()) {
                if (outFailReason) *outFailReason = "empty_path_entry";
                return std::nullopt;
            }
            // Trim trailing slash if any
            std::wstring path = rawPath;
            while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) {
                path.pop_back();
            }

            DWORD attrs = GetFileAttributesW(path.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                if (outFailReason) *outFailReason = "get_attrs_failed(err=" + std::to_string(GetLastError()) + ")";
                return std::nullopt;
            }
            if ((attrs & FILE_ATTRIBUTE_DEVICE) != 0) {
                if (outFailReason) *outFailReason = "device_entry_not_allowed";
                return std::nullopt;
            }
            if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                DWORD reparseTag = 0;
                if (!queryReparseTag(path, reparseTag) || !isAllowedCloudReparseTag(reparseTag)) {
                    if (outFailReason) {
                        char buf[64]{};
                        std::snprintf(buf, sizeof(buf), "blocked_reparse_root(tag=0x%08lX)",
                                      static_cast<unsigned long>(reparseTag));
                        *outFailReason = buf;
                    }
                    return std::nullopt;
                }
            }

            std::wstring baseW = std::filesystem::path(path).filename().wstring();
            std::string baseUtf8 = wideToUtf8(baseW);
            if (!protocol::isValidTransferBasename(baseUtf8)) {
                if (outFailReason) *outFailReason = "invalid_root_basename";
                return std::nullopt;
            }
            if (!seenLowerRoots.insert(protocol::toAsciiLower(baseUtf8)).second) {
                if (outFailReason) *outFailReason = "duplicate_root_basename";
                return std::nullopt;
            }

            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                uint64_t folderBytes = 0;
                if (!walkDir(path, baseUtf8, 1, folderBytes)) {
                    return std::nullopt;
                }
                batch.topLevelRoots.push_back(ValidatedLocalFile{ path, baseUtf8, folderBytes, true });
            } else {
                if (batch.entries.size() >= protocol::kMaxFileTransferCount) {
                    if (outFailReason) *outFailReason = "too_many_entries";
                    return std::nullopt;
                }
                uint64_t fileSize = 0;
                HANDLE hFile = openSafeReadableFile(path, false, fileSize, outFailReason);
                if (hFile == INVALID_HANDLE_VALUE) {
                    return std::nullopt;
                }
                CloseHandle(hFile);
                if (fileSize > protocol::kMaxFileTransferTotalBytes ||
                    batch.totalBytes > protocol::kMaxFileTransferTotalBytes - fileSize) {
                    if (outFailReason) *outFailReason = "batch_exceeds_size_limit";
                    return std::nullopt;
                }
                if (!seenLowerRelPaths.insert(protocol::toAsciiLower(baseUtf8)).second) {
                    if (outFailReason) *outFailReason = "duplicate_root_relpath";
                    return std::nullopt;
                }
                batch.totalBytes += fileSize;
                ValidatedLocalFile item{ path, baseUtf8, fileSize, false };
                batch.entries.push_back(item);
                batch.topLevelRoots.push_back(std::move(item));
            }
        }

        if (batch.entries.empty()) {
            if (outFailReason) *outFailReason = "no_valid_entries";
            return std::nullopt;
        }
        return batch;
    }

    static std::optional<std::vector<ValidatedLocalFile>> validateLocalUploadFiles(
        const std::vector<std::wstring>& paths,
        std::string* outFailReason = nullptr) {
        auto batch = validateLocalUploadBatch(paths, outFailReason);
        if (!batch.has_value()) return std::nullopt;
        return std::move(batch->entries);
    }

    /// Reads UTF-8 text from the current desktop's Windows clipboard if CF_UNICODETEXT is available.
    static std::optional<std::string> readUtf8Text(DWORD* outSequenceNumber = nullptr) {
        if (outSequenceNumber) {
            *outSequenceNumber = GetClipboardSequenceNumber();
        }
        if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            return std::nullopt;
        }
        if (!openClipboardWithRetry()) {
            return std::nullopt;
        }

        struct ClipboardCloser {
            ~ClipboardCloser() { CloseClipboard(); }
        } closer;

        HANDLE hData = GetClipboardData(CF_UNICODETEXT);
        if (!hData) {
            return std::nullopt;
        }
        const auto* raw = static_cast<const wchar_t*>(GlobalLock(hData));
        if (!raw) {
            return std::nullopt;
        }
        // Bound clipboard text to 128 KB to avoid giant network transfers
        constexpr size_t kMaxChars = 65536;
        size_t len = wcsnlen(raw, kMaxChars);
        std::wstring wide(raw, len);
        GlobalUnlock(hData);
        return wideToUtf8(wide);
    }

private:
    static bool ensureGdiplusStarted() {
        struct GdiplusGuard {
            ULONG_PTR token = 0;
            bool ok = false;
            GdiplusGuard() {
                Gdiplus::GdiplusStartupInput input;
                ok = (Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok);
            }
        };
        static GdiplusGuard guard;
        return guard.ok;
    }

    static bool getPngEncoderClsid(CLSID& outClsid) {
        UINT num = 0;
        UINT size = 0;
        Gdiplus::GetImageEncodersSize(&num, &size);
        if (size == 0) return false;
        std::vector<uint8_t> buf(size);
        auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
        if (Gdiplus::GetImageEncoders(num, size, codecs) != Gdiplus::Ok) {
            return false;
        }
        for (UINT i = 0; i < num; ++i) {
            if (codecs[i].MimeType && std::wcscmp(codecs[i].MimeType, L"image/png") == 0) {
                outClsid = codecs[i].Clsid;
                return true;
            }
        }
        return false;
    }

    static void pruneOldTempImages(const std::filesystem::path& imgDir, size_t keepCount) {
        std::error_code ec;
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> items;
        for (const auto& entry : std::filesystem::directory_iterator(imgDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (entry.path().extension() != L".png") continue;
            auto wt = entry.last_write_time(ec);
            if (!ec) {
                items.emplace_back(wt, entry.path());
            }
        }
        if (items.size() <= keepCount) return;
        std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        const size_t toRemove = items.size() - keepCount;
        for (size_t i = 0; i < toRemove; ++i) {
            std::filesystem::remove(items[i].second, ec);
        }
    }

    static bool openClipboardWithRetry(HWND ownerHwnd = nullptr) {
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (OpenClipboard(ownerHwnd)) {
                return true;
            }
            Sleep(10);
        }
        return false;
    }
};

} // namespace dh

#endif // _WIN32
