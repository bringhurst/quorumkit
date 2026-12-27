//! How long can an application borrow a packet? The C handle owns each
//! output through the current event. Copy any bytes the host needs later.

use std::ffi::c_void;
use std::ptr::NonNull;

#[repr(C)]
pub(crate) struct Bytes {
    data: *const u8,
    size: usize,
}

impl Bytes {
    pub(crate) fn borrow(data: &[u8]) -> Self {
        Self {
            data: data.as_ptr(),
            size: data.len(),
        }
    }

    // Pass the handle that returned these bytes. Keep it idle until
    // the borrow ends. A zero-length value can have a null pointer.
    pub(crate) unsafe fn view(self, _owner: &NonNull<c_void>) -> &[u8] {
        if self.size == 0 {
            return &[];
        }

        // SAFETY: The caller holds the handle that owns these contiguous
        // initialized bytes. Each C API limits outputs to less than isize::MAX.
        unsafe { std::slice::from_raw_parts(self.data, self.size) }
    }
}
