// Private receiver for an idle replacement. Read the SAME installed bundle,
// signed update selection and sandboxed data directory as the ordinary host.
// No new file association / login item, nor a second public receiver until
// the launcher commits the handoff. Slot names and the package path are fixed.
use std::{path::PathBuf, process::ExitCode};
use nsh_platform_windows::{AppOptions, AppSource, Appearance, AssetBase, Bundle, Limits};
use windows::{core::HSTRING, Win32::{Foundation::{CloseHandle,HANDLE}, System::Threading::CreateMutexW}};

struct OrdinaryMarker(HANDLE);
impl Drop for OrdinaryMarker {
    fn drop(&mut self) { unsafe { let _ = CloseHandle(self.0); } }
}

pub fn run(slot: &str) -> Option<ExitCode> {
    if !matches!(slot, "a" | "b") || std::env::args_os().len() != 1 ||
        std::env::var_os("NSH_APP_DIR").is_some() ||
        std::env::var("FLASHPEEK_RESIDENT").as_deref() != Ok("renew") { return None; }
    let dir: PathBuf = std::env::current_exe().ok()?.parent()?.join("nsh");
    let manifest: serde_json::Value = serde_json::from_slice(&std::fs::read(dir.join("app.json")).ok()?).ok()?;
    let id = manifest["id"].as_str()?;
    if id.len() > 128 || !id.bytes().all(|c| c.is_ascii_alphanumeric() || matches!(c,b'.'|b'-')) ||
        manifest["singleInstance"].as_bool() != Some(true) { return None; }
    // Keep the normal NSH mutex alive when the outgoing process exits:
    // a legacy launch must still forward rather than starting as a first instance.
    let mutex = HSTRING::from(format!("Local\\nsh-app-{id}"));
    let _marker = OrdinaryMarker(unsafe { CreateMutexW(None, false, &mutex) }.ok()?);
    let data_dir = nsh_engine::resolve_data_dir(manifest["dataDir"].as_str()?)?;
    // SAFETY: only the bytecode adjacent to the installed binary, as in nsh_windows_app::main.
    let bundle = unsafe { Bundle::read_trusted(&dir.join("bundle.nshc")) }.ok()?;
    let launch = nsh_engine::updates::launch(bundle,&dir,nsh_engine::support_dir().as_deref());
    let icon=dir.join("icon.ico");
    // Match the ordinary NSH host's packaged-manifest appearance.
    let appearance = match manifest["appearance"].as_str() {
        Some("light") => Appearance::Light,
        Some("dark") => Appearance::Dark,
        _ => Appearance::System,
    };
    let mut logging=nsh_engine::logging::LogOptions::default();
    logging.directory=nsh_engine::logging::log_directory(id,Some(&data_dir),None);
    nsh_engine::logging::install(logging);
    let options=AppOptions {
        app_id:format!("{id}.reserve-{slot}"), title:manifest["name"].as_str()?.into(),
        data_dir:Some(data_dir), asset_base:Some(AssetBase::Directory(launch.assets)),
        icon:icon.is_file().then_some(icon), single_instance:true, appearance,
        limits:Limits::standalone(), ..Default::default()
    };
    Some(nsh_platform_windows::run_app(AppSource::Bundle(launch.bundle),options))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unrecognized_slot_cannot_open_a_bundle_or_create_an_instance() {
        for slot in ["", "primary", "A", "../a", "a/b"] {
            assert!(run(slot).is_none());
        }
    }
}
