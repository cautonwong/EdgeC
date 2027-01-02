#ifndef EDGEOS_LAUNCHER_CGROUP_DELEGATE_H
#define EDGEOS_LAUNCHER_CGROUP_DELEGATE_H

/** mkdir -p for the socket dir and cgroup leaf paths. */
int launcher_mkdir_p(const char *path);

/**
 * Under systemd Delegate=yes, move the launcher into <cgroup_root>/daemon and
 * enable +memory +pids +cpu top-down on <cgroup_root> and <cgroup_root>/edgeos.
 * Returns 0 when the root is not a real cgroupfs or delegation succeeded.
 */
int launcher_cgroup_delegate(const char *cgroup_root);

#endif
