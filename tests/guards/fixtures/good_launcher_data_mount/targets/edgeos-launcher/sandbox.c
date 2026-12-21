#include <sys/mount.h>

int setup_data_dir(const launch_spec_t *spec) {
    return mount(NULL, spec->data_dir, NULL,
                 MS_BIND | MS_REMOUNT | MS_NOEXEC | MS_NOSUID | MS_NODEV, NULL);
}
