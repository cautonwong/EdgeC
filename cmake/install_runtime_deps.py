#!/usr/bin/env python3
"""install_runtime_deps.py - bundle private .local shared libraries into prefix/lib.

Invoked from cmake/EdgePackaging.cmake at install/CPack time. Walks the
installed ELF binaries (bin/ and libexec/edgeos/), reads their DT_NEEDED
entries with readelf, and copies any dependency found in the selected
.local/<platform>/lib directory into <prefix>/lib. Symlink chains are copied
as symlinks (the real payload is copied once, mode 0644) so SONAME links such
as libddsc.so.11 -> libddsc.so.11.0.1 survive packaging.

A needed library missing from both the local prefix and the target system
library directories is a fatal error naming the platform prefix searched, so
an arm64 cross build can never silently ship an x86_64 or incomplete bundle.
"""

import argparse
import glob
import os
import re
import shutil
import subprocess
import sys

PREFIX = "[EdgePackaging]"
SYSTEM_SONAME_RE = re.compile(
    r"^(?:libc\.so\.6|libm\.so\.6|libdl\.so\.2|libpthread\.so\.0|librt\.so\.1|"
    r"libssl\.so\.3|libcrypto\.so\.3|ld-linux-[^/]+\.so\.\d+)$")


def log(message):
    print(f"{PREFIX} {message}")


def fail(message):
    print(f"{PREFIX} FATAL: {message}", file=sys.stderr)
    return 1


def is_elf(path):
    try:
        with open(path, "rb") as handle:
            return handle.read(4) == b"\x7fELF"
    except OSError:
        return False


