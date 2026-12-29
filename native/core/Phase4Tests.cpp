#include "../ui/RenderBudget.h"
#include "../ui/TextRenderer.h"
#include "../ui/ImageRenderer.h"
#include "../ui/MediaRenderer.h"
#include "../ui/TableRenderer.h"
#include "DesignTokens.h"
#include "SourceWatcher.h"
#include "ThemeTokens.h"
#include "Updater.h"
#include "YogaLayout.h"
#include "../ui/ChromeLayout.h"
#include "../ui/DocumentPipeline.h"
#include "../ui/MarkdownRenderer.h"
#include "../worker/WorkerClient.h"

#include <objidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace fp::ui {
struct TextTestAccess {
    static bool equal(const TextRenderer& a, const TextRenderer& b) {
        if (a.lines_ != b.lines_ || a.matches_ != b.matches_ || a.rowCount() != b.rowCount()) return false;
        for (size_t i = 0; i < a.rowCount(); ++i) {
            const auto x = a.visualRow(i), y = b.visualRow(i);
            if (x.begin != y.begin || x.end != y.end || x.line != y.line) return false;
        }
        return true;
    }
};
struct MarkdownTestAccess {
    static size_t exact(const MarkdownRenderer& r) {
        return static_cast<size_t>(std::count_if(r.layout_.begin(), r.layout_.end(), [](const auto& b) { return b.exact; }));
    }
    static size_t rows(const MarkdownRenderer& r) {
        const auto& heights = r.layout_.front().rowHeights;
        return static_cast<size_t>(std::count_if(heights.begin(), heights.end(), [](float h) { return h > 0; }));
    }
    static bool lastLine(const MarkdownRenderer& r) {
        return r.layout_.back().exact && r.decor_.back() && r.decor_.back()->prose.runs.size() > 1;
    }
    static D2D1_POINT_2F track(const MarkdownRenderer& r) {
        const auto t = r.scrollbar();
        return {(t.left + t.right) / 2, (t.top + t.bottom) / 2};
    }
};
}

namespace {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void documentPipeline() {
    using namespace fp;
    using namespace fp::ui;
    DocumentRequests requests;
    const auto old = requests.begin();
    std::atomic_bool late{false};
    std::thread worker([&] {
        while (!old.cancelled->load()) std::this_thread::yield();
        late.store(true);
    });
    const auto current = requests.begin();
    worker.join();
    require(late.load() && !requests.current(old), "late completion after replacement");
    require(old.cancelled->load() && !requests.current(old) && requests.current(current), "reject late result");
    requests.cancel();
    require(!requests.current(current) && current.cancelled->load(), "close cancels preparation");
    auto held = std::make_shared<std::atomic_bool>(false);
    const auto adopted = requests.begin(held);
    require(requests.current(adopted) && adopted.cancelled == held, "adopt work started during key hold");
    const auto replacement = requests.begin();
    require(held->load() && !requests.current(adopted) && requests.current(replacement),
            "superseded speculative worker observes cancellation");
    requests.cancel();
    WordCache cache;
    PreviewDocument d;
    cache.identity = d.identity = {122, 1234, 2, 88, true};
    cache.path = d.sourcePath = L"word.doc";
    require(cache.matches(d), "Word identity hit");
    ++d.identity.lastWriteTime;
    require(!cache.matches(d), "Word changed");
    d.identity = cache.identity;
    d.sourcePath += L"x";
    require(!cache.matches(d), "Word path changed");
    cache.model.blocks.emplace_back().text = L"literal";
    require(WordCache::fits(cache.model), "small model fits");
    cache.model.truncated = true;
    require(!WordCache::fits(cache.model), "truncated model rejected");
    cache.model.truncated = false;
    cache.model.blocks.front().text.resize(300000);
    require(!WordCache::fits(cache.model), "large model rejected");

