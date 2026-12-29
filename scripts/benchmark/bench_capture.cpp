#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

using Microsoft::WRL::ComPtr;

namespace {

LONGLONG qpcNow() noexcept {
    LARGE_INTEGER v{};
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

LONGLONG qpcFreq() noexcept {
    LARGE_INTEGER v{};
    QueryPerformanceFrequency(&v);
    return v.QuadPart;
}

double qpcMs(LONGLONG delta, LONGLONG freq) noexcept {
    return freq > 0 ? (static_cast<double>(delta) * 1000.0 / static_cast<double>(freq)) : 0.0;
}

struct Rgb {
    int r = 0, g = 0, b = 0;
};

bool parseRgb(const wchar_t* text, Rgb& out) noexcept {
    int vals[3]{};
    int idx = 0;
    const wchar_t* p = text;
    while (*p && idx < 3) {
        wchar_t* end = nullptr;
        long v = std::wcstol(p, &end, 10);
        if (end == p || v < 0 || v > 255) return false;
        vals[idx++] = static_cast<int>(v);
        if (*end == L',') p = end + 1;
        else { p = end; break; }
    }
    if (idx != 3 || *p != L'\0') return false;
    out = {vals[0], vals[1], vals[2]};
    return true;
}

bool colorClose(Rgb a, Rgb b, int tol = 18) noexcept {
    return std::abs(a.r - b.r) <= tol && std::abs(a.g - b.g) <= tol && std::abs(a.b - b.b) <= tol;
}

struct DxgiDup {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIOutputDuplication> dup;
    ComPtr<ID3D11Texture2D> staging;
    DXGI_OUTPUT_DESC outDesc{};
    UINT accumulated = 0;
    bool ok = false;
    HRESULT lastHr = S_OK;

    bool init(HWND targetHint = nullptr) {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        lastHr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &ctx);
        if (FAILED(lastHr)) {
            lastHr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                       nullptr, 0, D3D11_SDK_VERSION, &device, &fl, &ctx);
            if (FAILED(lastHr)) return false;
        }
        ComPtr<IDXGIDevice> dxgiDev;
        if (FAILED(lastHr = device.As(&dxgiDev))) return false;
        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(lastHr = dxgiDev->GetAdapter(&adapter))) return false;

        HMONITOR mon = targetHint ? MonitorFromWindow(targetHint, MONITOR_DEFAULTTOPRIMARY)
                                  : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        ComPtr<IDXGIOutput> chosen;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIOutput> out;
            if (adapter->EnumOutputs(i, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC d{};
            if (SUCCEEDED(out->GetDesc(&d))) {
                if (!chosen) chosen = out;
                if (d.Monitor == mon) { chosen = out; break; }
            }
        }
        if (!chosen) return false;
        chosen->GetDesc(&outDesc);
        ComPtr<IDXGIOutput1> out1;
        if (FAILED(lastHr = chosen.As(&out1))) return false;
        lastHr = out1->DuplicateOutput(device.Get(), &dup);
        if (FAILED(lastHr)) return false;

        return ok = true;
    }

    bool ensureStaging(UINT width, UINT height) {
        if (staging && stageWidth == width && stageHeight == height) return true;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = width;
        td.Height = height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        lastHr = device->CreateTexture2D(&td, nullptr, staging.ReleaseAndGetAddressOf());
        if (FAILED(lastHr)) return false;
        stageWidth = width;
        stageHeight = height;
        return true;
    }

    // Duplication surfaces are unrotated even when desktop coordinates are rotated.
    POINT texturePoint(POINT p) const noexcept {
        const RECT& desktop = outDesc.DesktopCoordinates;
        const LONG x = p.x - desktop.left, y = p.y - desktop.top;
        const LONG w = desktop.right - desktop.left, h = desktop.bottom - desktop.top;
        switch (outDesc.Rotation) {
        case DXGI_MODE_ROTATION_ROTATE90:  return {y, w - 1 - x};
        case DXGI_MODE_ROTATION_ROTATE180: return {w - 1 - x, h - 1 - y};
        case DXGI_MODE_ROTATION_ROTATE270: return {h - 1 - y, x};
        default:                         return {x, y};
        }
    }

