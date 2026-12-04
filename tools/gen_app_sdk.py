#!/usr/bin/env python3
"""Generate sdk/c/edge_app_sdk.h from sdk/wit/app.v1.wit, deterministically.

The WIT file is the only source of truth for the ABI version, enum values,
value-variant kinds and host function set. `--check` compares the rendered
bytes with the committed header and fails on any difference; the CI guard
imports `render()` and uses the same function, so a manual edit cannot pass.
"""

import argparse
import hashlib
import os
import re
import sys

PACKAGE_RE = re.compile(
    r"package\s+([a-z0-9_.-]+):([a-z0-9_.-]+)@(\d+)\.(\d+)\.(\d+)\s*;", re.MULTILINE
)
ENUM_RE = re.compile(r"enum\s+([a-z0-9-]+)\s*\{([^}]*)\}", re.MULTILINE)
VARIANT_RE = re.compile(r"variant\s+point-value\s*\{([^}]*)\}", re.MULTILINE)
HOST_RE = re.compile(r"interface\s+host\s*\{(.*?)\n\}", re.MULTILINE | re.DOTALL)
HOST_FN_RE = re.compile(
    r"([a-z][a-z0-9-]*)\s*:\s*func\s*\(([^)]*)\)\s*(?:->\s*([^;]+))?;"
)

# One prototype per WIT host function. The set must match the WIT exactly:
# adding a function without deciding its C signature is a generation error.
SDK_PROTOTYPES = {
    "point-resolve": """const char *edge_app_point_resolve(edge_app_sdk_t *sdk, const char *name,
                                   uint32_t *handle, const char **access);""",
    "point-read": """const char *edge_app_point_read(edge_app_sdk_t *sdk, uint32_t handle,
                                edge_app_sample_t *sample);""",
    "point-subscribe": """const char *edge_app_point_subscribe(edge_app_sdk_t *sdk, uint32_t handle,
                                     double deadband, uint32_t min_interval_ms,
                                     uint32_t max_interval_ms,
                                     uint32_t *subscription);""",
    "point-publish": """const char *edge_app_point_publish(edge_app_sdk_t *sdk, uint32_t handle,
                                   const edge_app_sample_t *sample);""",
    "log": """const char *edge_app_log(edge_app_sdk_t *sdk, const char *level,
                         const char *message);""",
    "now": "const char *edge_app_now(edge_app_sdk_t *sdk, uint64_t *now_ms);",
}


def _c_identifier(value):
    return value.strip().replace("-", "_")


def _parse_enum_members(body):
    members = []
    for item in body.replace("\n", " ").split(","):
        item = item.split("//", 1)[0].strip()
        if item:
            members.append(_c_identifier(item))
    return members


def _parse_package(wit):
    match = PACKAGE_RE.search(wit)
    if not match:
        raise ValueError("WIT package declaration is missing")
    return {
        "namespace": match.group(1),
        "name": match.group(2),
        "major": int(match.group(3)),
        "minor": int(match.group(4)),
        "patch": int(match.group(5)),
        "version": f"{match.group(3)}.{match.group(4)}.{match.group(5)}",
    }


def _parse_enums(wit):
    enums = {}
    for match in ENUM_RE.finditer(wit):
        enums[_c_identifier(match.group(1))] = _parse_enum_members(match.group(2))
    return enums


def _parse_variant(wit):
    match = VARIANT_RE.search(wit)
    if not match:
        raise ValueError("WIT point-value variant is missing")
    kinds = []
    for item in match.group(1).replace("\n", " ").split(","):
        item = item.strip().split("(", 1)[0].strip()
        if item:
            kinds.append(_c_identifier(item))
    return kinds


def _parse_host_functions(wit):
    match = HOST_RE.search(wit)
    if not match:
        raise ValueError("WIT host interface is missing")
    functions = [m.group(1) for m in HOST_FN_RE.finditer(match.group(1))]
    if set(functions) != set(SDK_PROTOTYPES):
        missing = sorted(set(functions) - set(SDK_PROTOTYPES))
        extra = sorted(set(SDK_PROTOTYPES) - set(functions))
        raise ValueError(f"WIT host functions changed: missing prototypes={missing} stale={extra}")
    return functions


