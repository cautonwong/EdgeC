/* Stage 8 (iems waiver debt, shrink-only): discard unwind tables that
 * arrive via prebuilt static archives in .local (sqlite3/curl/paho/
 * quickjs/libuv/cjson), which cannot be recompiled with
 * -fno-asynchronous-unwind-tables the way first-party code and the
 * vendored open62541 objects were in Stage 7. Measured on iems x86_64
 * coverage caliber: .eh_frame + .eh_frame_hdr = 225 KiB of the
 * stripped binary. The tree is C-only (no exceptions, no
 * pthread_cancel/backtrace in first-party code), so these tables are
 * dead weight in production configs; sanitizer builds never get this
 * script (see top-level CMakeLists.txt) and keep usable stack traces.
 * Supplementary script: INSERT AFTER keeps the default layout. */
SECTIONS { /DISCARD/ : { *(.eh_frame) *(.eh_frame_hdr) } } INSERT AFTER .rodata;
