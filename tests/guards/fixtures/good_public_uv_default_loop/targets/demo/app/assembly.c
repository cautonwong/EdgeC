/* Composition roots under targets/<product>/app/ may create the default loop. */
extern void *uv_default_loop(void);

void *demo_app_loop(void) {
    return uv_default_loop();
}