def render(wit_text):
    """Return the canonical C header bytes for one WIT document."""
    package = _parse_package(wit_text)
    enums = _parse_enums(wit_text)
    value_kinds = _parse_variant(wit_text)
    functions = _parse_host_functions(wit_text)
    if set(enums) != {"access", "quality", "log_level", "error_code"}:
        raise ValueError(f"unexpected WIT enum set: {sorted(enums)}")
    if value_kinds != ["float", "integer", "boolean", "text"]:
        raise ValueError(f"point-value kinds changed: {value_kinds}")
    digest = hashlib.sha256(wit_text.encode("utf-8")).hexdigest()

    def enum_typedef(wit_name, c_name, prefix):
        members = enums[wit_name]
        lines = [f"typedef enum {{"]
        for index, member in enumerate(members):
            suffix = "," if index + 1 < len(members) else ""
            lines.append(f"    {prefix}{member.upper()}{suffix}")
        lines.append(f"}} {c_name};")
        return "\n".join(lines)

    error_codes = enums["error_code"]
    error_list = " \\\n".join(
        f'    X({index}, "{member}")' for index, member in enumerate(error_codes)
    )
    prototypes = "\n\n".join(SDK_PROTOTYPES[name] for name in functions)

    return f"""#ifndef EDGE_APP_SDK_H
#define EDGE_APP_SDK_H

/*
 * Generated by tools/gen_app_sdk.py from sdk/wit/app.v1.wit.
 * Do not edit: ci/scripts/check_sdk_wit.py regenerates in memory and fails on
 * any byte difference. ABI version negotiation: a host accepts an app only
 * when the app's ABI major matches the host's supported major.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {{
#endif

#define EDGE_APP_ABI_VERSION "{package['version']}"
#define EDGE_APP_ABI_VERSION_MAJOR {package['major']}
#define EDGE_APP_ABI_VERSION_MINOR {package['minor']}
#define EDGE_APP_ABI_VERSION_PATCH {package['patch']}
#define EDGE_APP_ABI_V1 {package['major']}
#define EDGE_APP_WIT_SHA256 "{digest}"

/* WIT interfaces/types */
{enum_typedef('access', 'edge_app_access_t', 'EDGE_APP_ACCESS_')}

{enum_typedef('quality', 'edge_app_quality_t', 'EDGE_APP_QUALITY_')}

{enum_typedef('log_level', 'edge_app_log_level_t', 'EDGE_APP_LOG_')}

/* WIT variant point-value: {', '.join(value_kinds)} */
typedef enum {{
    EDGE_APP_VALUE_FLOAT,
    EDGE_APP_VALUE_INTEGER,
    EDGE_APP_VALUE_BOOLEAN,
    EDGE_APP_VALUE_TEXT
}} edge_app_value_kind_t;

/* WIT enum error-code as (index, wire string) pairs. */
#define EDGE_APP_ERROR_CODES(X) \\
{error_list}

typedef struct {{
    edge_app_value_kind_t kind;
    double number;
    int64_t integer;
    bool boolean;
    char text[64];
}} edge_app_value_t;

typedef struct {{
    edge_app_value_t value;
    const char *quality;
    uint64_t source_ts;
}} edge_app_sample_t;

typedef struct edge_app_sdk edge_app_sdk_t;

typedef void (*edge_app_init_fn)(void *ctx);
/* Return 0 when the event was handled; nonzero makes dispatch answer
 * {{"id":E,"ok":false,"code":"internal"}}. */
typedef int (*edge_app_event_fn)(void *ctx, const char *event_json);
typedef void (*edge_app_stop_fn)(void *ctx);

/* Takes ownership of fd. Returns NULL only when allocation fails. */
edge_app_sdk_t *edge_app_sdk_create(int fd);
void edge_app_sdk_destroy(edge_app_sdk_t *sdk);

/* Register the three exports. The future app-host calls dispatch() with the
 * decoded host request; this slice does not start a reader thread. */
void edge_app_sdk_set_exports(edge_app_sdk_t *sdk, edge_app_init_fn init,
                              edge_app_event_fn on_event, edge_app_stop_fn stop,
                              void *ctx);

/* Handle one host-to-app request (app_init / app_on_event / app_stop) and write
 * the response JSON. Returns 0 on success, -1 on malformed input or short buffer. */
int edge_app_sdk_dispatch(edge_app_sdk_t *sdk, const char *request_json,
                          char *response_json, size_t response_cap);

/* Receive the next host-to-app frame: one stashed during a preceding host call
 * first, then the next wire frame. Returns 0 on success, -1 on transport error
 * or short buffer. */
int edge_app_sdk_next_frame(edge_app_sdk_t *sdk, char *out, size_t cap);

/* Write one already-framed JSON response. Returns 0 on success. */
int edge_app_sdk_send_frame(edge_app_sdk_t *sdk, const char *json);

/* Raw host call. Returns NULL and fills result_json on success; otherwise returns
 * the host error code (or "protocol" / "transport"). The pointer stays valid until
 * the next SDK call. */
const char *edge_app_sdk_call(edge_app_sdk_t *sdk, const char *fn,
                              const char *args_json, char *result_json,
                              size_t result_cap);

/* WIT host interface functions (sdk/wit/app.v1.wit interface host). */
{prototypes}

/* Ext ABI: copy the app's own setting as JSON text into value_json.
 * Returns NULL on success, otherwise "not_set" when no value or default exists,
 * "not_found" for an undeclared key, or another host error code. */
const char *edge_app_setting_get(edge_app_sdk_t *sdk, const char *key,
                                 char *value_json, size_t cap);

/* Ext ABI: ask the host to deliver settings_changed events for later writes.
 * Returns NULL on success, otherwise a host error code ("not_supported" when
 * the host product has no settings store). Idempotent per connection. */
const char *edge_app_setting_watch(edge_app_sdk_t *sdk);

#ifdef __cplusplus
}}
#endif

#endif
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=os.path.abspath(os.path.join(os.path.dirname(__file__), "..")),
                        help="repository root")
    parser.add_argument("--check", action="store_true",
                        help="compare instead of writing; exit 1 on drift")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    wit_path = os.path.join(root, "sdk", "wit", "app.v1.wit")
    header_path = os.path.join(root, "sdk", "c", "edge_app_sdk.h")
    with open(wit_path, "r", encoding="utf-8") as handle:
        rendered = render(handle.read())
    if args.check:
        try:
            with open(header_path, "rb") as handle:
                committed = handle.read()
        except OSError as error:
            print(f"gen_app_sdk: {error}")
            return 1
        if committed != rendered.encode("utf-8"):
            print("gen_app_sdk: sdk/c/edge_app_sdk.h differs from the WIT-derived bytes")
            return 1
        print("gen_app_sdk: header matches WIT")
        return 0
    with open(header_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(rendered)
    print(f"gen_app_sdk: wrote {header_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