def elf_dynamic(path):
    proc = subprocess.run(
        ["readelf", "-d", path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"readelf failed for {path}: {proc.stderr.strip()}")
    needed = []
    soname = None
    for line in proc.stdout.splitlines():
        if "(NEEDED)" in line and "[" in line and "]" in line:
            needed.append(line.split("[", 1)[1].split("]", 1)[0])
        elif "(SONAME)" in line and "[" in line and "]" in line:
            soname = line.split("[", 1)[1].split("]", 1)[0]
    return needed, soname


def installed_elfs(prefix):
    found = []
    for relative in ("bin", "libexec/edgeos"):
        root = os.path.join(prefix, relative)
        if not os.path.isdir(root):
            continue
        for dirpath, _dirnames, filenames in os.walk(root):
            for name in sorted(filenames):
                path = os.path.join(dirpath, name)
                if os.path.isfile(path) and is_elf(path):
                    found.append(path)
    return sorted(found)


def system_library_dirs(deb_arch):
    triples = []
    if deb_arch == "arm64":
        triples.append("aarch64-linux-gnu")
    elif deb_arch == "amd64":
        triples.append("x86_64-linux-gnu")
    host = os.uname().machine
    host_arch = "arm64" if host in ("aarch64", "arm64") else "amd64"
    dirs = []
    # Only search the target's own directories for cross builds; searching
    # host multiarch dirs could mistake a missing private library for a host
    # system library that happens to share the SONAME.
    if deb_arch == host_arch:
        dirs.extend(["/lib64", "/lib", "/usr/lib", "/usr/lib64"])
    for triple in triples:
        dirs.extend([
            f"/lib/{triple}",
            f"/usr/lib/{triple}",
            f"/usr/{triple}/lib",
            f"/usr/{triple}/lib64",
        ])
    for pattern in ("/usr/lib/*-linux-gnu", "/usr/*-linux-gnu/lib", "/usr/*-linux-gnu/lib64"):
        for directory in glob.glob(pattern):
            if deb_arch == host_arch or any(triple in directory for triple in triples):
                dirs.append(directory)
    seen = []
    for directory in dirs:
        if directory not in seen and os.path.isdir(directory):
            seen.append(directory)
    return seen


def system_library_exists(name, dirs):
    return any(os.path.isfile(os.path.join(directory, name)) for directory in dirs)


def install_chain(entry_name, local_lib, dest_lib):
    """Copy entry_name and its symlink target chain. Returns the real source path."""
    local_root = os.path.realpath(local_lib)
    src = os.path.join(local_lib, entry_name)
    chain = []
    current = os.path.abspath(src)
    seen = set()
    real_source = None
    while True:
        if current in seen:
            raise RuntimeError(f"symlink cycle while resolving {entry_name}")
        seen.add(current)
        if os.path.commonpath([local_root, os.path.realpath(current)]) != local_root:
            raise RuntimeError(
                f"{entry_name} resolves outside the local prefix {local_lib}")
        rel = os.path.relpath(current, local_lib)
        if rel.startswith(".."):
            raise RuntimeError(f"{entry_name} escapes {local_lib}")
        if os.path.islink(current):
            target = os.readlink(current)
            chain.append((rel, "symlink", target))
            if os.path.isabs(target):
                next_path = target
            else:
                next_path = os.path.normpath(os.path.join(os.path.dirname(current), target))
            current = next_path
            continue
        if not os.path.isfile(current):
            raise RuntimeError(f"{entry_name} chain ends at missing file {current}")
        chain.append((rel, "file", None))
        real_source = current
        break

    os.makedirs(dest_lib, exist_ok=True)
    for rel, kind, target in chain:
        dst = os.path.join(dest_lib, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if os.path.lexists(dst):
            if os.path.isdir(dst) and not os.path.islink(dst):
                raise RuntimeError(f"refusing to replace directory {dst}")
            os.remove(dst)
        if kind == "symlink":
            # Preserve relative links as-is; convert an absolute link inside the
            # local prefix to a relative one so the package stays relocatable.
            if os.path.isabs(target):
                link_path = os.path.join(local_lib, rel)
                target = os.path.relpath(target, os.path.dirname(link_path))
            os.symlink(target, dst)
        else:
            shutil.copyfile(real_source, dst)
            os.chmod(dst, 0o644)
    return real_source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", required=True,
                        help="install prefix staging dir (e.g. <stage>/usr)")
    parser.add_argument("--local-lib", required=True,
                        help=".local/<platform>/lib directory for the target")
    parser.add_argument("--platform", required=True,
                        help="target package architecture label (x86_64/aarch64)")
    parser.add_argument("--deb-arch", required=True, help="Debian arch (amd64/arm64)")
    args = parser.parse_args()

    prefix = os.path.abspath(args.prefix)
    local_lib = os.path.abspath(args.local_lib)
    dest_lib = os.path.join(prefix, "lib")
    if not os.path.isdir(prefix):
        return fail(f"install prefix does not exist: {prefix}")
    if not os.path.isdir(local_lib):
        return fail(
            f"local shared library directory for {args.platform} not found: {local_lib} "
            f"(expected .local/linux-{args.platform}/lib for the target architecture)")
    if not shutil.which("readelf"):
        return fail("readelf is required to inspect installed ELF dependencies")

    elfs = installed_elfs(prefix)
    if not elfs:
        return fail(f"no installed ELF binaries found under {prefix}/bin or "
                    f"{prefix}/libexec/edgeos")

    sys_dirs = system_library_dirs(args.deb_arch)
    handled_names = set()
    processed_files = set()
    queue = list(elfs)
    copied_entries = []
    unresolved = []
    system_names = set()

    try:
        while queue:
            path = queue.pop(0)
            real = os.path.realpath(path)
            if real in processed_files:
                continue
            processed_files.add(real)
            needed, _soname = elf_dynamic(path)
            for name in needed:
                if name in handled_names:
                    continue
                handled_names.add(name)
                local_entry = os.path.join(local_lib, name)
                if os.path.lexists(local_entry):
                    real_source = install_chain(name, local_lib, dest_lib)
                    copied_entries.append((name, os.path.relpath(real_source, local_lib)))
                    log(f"bundled {name} -> {os.path.relpath(real_source, local_lib)} "
                        f"(from {args.platform} prefix)")
                    if real_source not in processed_files:
                        queue.append(real_source)
                elif SYSTEM_SONAME_RE.match(name) or system_library_exists(name, sys_dirs):
                    system_names.add(name)
                else:
                    unresolved.append((os.path.relpath(path, prefix), name))
    except (OSError, RuntimeError) as exc:
        return fail(str(exc))

    if unresolved:
        details = ", ".join(f"{binary} needs {name}" for binary, name in unresolved)
        return fail(
            f"unresolved shared library dependency for {args.platform}: {details}; "
            f"searched local prefix {local_lib} and system dirs {sys_dirs}. "
            f"A missing .local/linux-{args.platform}/lib library or an unprovisioned "
            f"cross sysroot must be fixed before packaging.")

    log(f"bundled {len(copied_entries)} private shared library entr"
        f"{'y' if len(copied_entries) == 1 else 'ies'} for {args.platform}; "
        f"{len(system_names)} system dependency name(s) left to DEB Depends")
    return 0


if __name__ == "__main__":
    sys.exit(main())
