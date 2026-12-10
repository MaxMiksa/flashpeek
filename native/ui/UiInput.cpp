#include "UiInput.h"
#include <algorithm>
#include <cstring>
#include <shellapi.h>

namespace fp::ui {
namespace {
struct ClipboardClose { ~ClipboardClose() { CloseClipboard(); } };
struct GlobalUnlocker { HGLOBAL handle; ~GlobalUnlocker() { GlobalUnlock(handle); } };

bool copyDib(HGLOBAL memory, std::vector<uint8_t>& result) {
    constexpr size_t byteLimit = 64 * 1024 * 1024;
    const size_t length = GlobalSize(memory);
    if (length < sizeof(BITMAPINFOHEADER) || length > byteLimit) return false;
    const auto* bytes = static_cast<const uint8_t*>(GlobalLock(memory));
    if (!bytes) return false;
    const GlobalUnlocker unlock{memory};
    BITMAPINFOHEADER header{};
    std::memcpy(&header, bytes, sizeof(header));
    if (header.biSize != sizeof(BITMAPINFOHEADER) && header.biSize != sizeof(BITMAPV4HEADER) &&
        header.biSize != sizeof(BITMAPV5HEADER) && header.biSize != 52 && header.biSize != 56) return false;
    if (header.biSize > length || header.biWidth <= 0 || !header.biHeight || header.biHeight == LONG_MIN ||
        header.biPlanes != 1 || (header.biCompression != BI_RGB && header.biCompression != BI_BITFIELDS)) return false;
    const auto bits = header.biBitCount;
    if (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32) return false;
    if (header.biCompression == BI_BITFIELDS && bits != 16 && bits != 32) return false;
    if (header.biSize == sizeof(BITMAPV5HEADER)) {
        BITMAPV5HEADER v5{};
        std::memcpy(&v5, bytes, sizeof(v5));
        // Do not accept linked or embedded color profiles from the clipboard.
        if (v5.bV5CSType == PROFILE_LINKED || v5.bV5CSType == PROFILE_EMBEDDED ||
            v5.bV5ProfileData || v5.bV5ProfileSize) return false;
    }
    const auto width = static_cast<size_t>(header.biWidth);
    const auto height = static_cast<size_t>(header.biHeight < 0 ? -header.biHeight : header.biHeight);
    if (width > 12000 || height > 12000 || width * height > 50000000) return false;
    const size_t pitch = ((width * bits + 31) / 32) * 4;
    const size_t pixels = pitch * height;
    const size_t colors = header.biClrUsed ? header.biClrUsed : bits <= 8 ? size_t{1} << bits : 0;
    if (colors > 256 || (bits <= 8 && colors > (size_t{1} << bits))) return false;
    const size_t masks = header.biCompression == BI_BITFIELDS && header.biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0;
    const size_t offset = header.biSize + masks + colors * sizeof(RGBQUAD);
    if (offset > length || pixels > length - offset) return false;
    BITMAPFILEHEADER file{};
    file.bfType = 0x4d42;
    file.bfSize = static_cast<DWORD>(sizeof(file) + offset + pixels);
    file.bfOffBits = static_cast<DWORD>(sizeof(file) + offset);
    result.resize(file.bfSize);
    std::memcpy(result.data(), &file, sizeof(file));
    std::memcpy(result.data() + sizeof(file), bytes, offset + pixels);
    return true;
}

bool unsafe(DWORD a) noexcept {
    return (a & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE |
                 FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_DIRECTORY)) != 0;
}
} // namespace

bool copyBgraDib(HWND owner, const void* pixels, UINT width, UINT height) noexcept {
    return copyBgraDib(owner, pixels, width, height, false, 0);
}

