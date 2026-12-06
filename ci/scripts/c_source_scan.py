"""Strip C comments while keeping line numbers stable.

A guard that scans raw source text lets a comment satisfy or break a rule:
`argv[3]` in a comment is not a use, and a commented-out literal is not a
violation. Comments become spaces, newlines stay, and string/char literals are
kept so `"http://..."` does not open a comment.
"""

import glob
import os


# Harnesses under formal/ use CBMC-only intrinsics and are not product source.
SHARED_PRUNE_DIRS = {"formal"}

# The canonical six-layer layout (ENDSTATE v2.3 §2). Guards must derive their
# scan surface here instead of hardcoding pre-W2-01b roots (cmd/, modules/,
# adapters/, include/), which survived the layout move and silently scanned
# nothing.
SIX_LAYER_ROOTS = ("products", "targets", "components", "domain", "infra", "foundation")

# products/ and targets/ are composition roots and own resource creation, so
# source-shape rules scan the four reusable layers only.
NON_TARGET_LAYERS = ("components", "domain", "infra", "foundation")

# Public contract headers of the four reusable layers.
PUBLIC_HEADER_GLOBS = (
    "foundation/include/**/*.h",
    "components/**/include/**/*.h",
    "domain/**/include/**/*.h",
    "infra/**/include/**/*.h",
)

# Composition-root entry points (main <= 100 lines per ENDSTATE v2.3 §2).
PRODUCT_MAIN_GLOB = "targets/**/main.c"


def iter_layer_files(root, layers=NON_TARGET_LAYERS, suffixes=(".c", ".h")):
    """Yield (repo-relative path, absolute path) for source files under `layers`."""
    for layer in layers:
        base = os.path.join(root, layer)
        if not os.path.isdir(base):
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [d for d in dirnames if d not in SHARED_PRUNE_DIRS]
            for name in sorted(filenames):
                if not name.endswith(suffixes):
                    continue
                path = os.path.join(dirpath, name)
                yield os.path.relpath(path, root).replace(os.sep, "/"), path


def iter_public_headers(root):
    """Yield (repo-relative path, absolute path) for public contract headers."""
    for pattern in PUBLIC_HEADER_GLOBS:
        for path in sorted(glob.glob(os.path.join(root, pattern), recursive=True)):
            yield os.path.relpath(path, root).replace(os.sep, "/"), path


def require_nonempty(label, items):
    """Return `items`, or fail the guard when its scan surface is empty.

    A guard that matches no files passes vacuously (the post-W2-01b failure
    mode); fail closed instead so a layout move cannot silence a rule.
    """
    items = list(items)
    if items:
        return items
    print(f"❌ [{label}] scan surface is empty; the guard would pass vacuously.")
    raise SystemExit(1)


def rel_scan_parts(path, target_dir):
    """Path segments of `path` below the scan target; empty for the target itself.

    Guard exemptions key off the tree being scanned, never the checkout path:
    a worktree at /tmp/guards/edgec must scan the same files as one at /tmp/x.
    """
    rel = os.path.relpath(path, target_dir).replace("\\", "/")
    return [] if rel == "." else rel.split("/")


def skip_subtree(root, target_dir):
    """True for the fixture and test subtrees guards must not scan.

    Fixtures are validated by the refutation suite, not as repo code; a target
    that is itself a fixture has no `fixtures` segment below it and is scanned.
    Tests are out of scope except under `guards` (the guard fixtures).
    """
    parts = rel_scan_parts(root, target_dir)
    if "fixtures" in parts:
        return True
    return "tests" in parts and "guards" not in parts


def strip_comments(text):
    out = []
    i = 0
    size = len(text)
    while i < size:
        char = text[i]
        if text.startswith("//", i):
            while i < size and text[i] != "\n":
                out.append(" ")
                i += 1
        elif text.startswith("/*", i):
            out.append("  ")
            i += 2
            while i < size and not text.startswith("*/", i):
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            if i < size:
                out.append("  ")
                i += 2
        elif char in "\"'":
            quote = char
            out.append(char)
            i += 1
            while i < size:
                out.append(text[i])
                if text[i] == "\\" and i + 1 < size:
                    out.append(text[i + 1])
                    i += 2
                    continue
                i += 1
                if text[i - 1] == quote or text[i - 1] == "\n":
                    break
        else:
            out.append(char)
            i += 1
    return "".join(out)
