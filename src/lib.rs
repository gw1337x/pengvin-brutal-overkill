//! Modified by gw1337x, 2026-12-21: entry point of the Brutal Overkill fork.
//!
//! Overkill VI for PengVIn. All of the mod is in port/, as in its own repository.

use std::ffi::c_void;

unsafe extern "C" {
    fn overkill_mod_entry(host: *const c_void, callbacks: *mut c_void) -> bool;
}

/// # Safety
/// Called by PengVIn, with the host and callback tables of its mod ABI.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pengvin_mod_entry(host: *const c_void, callbacks: *mut c_void) -> bool {
    // SAFETY: both tables are passed on as they came; the C++ side checks their version and sizes.
    unsafe { overkill_mod_entry(host, callbacks) }
}
