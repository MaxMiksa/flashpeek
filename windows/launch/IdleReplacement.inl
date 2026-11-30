// Shared by simultaneous deliveries. Only the (short, non-blocking) publication
// of two HWND properties takes a writer lease, never process startup or IPC.
constexpr wchar_t idleEpoch[] = L"FlashPeek.Launcher.LastDispatch.v3";
constexpr wchar_t deferredObserver[] = L"FlashPeek.Launcher.DeferredHints.v1";
struct RouteLease {
    Handle file;
    explicit RouteLease(const std::wstring& root, bool writer, bool valid=true) : file(!valid ? INVALID_HANDLE_VALUE : CreateFileW((root+L"\\route.lease").c_str(),
        GENERIC_READ|GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT, nullptr)) {
        BY_HANDLE_FILE_INFORMATION info{}; OVERLAPPED range{};
        if (file.value == INVALID_HANDLE_VALUE) return;
        const auto deadline = GetTickCount64() + 150;
        if (GetFileInformationByHandle(file.value,&info) &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) &&
            info.nNumberOfLinks == 1) {
            do {
                if (LockFileEx(file.value, LOCKFILE_FAIL_IMMEDIATELY | (writer ? LOCKFILE_EXCLUSIVE_LOCK : 0),
                               0, 1, 0, &range)) return;
                if (writer || GetLastError() != ERROR_LOCK_VIOLATION) break;
                Sleep(1);
            } while (GetTickCount64() < deadline);
        }
        CloseHandle(file.value);
        file.value = INVALID_HANDLE_VALUE;
    }
    explicit operator bool() const {return file.value!=INVALID_HANDLE_VALUE;}
};

#ifndef PREVIEW_LAUNCHER_TEST
bool alone(HWND receiver) {
    for(HWND other=nullptr;(other=FindWindowExW(nullptr,other,L"NshWindow",nullptr));)
        if(other!=receiver && compatibleRunner(other)) return false;
    return true;
}

bool idleCandidate(const std::wstring& runner,const std::wstring& root,HANDLE process,DWORD pid,
                   HWND receiver,FILETIME* stamp=nullptr) {
    if(!primaryReceiver(receiver,pid) || !alone(receiver) || findViewer(runner,pid) ||
       WaitForSingleObject(process,0)!=WAIT_TIMEOUT) return false;
    FILETIME birth{},exit{},kernel{},user{},written{},now{};
    if(!GetProcessTimes(process,&birth,&exit,&kernel,&user) ||
       readRunnerMarker(root+L"\\resident-"+std::to_wstring(pid),birth,&written)!=pid) return false;
    GetSystemTimePreciseAsFileTime(&now);
    ULARGE_INTEGER n{},w{}; n.LowPart=now.dwLowDateTime; n.HighPart=now.dwHighDateTime;
    w.LowPart=written.dwLowDateTime;w.HighPart=written.dwHighDateTime;
    if(n.QuadPart < w.QuadPart+18000000) return false;
    if(stamp) *stamp=written;
    PROCESS_MEMORY_COUNTERS_EX mem{};mem.cb=sizeof(mem);
    return K32GetProcessMemoryInfo(process,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem)) &&
        mem.PrivateUsage>110000000;
}

HWND hiddenSlot(const std::wstring& channel,DWORD pid){
    for(HWND w=nullptr;(w=FindWindowExW(nullptr,w,L"NshWindow",nullptr));){
        DWORD owner=0;
        if(GetWindowThreadProcessId(w,&owner) && owner==pid && !IsWindowVisible(w) && GetPropW(w,channel.c_str()))return w;
    }
    return nullptr;
}

