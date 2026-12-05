/* Persistent exact-frame protocol. Only the decoder thread touches MF/WIC;
   the stdin pump never waits for a codec, clipboard operation or stdout. */
namespace {
struct FrameCancelled {};
struct FrameCommand {
    std::string line;
    std::atomic<bool> cancelled{false};
    void checkpoint() const { if (cancelled.load()) throw FrameCancelled{}; }

    std::wstring parse(FrameInfo& frame) const {
        const auto tab = line.find('\t');
        require(tab != std::string::npos && tab && tab + 3 < line.size() &&
            (line[tab + 1] == '0' || line[tab + 1] == '1') && line[tab + 2] == '\t' &&
            line.find_first_of("\t\r\n", tab + 3) == std::string::npos &&
            line.find('\0') == std::string::npos);
        frame.positionMs = 0;
        for (size_t i = 0; i < tab; ++i) {
            const auto c = line[i];
            require(c >= '0' && c <= '9' && frame.positionMs <= (604800000 - (c - '0')) / 10);
            frame.positionMs = frame.positionMs * 10 + c - '0';
        }
        frame.copy = line[tab + 1] == '1';
        const auto path = line.data() + tab + 3;
        const auto n = static_cast<int>(line.size() - tab - 3);
        const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, n, nullptr, 0);
        require(count > 0 && count <= 32760);
        std::wstring result(count, L'\0');
        require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, n, result.data(), count) == count);
        return result; // publish() enforces the same absolute local scratch path policy as one-shot.
    }
};

struct FrameInbox {
    std::mutex mutex;
    std::condition_variable ready;
    std::shared_ptr<FrameCommand> active;

    void receive(std::string line) {
        std::lock_guard lock(mutex);
        if (line == "cancel") {
            if (active) active->cancelled.store(true);
            return;
        }
        require(!active); // A conforming host waits for the flushed reply.
        active = std::make_shared<FrameCommand>();
        active->line = std::move(line);
        ready.notify_one();
    }
    std::shared_ptr<FrameCommand> take() {
        std::unique_lock lock(mutex);
        ready.wait(lock, [&]{ return bool(active); });
        return active;
    }
    void finish() {
        std::lock_guard lock(mutex);
        active.reset(); // Before stdout: late cancel and next request are ordered by stdin.
    }
    void pump() noexcept {
        UINT exitCode = 0;
        try {
            char block[4096];
            std::string line;
            bool truncated = false, first = true;
            DWORD n = 0;
            while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), block, sizeof(block), &n, nullptr) && n) {
                for (DWORD i = 0; i < n; ++i) {
                    if (block[i] != '\n') {
                        if (line.size() < 4 * 32760 + 32) line.push_back(block[i]);
                        else truncated = true;
                        continue;
                    }
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (first && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
                    if (truncated) line.clear(); // Exactly one failed reply; drain to newline first.
                    receive(std::move(line));
                    line.clear();
                    first = truncated = false;
                }
            }
        } catch (...) { exitCode = 1; }
        // The host disappeared. Do not join a codec thread or run DLL detach handlers:
        // ReadSample/clipboard can be permanently blocked. Uncommitted outputs are delete-on-close.
        TerminateProcess(GetCurrentProcess(), exitCode);
    }
};

struct TimedFrame {
    ComPtr<IMFSample> sample;
    LONGLONG start, end; // normalized 100ns, exclusive end; -1 is the unconsumed lookahead
    DWORD bytes;
};

class FrameDecoder {
    static constexpr ULONGLONG readLimit = 128ull << 20;
    static constexpr LONGLONG eos = std::numeric_limits<LONGLONG>::max();
    static constexpr LONGLONG preroll = 2000000;
    Foundation foundation;
    ComPtr<Source> source;
    ComPtr<IMFSourceReader> reader;
    VideoLayout layout{};
    LONGLONG edit = -1, origin = 0;
    bool fresh = true, originKnown = false, terminal = false, firstRequest = true;
    std::deque<TimedFrame> cache;
    // Includes lookahead and all preroll neighbors, charged by buffer capacity, not payload.
    static constexpr size_t cacheFrames = 4;
    size_t cacheBytes = 0;
    const size_t byteCap;