    template <size_t N>
    bool acquireSamples(const std::array<POINT, N>& screenPoints, UINT timeoutMs,
                        LONGLONG earliestQpc, LONGLONG& outPresentQpc, std::array<Rgb, N>& colors) {
        if (!ok) return false;
        ComPtr<IDXGIResource> res;
        DXGI_OUTDUPL_FRAME_INFO info{};
        HRESULT hr = dup->AcquireNextFrame(timeoutMs, &info, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
        if (FAILED(hr)) { lastHr = hr; return false; }

        struct ReleaseGuard {
            IDXGIOutputDuplication* d;
            ~ReleaseGuard() { d->ReleaseFrame(); }
        } guard{dup.Get()};

        accumulated = info.AccumulatedFrames;
        const LONGLONG present = info.LastPresentTime.QuadPart;
        if (!present || present < earliestQpc) return false;
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(lastHr = res.As(&tex))) return false;

        // Read back only the ROI enclosing the sampled points, never the entire output.
        std::array<POINT, N> points{};
        POINT lo = texturePoint(screenPoints.front()), hi = lo;
        for (size_t i = 0; i < N; ++i) {
            points[i] = texturePoint(screenPoints[i]);
            lo.x = std::min(lo.x, points[i].x);
            lo.y = std::min(lo.y, points[i].y);
            hi.x = std::max(hi.x, points[i].x);
            hi.y = std::max(hi.y, points[i].y);
        }
        const D3D11_BOX roi{static_cast<UINT>(lo.x), static_cast<UINT>(lo.y), 0,
                            static_cast<UINT>(hi.x + 1), static_cast<UINT>(hi.y + 1), 1};
        if (!ensureStaging(roi.right - roi.left, roi.bottom - roi.top)) return false;
        ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex.Get(), 0, &roi);

        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(lastHr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
        for (size_t i = 0; i < N; ++i) {
            const auto* row = static_cast<const uint8_t*>(map.pData)
                + static_cast<size_t>(points[i].y - lo.y) * map.RowPitch;
            const auto* px = row + static_cast<size_t>(points[i].x - lo.x) * 4;
            colors[i] = {px[2], px[1], px[0]};
        }
        ctx->Unmap(staging.Get(), 0);
        outPresentQpc = present;
        return true;
    }

    bool acquireAndSample(int screenX, int screenY, UINT timeoutMs, LONGLONG& outPresentQpc, Rgb& outRgb) {
        const RECT& desktop = outDesc.DesktopCoordinates;
        const POINT point{screenX, screenY};
        if (!PtInRect(&desktop, point)) return false;
        std::array<Rgb, 1> sample{};
        if (!acquireSamples(std::array{point}, timeoutMs, 0, outPresentQpc, sample)) return false;
        outRgb = sample.front();
        return true;
    }

    UINT stageWidth = 0;
    UINT stageHeight = 0;
};

Rgb gdiSample(int screenX, int screenY) noexcept {
    HDC hdc = GetDC(nullptr);
    COLORREF c = GetPixel(hdc, screenX, screenY);
    ReleaseDC(nullptr, hdc);
    return {GetRValue(c), GetGValue(c), GetBValue(c)};
}

double median(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    size_t n = vals.size();
    return (n % 2) ? vals[n / 2] : 0.5 * (vals[n / 2 - 1] + vals[n / 2]);
}

double stddev(const std::vector<double>& vals) {
    if (vals.size() < 2) return 0.0;
    double sum = 0.0;
    for (double v : vals) sum += v;
    double mean = sum / static_cast<double>(vals.size());
    double sq = 0.0;
    for (double v : vals) sq += (v - mean) * (v - mean);
    return std::sqrt(sq / static_cast<double>(vals.size() - 1));
}

