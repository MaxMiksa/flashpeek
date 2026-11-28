#define PREVIEW_LAUNCHER_TEST
#include "../launch/PreviewLauncher.cpp"
#include <cstdio>

int main() {
    const std::wstring root = LR"(C:\Users\Example User\AppData\Roaming\dev.bettercodex.workspace-preview\requests\)";
    const std::wstring id = L"01234567-89ab-4cde-8123-456789abcdef";
    const auto file = root + id + L"\\request.bcpreview";
    const auto shell = root + L"windows\\" + id + L"\\request.bcpreview";
    auto slash = shell;
    for (auto& c : slash) if (c == L'\\') c = L'/';
    const auto dismiss = std::wstring(dismissFlag);
    Request out{};
    const bool ok = parse(root, file, L"", 1, out) && out.path == file && !out.dismiss && !out.space &&
        parse(root, slash, L"", 1, out) && out.path == shell &&
        parse(root, dismiss + file, L"", 1, out) && out.dismiss && !out.space &&
        parse(root, dismiss + shell, L"--space", 2, out) && out.path == shell && out.dismiss && out.space &&
        !parse(root, file, L"--space", 2, out) && !parse(root, dismiss + file, L"--unknown", 2, out) &&
        !parse(root, L"", L"", 0, out) && !parse(root, root + L"..\\" + id + L"\\request.bcpreview", L"", 1, out) &&
        !parse(root, file + L":stream", L"", 1, out) &&
        !parse(root, L"D:\\elsewhere\\" + id + L"\\request.bcpreview", L"", 1, out);
    if (!ok) return 1;
    std::puts("Launcher argument and staging scope: 10 passed.");
}
