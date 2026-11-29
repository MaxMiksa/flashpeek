#define PREVIEW_LAUNCHER_TEST
#include "../launch/PreviewLauncher.cpp"
#include <cstdio>

bool terminalMarkers() {
    wchar_t temp[MAX_PATH]{}, name[MAX_PATH]{};
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"pvt", 0, name) ||
        !DeleteFileW(name) || !CreateDirectoryW(name, nullptr)) return false;
    const auto folder = std::wstring(name) + L"\\";
    const auto recycle = folder + L"recycle", cancelled = folder + L"cancelled";
    const auto touch = [](const std::wstring& path) {
        const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        return file != INVALID_HANDLE_VALUE && CloseHandle(file);
    };
    const bool ok = !terminal(folder, false) && touch(recycle) && terminal(folder, false) && !terminal(folder, true) &&
        touch(cancelled) && terminal(folder, false) && terminal(folder, true);
    DeleteFileW(recycle.c_str());
    DeleteFileW(cancelled.c_str());
    RemoveDirectoryW(name);
    return ok && terminal(folder, false);
}

int main() {
    const std::wstring root = LR"(C:\Users\Example User\AppData\Roaming\dev.preview.windows\requests\)";
    const std::wstring id = L"01234567-89ab-4cde-8123-456789abcdef";
    const auto file = root + id + L"\\request.previewreq";
    const auto shell = root + L"windows\\" + id + L"\\request.previewreq";
    const auto cliRequest = root + L"cli\\" + id + L"\\request.previewreq";
    const auto shellV2 = root + L"windows\\v2\\" + id + L"\\request.previewreq";
    const auto cliV2 = root + L"cli\\v2\\" + id + L"\\request.previewreq";
    auto slash = shell;
    for (auto& c : slash) if (c == L'\\') c = L'/';
    const auto dismiss = std::wstring(dismissFlag);
    Request out{};
    const bool ok = parse(root, file, L"", 1, out) && out.path == file && !out.dismiss && !out.space &&
        parse(root, slash, L"", 1, out) && out.path == shell &&
        parse(root, dismiss + file, L"", 1, out) && out.dismiss && !out.space &&
        parse(root, dismiss + shell, L"--space", 2, out) && out.path == shell && out.dismiss && out.space &&
        parse(root, cliRequest, L"", 1, out) && out.path == cliRequest && !out.dismiss && !out.space &&
        parse(root, cliV2, L"", 1, out) && out.path == cliV2 && !out.dismiss && !out.space &&
        parse(root, dismiss + shellV2, L"--space", 2, out) && out.path == shellV2 && out.dismiss && out.space &&
        !parse(root, root + L"v2\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, root + L"cli\\v3\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, root + L"cli\\windows\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, file, L"--space", 2, out) && !parse(root, dismiss + file, L"--unknown", 2, out) &&
        !parse(root, L"", L"", 0, out) && !parse(root, root + L"..\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, file + L":stream", L"", 1, out) &&
        !parse(root, L"D:\\elsewhere\\" + id + L"\\request.previewreq", L"", 1, out);
    if (!ok) return 1;
    if (!protocolArgument(file) || !protocolArgument(slash) || !protocolArgument(cliRequest) ||
        !protocolArgument(dismiss + shell) || !protocolArgument(L"D:\\foreign\\request.PREVIEWREQ") ||
        protocolArgument(L".\\file.previewreq") || protocolArgument(L"--version") || protocolArgument(L"D:\\file.txt") ||
        quoteArgument(L"a b\\") != L"\"a b\\\\\"" || quoteArgument(L"a\"b") != L"\"a\\\"b\"") return 1;
    if (!terminalMarkers()) return 1;
    std::puts("Launcher argument, staging scope, recycle and cancellation tests passed.");
}