int runCalibrate(int trials) {
    const LONGLONG freq = qpcFreq();
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
    const DWORD refreshHz = dm.dmDisplayFrequency ? dm.dmDisplayFrequency : 60;

    // 1. Measure QPC internal 1ms sleep/spin distinguishability
    std::vector<double> delta0, delta1;
    for (int i = 0; i < trials; ++i) {
        LONGLONG t0 = qpcNow();
        LONGLONG t1 = qpcNow();
        delta0.push_back(qpcMs(t1 - t0, freq));

        LONGLONG s0 = qpcNow();
        while (qpcMs(qpcNow() - s0, freq) < 1.0) {}
        delta1.push_back(qpcMs(qpcNow() - s0, freq));
    }

    // 2. Test DXGI Desktop Duplication with a tiny test window
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FlashPeek.Calibrate.Win";
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Calibrate",
                                WS_POPUP | WS_VISIBLE, 120, 120, 160, 160, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);

    DxgiDup dup;
    const bool dxgiOk = dup.init(hwnd);
    std::vector<double> presentLags;
    int hits = 0;

    if (dxgiOk) {
        const HBRUSH bA = CreateSolidBrush(RGB(20, 24, 32));
        const HBRUSH bB = CreateSolidBrush(RGB(214, 46, 106));
        const Rgb target{214, 46, 106};
        const int cx = 200, cy = 200;

        for (int i = 0; i < trials; ++i) {
            HDC hdc = GetDC(hwnd);
            RECT rc{0, 0, 160, 160};
            FillRect(hdc, &rc, bA);
            ReleaseDC(hwnd, hdc);
            Sleep(25);
            // Drain any pending frame
            LONGLONG dummyQpc = 0; Rgb dummyRgb{};
            dup.acquireAndSample(cx, cy, 5, dummyQpc, dummyRgb);

            const LONGLONG tPaint = qpcNow();
            hdc = GetDC(hwnd);
            FillRect(hdc, &rc, bB);
            ReleaseDC(hwnd, hdc);

            const LONGLONG deadline = qpcNow() + freq / 4; // 250ms max
            while (qpcNow() < deadline) {
                LONGLONG pQpc = 0;
                Rgb px{};
                if (dup.acquireAndSample(cx, cy, 40, pQpc, px) && colorClose(px, target)) {
                    presentLags.push_back(qpcMs(pQpc - tPaint, freq));
                    ++hits;
                    break;
                }
            }
        }
        DeleteObject(bA);
        DeleteObject(bB);
    }

    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    std::printf(
        "{\"dxgiSupported\":%s,\"dxgiHr\":%ld,\"refreshHz\":%lu,\"qpcFreqHz\":%lld,"
        "\"qpc0msMedian\":%.4f,\"qpc1msMedian\":%.4f,"
        "\"dxgiHits\":%d,\"dxgiTrials\":%d,\"presentLagMedianMs\":%.3f,\"presentLagStddevMs\":%.3f}\n",
        dxgiOk ? "true" : "false", static_cast<long>(dup.lastHr), static_cast<unsigned long>(refreshHz),
        freq, median(delta0), median(delta1),
        hits, trials, median(presentLags), stddev(presentLags));
    return 0;
}

struct PidSearch {
    DWORD pid = 0;
    HWND found = nullptr;
};

