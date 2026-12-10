#include "SourceWatcher.h"
#include "Updater.h"
#include "../worker/WorkerClient.h"

#include <objidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct TempDir {
    fs::path path;
    TempDir() {
        GUID id{};
        wchar_t label[40]{};
        require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, label, ARRAYSIZE(label)), "fixture ID");
        path = fs::temp_directory_path() / (std::wstring(L"FlashPeek Phase4 ") + label);
        require(fs::create_directory(path), "create fixture directory");
    }
    ~TempDir() {
        std::error_code ignored;
        for (fs::directory_iterator it(path, ignored), end; it != end; it.increment(ignored)) {
            if (ignored) break;
            fs::remove(it->path(), ignored);
        }
        fs::remove(path, ignored);
    }
};

void write(const fs::path& path, std::string_view text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    require(static_cast<bool>(file), "write fixture");
}

fp::FileIdentity identity(const fs::path& path) {
    const auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
        FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(file != INVALID_HANDLE_VALUE, "open fixture identity");
    BY_HANDLE_FILE_INFORMATION info{};
    const auto ok = GetFileInformationByHandle(file, &info);
    CloseHandle(file);
    require(ok != FALSE, "read fixture identity");
    return {(uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow,
        (uint64_t{info.ftLastWriteTime.dwHighDateTime} << 32) | info.ftLastWriteTime.dwLowDateTime,
        info.dwVolumeSerialNumber, (uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow, true};
}

void watcher(const fs::path& dir) {
    const auto path = dir / L"watched source.txt";
    write(path, "initial");
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<bool> availability;
    fp::SourceWatcher watcher;
    const auto record = [&](bool available) {
        {
            std::lock_guard lock(mutex);
            availability.push_back(available);
        }
        changed.notify_all();
    };
    const auto expect = [&](size_t count, bool available) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, 4s, [&] { return availability.size() >= count; }) &&
            availability.size() == count && availability.back() == available;
    };
    const auto quiet = [&](size_t count) {
        std::unique_lock lock(mutex);
        return !changed.wait_for(lock, 600ms, [&] { return availability.size() != count; });
    };
    require(watcher.start(path.native(), identity(path), record), "start local source watch");
    write(dir / L"unrelated.txt", "not the source");
    require(quiet(0), "ignore changes to a different file");
    write(path, "external edit");
    write(path, "external edit in the same burst");
    require(expect(1, true), "external write is detected and debounced");
    const auto replacement = dir / L"atomic self-save.txt";
    write(replacement, "saved by FlashPeek");
    const auto saved = identity(replacement);
    require(MoveFileExW(replacement.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE, "atomic fixture save");
    watcher.markSelfSave(saved);
    require(quiet(1), "marked atomic self-save is ignored");
    require(fs::remove(path) && expect(2, false), "deletion is reported as unavailable");
    write(path, "re-created");
    require(expect(3, true), "recreated file is available");
    watcher.stop();
    watcher.stop();
    write(path, "after stop");
    require(quiet(3), "no callback after stop");
}

void updater() {
    using fp::UpdateStatus;
    using fp::isNewerSemVer;
    require(isNewerSemVer(L"0.2.9", L"0.2.8") && !isNewerSemVer(L"0.2.8-rc1", L"0.2.8") &&
        isNewerSemVer(L"0.2.8", L"0.2.8-rc1") && isNewerSemVer(L"1.0.0-rc.10", L"1.0.0-rc.2") &&
        isNewerSemVer(L"1.0.0-rc.beta", L"1.0.0-rc.10") && isNewerSemVer(L"1.0.0-alpha.1", L"1.0.0-alpha") &&
        !isNewerSemVer(L"1.0.0+build.2", L"1.0.0+build.1") && !isNewerSemVer(L"01.0.0", L"0.1.0") &&
        !isNewerSemVer(L"1.0.0-01", L"0.1.0") && !isNewerSemVer(L"2.0.0.", L"1.0.0") &&
        !isNewerSemVer(L"2.0.0+.", L"1.0.0"), "SemVer 2.0 precedence and syntax");
    const std::string json = R"({"version":"0.2.9","installerUrl":"https://example.com/FlashPeek-Setup.exe",
        "sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","notes":"New\nrelease \u2713"})";
    const auto update = fp::parseUpdateManifest(json, L"0.2.8");
    require(update.status == UpdateStatus::Available && update.version == L"0.2.9" && update.sha256.size() == 64 &&
        update.notes == L"New\nrelease \u2713" && update.installerUrl.ends_with(L"/FlashPeek-Setup.exe"),
        "published manifest parses and preserves metadata");
    require(fp::parseUpdateManifest("\xef\xbb\xbf" + json, L"0.2.9").status == UpdateStatus::UpToDate,
        "same version is up-to-date; optional UTF-8 BOM");
    require(fp::parseUpdateManifest(json, L"current").status == UpdateStatus::InvalidVersion &&
        fp::parseUpdateManifest(std::string(65537, ' '), L"0.2.8").status == UpdateStatus::TooLarge &&
        fp::parseUpdateManifest(json + "[]", L"0.2.8").status == UpdateStatus::InvalidManifest &&
        fp::parseUpdateManifest(R"({"version":"0.2.9","version":"1.0.0"})", L"0.2.8").status ==
            UpdateStatus::InvalidManifest, "invalid, oversized or ambiguous manifests are rejected");
    auto insecure = json;
    insecure.replace(insecure.find("https:"), 6, "http:");
    require(fp::parseUpdateManifest(insecure, L"0.2.8").status == UpdateStatus::InvalidManifest,
        "HTTP installer URL is rejected");
    require(fp::checkForUpdate(L"http://example.com/flashpeek-update.json", L"0.2.8").status == UpdateStatus::InvalidUrl &&
        fp::checkForUpdate(L"https://user@example.com/flashpeek-update.json", L"0.2.8").status == UpdateStatus::InvalidUrl &&
        fp::checkForUpdate(L"https://example.com\\redirect/flashpeek-update.json", L"0.2.8").status ==
            UpdateStatus::InvalidUrl, "invalid feed URLs rejected before network access");
}