    void clear() { cache.clear(); cacheBytes = 0; }
    void remember(const ComPtr<IMFSample>& sample, LONGLONG start, LONGLONG end) {
        DWORD n = 0, capacity = 0;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->GetBufferCount(&n)) || n != 1 ||
            FAILED(sample->GetBufferByIndex(0, &buffer)) || FAILED(buffer->GetMaxLength(&capacity)) ||
            !capacity || capacity > byteCap) return; // Safe to render, not to retain.
        while (cache.size() >= cacheFrames || cacheBytes + capacity > byteCap) {
            cacheBytes -= cache.front().bytes;
            cache.pop_front();
        }
        cache.push_back({sample, start, end, capacity});
        cacheBytes += capacity;
    }
    ComPtr<IMFSample> read(const FrameCommand& cmd, DWORD& flags, LONGLONG& stamp) {
        cmd.checkpoint();
        ComPtr<IMFSample> sample;
        check(reader->ReadSample(videoStream, 0, nullptr, &flags, &stamp, &sample));
        if (flags & MF_SOURCE_READERF_ERROR) { terminal = true; throw E_FAIL; }
        return sample;
    }
    ComPtr<IMFSample> select(const FrameCommand& cmd, FrameInfo& frame) {
        require(!terminal);
        const auto target = frame.positionMs * 10000;
        for (const auto& entry : cache) {
            if (entry.start <= target && target < entry.end) {
                frame.timestamp = entry.start;
                frame.next = entry.end == eos ? -1 : entry.end;
                return entry.sample;
            }
        }
        ComPtr<IMFSample> first, best;
        LONGLONG firstTime = 0, bestTime = -1;
        if (!originKnown && edit > 0) {
            for (int i = 0; i < 24 && !first; ++i) {
                DWORD flags = 0;
                first = read(cmd, flags, firstTime);
                require(!(flags & MF_SOURCE_READERF_ENDOFSTREAM));
            }
            require(bool(first));
            if (firstTime >= edit - 1000 && firstTime <= edit + 1000) origin = firstTime;
        }
        originKnown = true;
        const auto absolute = target + origin;
        LONGLONG seekAt = absolute > preroll ? absolute : 0;
        bool retry = seekAt != 0;
        const auto position = [&] {
            cmd.checkpoint();
            PROPVARIANT value{};
            value.vt = VT_I8;
            value.hVal.QuadPart = seekAt;
            return reader->SetCurrentPosition(GUID_NULL, value);
        };
        const auto retryEarlier = [&] {
            retry = false;
            seekAt = absolute - preroll;
            check(position());
        };
        if (!cache.empty() && cache.back().end == -1 && cache.back().start <= target &&
            target - cache.back().start < 10000) {
            // nextPositionMs rounds UP. Keep the actual 100ns start, not the rounded request.
            bestTime = cache.back().start;
            best = std::move(cache.back().sample);
            cacheBytes -= cache.back().bytes;
            cache.pop_back();
            retry = false;
        } else {
            clear();
            if (!fresh || seekAt) {
                first.Reset();
                if (FAILED(position())) {
                    if (!retry) throw E_FAIL;
                    retryEarlier();
                }
            }
        }
        fresh = false;
        for (int i = 0; i < 1200; ++i) {
            cmd.checkpoint();
            DWORD flags = 0;
            LONGLONG stamp = firstTime;
            auto decoded = first ? std::move(first) : read(cmd, flags, stamp);
            if (flags & (MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED | MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)) {
                clear();
                require(!best);
            }
            const bool ended = (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
            if (decoded && stamp >= origin) {
                const auto t = stamp - origin;
                if (t > target) {
                    if (best) {
                        remember(best, bestTime, t);
                        remember(decoded, t, -1);
                        frame.timestamp = bestTime;
                        frame.next = t;
                        return best;
                    }
                    if (!seekAt) { // Match one-shot's first-frame fallback before stream start.
                        remember(decoded, t, -1);
                        frame.timestamp = t;
                        return decoded;
                    }
                    if (!retry) break;
                    retryEarlier();
                    continue;
                }
                if (t >= bestTime) {
                    if (best && t != bestTime) remember(best, bestTime, t);
                    bestTime = t;
                    best = std::move(decoded);
                }
            }
            if (ended) {
                if (best) {
                    remember(best, bestTime, eos);
                    frame.timestamp = bestTime;
                    return best;
                }
                if (!retry) break;
                retryEarlier();
            }
        }
        throw E_FAIL;
    }
public:
    FrameDecoder(const wchar_t* path, std::wstring_view ext, HANDLE largeJob)
        : byteCap(largeJob ? 48ull << 20 : 16ull << 20) {
        require(videoExtension(ext));
        source = openLocal(path, readLimit);
        if (source->Length() > readLimit) throw Limit::Bytes;
        const auto mime = mediaMime(source.Get(), ext, &edit);
        reader = sourceReader(source.Get(), ext, mime, largeJob != nullptr, false);
        layout = configureVideo(reader.Get(), true, false, largeJob);
    }

    Result render(const FrameCommand& cmd, FrameInfo& frame, IWICImagingFactory* wic, IStream* output) {
        // Initialization is charged to the first request, as in one-shot. All MF stream
        // clones continue sharing one locked I/O budget for each subsequent request.
        if (!firstRequest) source->beginRequest(readLimit);
        firstRequest = false;
        ComPtr<IMFSample> sample;
        try { sample = select(cmd, frame); }
        catch (...) {
            // A cancelled/mid-failure decode has consumed an unknown prefix. Don't use
            // that cursor as a neighbor next time. Seek on the SAME source reader.
            clear();
            fresh = false;
            throw;
        }
        cmd.checkpoint();
        Size visible{};
        Orientation orientation{};
        auto raster = rasterizeVideo(reader.Get(), sample.Get(), layout, false, visible, orientation);
        sample.Reset();
        cmd.checkpoint();
        const auto result = encode(wic, raster, visible, output, false, orientation);
        if (frame.copy) frame.raster = std::make_unique<Raster>(std::move(raster));
        return result;
    }
};

