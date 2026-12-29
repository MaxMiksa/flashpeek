struct FrameInfo {
    LONGLONG positionMs = -1, timestamp = -1, next = -1;
    bool copy = false;
    std::unique_ptr<Raster> raster;
};

ComPtr<IMFSample> seekFrame(IMFSourceReader* reader, DWORD video, FrameInfo& frame, LONGLONG editOffset) {
    ComPtr<IMFSample> first;
    LONGLONG firstTime = 0, origin = 0;
    if (editOffset > 0) {
        for (int i = 0; i < 24 && !first; ++i) {
            DWORD flags = 0;
            check(reader->ReadSample(video, 0, nullptr, &flags, &firstTime, &first));
            require(!(flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)));
        }
        require(bool(first));
        if (firstTime >= editOffset - 1000 && firstTime <= editOffset + 1000) origin = firstTime;
    }
    const auto target = frame.positionMs * 10000 + origin;
    PROPVARIANT time{};
    time.vt = VT_I8;
    constexpr LONGLONG preroll = 2000000;
    bool canRetry = target > preroll;
    const auto seek = [&](LONGLONG at) {
        time.hVal.QuadPart = at;
        return reader->SetCurrentPosition(GUID_NULL, time);
    };
    const auto seekWithPreroll = [&] {
        canRetry = false;
        check(seek(target - preroll));
    };
    if (canRetry) {
        first.Reset();
        // Seeking early can land in the previous GOP even when the target
        // is just after a keyframe. Let MF pick the keyframe at the target,
        // or use preroll if the source rejects that position (e.g. EOF).
        if (FAILED(seek(target))) seekWithPreroll();
    }
    ComPtr<IMFSample> sample;
    for (int i = 0; i < 1200; ++i) {
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> decoded;
        if (first) { decoded = std::move(first); timestamp = firstTime; }
        else check(reader->ReadSample(video, 0, nullptr, &flags, &timestamp, &decoded));
        require(!(flags & MF_SOURCE_READERF_ERROR));
        // Some decoders announce their negotiated NV12 layout on the first
        // output. Only reject a type change once a frame is being retained.
        require(!sample || !(flags & (MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED |
            MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)));
        const bool pastTarget = decoded && timestamp > target;
        const bool ended = flags & MF_SOURCE_READERF_ENDOFSTREAM;
        if (pastTarget) {
            if (sample) { frame.next = timestamp - origin; return sample; }
            if (!time.hVal.QuadPart) { frame.timestamp = timestamp - origin; return decoded; }
        } else if (decoded) {
            if (timestamp >= origin && (!sample || timestamp - origin >= frame.timestamp)) {
                sample = decoded;
                frame.timestamp = timestamp - origin;
            }
        }
        if (!pastTarget && !ended) continue;
        if (ended && (sample || !canRetry)) return sample;
        if (!canRetry) break;
        // Some sources land after the target. Retry once with preroll,
        // counting both attempts against the same sample cap.
        seekWithPreroll();
    }
    throw E_FAIL;
}

const char* copyDib(const Raster& raster) {
    const UINT stride = (raster.stride + 3) & ~3u;
    const SIZE_T length = sizeof(BITMAPINFOHEADER) + stride * raster.size.h;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, length);
    if (!memory) return "failed";
    const char* status = "failed";
    if (auto* bytes = static_cast<BYTE*>(GlobalLock(memory))) {
        BITMAPINFOHEADER header{};
        header.biSize = sizeof(header);
        header.biWidth = static_cast<LONG>(raster.size.w);
        header.biHeight = static_cast<LONG>(raster.size.h);
        header.biPlanes = 1;
        header.biBitCount = 24;
        header.biCompression = BI_RGB;
        header.biSizeImage = stride * raster.size.h;
        std::memcpy(bytes, &header, sizeof(header));
        for (UINT y = 0; y < raster.size.h; ++y)
            std::memcpy(bytes + sizeof(header) + stride * (raster.size.h - 1 - y),
                raster.pixels.data() + raster.stride * y, raster.stride);
        GlobalUnlock(memory);
        // A message-only owner never shows a desktop window.
        if (auto owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr)) {
            if (OpenClipboard(owner)) {
                if (EmptyClipboard() && SetClipboardData(CF_DIB, memory)) {
                    memory = nullptr;
                    status = "ok";
                }
                CloseClipboard();
            } else status = "busy";
            DestroyWindow(owner);
        }
    }
    if (memory) GlobalFree(memory);
    return status;
}