struct Com {
    Com() { require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "initialize COM for JPEG fixture"); }
    ~Com() { CoUninitialize(); }
};

std::vector<BYTE> encodeJpeg() {
    const Com apartment;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IStream> stream;
    require(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
        SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)),
        "initialize fixture JPEG encoder");
    constexpr UINT width = 1200, height = 900, stride = width * 3;
    WICPixelFormatGUID bgr = GUID_WICPixelFormat24bppBGR;
    require(SUCCEEDED(frame->SetSize(width, height)) && SUCCEEDED(frame->SetPixelFormat(&bgr)) &&
        bgr == GUID_WICPixelFormat24bppBGR, "configure fixture JPEG");
    std::vector<BYTE> pixels(size_t{stride} * height);
    for (UINT y = 0; y < height; ++y) {
        for (UINT x = 0; x < width; ++x) {
            auto* pixel = pixels.data() + size_t{y} * stride + x * 3;
            pixel[0] = x < width / 2 ? 20 : 210;
            pixel[1] = 40;
            pixel[2] = x < width / 2 ? 210 : 20;
        }
    }
    require(SUCCEEDED(frame->WritePixels(height, stride, static_cast<UINT>(pixels.size()), pixels.data())) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()), "encode fixture JPEG");
    STATSTG stats{};
    require(SUCCEEDED(stream->Stat(&stats, STATFLAG_NONAME)) && stats.cbSize.QuadPart < (1u << 20) &&
        SUCCEEDED(stream->Seek({}, STREAM_SEEK_SET, nullptr)), "size fixture JPEG");
    std::vector<BYTE> jpeg(static_cast<size_t>(stats.cbSize.QuadPart));
    ULONG read = 0;
    require(SUCCEEDED(stream->Read(jpeg.data(), static_cast<ULONG>(jpeg.size()), &read)) && read == jpeg.size(),
        "read encoded fixture JPEG");
    return jpeg;
}

void tiffJpeg(const fs::path& path, const std::vector<BYTE>& jpeg, bool complete) {
    // Place the JPEG beyond reach of both fallback scan windows. Success must
    // come from the real TIFF SubIFD and its JPEG offset/length tags.
    const uint32_t jpegOffset = complete ? 27u << 20 : 80u, length = static_cast<uint32_t>(jpeg.size());
    std::vector<char> bytes(80);
    const auto put = [&](size_t at, uint32_t value, size_t count) {
        for (size_t i = 0; i < count; ++i) bytes[at + i] = static_cast<char>(value >> (i * 8));
    };
    bytes[0] = bytes[1] = 'I';
    put(2, 42, 2);
    put(4, 8, 4);
    put(8, 1, 2);
    put(10, 330, 2);
    put(12, 4, 2);
    put(14, 1, 4);
    put(18, 32, 4);
    put(32, 2, 2);
    put(34, 513, 2);
    put(36, 4, 2);
    put(38, 1, 4);
    put(42, jpegOffset, 4);
    put(46, 514, 2);
    put(48, 4, 2);
    put(50, 1, 4);
    put(54, complete ? length : length - 2, 4);
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.seekp(jpegOffset);
    file.write(reinterpret_cast<const char*>(jpeg.data()), complete ? length : length - 2);
    if (complete) { file.seekp(42u << 20); file.put('\0'); }
    file.close();
    require(static_cast<bool>(file), "write TIFF/embedded JPEG fixture");
}

