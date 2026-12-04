int sandbox(void) { return mount(NULL, "/", NULL, MS_BIND | MS_REMOUNT | MS_RDONLY, NULL); }
