// Same release host and sandbox as the packaged NSH 0.7.2 runner. The limits
// apply to reusable cache entries, not to the file size or a live view's lease.
#![windows_subsystem = "windows"]

mod shadow;
mod text_apartment;

const DECODED: usize = 4 << 20;
const ENCODED: usize = 2 << 20;

fn main() -> std::process::ExitCode {
    nsh_core::image::budget().set_limit(DECODED);
    nsh_core::image::loader::loader().set_encoded_limit(ENCODED);
    nsh_platform_windows::set_ui_sets(vec![nsh_base::registry()]);
    let _text = text_apartment::TextApartment::resident();
    if let Ok(slot) = std::env::var("FLASHPEEK_RESERVE_SLOT") {
        return shadow::run(&slot).unwrap_or(std::process::ExitCode::FAILURE);
    }
    nsh_windows_app::main()
}

#[cfg(test)]
mod tests {
    use super::*;
    use nsh_core::image::{Budget, MemoryCache};

    #[test]
    fn an_oversized_preview_survives_until_its_last_window_releases_it() {
        let budget = Budget::new(DECODED);
        let cache = MemoryCache::new(&budget);
        let page = cache.insert("page", 1, 3 << 20);
        cache.add_cost(&"page", 3 << 20); // Native GPU copy of the leased pixels.
        let comparison = page.clone();
        drop(page);
        assert!(cache.contains(&"page"));
        drop(comparison);
        assert_eq!(budget.used(), 0);
    }
}