bool copyBgraDib(HWND owner, const void* pixels, UINT width, UINT height,
                 bool premultiplied, unsigned clockwiseTurns) noexcept {
    constexpr size_t maxBytes = 64 * 1024 * 1024;
    if (!owner || !pixels || !width || !height || width > 12000 || height > 12000 ||
        uint64_t{width} * height > (maxBytes - sizeof(BITMAPV5HEADER)) / 4) return false;
    const size_t bytes = size_t{width} * height * 4;
    const unsigned turn = clockwiseTurns & 3u;
    const UINT outWidth = (turn & 1u) ? height : width, outHeight = (turn & 1u) ? width : height;
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + bytes);
    if (!memory) return false;
    auto* storage = static_cast<uint8_t*>(GlobalLock(memory));
    if (!storage) { GlobalFree(memory); return false; }
    {
        const GlobalUnlocker unlock{memory};
        BITMAPV5HEADER header{};
        header.bV5Size = sizeof(header);
        header.bV5Width = static_cast<LONG>(outWidth);
        header.bV5Height = -static_cast<LONG>(outHeight);
        header.bV5Planes = 1;
        header.bV5BitCount = 32;
        header.bV5Compression = BI_BITFIELDS;
        header.bV5SizeImage = static_cast<DWORD>(bytes);
        header.bV5RedMask = 0x00ff0000u;
        header.bV5GreenMask = 0x0000ff00u;
        header.bV5BlueMask = 0x000000ffu;
        header.bV5AlphaMask = 0xff000000u;
        header.bV5CSType = LCS_sRGB;
        header.bV5Intent = LCS_GM_IMAGES;
        std::memcpy(storage, &header, sizeof(header));
        const auto* src = static_cast<const uint8_t*>(pixels);
        auto* dst = storage + sizeof(header);
        if (!turn && !premultiplied) std::memcpy(dst, src, bytes);
        else for (UINT y = 0; y < outHeight; ++y) for (UINT x = 0; x < outWidth; ++x, dst += 4) {
            const UINT sx = turn == 1 ? y : turn == 2 ? width - 1 - x : turn == 3 ? width - 1 - y : x;
            const UINT sy = turn == 1 ? height - 1 - x : turn == 2 ? height - 1 - y : turn == 3 ? x : y;
            const auto* in = src + (size_t{sy} * width + sx) * 4;
            const unsigned alpha = in[3];
            if (!premultiplied || alpha == 255) std::memcpy(dst, in, 4);
            else {
                for (unsigned channel = 0; channel < 3; ++channel)
                    dst[channel] = static_cast<uint8_t>(alpha ?
                        std::min(255u, (in[channel] * 255u + alpha / 2) / alpha) : 0u);
                dst[3] = in[3];
            }
        }
    }
    if (OpenClipboard(owner)) {
        const ClipboardClose close;
        if (EmptyClipboard() && SetClipboardData(CF_DIBV5, memory)) return true; // System owns it now.
    }
    GlobalFree(memory);
    return false;
}

ClipboardCapture captureClipboard(HWND owner) {
    ClipboardCapture data;
    for (unsigned tries = 0; !OpenClipboard(owner); ++tries) {
        if (tries == 3) { data.busy = true; return data; }
        Sleep(15);
    }
    const ClipboardClose close;
    if (const auto memory = GetClipboardData(CF_HDROP)) {
        const auto drop = static_cast<HDROP>(memory);
        const UINT units = DragQueryFileW(drop, 0, nullptr, 0);
        if (units && units < 32767) {
            data.path.resize(static_cast<size_t>(units) + 1);
            if (DragQueryFileW(drop, 0, data.path.data(), units + 1) == units) {
                data.path.resize(units);
                return data;
            }
            data.path.clear();
        }
    }
    for (const auto format : {CF_DIBV5, CF_DIB})
        if (const auto memory = GetClipboardData(format); memory && copyDib(memory, data.bmp)) return data;
    const auto memory = GetClipboardData(CF_UNICODETEXT);
    constexpr size_t cap = 81920; // Same UTF-16 footprint as native text previews.
    const size_t units = memory ? GlobalSize(memory) / sizeof(wchar_t) : 0;
    const auto* wide = units ? static_cast<const wchar_t*>(GlobalLock(memory)) : nullptr;
    if (!wide) return data;
    const GlobalUnlocker unlock{memory};
    const auto end = std::find(wide, wide + std::min(units, cap + 1), L'\0');
    const auto available = static_cast<size_t>(end - wide);
    const auto length = std::min(cap, available);
    data.truncated = available > cap || (end == wide + units && units > cap);
    data.text.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        const auto ch = wide[i];
        if (ch == L'\r') {
            if (i + 1 < length && wide[i + 1] == L'\n') ++i;
            data.text += L'\n';
        } else if (ch >= 0xd800 && ch <= 0xdbff) {
            if (i + 1 < length && wide[i + 1] >= 0xdc00 && wide[i + 1] <= 0xdfff) {
                data.text += ch;
                data.text += wide[++i];
            } else data.text += L'\ufffd';
        } else if ((ch >= 0xdc00 && ch <= 0xdfff) || (ch < L' ' && ch != L'\n' && ch != L'\t'))
            data.text += L'\ufffd';
        else data.text += ch;
    }
    return data;
}

FileIdentity probeSource(std::wstring_view path) {
    if (path.empty()) return {};
    const std::wstring full = path.starts_with(L"\\\\?\\") ? std::wstring(path) : L"\\\\?\\" + std::wstring(path);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(full.c_str(), GetFileExInfoStandard, &data) || unsafe(data.dwFileAttributes)) return {};
    const auto handle = CreateFileW(full.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    const std::unique_ptr<void, LocalInput::Close> pin(handle);
    BY_HANDLE_FILE_INFORMATION info{};
    wchar_t volume[8]{};
    if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info) ||
        unsafe(info.dwFileAttributes) ||
        !GetFinalPathNameByHandleW(handle, volume, ARRAYSIZE(volume), VOLUME_NAME_GUID)) return {};
    const auto pair = [](DWORD hi, DWORD lo) { return uint64_t{hi} << 32 | lo; };
    return {pair(info.nFileSizeHigh, info.nFileSizeLow),
        pair(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime), info.dwVolumeSerialNumber,
        pair(info.nFileIndexHigh, info.nFileIndexLow), true};
}
} // namespace fp::ui
