extern void *uv_default_loop(void);

void *bad_library_loop(void) {
    return uv_default_loop();
}