const fp::SharedBitmapHeader& checkFrame(const fp::WorkerResult& reply, const char* mode) {
    if (!reply) std::cerr << mode << " worker status " << static_cast<int>(reply.status) << ", native error 0x" <<
        std::hex << reply.nativeError << std::dec << '\n';
    require(static_cast<bool>(reply), "restricted worker returns a shared frame");
    const auto& h = reply.frame.header();
    const auto pixels = reply.frame.pixels();
    require(h.stride == h.width * 4 && pixels.size() == h.dataBytes && h.dataBytes == h.stride * h.height &&
        h.pageIndex == 0 && h.pageCount == 0, "shared BGRA layout");
    for (size_t i = 3; i < pixels.size(); i += 4) require(pixels[i] == 255, "opaque BGRA alpha");
    return h;
}

void rawWorker(const fs::path& dir) {
    const auto good = dir / L"camera preview.dng", incomplete = dir / L"incomplete camera.dng";
    const auto jpeg = encodeJpeg();
    tiffJpeg(good, jpeg, true);
    tiffJpeg(incomplete, jpeg, false);
    const auto result = fp::WorkerClient::requestRawPreview(good.native(), 320, 200);
    const auto& h = checkFrame(result, "RAW");
    require(h.width == 266 && h.height == 200 && h.reserved == 0, "bounded RAW preview keeps its aspect ratio");
    const auto pixels = result.frame.pixels();
    const auto left = size_t{h.height / 2} * h.stride + 32 * 4;
    const auto right = left + 200 * 4;
    require(pixels[left + 2] > 170 && pixels[left] < 60 && pixels[right] > 170 && pixels[right + 2] < 60,
        "real jpeg colours reach the mapping in BGRA order");
    require(fp::WorkerClient::requestRawPreview(incomplete.native(), 320, 200).status ==
        fp::WorkerStatus::DecodeFailed, "JPEG without EOI is rejected");
}

void fontWorker() {
    wchar_t windows[MAX_PATH]{};
    const auto len = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    require(len && len < ARRAYSIZE(windows), "Windows font directory");
    const auto fonts = fs::path(windows) / L"Fonts";
    const auto font = fonts / L"segoeui.ttf";
    const auto result = fp::WorkerClient::requestFontSpecimen(font.native(), 540, 300);
    const auto& h = checkFrame(result, "Font");
    require(h.width == 540 && h.height == 240 && h.reserved == 0, "Segoe UI is a Latin specimen without CJK");
    const auto pixels = result.frame.pixels();
    const auto ink = [](const fp::WorkerFrame& frame, unsigned top, unsigned bottom) {
        const auto& header = frame.header();
        const auto data = frame.pixels();
        unsigned dark = 0;
        for (unsigned y = top; y < bottom; ++y)
            for (unsigned x = 0; x < header.width; ++x)
                if (data[size_t{y} * header.stride + x * 4] < 200) ++dark;
        return dark;
    };
    require(pixels[0] == 255 && ink(result.frame, 10, 64) > 30 && ink(result.frame, 65, 110) > 50 &&
        ink(result.frame, 112, 155) > 30 && ink(result.frame, 160, 240) == 0,
        "font name, pangram and numbers are drawn, without unsupported CJK text");
    const auto cjkFont = fonts / L"simhei.ttf"; // Optional Windows supplemental fonts.
    if (fs::is_regular_file(cjkFont)) {
        const auto cjkFrame = fp::WorkerClient::requestFontSpecimen(cjkFont.native(), 540, 300);
        const auto& cjkHeader = checkFrame(cjkFrame, "CJK font");
        require(cjkHeader.width == 540 && cjkHeader.height == 240 &&
            (cjkHeader.reserved & fp::worker_protocol::fontHasCjk) && ink(cjkFrame.frame, 160, 240) > 100,
            "a supported CJK specimen draws the extra row and sets the header flag");
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        // Optional live smoke check; the default suite never depends on the network.
        if (argc == 3 && std::wstring_view(argv[1]) == L"--check-feed") {
            const auto reply = fp::checkForUpdate(argv[2], L"0.0.0");
            if (reply.status != fp::UpdateStatus::Available) {
                std::cerr << "Live update feed status: " << static_cast<int>(reply.status) << '\n';
                return 1;
            }
            std::wcout << L"Live HTTPS feed: " << reply.version << L'\n';
            return 0;
        }
        const TempDir fixtures;
        watcher(fixtures.path);
        updater();
        rawWorker(fixtures.path);
        fontWorker();
        std::cout << "Phase4Tests: 4/4 suites passed (SourceWatcher, Updater, RAW worker, Font worker).\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Phase4Tests: " << error.what() << '\n';
        return 1;
    }
}
