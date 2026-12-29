// Keep the Windows text-services manager active between editor instances on the
// same UI STA. Activate on the first real show: activating during hidden startup
// can itself show a system input indicator on a non-input desktop.
use std::cell::Cell;
use windows::Win32::{
    Foundation::{LPARAM, LRESULT, WPARAM},
    System::{Com::{CLSCTX_INPROC_SERVER, CoCreateInstance}, Ole::{OleInitialize, OleUninitialize},
        LibraryLoader::{LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32}, Threading::GetCurrentThreadId},
    UI::{TextServices::{CLSID_TF_ThreadMgr, ITfThreadMgrEx, TF_TMAE_NOACTIVATEKEYBOARDLAYOUT},
        WindowsAndMessaging::{CWPSTRUCT, CallNextHookEx, GetClassNameW, HHOOK, SetWindowsHookExW,
            UnhookWindowsHookEx, WH_CALLWNDPROC, WM_SHOWWINDOW}},
};

thread_local! {
    static HOOK: Cell<Option<HHOOK>> = const { Cell::new(None) };
    static ACTIVE: Cell<Option<ITfThreadMgrEx>> = const { Cell::new(None) };
}

unsafe extern "system" fn first_show(code: i32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    if code >= 0 && lp.0 != 0 {
        // CWPSTRUCT comes from USER32 for this thread only; don't inspect IPC payloads.
        let msg = unsafe { &*(lp.0 as *const CWPSTRUCT) };
        if msg.message == WM_SHOWWINDOW && msg.wParam.0 != 0 {
            let mut class = [0u16; 32];
            let len = unsafe { GetClassNameW(msg.hwnd, &mut class) };
            if class[..len as usize].iter().copied().eq("NshWindow".encode_utf16()) {
                if let Some(hook) = HOOK.take() {
                    unsafe { let _ = UnhookWindowsHookEx(hook); }
                    if let Ok(manager) = unsafe { CoCreateInstance::<_, ITfThreadMgrEx>(
                        &CLSID_TF_ThreadMgr, None, CLSCTX_INPROC_SERVER) } {
                        let mut client = 0;
                        if unsafe { manager.ActivateEx(&mut client, TF_TMAE_NOACTIVATEKEYBOARDLAYOUT) }.is_ok() {
                            ACTIVE.set(Some(manager));
                        }
                    }
                }
            }
        }
    }
    unsafe { CallNextHookEx(None, code, wp, lp) }
}

pub struct TextApartment(Option<windows::Win32::Foundation::HMODULE>);
impl TextApartment {
    pub fn resident() -> Option<Self> {
        if !matches!(std::env::var("FLASHPEEK_RESIDENT").as_deref(), Ok("prewarm" | "renew" | "1")) ||
            std::env::var_os("FLASHPEEK_LAUNCH").is_none() { return None; }
        unsafe {
            OleInitialize(None).ok()?;
            // Map only the system editor library; do not create an input context while hidden.
            let library = LoadLibraryExW(windows::core::w!("msftedit.dll"), None, LOAD_LIBRARY_SEARCH_SYSTEM32).ok();
            HOOK.set(SetWindowsHookExW(WH_CALLWNDPROC, Some(first_show), None, GetCurrentThreadId()).ok());
            Some(Self(library))
        }
    }
}
impl Drop for TextApartment {
    fn drop(&mut self) {
        unsafe {
            if let Some(hook) = HOOK.take() { let _ = UnhookWindowsHookEx(hook); }
            if let Some(manager) = ACTIVE.take() { let _ = manager.Deactivate(); }
            if let Some(dll) = self.0.take() { let _ = windows::Win32::Foundation::FreeLibrary(dll); }
            OleUninitialize();
        }
    }
}