BOOL CALLBACK enumPidWindow(HWND hwnd, LPARAM lp) {
    auto* s = reinterpret_cast<PidSearch*>(lp);
    if (!IsWindowVisible(hwnd)) return TRUE;
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid != s->pid) return TRUE;
    RECT rc{};
    GetWindowRect(hwnd, &rc);
    if ((rc.right - rc.left) >= 100 && (rc.bottom - rc.top) >= 100) {
        s->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

struct ExeSearch {
    const wchar_t* exeName = nullptr;
    HWND found = nullptr;
};

bool processMatchesExe(DWORD pid, const wchar_t* targetExe) noexcept {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t path[MAX_PATH]{};
    DWORD len = ARRAYSIZE(path);
    bool match = false;
    if (QueryFullProcessImageNameW(h, 0, path, &len)) {
        const wchar_t* base = std::wcsrchr(path, L'\\');
        base = base ? base + 1 : path;
        match = (_wcsicmp(base, targetExe) == 0);
    }
    CloseHandle(h);
    return match;
}

BOOL CALLBACK enumExeWindow(HWND hwnd, LPARAM lp) {
    auto* s = reinterpret_cast<ExeSearch*>(lp);
    if (!IsWindowVisible(hwnd)) return TRUE;
    RECT rc{};
    GetWindowRect(hwnd, &rc);
    if ((rc.right - rc.left) < 100 || (rc.bottom - rc.top) < 100) return TRUE;
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (processMatchesExe(wpid, s->exeName)) {
        s->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

// Supplemental metric for static fixtures. Do not conflate with the legacy
// first nonblank sample. Keep only body samples in memory; never export RGB.
constexpr int bodySide = 95;
struct BodySample {
    LONGLONG qpc = 0;
    RECT rect{};
    std::array<Rgb, bodySide * bodySide> grid{};
    UINT accumulated = 0;
};

int runWatchBody(const wchar_t* exeName, int timeoutMs, int referenceMs) {
    struct TimerPeriod {
        bool active = timeBeginPeriod(1) == TIMERR_NOERROR;
        ~TimerPeriod() { if (active) timeEndPeriod(1); }
    } timer;
    const auto freq = qpcFreq();
    DxgiDup dup;
    if (!dup.init(nullptr)) return 1;
    std::vector<BodySample> samples;
    samples.reserve(referenceMs <= 400 ? 64 : (referenceMs > 4000 ? 1600 : 160));
    const auto deadline = qpcNow() + freq * timeoutMs / 1000;
    std::printf("READY\n");
    std::fflush(stdout);
    ExeSearch es{exeName, nullptr};
    while (qpcNow() < deadline) {
        EnumWindows(enumExeWindow, reinterpret_cast<LPARAM>(&es));
        if (es.found) break;
        Sleep(1);
    }
    const auto hwnd = es.found;
    const auto visible = qpcNow();
    // A late frame, not the first quiet interval, defines the reference.
    // Include the final viewport after an asynchronous thumbnail replacement.
    const auto end = std::min(deadline, visible + freq * referenceMs / 1000);
    const size_t frameLimit = referenceMs <= 400 ? 96 : (referenceMs > 4000 ? 2000 : 512);
    while (hwnd && qpcNow() < end && samples.size() < frameLimit && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
        RECT client{};
        if (!GetClientRect(hwnd, &client)) break;
        POINT origin{};
        if (!ClientToScreen(hwnd, &origin)) break;
        OffsetRect(&client, origin.x, origin.y);
        RECT onScreen{};
        if (!IntersectRect(&onScreen, &client, &dup.outDesc.DesktopCoordinates) ||
            !EqualRect(&client, &onScreen)) break;
        const LONG width = client.right - client.left, height = client.bottom - client.top;
        if (width < bodySide || height < bodySide) break;
        std::array<POINT, bodySide * bodySide> points{};
        size_t pos = 0;
        for (int y = 1; y <= bodySide; ++y)
            for (int x = 1; x <= bodySide; ++x)
                points[pos++] = {client.left + width * x / (bodySide + 1), client.top + height * y / (bodySide + 1)};
        auto& frame = samples.emplace_back();
        frame.rect = client;
        if (!dup.acquireSamples(points, 12, visible, frame.qpc, frame.grid)) {
            samples.pop_back();
            if (FAILED(dup.lastHr)) break;
            continue;
        }
        frame.accumulated = dup.accumulated;
    }
    // Require local contrast on the reference. A blank or flat-tinted loading
    // surface cannot qualify. Ignore title, borders, and bottom floating tools.
    std::array<std::vector<size_t>, 4> regions;
    if (!samples.empty()) {
        const auto& pixels = samples.back().grid;
        for (int y = 12; y < 82; ++y) {
            for (int x = 4; x < bodySide - 4; ++x) {
                const size_t i = static_cast<size_t>(y) * bodySide + x;
                if (!colorClose(pixels[i], pixels[i + 1], 26) ||
                    !colorClose(pixels[i], pixels[i + bodySide], 26))
                    regions[(y >= bodySide / 2 ? 2 : 0) + (x >= bodySide / 2 ? 1 : 0)].push_back(i);
            }
        }
    }
    int active = 0;
    for (const auto& region : regions) if (region.size() >= 12) ++active;
    LONGLONG matched = 0, strict = 0, nonblank = 0;
    std::string series;
    for (const auto& frame : samples) {
        const auto& ref = samples.back();
        int score = 1000;
        if (active < 2 || !EqualRect(&frame.rect, &ref.rect)) score = 0;
        for (const auto& region : regions) {
            if (region.size() < 12) continue;
            size_t good = 0;
            for (auto i : region) if (colorClose(frame.grid[i], ref.grid[i], 12)) ++good;
            score = std::min(score, static_cast<int>(1000 * good / region.size()));
        }
        if (!matched && score >= 900) matched = frame.qpc;
        if (!strict && score >= 980) strict = frame.qpc;
        if (!nonblank) {
            const auto first = frame.grid[2 * bodySide + 2];
            for (int y = 2; y < bodySide; y += 3) {
                for (int x = 2; x < bodySide; x += 3) {
                    const auto c = frame.grid[y * bodySide + x];
                    if (!colorClose(c, first, 12) || std::max({c.r, c.g, c.b}) - std::min({c.r, c.g, c.b}) > 12)
                        nonblank = frame.qpc;
                }
            }
        }
        if (!series.empty()) series += ',';
        series += "[" + std::to_string(frame.qpc) + "," + std::to_string(score) + "," + std::to_string(frame.accumulated) + "]";
    }
    std::printf("{\"qpcFreqHz\":%lld,\"visibleQpc\":%lld,\"firstNonBlankPresentQpc\":%lld,"
        "\"body90Qpc\":%lld,\"body98Qpc\":%lld,\"regions\":%d,\"series\":[%s]}\n",
        freq, visible, nonblank, matched, strict, active, series.c_str());
    return matched ? 0 : 1;
}

int runWatchExeSettled(const wchar_t* exeName, int timeoutMs) {
    const LONGLONG freq = qpcFreq();
    DxgiDup dup;
    const bool dxgiOk = dup.init(nullptr);
    const LONGLONG armNow = qpcNow();
    std::printf("READY\n");
    std::fflush(stdout);

    const LONGLONG deadline = armNow + (freq * timeoutMs) / 1000;

    HWND target = nullptr;
    LONGLONG visibleQpc = 0;
    while (qpcNow() < deadline) {
        ExeSearch es{exeName, nullptr};
        EnumWindows(enumExeWindow, reinterpret_cast<LPARAM>(&es));
        if (es.found) {
            target = es.found;
            visibleQpc = qpcNow();
            break;
        }
        Sleep(1);
    }
    if (!target) {
        std::printf("{\"status\":\"no-window\",\"dxgiSupported\":%s}\n", dxgiOk ? "true" : "false");
        return 1;
    }

    constexpr int gridSide = 7;
    std::array<Rgb, gridSide * gridSide> prevGrid{};
    LONGLONG firstPresentQpc = 0;
    LONGLONG firstNonBlankPresentQpc = 0;
    LONGLONG lastChangeQpc = 0;
    LONGLONG contentPresentQpc = 0;
    LONGLONG lastChangeWall = 0;
    const LONGLONG settleTicks = (freq * 250) / 1000;
    const LONGLONG blankSettleTicks = (freq * 750) / 1000;

    while (qpcNow() < deadline) {
        if (!IsWindow(target) || !IsWindowVisible(target) || IsIconic(target)) break;
        RECT client{};
        if (!GetClientRect(target, &client)) break;
        POINT tl{client.left, client.top}, br{client.right, client.bottom};
        if (!ClientToScreen(target, &tl) || !ClientToScreen(target, &br)) break;
        RECT rc{tl.x, tl.y, br.x, br.y};
        if (dxgiOk && !IntersectRect(&rc, &rc, &dup.outDesc.DesktopCoordinates)) { Sleep(5); continue; }
        const LONG w = rc.right - rc.left, h = rc.bottom - rc.top;
        if (w < gridSide || h < gridSide) { Sleep(5); continue; }

        std::array<POINT, gridSide * gridSide> points{};
        size_t i = 0;
        for (int gy = 1; gy <= gridSide; ++gy) {
            for (int gx = 1; gx <= gridSide; ++gx) {
                points[i++] = {rc.left + w * gx / (gridSide + 1), rc.top + h * gy / (gridSide + 1)};
            }
        }
        std::array<Rgb, gridSide * gridSide> grid{};
        LONGLONG frameQpc = 0;
        bool gotFrame = false;

        if (dxgiOk) {
            // A queued present from before window discovery can show the desktop
            // underneath the new client area, not pixels from the target window.
            gotFrame = dup.acquireSamples(points, 25, visibleQpc, frameQpc, grid);
            if (FAILED(dup.lastHr)) break;
        } else {
            HDC dc = GetDC(nullptr);
            if (!dc) break;
            frameQpc = qpcNow();
            gotFrame = true;
            for (size_t j = 0; j < points.size(); ++j) {
                const COLORREF c = GetPixel(dc, points[j].x, points[j].y);
                if (c == CLR_INVALID) { gotFrame = false; break; }
                grid[j] = {GetRValue(c), GetGValue(c), GetBValue(c)};
            }
            ReleaseDC(nullptr, dc);
            Sleep(10);
            if (!gotFrame) continue;
        }

        if (gotFrame) {
            // A valid pixel sample can still be a blank loading frame.
            if (firstPresentQpc == 0) firstPresentQpc = frameQpc;
            const bool firstNonBlank = !firstNonBlankPresentQpc &&
                std::any_of(grid.begin(), grid.end(), [&](Rgb c) {
                    return !colorClose(c, grid.front(), 12) ||
                           std::max({c.r, c.g, c.b}) - std::min({c.r, c.g, c.b}) > 12;
                });
            if (firstNonBlank) firstNonBlankPresentQpc = frameQpc;
            if (!lastChangeQpc || firstNonBlank ||
                !std::equal(grid.begin(), grid.end(), prevGrid.begin(),
                            [](Rgb a, Rgb b) { return colorClose(a, b, 6); })) {
                prevGrid = grid;
                lastChangeQpc = frameQpc;
                lastChangeWall = qpcNow();
            }
        }
        // Give blank startup surfaces a longer grace period. Report the present
        // that began the quiet interval, not the wall time at its end.
        if (lastChangeQpc && (qpcNow() - lastChangeWall) >=
                (firstNonBlankPresentQpc ? settleTicks : blankSettleTicks)) {
            contentPresentQpc = lastChangeQpc;
            break;
        }
    }

    const auto jsonQpc = [](LONGLONG qpc) { return qpc ? std::to_string(qpc) : std::string("null"); };
    std::printf(
        "{\"status\":\"%s\",\"captureMethod\":\"%s\",\"dxgiSupported\":%s,"
        "\"qpcFreqHz\":%lld,\"visibleQpc\":%lld,\"firstPresentQpc\":%s,"
        "\"firstNonBlankPresentQpc\":%s,\"contentPresentQpc\":%s}\n",
        contentPresentQpc ? "ok" : "not-settled",
        dxgiOk ? "dxgi-duplication" : "gdi-fallback",
        dxgiOk ? "true" : "false",
        freq, visibleQpc, jsonQpc(firstPresentQpc).c_str(), jsonQpc(firstNonBlankPresentQpc).c_str(),
        jsonQpc(contentPresentQpc).c_str());
    return contentPresentQpc ? 0 : 1;
}

int runWatchPreview(const wchar_t* className, DWORD targetPid, const Rgb& targetRgb, int timeoutMs, LONGLONG triggerQpc) {
    const LONGLONG freq = qpcFreq();
    DxgiDup dup;
    const bool dxgiOk = dup.init(nullptr);
    std::printf("READY\n");
    std::fflush(stdout);

    // Wait for caller-supplied triggerQpc or first window appearance.
    const LONGLONG armNow = qpcNow();
    if (triggerQpc <= 0) triggerQpc = armNow;
    const LONGLONG deadline = armNow + (freq * timeoutMs) / 1000;

    HWND target = nullptr;
    LONGLONG visibleQpc = 0;
    while (qpcNow() < deadline) {
        HWND found = nullptr;
        if (targetPid != 0) {
            PidSearch ps{targetPid, nullptr};
            EnumWindows(enumPidWindow, reinterpret_cast<LPARAM>(&ps));
            found = ps.found;
        } else if (className && *className) {
            HWND w = FindWindowW(className, nullptr);
            if (w && IsWindowVisible(w)) found = w;
        }
        if (found) {
            target = found;
            visibleQpc = qpcNow();
            break;
        }
        Sleep(1);
    }
    if (!target) {
        std::printf("{\"status\":\"no-window\",\"dxgiSupported\":%s}\n", dxgiOk ? "true" : "false");
        return 1;
    }

    RECT rc{};
    GetWindowRect(target, &rc);
    LONGLONG presentQpc = 0;
    LONGLONG detectedQpc = 0;
    Rgb finalRgb{};
    bool matched = false;

    while (qpcNow() < deadline) {
        GetWindowRect(target, &rc);
        const int sx = (rc.left + rc.right) / 2;
        const int sy = (rc.top + rc.bottom) / 2;
        if (dxgiOk) {
            LONGLONG pQpc = 0;
            Rgb px{};
            if (dup.acquireAndSample(sx, sy, 20, pQpc, px)) {
                finalRgb = px;
                if (colorClose(px, targetRgb)) {
                    presentQpc = pQpc;
                    detectedQpc = qpcNow();
                    matched = true;
                    break;
                }
            }
        } else {
            Rgb px = gdiSample(sx, sy);
            finalRgb = px;
            if (colorClose(px, targetRgb)) {
                detectedQpc = qpcNow();
                presentQpc = detectedQpc;
                matched = true;
                break;
            }
            Sleep(1);
        }
    }

    std::printf(
        "{\"status\":\"%s\",\"captureMethod\":\"%s\",\"dxgiSupported\":%s,"
        "\"qpcFreqHz\":%lld,\"visibleQpc\":%lld,\"presentQpc\":%lld,\"detectedQpc\":%lld,"
        "\"windowVisibleMs\":%.3f,\"presentMs\":%.3f,\"detectWallMs\":%.3f,"
        "\"sampledRgb\":[%d,%d,%d]}\n",
        matched ? "ok" : "timeout",
        dxgiOk ? "dxgi-duplication" : "gdi-fallback",
        dxgiOk ? "true" : "false",
        freq, visibleQpc, presentQpc, detectedQpc,
        qpcMs(visibleQpc - triggerQpc, freq),
        matched ? qpcMs(presentQpc - triggerQpc, freq) : -1.0,
        matched ? qpcMs(detectedQpc - triggerQpc, freq) : -1.0,
        finalRgb.r, finalRgb.g, finalRgb.b);
    return matched ? 0 : 1;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc >= 2 && std::wcscmp(argv[1], L"--calibrate") == 0) {
        int trials = (argc >= 3) ? std::clamp(std::wcstol(argv[2], nullptr, 10), 5L, 200L) : 20;
        return runCalibrate(trials);
    }
    if (argc >= 5 && std::wcscmp(argv[1], L"--watch-preview") == 0) {
        const wchar_t* cls = argv[2];
        Rgb target{};
        if (!parseRgb(argv[3], target)) return 2;
        int timeoutMs = std::clamp(std::wcstol(argv[4], nullptr, 10), 100L, 30000L);
        LONGLONG trig = (argc >= 6) ? std::wcstoll(argv[5], nullptr, 10) : 0;
        return runWatchPreview(cls, 0, target, timeoutMs, trig);
    }
    if (argc >= 5 && std::wcscmp(argv[1], L"--watch-pid") == 0) {
        DWORD pid = static_cast<DWORD>(std::wcstoul(argv[2], nullptr, 10));
        Rgb target{};
        if (!parseRgb(argv[3], target)) return 2;
        int timeoutMs = std::clamp(std::wcstol(argv[4], nullptr, 10), 100L, 30000L);
        LONGLONG trig = (argc >= 6) ? std::wcstoll(argv[5], nullptr, 10) : 0;
        return runWatchPreview(nullptr, pid, target, timeoutMs, trig);
    }
    if (argc >= 4 && std::wcscmp(argv[1], L"--watch-body") == 0)
        return runWatchBody(argv[2], std::clamp(std::wcstol(argv[3], nullptr, 10), 500L, 30000L),
                            argc >= 5 ? std::clamp(std::wcstol(argv[4], nullptr, 10), 400L, 15000L) : 400);
    if (argc >= 4 && std::wcscmp(argv[1], L"--watch-exe") == 0) {
        const wchar_t* exeName = argv[2];
        int timeoutMs = std::clamp(std::wcstol(argv[3], nullptr, 10), 200L, 30000L);
        return runWatchExeSettled(exeName, timeoutMs);
    }
    std::fprintf(stderr,
                 "BenchCapture --calibrate [trials]\n"
                 "BenchCapture --watch-preview <class> <r,g,b> <timeoutMs> [triggerQpc]\n"
                 "BenchCapture --watch-pid <pid> <r,g,b> <timeoutMs> [triggerQpc]\n"
                 "BenchCapture --watch-body <exeName> <timeoutMs> [referenceMs]\n"
                 "BenchCapture --watch-exe <exeName> <timeoutMs>\n");
    return 2;
}