    D2DContext gfx(defaultDesignTokens()), target(defaultDesignTokens());
    require(documentFrameFits(900, 600) && !documentFrameFits(4096, 4096) &&
        SUCCEEDED(gfx.create(nullptr, true)) && SUCCEEDED(gfx.resize(900, 600, 96)) &&
        SUCCEEDED(target.create(nullptr, true)) && SUCCEEDED(target.resize(900, 600, 96)), "frame buffers");
    gfx.clear({1, 0, 0, 1});
    require(gfx.bandBottom() == 600 && gfx.present(target.dc(), {0, 0, 900, 600}) &&
        GetPixel(target.dc(), 899, 599) == RGB(255, 0, 0), "one blit covers last pixel");
    require(SUCCEEDED(gfx.resize(900, 600, 96, PaintSurface::FormattedText)) && gfx.bandBottom() < 600,
        "release full DIB");
    MarkdownDocument model;
    auto& table = model.blocks.emplace_back();
    table.kind = MarkdownBlockKind::Table;
    table.tableHeaders = {L"A", L"B"};
    table.tableRows.resize(320, {L"first", L"second"});
    for (int i = 0; i < 250; ++i) model.blocks.emplace_back().text.assign(500, L'a');
    MarkdownRenderer view(defaultDesignTokens());
    view.load(std::move(model), false);
    const auto arrange = [&] { view.arrange(gfx, {0, 0, 900, 600}); };
    arrange();
    const auto rows = MarkdownTestAccess::rows(view);
    require(rows > 1 && rows < 100 && MarkdownTestAccess::exact(view) < 20, "only prefetch visible rows and blocks");
    require(view.hoverTarget({300, 200}) == view.hoverTarget({305, 202}) &&
        view.hoverTarget(MarkdownTestAccess::track(view)) != 0, "hover only on interactive regions");
    view.wheel({300, 200}, 1400, false);
    arrange();
    require(MarkdownTestAccess::rows(view) > rows, "incremental table measure");
    view.scrollTo(true);
    arrange();
    require(MarkdownTestAccess::lastLine(view), "end navigation measures wrapped plain runs");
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

bool sameColor(D2D1_COLOR_F a, D2D1_COLOR_F b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

void designTokens(const fs::path& dir, const wchar_t* canonicalJson) {
    using namespace fp::design_tokens::detail;
    const auto& defaults = fp::defaultDesignTokens();
    const auto light = fp::lightPalette(), dark = fp::darkPalette();
    for (const auto& field : ThemePaletteFields) {
        require(sameColor(defaults.light.*field.member, light.*field.member) &&
                sameColor(defaults.dark.*field.member, dark.*field.member), "legacy palettes match generated defaults");
        const std::string_view key = field.key;
        const bool syntaxColor = key == "synKeyword" || key == "synString" || key == "synNumber" || key == "synType";
        if (!syntaxColor) {
            for (const auto color : {light.*field.member, dark.*field.member})
                require(color.r <= color.g && color.g <= color.b && color.b - color.r <= 9.0f / 255.0f + .0001f,
                        "canonical chrome palette uses neutral zinc tones");
        }
    }
    require(sameColor(light.background, fp::rgba(255, 255, 255)) &&
            sameColor(dark.background, fp::rgba(18, 18, 20)) &&
            sameColor(dark.glassEdge, fp::rgba(39, 39, 42)) &&
            sameColor(light.glassTop, light.glassBottom) && sameColor(light.glassTop, light.rail) &&
            sameColor(dark.glassTop, dark.glassBottom) && sameColor(dark.glassTop, dark.rail) &&
            sameColor(light.noticeSurface, light.background) && sameColor(dark.noticeSurface, dark.background) &&
            defaults.metrics.topBarHeight == 42, "v9 top bar is opaque and status shares the canvas");
    const auto positive = [](const auto& group, const auto& fields) {
        for (const auto& field : fields) {
            const auto value = group.*field.member;
            require(std::isfinite(value) && value > 0 && (!field.unitInterval || value <= 1),
                    "valid positive numeric token defaults");
        }
    };
    positive(defaults.typography, TypographyTokensFields);
    positive(defaults.spacing, SpacingTokensFields);
    positive(defaults.radius, RadiusTokensFields);
    positive(defaults.elevation, ElevationTokensFields);
    positive(defaults.metrics, MetricTokensFields);

    std::wstring error;
    if (canonicalJson) {
        fp::DesignTokens loaded{};
        require(fp::loadDesignTokensFile(canonicalJson, loaded, error) && error.empty(), "read canonical JSON");
        for (const auto& field : ThemePaletteFields) {
            require(sameColor(loaded.light.*field.member, defaults.light.*field.member) &&
                    sameColor(loaded.dark.*field.member, defaults.dark.*field.member), "canonical palette round trip");
        }
        const auto sameNumbers = [](const auto& loadedGroup, const auto& defaultGroup, const auto& fields) {
            for (const auto& field : fields)
                require(loadedGroup.*field.member == defaultGroup.*field.member, "canonical numeric token round trip");
        };
        sameNumbers(loaded.typography, defaults.typography, TypographyTokensFields);
        sameNumbers(loaded.spacing, defaults.spacing, SpacingTokensFields);
        sameNumbers(loaded.radius, defaults.radius, RadiusTokensFields);
        sameNumbers(loaded.elevation, defaults.elevation, ElevationTokensFields);
        sameNumbers(loaded.metrics, defaults.metrics, MetricTokensFields);
    }

    auto tokens = defaults;
    error = L"stale error";
    require(fp::parseDesignTokensJson(R"({
        "light": {"background":"#12345678"}, "spacing":{"sm": 6.5},
        "radius":{"md":0}, "metrics":{"topBarHeight":5.2e1}
    })", tokens, error) && error.empty(), "partial token overlay");
    require(sameColor(tokens.light.background, fp::rgba(0x12, 0x34, 0x56, 0x78)) &&
            sameColor(tokens.dark.background, dark.background) && tokens.spacing.sm == 6.5f &&
            tokens.spacing.md == defaults.spacing.md && tokens.radius.md == 0 && tokens.metrics.topBarHeight == 52,
            "partial overlay changes only the requested fields");

    for (const auto* malformed : {"", "[]", "{", R"({"metrics":{"topBarHeight":99},})",
        R"({"metrics":{"topBarHeight":99},"light":{"ring":"#zz9910"}})",
        R"({"metrics":{"topBarHeight":99,"pillGap":1e99}})", R"({"metrics":{"topBarHeight":01}})",
        R"({"metrics":{"topBarHeight":"99"}})", R"({"metrics":{"topBarHeight":-2}})",
        R"({"metrics":{"topBarHeight":99,"topBarHeight":100}})", R"({"metrics":{},"metrics":{}})",
        R"({"metrics":{"topbarHeight":99}})", R"({"metrics":{"topBarHeight":99}}extra)",
        R"({"elevation":{"pillShadowAlpha":1.1}})", R"({"light":{"background":"#123456\"})"}) {
        require(!fp::parseDesignTokensJson(malformed, tokens, error) && !error.empty(), "reject invalid token JSON");
        require(tokens.metrics.topBarHeight == 52 && tokens.spacing.sm == 6.5f &&
                sameColor(tokens.light.background, fp::rgba(0x12, 0x34, 0x56, 0x78)), "failed overlay is atomic");
    }

    const auto path = dir / L"主题覆盖.json";
    write(path, "\xef\xbb\xbf" R"({"dark":{"\u0072ing":"#ABCDEF"}})");
    require(fp::loadDesignTokensFile(path.native(), tokens, error) && error.empty() &&
            sameColor(tokens.dark.ring, fp::rgba(0xab, 0xcd, 0xef)) && tokens.metrics.topBarHeight == 52,
            "load UTF-8 BOM and preserve existing overrides");
    write(path, std::string(64 * 1024 + 1, ' '));
    require(!fp::loadDesignTokensFile(path.native(), tokens, error) && !error.empty() &&
            sameColor(tokens.dark.ring, fp::rgba(0xab, 0xcd, 0xef)), "reject oversized token files atomically");
    require(sameColor(defaults.light.background, light.background), "overrides never mutate compiled defaults");
}

void requireRect(D2D1_RECT_F rect, float l, float t, float r, float b, const char* message) {
    const auto closeEnough = [](float a, float expected) { return std::abs(a - expected) < .001f; };
    require(closeEnough(rect.left, l) && closeEnough(rect.top, t) && closeEnough(rect.right, r) &&
            closeEnough(rect.bottom, b), message);
}

void yogaLayout() {
    fp::FlexTree nested;
    const auto row = nested.root().row().padding(10, 8).gap(6);
    const auto rail = row.child().column().width(40).padding(4, 5, 6, 7).gap(3);
    const auto first = rail.child().height(12);
    const auto second = rail.child().height(10).margin(2, 1);
    const auto main = row.child().flexGrow(1);
    const auto inset = main.child().absolute(3, 4, 5, 6);
    nested.compute(160, 90);
    requireRect(nested.rect(row.id()), 0, 0, 160, 90, "root rect in DIPs");
    requireRect(nested.rect(first.id()), 14, 13, 44, 25, "nested column with four-edge padding");
    requireRect(nested.rect(second.id()), 16, 29, 42, 39, "nested gap and margin");
    requireRect(nested.rect(main.id()), 56, 8, 150, 82, "row padding, gap and flexible width");
    requireRect(nested.rect(inset.id()), 59, 12, 145, 76, "absolute insets accumulate parent offsets");

    fp::FlexTree resize;
    const auto strip = resize.root().row().gap(10).alignItems(YGAlignCenter);
    const auto left = strip.child().width(60).height(16).minWidth(50).maxWidth(70)
        .minHeight(20).flexGrow(1).flexShrink(1);
    const auto right = strip.child().width(60).height(30).maxHeight(22).flexGrow(1).flexShrink(1);
    resize.compute(160, 40);
    requireRect(resize.rect(left.id()), 0, 10, 70, 30, "grow clamps at max width and honors min height");
    requireRect(resize.rect(right.id()), 80, 9, 160, 31, "grow redistributes extra space");
    resize.compute(100, 40);
    requireRect(resize.rect(left.id()), 0, 10, 50, 30, "shrink clamps at min width");
    requireRect(resize.rect(right.id()), 60, 9, 100, 31, "shrink redistributes the space deficit");

    fp::FlexTree wrapping;
    const auto wrap = wrapping.root().row().wrap(true).padding(2).gap(4).justifyContent(YGJustifyCenter);
    const auto a = wrap.child().width(30).height(10);
    const auto b = wrap.child().width(30).height(10);
    const auto c = wrap.child().width(30).height(10);
    wrapping.compute(68, 40);
    requireRect(wrapping.rect(a.id()), 2, 2, 32, 12, "first wrapped row");
    requireRect(wrapping.rect(b.id()), 36, 2, 66, 12, "wrapped row horizontal gap");
    requireRect(wrapping.rect(c.id()), 19, 16, 49, 26, "wrapped row vertical gap and centering");

    fp::FlexTree scaled(144);
    const auto root = scaled.root().width(50).height(40).padding(.8f).margin(2.0f);
    const auto group = root.child().padding(.8f).height(20);
    const auto leaf = group.child().width(10.2f).height(5.1f);
    scaled.compute(60, 60);
    const auto rect = scaled.rect(leaf.id());
    requireRect(rect, 2 / 1.5f, 2 / 1.5f, 18 / 1.5f, 10 / 1.5f, "144 DPI layout relative to root, not its margin");
    for (const float edge : {rect.left, rect.top, rect.right, rect.bottom})
        require(std::abs(edge * 1.5f - std::round(edge * 1.5f)) < .001f, "each DIP edge maps to a whole physical pixel");
}

void chromeLayout() {
    using namespace fp::ui;
    TopBarKey barKey{1000, 42, 96, 12, 12, 4, 71, 60, 4};
    const auto bar = arrangeTopBar(barKey);
    require(boxWidth(bar.logo) == 16 && bar.logo.left == bar.logo.top && bar.divider.left > bar.logo.right &&
        boxWidth(bar.divider) == 1 && bar.title.left > bar.divider.right && bar.meta.left == bar.title.right &&
        bar.buttons[0].left > bar.meta.right + 100, "identity stays together before the growing spacer");
    requireRect(bar.buttons[0], 864, 7, 892, 35, "standard 28 DIP action target");
    requireRect(bar.buttons[1], 896, 7, 924, 35, "four DIP action gutter");
    barKey.width = 205;
    const auto narrow = arrangeTopBar(barKey);
    require(narrow.title.right <= narrow.buttons[0].left && boxWidth(narrow.meta) == 0 &&
        narrow.buttons[3].right <= barKey.width, "narrow bar drops metadata before overlapping an action");

    const D2D1_RECT_F viewport{20, 40, 260, 200};
    const auto panes = splitRail(viewport, 80, 144);
    requireRect(panes.rail, 20, 40, 100, 200, "rail tracks the viewport origin");
    requireRect(panes.main, 100, 40, 260, 200, "main pane abuts rail");
    const auto unsplit = splitRail(viewport, 0, 96);
    requireRect(unsplit.main, 20, 40, 260, 200, "hidden rail uses the whole viewport");

    LayoutCache<PillKey, PillLayout> cache;
    PillKey key{LayoutBox(panes.main), 96, 120, 40, 10, 10, 4, 4, 4, {90, 90}, 2};
    int builds = 0;
    const auto build = [&] { ++builds; return arrangePill(panes.main, key); };
    const auto& first = cache.get(key, build);
    requireRect(first.bounds, 120, 150, 240, 190, "pill is centered above its bottom margin");
    requireRect(first.buttons[0], 130, 154, 178, 186, "narrow pill shrinks the left control");
    requireRect(first.buttons[1], 182, 154, 230, 186, "narrow pill preserves gap and right padding");
    cache.get(key, build);
    require(builds == 1, "repaints reuse cached geometry");
    key.bottomMargin = 16;
    requireRect(cache.get(key, build).bounds, 120, 144, 240, 184, "token changes invalidate geometry");
    key.dpi = 120;
    cache.get(key, build);
    require(builds == 3, "DPI changes invalidate geometry");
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
    const auto started = GetTickCount64();
    watcher.stop();
    watcher.stop();
    require(GetTickCount64() - started < 150, "stop does not wait for debounce or drain");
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

void renderingBudgets(const fs::path& dir) {
    using namespace fp;
    using namespace fp::ui;
    require(bandLines(50, 300, 15, 20, 115, 155, 500) == std::pair<size_t, size_t>{4, 6} &&
        bandLines(50, 300, 15, 20, 0, 40, 500).second == 0, "PDF text only intersects current band");
    require(measureRows == 32 && sampleRow(31, 500) == 499 && sampleRow(10, 500) == 10,
        "bounded table sample covers first viewport and tail");
    require(reuseDelay(9000000, 2500) < reuseDelay(3000000, 2500) && reuseDelay(1234, 2500) == 2500,
        "tiered cache expiry");
    const auto release = [](BYTE* p) { VirtualFree(p, 0, MEM_RELEASE); };
    std::unique_ptr<BYTE, decltype(release)> buffer(nullptr, release);
    size_t capacity = 0;
    require(ensureFrameBuffer(buffer, capacity, 65536), "frame allocation");
    buffer.get()[0] = 31;
    require(ensureFrameBuffer(buffer, capacity, 1024) && capacity == 65536 && buffer.get()[0] == 31,
        "smaller animation frame reuses scratch");
    const auto& tokens = defaultDesignTokens();
    D2DContext gfx(tokens);
    require(SUCCEEDED(gfx.create(nullptr, true)) && SUCCEEDED(gfx.resize(800, 600, 96)), "editing DC");
    Buttons buttons;
    PreviewDocument doc;
    doc.kind = PreviewKind::Text;
    doc.editable = true;
    doc.textBody = L"aaaaaa\nshort\n" + std::wstring(120, L'a') + L"\nlast\n";
    TextRenderer incremental(tokens);
    incremental.load(doc);
    incremental.search(doc, L"aa");
    const D2D1_RECT_F viewport{0, 0, 212, 320};
    incremental.arrange(gfx, buttons, doc, viewport);
    require(incremental.toggleEdit(doc), "begin editing");
    for (unsigned i = 0; i < 80; ++i) {
        incremental.jumpTo(i * 17 % (doc.textBody.size() + 1));
        const bool modified = i % 3 ? incremental.insert(doc, i % 2 ? L"a" : L"a\na") :
            incremental.erase(doc, true);
        if (!modified) continue;
        doc.textBody = incremental.draft();
        if (i % 5 == 1) continue; // two edits before the next paint
        incremental.arrange(gfx, buttons, doc, viewport);
        TextRenderer full(tokens);
        full.load(doc);
        full.search(doc, L"aa");
        full.arrange(gfx, buttons, doc, viewport);
        require(TextTestAccess::equal(incremental, full), "incremental index, wrapping and ordinal matches");
    }
    MediaRenderer media(tokens);
    doc.kind = PreviewKind::Video;
    doc.mediaDurationMs = 60000;
    media.arrange(gfx, buttons, doc, {0, 0, 800, 600});
    require(!media.hoverTimestamp({5, 5}) && !media.clearHover(), "no blank-area media invalidation");
    bool hit = false;
    for (int y = 599; y > 450; --y) {
        const D2D1_POINT_2F point{400, static_cast<float>(y)};
        if (!media.hoverTimestamp(point)) continue;
        hit = !media.hoverTimestamp(point) && media.clearHover() && !media.clearHover();
        break;
    }
    require(hit, "media hover invalidates only on change");
    TableRenderer table;
    doc.kind = PreviewKind::Table;
    doc.textBody = L"x,y\n1,2";
    table.load(doc);
    table.arrange(viewport);
    const auto before = table.scrollState();
    table.scroll(-10);
    require(before == table.scrollState(), "table scroll at boundary");

    const auto path = dir / L"async.jpg";
    const auto jpeg = encodeJpeg();
    write(path, {reinterpret_cast<const char*>(jpeg.data()), jpeg.size()});
    const auto svg = dir / L"async.svg";
    write(svg, R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32"><rect width="64" height="32"/></svg>)");
    for (const auto& input : {path, svg}) {
        DocumentRequests requests;
        const auto old = requests.begin();
        const auto active = requests.begin();
        PreviewDocument picture;
        picture.sourcePath = input.native();
        picture.identity = identity(input);
        picture.extension = input == svg ? L"svg" : L"jpg";
        ImageRenderer prepared(tokens);
        HRESULT rejected = S_OK, decoded = E_FAIL;
        std::thread worker([&] {
            Com apartment;
            auto load = [&](CancelToken cancel) {
                return input == svg ? prepared.loadSvg(picture, cancel) : prepared.load(picture, 0, 0, cancel);
            };
            rejected = load(old.cancelled.get());
            decoded = load(active.cancelled.get());
        });
        worker.join();
        require(FAILED(rejected) && !requests.current(old) && requests.current(active), "reject stale image or SVG");
        require(SUCCEEDED(decoded) && prepared.surfaceBytes(), "worker decoded still");
        ImageRenderer view(tokens);
        view.adoptStill(prepared);
        require(view.cacheable() && !prepared.cacheable(), "transfer sole pixel ownership");
    }
}

void rawWorker(const fs::path& dir) {
    const auto good = dir / L"camera preview.dng", incomplete = dir / L"incomplete camera.dng";
    const auto jpeg = encodeJpeg();
    tiffJpeg(good, jpeg, true);
    tiffJpeg(incomplete, jpeg, false);
    const auto fallback = dir / L"fallback preview.dng";
    {
        std::ofstream file(fallback, std::ios::binary);
        file.write("II*\0", 4);
        file.seekp(65537);
        file.write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
    }
    require(bool(fp::WorkerClient::requestRawPreview(fallback.native(), 320, 200)), "RAW fallback scan and exact JPEG reread");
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
        designTokens(fixtures.path, argc == 2 ? argv[1] : nullptr);
        yogaLayout();
        chromeLayout();
        documentPipeline();
        renderingBudgets(fixtures.path);
        std::cout << "Phase4Tests: 9/9 suites passed (SourceWatcher, Updater, RAW worker, Font worker, DesignTokens, YogaLayout, ChromeLayout, DocumentPipeline, RenderingBudgets).\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Phase4Tests: " << error.what() << '\n';
        return 1;
    }
}
