// NSH has no fs.watch. Keep its filesystem/process grants unchanged: an optional
// read-only native observer watches *protocol names*, not source files. One per
// cold Runner, regardless of how many requests/operations it serves.
unsigned long long processBirth(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
    return (static_cast<unsigned long long>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

struct ObserverEnvironment {
    LPWCH block;
    explicit ObserverEnvironment(bool wanted) : block(wanted ? GetEnvironmentStringsW() : nullptr) {}
    ~ObserverEnvironment() { if (block) FreeEnvironmentStringsW(block); }
    ObserverEnvironment(const ObserverEnvironment&) = delete;
    ObserverEnvironment& operator=(const ObserverEnvironment&) = delete;
};

bool startChangeHints(const std::wstring& launcher, HANDLE process, DWORD pid, LPWCH environment, bool replacement=false) {
    const auto birth = processBirth(process);
    if (!birth || GetProcessId(process) != pid) return false;
    auto command = quoteArgument(launcher) + (replacement ? L" --internal-idle-replace " : L" --internal-request-hints ") +
        std::to_wstring(pid) + L" " + std::to_wstring(birth);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION observer{};
    if (CreateProcessW(launcher.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
            environment, nullptr, &si, &observer)) {
        CloseHandle(observer.hThread);
        CloseHandle(observer.hProcess);
        return true;
    }
    return false;
}

template<class Wake>
int observeFileNames(const std::wstring& root, HANDLE stop, Wake wake, HANDLE armed = nullptr,
                     std::function<void()> idle = {}) {
    Handle dir(CreateFileW(root.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (dir.value == INVALID_HANDLE_VALUE || !event.value) return 1;
    DWORD buffer[4096];
    HANDLE signals[]{stop, event.value};
    while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        OVERLAPPED io{}; io.hEvent = event.value;
        ResetEvent(event.value);
        if (!ReadDirectoryChangesW(dir.value, buffer, sizeof(buffer), TRUE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE, nullptr, &io, nullptr)) break;
        if (armed) { SetEvent(armed); armed = nullptr; }
        DWORD bytes = 0;
        auto signal = WaitForMultipleObjects(2, signals, FALSE, idle ? 2100 : INFINITE);
        if (signal == WAIT_TIMEOUT) {
            idle(); // Keep this OVERLAPPED read armed; never miss a result during the idle check.
            signal = WaitForMultipleObjects(2, signals, FALSE, INFINITE);
        }
        if (signal != WAIT_OBJECT_0 + 1) {
            CancelIoEx(dir.value, &io);
            GetOverlappedResult(dir.value, &io, &bytes, TRUE);
            break;
        }
        if (!GetOverlappedResult(dir.value, &io, &bytes, FALSE)) break;
        bool relevant = !bytes; // Overflow: no guessing which result changed.
        for (DWORD at = 0; !relevant && at < bytes;) {
            const auto record = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(reinterpret_cast<const BYTE*>(buffer) + at);
            auto name = std::wstring_view(record->FileName, record->FileNameLength / sizeof(wchar_t));
            name.remove_prefix(name.rfind(L'\\') + 1);
            constexpr std::wstring_view result = L"-result.json";
            relevant = name == L"request.previewreq" || name == L"cancelled" || name == L"pdf-text.json" || name == L"focus-offer" ||
                (name.size() > result.size() && name.substr(name.size() - result.size()) == result);
            if (!record->NextEntryOffset) break;
            at += record->NextEntryOffset;
        }
        if (relevant) wake();
    }
    return 0;
}

#ifndef PREVIEW_LAUNCHER_TEST
int observeRequestChanges(const std::wstring& runner, DWORD pid, unsigned long long birth) {
    Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_INFORMATION, FALSE, pid));
    if (!process.value || !birth || processBirth(process.value) != birth || !isRunner(pid, runner)) return 1;
    const auto data = knownFolder(FOLDERID_RoamingAppData), app = data + L"\\dev.flashpeek.windows", root = app + L"\\requests";
    if (data.empty() || !plainDirectory(app) || !plainDirectory(root)) return 1;
    auto hint = instancePacket(L"--preview-files-changed", false);
    FILETIME attempted{};
    const auto installed=runner.substr(0,runner.rfind(L'\\')+1);
    return observeFileNames(root, process.value, [&] {
        if (const auto window = findReceiver(runner, pid)) sendInstance(window, hint);
    }, nullptr, [&] {
        FILETIME stamp{};
        if (residentListener(installed) && idleCandidate(runner,root,process.value,pid,findReceiver(runner,pid),&stamp) &&
            CompareFileTime(&attempted,&stamp)!=0) {
            attempted=stamp;
            startChangeHints(installed+L"FlashPeek.exe",process.value,pid,nullptr,true);
        }
    });
}
#endif
