// Purpose: Keep a screenshot readable while the OCR workbench uses its path.
// Entry: borrow_screenshot
// Scope: Windows local PNG handoff, no IPC or deletion authority.
// Ownership: Workbench holds only a read handle and its shared lock.
// Thread: UI thread, nonblocking lock acquisition.
// Failure: A missing or unrecognized hint falls back to ordinary image handling.

use std::cell::Cell;
use std::fs::File;
use std::os::windows::fs::{MetadataExt, OpenOptionsExt};
use std::path::Path;

pub(super) struct Screenshot(Cell<Option<File>>);

impl Screenshot {
    pub(super) fn is_held(&self) -> bool {
        let file = self.0.take();
        let held = file.is_some();
        self.0.set(file);
        held
    }

    // Called synchronously for the current path only, never by a cached callback.
    pub(super) fn release_after_decode_failure(&self) {
        self.0.take();
    }
}

pub(super) fn borrow_screenshot(path: &Path) -> Option<Screenshot> {
    // A filename is only a hint to try a read lease. Even a perfect imitation
    // gives us no right to write, rename or remove any file.
    let name = path.file_name()?.to_str()?;
    let guid = name
        .strip_prefix("CoopTools-Snip-{")
        .or_else(|| name.strip_prefix("CoopTools-Snip-Translate-{"))?
        .strip_suffix("}.png")?;

    if guid.len() != 36
        || !guid.bytes().enumerate().all(|(i, b)| match i {
            8 | 13 | 18 | 23 => b == b'-',
            _ => b.is_ascii_hexdigit(),
        })
    {
        return None;
    }
    const OPEN_REPARSE_POINT: u32 = 0x0020_0000;
    const TEMPORARY: u32 = 0x100;
    const REPARSE_POINT: u32 = 0x400;
    let file = File::options().read(true).custom_flags(OPEN_REPARSE_POINT).open(path).ok()?;
    let info = file.metadata().ok()?;
    if !info.is_file() || info.file_attributes() & (TEMPORARY | REPARSE_POINT) != TEMPORARY {
        return None;
    }
    file.try_lock_shared().ok()?;
    Some(Screenshot(Cell::new(Some(file))))
}