int runFrameSession(const wchar_t* path, std::wstring_view ext, bool large) {
    try {
        const File job(startLimits(256ull << 20, INFINITE));
        auto inbox = std::make_shared<FrameInbox>();
        std::thread([inbox]{ inbox->pump(); }).detach();
        ComApartment apartment;
        checkWin(_setmode(_fileno(stdout), _O_BINARY) != -1);
        ComPtr<IWICImagingFactory> wic;
        check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
        std::unique_ptr<FrameDecoder> decoder;
        bool openFailed = false;
        for (;;) {
            auto cmd = inbox->take();
            const char* status = nullptr;
            const char* clipboard = nullptr;
            Result result{};
            FrameInfo frame;
            try {
                const auto output = cmd->parse(frame);
                cmd->checkpoint();
                require(!openFailed);
                if (!decoder) {
                    openFailed = true;
                    decoder = std::make_unique<FrameDecoder>(path, ext, large ? job.handle : nullptr);
                    openFailed = false;
                }
                ComPtr<IStream> bytes;
                check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
                result = decoder->render(*cmd, frame, wic.Get(), bytes.Get());
                cmd->checkpoint();
                // Last cancellable point precedes irreversible file/clipboard publication.
                // After commit a late cancel is a no-op, never a cancel of the next identity.
                publish(bytes.Get(), output.c_str(), [&]{ cmd->checkpoint(); });
                if (frame.raster) clipboard = copyDib(*frame.raster);
            } catch (FrameCancelled&) { status = "cancelled"; }
            catch (...) { status = cmd->cancelled.load() ? "cancelled" : (openFailed ? "fatal" : "failed"); }
            inbox->finish();
            if (status) std::printf("{\"status\":\"%s\"}\n", status);
            else {
                std::printf("{\"width\":%u,\"height\":%u,\"imageWidth\":%u,\"imageHeight\":%u,"
                    "\"format\":\"%s\",\"frameTime100ns\":%lld", result.full.w, result.full.h,
                    result.output.w, result.output.h, result.format, frame.timestamp);
                if (frame.next >= 0) std::printf(",\"nextPositionMs\":%lld", frame.next / 10000 + (frame.next % 10000 != 0));
                if (clipboard) std::printf(",\"clipboardStatus\":\"%s\"", clipboard);
                std::puts("}");
            }
            require(!std::ferror(stdout) && !std::fflush(stdout));
            if (openFailed) return 0;
        }
    } catch (...) { return 1; }
}
}