bool replaceIdle(const std::wstring& installed,const std::wstring& root,const std::wstring& data,
                 HANDLE old,DWORD pid){
    const auto runner=installed+L"FlashPeek.Runner.exe";
    const HWND original=findReceiver(runner,pid);
    FILETIME epoch{};
    if(!residentListener(installed) || !idleCandidate(runner,root,old,pid,original,&epoch) ||
        GetEnvironmentVariableW(L"NSH_APP_DIR",nullptr,0))return false;
    const auto dispatch=GetPropW(original,idleEpoch);
    const std::wstring prefix=std::wstring(runnerChannel)+L".reserve-";
    const auto slot=GetPropW(original,(prefix+L"a").c_str()) ? L"b" : L"a";
    const auto channel=prefix+slot;
    const auto token=std::to_wstring(GetCurrentProcessId());
    const auto pidFile=root+L"\\runner-"+token;
    Handle identity(CreateFileW(pidFile.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE,nullptr));
    if(identity.value==INVALID_HANDLE_VALUE)return false;
    const auto local=knownFolder(FOLDERID_LocalAppData);
    if(local.empty() || !SetEnvironmentVariableW(L"HOME",local.c_str()) || !SetEnvironmentVariableW(L"USERPROFILE",data.c_str()) ||
        !SetEnvironmentVariableW(L"FLASHPEEK_LAUNCH",token.c_str()) || !SetEnvironmentVariableW(L"FLASHPEEK_RESIDENT",L"renew") ||
        !SetEnvironmentVariableW(L"FLASHPEEK_RESERVE_SLOT",slot)) return false;
    configureFocusRelay(installed);
    auto command=quoteArgument(runner); STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION child{};
    if(!CreateProcessW(runner.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED|CREATE_NO_WINDOW,
                       nullptr,installed.c_str(),&si,&child))return false;
    Handle process(child.hProcess),thread(child.hThread);
    const auto id=std::to_string(child.dwProcessId);
    DWORD bytes=0; bool committed=false;
    FILETIME birth{},exit{},kernel{},user{};
    HWND spare=nullptr;
    if(WriteFile(identity.value,id.data(),static_cast<DWORD>(id.size()),&bytes,nullptr) && bytes==id.size() &&
       GetProcessTimes(process.value,&birth,&exit,&kernel,&user) && ResumeThread(thread.value)!=DWORD(-1)){
        const auto marker=root+L"\\resident-"+std::to_wstring(child.dwProcessId);
        const auto deadline=GetTickCount64()+5000;
        do {
            if(GetPropW(original,idleEpoch)!=dispatch || !residentListener(installed) ||
               !exists(root+L"\\resident-"+std::to_wstring(pid)))break;
            spare=hiddenSlot(channel,child.dwProcessId);
            if(spare && readRunnerMarker(marker,birth)==child.dwProcessId){
                // Realize the successor's native drawing surface without showing,
                // enabling or focusing it. Never hold the routing writer while painting.
                for (HWND h=nullptr; (h=FindWindowExW(nullptr,h,L"NshWindow",nullptr));) {
                    DWORD owner=0;
                    if (h!=spare && GetWindowThreadProcessId(h,&owner) && owner==child.dwProcessId && !IsWindowVisible(h))
                        SendMessageTimeoutW(h,WM_PAINT,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,100,nullptr);
                }
                RouteLease publish(root,true); FILETIME current{};
                if(!publish || !idleCandidate(runner,root,old,pid,original,&current) ||
                   CompareFileTime(&epoch,&current)!=0 || GetPropW(original,idleEpoch)!=dispatch ||
                   !residentListener(installed) || WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT)break;
                const auto owner=ULongToHandle(child.dwProcessId);
                if(SetPropW(spare,primaryProperty,owner) && SetPropW(spare,deferredObserver,owner) &&
                   SetPropW(spare,runnerChannel,ULongToHandle(1))){
                    if(RemovePropW(original,runnerChannel))committed=true;
                    else RemovePropW(spare,runnerChannel);
                }
                break;
            }
        } while(GetTickCount64()<deadline && WaitForSingleObject(process.value,10)==WAIT_TIMEOUT);
    }
    if(committed){
        auto retire=instancePacket(L"--preview-retire-idle",false);
        sendInstance(original,retire); // Only the old UI can authorize its own idle exit.
    } else {
        // Our unpublished child has never been on the product request channel.
        // Prefer normal shutdown (including marker cleanup) when its UI exists.
        auto retire=instancePacket(L"--preview-retire-idle",false);
        if(!spare || !sendInstance(spare,retire) || WaitForSingleObject(process.value,500)!=WAIT_OBJECT_0)
            TerminateProcess(process.value,1);
        DeleteFileW((root+L"\\resident-"+std::to_wstring(child.dwProcessId)).c_str());
    }
    return committed;
}
#endif
