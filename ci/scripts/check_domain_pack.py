#!/usr/bin/env python3
"""Domain-pack guard for docs/domain-pack-spec-v1.md (pure stdlib).

Validates every `catalog/seeds/*-pack` against the domain-pack contract:
  - manifest.json vocabulary, limits, protocols, verification level/evidence
  - index.json evidence reconciliation (gcc-run / eapp-host-run)
  - profiles/*.yaml shape, uniqueness, UNCHECKED honesty, heterogeneity
  - config/edge_point_mapping.yaml shape, coverage equality, permissions
  - unit consistency across mapping / profiles / manifest contributes
  - README.md boundary section and source/tests layout
  - static source scan of pack C files: no device open("/dev/..."),
    no core connect(), glue connect() only with manifest egress hosts,
    no malloc/calloc/realloc (red lines 1 and 2)

The YAML reader is a small parser for the subset used by the pack files
(block mappings/lists, inline flow maps/lists, quoted/plain scalars,
comments, numbers, booleans).  A parse failure is reported with the file
and line number, never skipped.

Usage: python3 ci/scripts/check_domain_pack.py [--root .] [--selftest]
"""

import argparse
import json
import os
import re
import shutil
import sys
import tempfile

from c_source_scan import strip_comments

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
TAG = "[DOMAIN_PACK]"

DOMAIN_ENUM = (
    "basestation-energy",
    "building-retrofit",
    "carbon-metering",
    "coldchain",
    "datacenter",
    "ess-pv",
    "ev-station",
    "irrigation",
    "marine",
    "microgrid",
    "mining-oilgas",
    "taiqu",
    "water-utility",
    "mfg-oee-vibration",
    "hvac-coldchain",
    "marine-powertrain",
)
PROTOCOLS = {
    "modbus", "bacnet", "mqtt", "ocpp", "host-tags",
    "dlt698", "dlms-cosem", "iec104", "opc-ua", "j1939",
}
EXECUTION_PROFILES = {"native", "wasm", "script", "sidecar"}
VERIFICATION_LEVELS = {"L1_UNIT", "L2_SIM_E2E", "L3_HARDWARE"}
LIMIT_KEYS = ("heapKb", "cpuMsPerSec", "callsPerSec", "publishPerSec", "storage_kb")
VALUE_TYPES = {
    "Real", "Unsigned", "Enumerated", "Boolean", "F64", "U64", "I64",
    "U32", "I32", "F32", "U16", "I16",
}
ACCESS_VALUES = {"RO", "RW", "WO"}
SOURCE_VALUES = {"input", "derived", "measured"}
MAPPING_REQUIRED = (
    "handle", "name", "semantic_id", "value_type", "access",
    "unit", "min", "max",
)


# --------------------------------------------------------------- YAML subset

class YamlError(Exception):
    pass


def _strip_comment(line):
    in_single = in_double = False
    i = 0
    while i < len(line):
        ch = line[i]
        if in_double:
            if ch == "\\":
                i += 2
                continue
            if ch == '"':
                in_double = False
        elif in_single:
            if ch == "'":
                if i + 1 < len(line) and line[i + 1] == "'":
                    i += 2
                    continue
                in_single = False
        else:
            if ch == '"':
                in_double = True
            elif ch == "'":
                in_single = True
            elif ch == "#" and (i == 0 or line[i - 1] in " \t"):
                return line[:i]
        i += 1
    return line


def _parse_quoted(text, pos, path, lineno):
    quote = text[pos]
    if quote == '"':
        out = []
        escapes = {
            "n": "\n", "t": "\t", "r": "\r", '"': '"', "\\": "\\",
            "/": "/", "b": "\b", "f": "\f", "0": "\0",
        }
        i = pos + 1
        while i < len(text):
            ch = text[i]
            if ch == "\\":
                if i + 1 >= len(text):
                    raise YamlError(f"{path}:{lineno}: unterminated escape")
                nxt = text[i + 1]
                if nxt in escapes:
                    out.append(escapes[nxt])
                    i += 2
                    continue
                if nxt == "u" and i + 6 <= len(text):
                    try:
                        out.append(chr(int(text[i + 2:i + 6], 16)))
                    except ValueError as exc:
                        raise YamlError(
                            f"{path}:{lineno}: bad unicode escape") from exc
                    i += 6
                    continue
                raise YamlError(
                    f"{path}:{lineno}: unsupported escape \\{nxt}")
            if ch == '"':
                return "".join(out), i + 1
            out.append(ch)
            i += 1
        raise YamlError(f"{path}:{lineno}: unterminated double-quoted string")
    out = []
    i = pos + 1
    while i < len(text):
        ch = text[i]
        if ch == "'":
            if i + 1 < len(text) and text[i + 1] == "'":
                out.append("'")
                i += 2
                continue
            return "".join(out), i + 1
        out.append(ch)
        i += 1
    raise YamlError(f"{path}:{lineno}: unterminated single-quoted string")


class _YamlParser:
    def __init__(self, text, path):
        self.path = path
        self.lines = []
        for lineno, raw in enumerate(text.splitlines(), 1):
            prefix_len = len(raw) - len(raw.lstrip(" \t"))
            if "\t" in raw[:prefix_len]:
                raise YamlError(f"{path}:{lineno}: tab indentation")
            clean = _strip_comment(raw).rstrip()
            if not clean.strip():
                continue
            indent = len(clean) - len(clean.lstrip(" "))
            self.lines.append((lineno, indent, clean[indent:]))

    def _err(self, lineno, message):
        return YamlError(f"{self.path}:{lineno}: {message}")

    def parse(self):
        if not self.lines:
            return None
        value, idx = self.parse_block(0, self.lines[0][1])
        if idx != len(self.lines):
            lineno = self.lines[idx][0]
            raise self._err(lineno, "unexpected trailing content")
        return value

    def parse_block(self, idx, indent):
        lineno, line_indent, content = self.lines[idx]
        if line_indent != indent:
            raise self._err(lineno, "unexpected indentation")
        if content == "-" or content.startswith("- "):
            return self.parse_list(idx, indent)
        return self.parse_mapping(idx, indent)

    def parse_mapping(self, idx, indent, initial=None):
        result = dict(initial) if initial is not None else {}
        while idx < len(self.lines):
            lineno, line_indent, content = self.lines[idx]
            if line_indent < indent:
                break
            if line_indent > indent:
                raise self._err(lineno, "unexpected indentation")
            if content == "-" or content.startswith("- "):
                break
            key, rest = _split_mapping_entry(content, self.path, lineno)
            if key is None:
                raise self._err(lineno, "expected 'key: value' mapping entry")
            if key in result:
                raise self._err(lineno, f"duplicate key {key!r}")
            if rest == "":
                if idx + 1 < len(self.lines) and self.lines[idx + 1][1] > indent:
                    value, idx = self.parse_block(idx + 1, self.lines[idx + 1][1])
                else:
                    value = None
                    idx += 1
            else:
                value = self.parse_scalar(rest, lineno)
                idx += 1
            result[key] = value
        return result, idx

    def parse_list(self, idx, indent):
        items = []
        while idx < len(self.lines):
            lineno, line_indent, content = self.lines[idx]
            if line_indent < indent:
                break
            if line_indent > indent:
                raise self._err(lineno, "unexpected indentation")
            if not (content == "-" or content.startswith("- ")):
                break
            rest = content[1:].lstrip(" ")
            if rest == "":
                if idx + 1 < len(self.lines) and self.lines[idx + 1][1] > indent:
                    value, idx = self.parse_block(idx + 1, self.lines[idx + 1][1])
                else:
                    value = None
                    idx += 1
                items.append(value)
                continue
            key, valtext = _split_mapping_entry(rest, self.path, lineno)
            if key is None:
                items.append(self.parse_scalar(rest, lineno))
                idx += 1
                continue
            effective = indent + (len(content) - len(rest))
            if valtext == "":
                if idx + 1 < len(self.lines) and self.lines[idx + 1][1] > effective:
                    value, next_idx = self.parse_block(
                        idx + 1, self.lines[idx + 1][1])
                else:
                    value = None
                    next_idx = idx + 1
            else:
                value = self.parse_scalar(valtext, lineno)
                next_idx = idx + 1
            item = {key: value}
            item, idx = self.parse_mapping(next_idx, effective, item)
            items.append(item)
        return items, idx

    def parse_scalar(self, text, lineno):
        text = text.strip()
        if not text:
            return None
        first = text[0]
        if first in "{[":
            value, end = self._parse_flow(text, 0, lineno)
            if text[end:].strip():
                raise self._err(lineno, "unexpected text after flow collection")
            return value
        if first in "\"'":
            value, end = _parse_quoted(text, 0, self.path, lineno)
            if text[end:].strip():
                raise self._err(lineno, "unexpected text after quoted scalar")
            return value
        if first in "|>&*!":
            raise self._err(
                lineno, f"unsupported YAML construct starting with {first!r}")
        return self._atom(text, lineno)

    def _atom(self, raw, lineno):
        if raw in ("true", "True", "TRUE"):
            return True
        if raw in ("false", "False", "FALSE"):
            return False
        if raw in ("null", "Null", "NULL", "~"):
            return None
        if re.fullmatch(r"[+-]?\d+", raw):
            return int(raw)
        if re.fullmatch(
                r"[+-]?(?:(?:\d+\.\d*|\.\d+)(?:[eE][+-]?\d+)?|\d+[eE][+-]?\d+)",
                raw):
            return float(raw)
        return raw

    def _parse_flow(self, text, pos, lineno):
        if text[pos] == "{":
            return self._parse_flow_map(text, pos, lineno)
        return self._parse_flow_seq(text, pos, lineno)

    def _skip_spaces(self, text, pos):
        while pos < len(text) and text[pos] in " \t":
            pos += 1
        return pos

    def _parse_flow_value(self, text, pos, lineno):
        pos = self._skip_spaces(text, pos)
        if pos >= len(text):
            raise self._err(lineno, "truncated flow collection")
        ch = text[pos]
        if ch in "{[":
            return self._parse_flow(text, pos, lineno)
        if ch in "\"'":
            return _parse_quoted(text, pos, self.path, lineno)
        start = pos
        while pos < len(text) and text[pos] not in ",}]":
            pos += 1
        raw = text[start:pos].strip()
        if not raw:
            raise self._err(lineno, "empty value in flow collection")
        return self._atom(raw, lineno), pos

    def _parse_flow_map(self, text, pos, lineno):
        pos += 1  # '{'
        result = {}
        pos = self._skip_spaces(text, pos)
        if pos < len(text) and text[pos] == "}":
            return result, pos + 1
        while True:
            pos = self._skip_spaces(text, pos)
            if pos >= len(text):
                raise self._err(lineno, "unterminated flow mapping")
            if text[pos] in "\"'":
                key, pos = _parse_quoted(text, pos, self.path, lineno)
            else:
                start = pos
                while pos < len(text) and text[pos] not in ":}":
                    pos += 1
                key = text[start:pos].strip()
            if not isinstance(key, str) or not key:
                raise self._err(lineno, "empty key in flow mapping")
            pos = self._skip_spaces(text, pos)
            if pos >= len(text) or text[pos] != ":":
                raise self._err(lineno, "expected ':' in flow mapping")
            pos += 1
            value, pos = self._parse_flow_value(text, pos, lineno)
            if key in result:
                raise self._err(lineno, f"duplicate key {key!r} in flow mapping")
            result[key] = value
            pos = self._skip_spaces(text, pos)
            if pos >= len(text):
                raise self._err(lineno, "unterminated flow mapping")
            if text[pos] == ",":
                pos += 1
                continue
            if text[pos] == "}":
                return result, pos + 1
            raise self._err(lineno, "expected ',' or '}' in flow mapping")

    def _parse_flow_seq(self, text, pos, lineno):
        pos += 1  # '['
        result = []
        pos = self._skip_spaces(text, pos)
        if pos < len(text) and text[pos] == "]":
            return result, pos + 1
        while True:
            value, pos = self._parse_flow_value(text, pos, lineno)
            result.append(value)
            pos = self._skip_spaces(text, pos)
            if pos >= len(text):
                raise self._err(lineno, "unterminated flow sequence")
            if text[pos] == ",":
                pos += 1
                continue
            if text[pos] == "]":
                return result, pos + 1
            raise self._err(lineno, "expected ',' or ']' in flow sequence")


def _split_mapping_entry(content, path, lineno):
    in_single = in_double = False
    i = 0
    while i < len(content):
        ch = content[i]
        if in_double:
            if ch == "\\":
                i += 2
                continue
            if ch == '"':
                in_double = False
        elif in_single:
            if ch == "'":
                if i + 1 < len(content) and content[i + 1] == "'":
                    i += 2
                    continue
                in_single = False
        else:
            if ch == '"':
                in_double = True
            elif ch == "'":
                in_single = True
            elif ch == ":" and (i + 1 == len(content)
                                or content[i + 1] in " \t"):
                key_text = content[:i].strip()
                if not key_text:
                    raise YamlError(f"{path}:{lineno}: empty mapping key")
                if key_text[0] in "\"'":
                    key, end = _parse_quoted(key_text, 0, path, lineno)
                    if key_text[end:].strip():
                        raise YamlError(
                            f"{path}:{lineno}: bad quoted mapping key")
                else:
                    key = key_text
                return key, content[i + 1:].strip()
        i += 1
    return None, None


def parse_yaml(path):
    try:
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
    except OSError as exc:
        raise YamlError(f"{path}: unreadable: {exc}") from exc
    return _YamlParser(text, path).parse()


# ---------------------------------------------------------------- validators

def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _is_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def _freeze(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, default=str)


def _load_json(path):
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def _check_manifest(pack_id, pack_dir, errors):
    path = os.path.join(pack_dir, "manifest.json")
    if not os.path.isfile(path):
        errors.append("manifest.json missing")
        return None
    try:
        manifest = _load_json(path)
    except (OSError, json.JSONDecodeError) as exc:
        errors.append(f"manifest.json unreadable: {exc}")
        return None
    if not isinstance(manifest, dict):
        errors.append("manifest.json must be a JSON object")
        return None
    if manifest.get("id") != pack_id:
        errors.append(
            f"manifest id {manifest.get('id')!r} != directory name {pack_id!r}")
    domain = manifest.get("domain")
    if domain not in DOMAIN_ENUM:
        errors.append(f"manifest domain {domain!r} not in spec enum")
    elif manifest.get("id") != domain + "-pack":
        errors.append(
            f"manifest id {manifest.get('id')!r} != domain + '-pack' "
            f"{domain + '-pack'!r}")
    if manifest.get("execution_profile") not in EXECUTION_PROFILES:
        errors.append(
            f"execution_profile {manifest.get('execution_profile')!r} "
            f"not in {sorted(EXECUTION_PROFILES)}")
    capabilities = manifest.get("capabilities")
    if not isinstance(capabilities, dict):
        errors.append("capabilities must be an object")
    limits = manifest.get("limits")
    if not isinstance(limits, dict):
        errors.append("limits must be an object")
    else:
        for key in LIMIT_KEYS:
            value = limits.get(key)
            if not _is_int(value) or value <= 0:
                errors.append(
                    f"limits.{key} must be a positive integer, got {value!r}")
    protocols = manifest.get("protocols")
    if not isinstance(protocols, list) or not protocols:
        errors.append("protocols must be a non-empty list")
    else:
        if len(protocols) != len(set(map(repr, protocols))):
            errors.append("protocols contains duplicates")
        for protocol in protocols:
            if protocol not in PROTOCOLS:
                errors.append(f"protocol {protocol!r} not in spec enum")
    level = manifest.get("verification_level")
    if level not in VERIFICATION_LEVELS:
        errors.append(f"verification_level {level!r} not in spec enum")
    evidence = manifest.get("verification_evidence")
    if not isinstance(evidence, str) or not evidence.strip():
        errors.append("verification_evidence must be a non-empty string")
        if level == "L3_HARDWARE":
            errors.append(
                "verification_level L3_HARDWARE requires non-empty "
                "verification_evidence")
    return manifest


def _check_index(pack_id, level, index_data, errors):
    if index_data is None:
        errors.append("catalog/seeds/index.json missing or unreadable")
        return
    seeds = index_data.get("seeds") if isinstance(index_data, dict) else None
    if not isinstance(seeds, list):
        errors.append("catalog/seeds/index.json has no seeds list")
        return
    matches = [s for s in seeds
               if isinstance(s, dict) and s.get("name") == pack_id]
    if not matches:
        errors.append(f"catalog/seeds/index.json has no seed for {pack_id}")
        return
    if len(matches) > 1:
        errors.append(f"catalog/seeds/index.json has duplicate entries for {pack_id}")
    verify = matches[0].get("verify")
    kinds = {
        step.get("kind") for step in verify
        if isinstance(step, dict) and isinstance(step.get("kind"), str)
    } if isinstance(verify, list) else set()
    if level == "L2_SIM_E2E" and "eapp-host-run" not in kinds:
        errors.append(
            "verification_level L2_SIM_E2E requires an eapp-host-run step in "
            "catalog/seeds/index.json verify")
    if level == "L1_UNIT" and "gcc-run" not in kinds:
        errors.append(
            "verification_level L1_UNIT requires a gcc-run step in "
            "catalog/seeds/index.json verify")


def _check_profiles(pack_id, pack_dir, manifest, errors):
    profiles_dir = os.path.join(pack_dir, "profiles")
    if not os.path.isdir(profiles_dir):
        errors.append("profiles/ directory missing")
        return -1
    files = sorted(name for name in os.listdir(profiles_dir)
                   if name.endswith(".yaml")
                   and os.path.isfile(os.path.join(profiles_dir, name)))
    if len(files) < 2:
        errors.append(f"profiles/ must contain at least 2 profiles, found {len(files)}")
    level = manifest.get("verification_level") if isinstance(manifest, dict) else None
    protocols = manifest.get("protocols") if isinstance(manifest, dict) else None
    protocols = set(protocols) if isinstance(protocols, list) else set()
    names_seen = {}
    prefixes_seen = {}
    valid_profiles = []
    for name in files:
        path = os.path.join(profiles_dir, name)
        rel = f"profiles/{name}"
        try:
            with open(path, encoding="utf-8") as handle:
                text = handle.read()
        except OSError as exc:
            errors.append(f"{rel}: unreadable: {exc}")
            continue
        try:
            data = _YamlParser(text, rel).parse()
        except YamlError as exc:
            errors.append(f"{rel}: YAML parse failed: {exc}")
            continue
        if not isinstance(data, dict):
            errors.append(f"{rel}: top level must be a mapping")
            continue
        if data.get("kind") != "edge_point_mapping":
            errors.append(f"{rel}: kind must be edge_point_mapping")
        if not _is_int(data.get("schema_version")) or data.get("schema_version") != 1:
            errors.append(f"{rel}: schema_version must be 1")
        protocol = data.get("protocol")
        if protocol not in protocols:
            errors.append(
                f"{rel}: protocol {protocol!r} not in manifest protocols "
                f"{sorted(protocols)}")
        pname = data.get("name")
        prefix = data.get("prefix")
        if not isinstance(pname, str) or not pname.strip():
            errors.append(f"{rel}: name must be a non-empty string")
        else:
            if pname in names_seen:
                errors.append(
                    f"{rel}: name {pname!r} duplicates {names_seen[pname]}")
            names_seen[pname] = rel
        if not isinstance(prefix, str) or not prefix.strip():
            errors.append(f"{rel}: prefix must be a non-empty string")
        else:
            if prefix in prefixes_seen:
                errors.append(
                    f"{rel}: prefix {prefix!r} duplicates {prefixes_seen[prefix]}")
            prefixes_seen[prefix] = rel
        points = data.get("points")
        if not isinstance(points, list) or not points:
            errors.append(f"{rel}: points must be a non-empty list")
            continue
        handles = set()
        point_names = set()
        metrics = {}
        valid_points = True
        for index, point in enumerate(points, 1):
            label = f"{rel} point #{index}"
            if not isinstance(point, dict):
                errors.append(f"{label}: must be a mapping")
                valid_points = False
                continue
            handle = point.get("handle")
            if not _is_int(handle):
                errors.append(f"{label}: handle must be an integer")
                valid_points = False
            elif handle in handles:
                errors.append(f"{label}: duplicate handle {handle}")
            else:
                handles.add(handle)
            pname_point = point.get("name")
            if not isinstance(pname_point, str) or not pname_point.strip():
                errors.append(f"{label}: name must be a non-empty string")
                valid_points = False
                continue
            label = f"{rel} point {pname_point!r}"
            if pname_point in point_names:
                errors.append(f"{label}: duplicate name in profile")
            point_names.add(pname_point)
            access = point.get("access")
            if access not in ACCESS_VALUES:
                errors.append(f"{label}: access {access!r} not in {sorted(ACCESS_VALUES)}")
            if "scale" in point:
                scale = point.get("scale")
                if not _is_number(scale) or scale == 0:
                    errors.append(f"{label}: scale must be non-zero number, got {scale!r}")
            if "min" in point or "max" in point:
                pmin = point.get("min")
                pmax = point.get("max")
                if not _is_number(pmin) or not _is_number(pmax):
                    errors.append(f"{label}: min/max must be numbers")
                elif not pmin < pmax:
                    errors.append(f"{label}: min {pmin} must be < max {pmax}")
            metrics[pname_point] = (
                point.get("scale"), _freeze(point.get("address")))
        if level != "L3_HARDWARE" and "UNCHECKED" not in text:
            errors.append(
                f"{rel}: non-L3 profile must contain UNCHECKED evidence marker")
        if valid_points:
            valid_profiles.append((prefix, point_names, metrics, rel))
    if len(files) >= 2 and len(valid_profiles) >= 2:
        heterogeneous = False
        for i in range(len(valid_profiles)):
            for j in range(i + 1, len(valid_profiles)):
                pi, ni, mi, _ = valid_profiles[i]
                pj, nj, mj, _ = valid_profiles[j]
                if pi == pj:
                    continue
                if ni != nj or mi != mj:
                    heterogeneous = True
                    break
            if heterogeneous:
                break
        if not heterogeneous:
            errors.append(
                "profiles are isomorphic copies: need >=2 profiles with "
                "distinct prefix and distinct point names or scale/address")
    return len(files)


def _manifest_capability_sets(manifest):
    caps = manifest.get("capabilities") if isinstance(manifest, dict) else None
    if not isinstance(caps, dict):
        return set(), set(), False, None
    tags = caps.get("tags")
    tags = tags if isinstance(tags, dict) else {}
    read = tags.get("read") if isinstance(tags.get("read"), list) else []
    write = tags.get("write") if isinstance(tags.get("write"), list) else []
    points = caps.get("points")
    publish = (
        points.get("publish")
        if isinstance(points, dict) and isinstance(points.get("publish"), list)
        else []
    )
    read_names = {item for item in read if isinstance(item, str)}
    publish_short = {
        item.rsplit(".", 1)[-1] for item in publish if isinstance(item, str)
    }
    command = caps.get("command")
    has_command = isinstance(command, dict) and (
        "handle" in command or "submit" in command)
    has_write_permission = bool(write) or has_command
    return read_names, publish_short, has_write_permission, caps


def _check_mapping(pack_id, pack_dir, manifest, errors):
    path = os.path.join(pack_dir, "config", "edge_point_mapping.yaml")
    if not os.path.isfile(path):
        errors.append("config/edge_point_mapping.yaml missing")
        return None
    try:
        data = parse_yaml(path)
    except YamlError as exc:
        errors.append(f"config/edge_point_mapping.yaml: YAML parse failed: {exc}")
        return None
    if not isinstance(data, dict):
        errors.append("config/edge_point_mapping.yaml: top level must be a mapping")
        return None
    if data.get("kind") != "edge_point_mapping":
        errors.append("config/edge_point_mapping.yaml: kind must be edge_point_mapping")
    if not _is_int(data.get("schema_version")) or data.get("schema_version") != 1:
        errors.append("config/edge_point_mapping.yaml: schema_version must be 1")
    protocols = manifest.get("protocols") if isinstance(manifest, dict) else None
    protocols = set(protocols) if isinstance(protocols, list) else set()
    if data.get("protocol") not in protocols:
        errors.append(
            f"config/edge_point_mapping.yaml: protocol {data.get('protocol')!r} "
            f"not in manifest protocols {sorted(protocols)}")
    points = data.get("points")
    if not isinstance(points, list) or not points:
        errors.append("config/edge_point_mapping.yaml: points must be a non-empty list")
        return None
    domain = manifest.get("domain") if isinstance(manifest, dict) else None
    domain_roots = {domain, domain.split("-")[0]} if isinstance(domain, str) else set()
    read_names, publish_short, has_write_permission, _caps = (
        _manifest_capability_sets(manifest))
    handles = set()
    names = []
    semantic_ids = set()
    for index, point in enumerate(points, 1):
        label = f"config/edge_point_mapping.yaml point #{index}"
        if not isinstance(point, dict):
            errors.append(f"{label}: must be a mapping")
            continue
        for field in MAPPING_REQUIRED:
            if field not in point:
                errors.append(f"{label}: missing field {field}")
        handle = point.get("handle")
        if not _is_int(handle):
            errors.append(f"{label}: handle must be an integer")
        elif handle in handles:
            errors.append(f"{label}: duplicate handle {handle}")
        else:
            handles.add(handle)
        name = point.get("name")
        if not isinstance(name, str) or not name.strip():
            errors.append(f"{label}: name must be a non-empty string")
            continue
        label = f"config/edge_point_mapping.yaml point {name!r}"
        names.append(name)
        semantic_id = point.get("semantic_id")
        if not isinstance(semantic_id, str) or not semantic_id.strip():
            errors.append(f"{label}: semantic_id must be a non-empty string")
        else:
            if semantic_id in semantic_ids:
                errors.append(f"{label}: duplicate semantic_id {semantic_id!r}")
            semantic_ids.add(semantic_id)
            parts = semantic_id.split(".")
            if len(parts) < 3 or any(not part for part in parts):
                errors.append(
                    f"{label}: semantic_id {semantic_id!r} must look like a.b.c")
            elif parts[0] not in domain_roots:
                errors.append(
                    f"{label}: semantic_id {semantic_id!r} namespace "
                    f"{parts[0]!r} must be domain {domain!r} or its first segment")
        value_type = point.get("value_type")
        if value_type not in VALUE_TYPES:
            errors.append(f"{label}: value_type {value_type!r} not in spec enum")
        access = point.get("access")
        if access not in ACCESS_VALUES:
            errors.append(f"{label}: access {access!r} not in {sorted(ACCESS_VALUES)}")
        elif access in ("RW", "WO") and not has_write_permission:
            errors.append(
                f"{label}: access {access} requires manifest tags.write or "
                "command capability (未声明权限)")
        if "unit" in point and not isinstance(point.get("unit"), str):
            errors.append(f"{label}: unit must be a string")
        pmin = point.get("min")
        pmax = point.get("max")
        if not _is_number(pmin) or not _is_number(pmax):
            errors.append(f"{label}: min/max must be numbers")
        elif not pmin < pmax:
            errors.append(f"{label}: min {pmin} must be < max {pmax}")
        if "source" in point:
            source = point.get("source")
            if source not in SOURCE_VALUES:
                errors.append(
                    f"{label}: source {source!r} not in {sorted(SOURCE_VALUES)}")
            elif source == "input" and name not in read_names:
                errors.append(
                    f"{label}: source=input but name not in manifest tags.read")
            elif source == "derived" and name not in publish_short:
                errors.append(
                    f"{label}: source=derived but name not in manifest "
                    "points.publish short names")
    if len(names) != len(set(names)):
        duplicates = sorted({n for n in names if names.count(n) > 1})
        errors.append(f"config/edge_point_mapping.yaml: duplicate point names {duplicates}")
    expected = read_names | publish_short
    actual = set(names)
    if actual != expected:
        missing = sorted(expected - actual)
        extra = sorted(actual - expected)
        errors.append(
            "config/edge_point_mapping.yaml points != manifest tags.read ∪ "
            f"points.publish short names (missing={missing}, extra={extra})")
    return data


def _check_units(pack_id, pack_dir, manifest, mapping_data, errors):
    sources = []
    if isinstance(mapping_data, dict) and isinstance(mapping_data.get("points"), list):
        units = {}
        for point in mapping_data["points"]:
            if isinstance(point, dict) and isinstance(point.get("name"), str):
                units[point["name"]] = point.get("unit")
        sources.append(("config/edge_point_mapping.yaml", units))
    profiles_dir = os.path.join(pack_dir, "profiles")
    if os.path.isdir(profiles_dir):
        for name in sorted(os.listdir(profiles_dir)):
            if not name.endswith(".yaml"):
                continue
            path = os.path.join(profiles_dir, name)
            if not os.path.isfile(path):
                continue
            try:
                data = parse_yaml(path)
            except YamlError:
                continue
            if not isinstance(data, dict) or not isinstance(data.get("points"), list):
                continue
            units = {}
            for point in data["points"]:
                if isinstance(point, dict) and isinstance(point.get("name"), str):
                    units[point["name"]] = point.get("unit")
            sources.append((f"profiles/{name}", units))
    if isinstance(manifest, dict):
        contributes = manifest.get("contributes")
        telemetry = (
            contributes.get("telemetry")
            if isinstance(contributes, dict) else None)
        points = telemetry.get("points") if isinstance(telemetry, dict) else None
        if isinstance(points, list):
            units = {}
            for point in points:
                if isinstance(point, dict) and isinstance(point.get("name"), str):
                    units[point["name"]] = point.get("unit")
            sources.append(("manifest.json contributes.telemetry.points", units))
    by_name = {}
    for source, units in sources:
        for name, unit in units.items():
            by_name.setdefault(name, []).append((source, unit))
    for name in sorted(by_name):
        entries = by_name[name]
        if len(entries) < 2:
            continue
        first_source, first_unit = entries[0]
        for other_source, other_unit in entries[1:]:
            if other_unit != first_unit:
                errors.append(
                    f"unit conflict for point {name}: {first_source} "
                    f"unit={first_unit!r} != {other_source} unit={other_unit!r}")
                break


def _check_readme(pack_id, pack_dir, manifest, errors):
    path = os.path.join(pack_dir, "README.md")
    if not os.path.isfile(path):
        errors.append("README.md missing")
        return
    try:
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
    except OSError as exc:
        errors.append(f"README.md unreadable: {exc}")
        return
    if not re.search(r"(?m)^#{1,6}[ \t]+.*边界", text):
        errors.append("README.md missing a heading containing 边界")
    for label in ("适用", "不支持", "依赖", "实测"):
        if label not in text:
            errors.append(f"README.md missing boundary label {label!r}")
    level = manifest.get("verification_level") if isinstance(manifest, dict) else None
    if isinstance(level, str) and level and level not in text:
        errors.append(f"README.md missing verification_level literal {level!r}")
    if level != "L3_HARDWARE":
        if not any(marker in text for marker in ("未真机", "无真机", "UNCHECKED")):
            errors.append(
                "README.md must state 未真机/无真机/UNCHECKED for non-L3 pack")


_DEVICE_OPEN_RE = re.compile(
    r'(?<![\w.>])(open64|open|fopen)\s*\(\s*"((?:[^"\\]|\\.)*)"')
_CONNECT_RE = re.compile(r"(?<![\w.>])connect\s*\(")
_ALLOC_RE = re.compile(r"(?<![\w.>])(malloc|calloc|realloc)\s*\(")


def _mask_literals(text):
    """Blank string/char literal contents, preserving offsets and newlines."""
    out = list(text)
    size = len(text)
    i = 0
    while i < size:
        quote = text[i]
        if quote not in "\"'":
            i += 1
            continue
        i += 1
        while i < size:
            ch = text[i]
            if ch == "\\" and i + 1 < size:
                out[i] = " "
                if text[i + 1] != "\n":
                    out[i + 1] = " "
                i += 2
                continue
            if ch == "\n":
                break
            if ch == quote:
                i += 1
                break
            out[i] = " "
            i += 1
    return "".join(out)


def _line_number(text, pos):
    return text.count("\n", 0, pos) + 1


def _egress_hosts_declared(manifest):
    caps = manifest.get("capabilities") if isinstance(manifest, dict) else None
    egress = caps.get("egress") if isinstance(caps, dict) else None
    hosts = egress.get("hosts") if isinstance(egress, dict) else None
    return isinstance(hosts, list) and any(
        isinstance(host, str) and host.strip() for host in hosts)


def _iter_pack_source_files(pack_dir):
    for dirpath, dirnames, filenames in os.walk(pack_dir):
        dirnames.sort()
        for name in sorted(filenames):
            if not name.endswith((".c", ".h")) or name.endswith("_test.c"):
                continue
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, pack_dir).replace(os.sep, "/")
            if "tests" in rel.split("/")[:-1]:
                continue
            yield rel, path


def _scan_pack_sources(pack_dir, manifest, errors):
    egress_allowed = _egress_hosts_declared(manifest)
    for rel, path in _iter_pack_source_files(pack_dir):
        try:
            with open(path, encoding="utf-8") as handle:
                raw = handle.read()
        except (OSError, UnicodeDecodeError) as exc:
            errors.append(f"{rel}: unreadable: {exc}")
            continue
        stripped = strip_comments(raw)
        masked = _mask_literals(stripped)
        is_glue = os.path.basename(path).endswith("_app.c")
        for match in _DEVICE_OPEN_RE.finditer(stripped):
            literal = match.group(2)
            if literal == "/dev" or literal.startswith("/dev/"):
                lineno = _line_number(stripped, match.start())
                errors.append(
                    f'{rel}:{lineno}: forbidden device {match.group(1)}('
                    f'"{literal}") in domain-pack source '
                    "(red line 2: packs must not open devices)")
        for match in _CONNECT_RE.finditer(masked):
            if is_glue and egress_allowed:
                continue
            lineno = _line_number(masked, match.start())
            if is_glue:
                errors.append(
                    f"{rel}:{lineno}: forbidden connect() in domain-pack app "
                    "glue without manifest capabilities.egress.hosts "
                    "(red line 2: packs must not open devices)")
            else:
                errors.append(
                    f"{rel}:{lineno}: forbidden connect() in domain-pack core "
                    "(red line 2: packs must not open devices)")
        for match in _ALLOC_RE.finditer(masked):
            lineno = _line_number(masked, match.start())
            errors.append(
                f"{rel}:{lineno}: forbidden {match.group(1)}() in domain-pack "
                "source (red line 1: core zero-heap)")


def _check_sources(pack_id, pack_dir, manifest, errors):
    try:
        entries = os.listdir(pack_dir)
    except OSError as exc:
        errors.append(f"pack directory unreadable: {exc}")
        return
    c_files = [
        name for name in entries
        if name.endswith(".c") and os.path.isfile(os.path.join(pack_dir, name))
    ]
    has_test = any(name.endswith("_test.c") for name in c_files)
    has_core = any(not name.endswith("_test.c") for name in c_files)
    layout_ok = has_test and has_core
    if not layout_ok:
        layout_ok = (
            os.path.isdir(os.path.join(pack_dir, "src"))
            and os.path.isdir(os.path.join(pack_dir, "tests")))
    if not layout_ok:
        errors.append(
            "source layout missing: need *_test.c + non-test .c (flat) or "
            "src/ + tests/ directories")
    _scan_pack_sources(pack_dir, manifest, errors)


def validate_pack(seeds_dir, pack_id, index_data):
    pack_dir = os.path.join(seeds_dir, pack_id)
    errors = []
    if not os.path.isdir(pack_dir):
        return ["missing pack directory"], {}
    manifest = _check_manifest(pack_id, pack_dir, errors)
    level = manifest.get("verification_level") if isinstance(manifest, dict) else None
    _check_index(pack_id, level, index_data, errors)
    profile_count = _check_profiles(pack_id, pack_dir, manifest, errors)
    mapping = _check_mapping(pack_id, pack_dir, manifest, errors)
    _check_units(pack_id, pack_dir, manifest, mapping, errors)
    _check_readme(pack_id, pack_dir, manifest, errors)
    _check_sources(pack_id, pack_dir, manifest, errors)
    info = {
        "domain": manifest.get("domain") if isinstance(manifest, dict) else None,
        "protocols": manifest.get("protocols") if isinstance(manifest, dict) else None,
        "level": level,
        "profiles": profile_count,
    }
    return errors, info


def validate_tree(root):
    seeds_dir = os.path.join(root, "catalog", "seeds")
    global_errors = []
    results = {}
    if not os.path.isdir(seeds_dir):
        global_errors.append("catalog/seeds directory missing")
        return results, global_errors
    index_path = os.path.join(seeds_dir, "index.json")
    index_data = None
    if not os.path.isfile(index_path):
        global_errors.append("catalog/seeds/index.json missing")
    else:
        try:
            index_data = _load_json(index_path)
        except (OSError, json.JSONDecodeError) as exc:
            global_errors.append(f"catalog/seeds/index.json unreadable: {exc}")
    discovered = sorted(
        name for name in os.listdir(seeds_dir)
        if name.endswith("-pack") and os.path.isdir(os.path.join(seeds_dir, name))
    )
    expected = {domain + "-pack" for domain in DOMAIN_ENUM}
    for pack_id in sorted(expected - set(discovered)):
        results[pack_id] = (["missing pack directory (required by spec enum)"], {})
    for pack_id in discovered:
        results[pack_id] = validate_pack(seeds_dir, pack_id, index_data)
    return results, global_errors


# ------------------------------------------------------------------ selftest

class SelftestError(Exception):
    pass


def _copy_seeds(src_seeds, tmp_root, label):
    dst_seeds = os.path.join(tmp_root, label, "catalog", "seeds")
    os.makedirs(dst_seeds)
    copied = 0
    for name in sorted(os.listdir(src_seeds)):
        src = os.path.join(src_seeds, name)
        if name.endswith("-pack") and os.path.isdir(src):
            shutil.copytree(src, os.path.join(dst_seeds, name))
            copied += 1
        elif name == "index.json" and os.path.isfile(src):
            shutil.copy2(src, os.path.join(dst_seeds, name))
    if copied == 0:
        raise SelftestError("no *-pack directories found under catalog/seeds")
    return os.path.join(tmp_root, label)


def _require_anchor(path, old, label):
    with open(path, encoding="utf-8") as handle:
        text = handle.read()
    if old not in text:
        raise SelftestError(f"{label}: fixture anchor not found in {path}")
    return text


def _replace_once(path, old, new, label):
    text = _require_anchor(path, old, label)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text.replace(old, new, 1))


def _mutate_json(path, mutate, label):
    try:
        data = _load_json(path)
    except (OSError, json.JSONDecodeError) as exc:
        raise SelftestError(f"{label}: cannot load {path}: {exc}") from exc
    if not mutate(data):
        raise SelftestError(f"{label}: fixture anchor not found in {path}")
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(data, handle, indent=1, ensure_ascii=False)
        handle.write("\n")


def _expect_red(root, pack_id, label, needle=None):
    results, global_errors = validate_tree(root)
    errors = results.get(pack_id, ([], {}))[0] + global_errors
    if not errors:
        raise SelftestError(f"{label}: tamper was not detected")
    if needle and not any(needle in err for err in errors):
        raise SelftestError(
            f"{label}: tamper caught for unexpected reason: {errors[0]}")
    print(f"  ok selftest {label}: caught ({errors[0]})")


def selftest(root):
    src_seeds = os.path.join(root, "catalog", "seeds")
    if not os.path.isdir(src_seeds):
        print(f"❌ {TAG} selftest FAIL: catalog/seeds missing under {root}",
              file=sys.stderr)
        return 1
    cases = []
    with tempfile.TemporaryDirectory(prefix="domain-pack-selftest-") as tmp:
        clean = _copy_seeds(src_seeds, tmp, "clean")
        results, global_errors = validate_tree(clean)
        bad = {pack: errs for pack, (errs, _info) in results.items() if errs}
        if global_errors or bad:
            detail = global_errors[:] + [
                f"{pack}: {errs[0]}" for pack, errs in sorted(bad.items())]
            print(f"❌ {TAG} selftest FAIL: clean copy rejected: "
                  f"{'; '.join(detail)}", file=sys.stderr)
            return 1
        if len(results) != len(DOMAIN_ENUM):
            print(f"❌ {TAG} selftest FAIL: clean copy has {len(results)} packs, "
                  f"expected {len(DOMAIN_ENUM)}", file=sys.stderr)
            return 1
        print(f"  ok selftest clean_copy: {len(results)}/{len(DOMAIN_ENUM)} "
              "packs accepted")

        def case_wrap(label, setup, pack_id, needle=None):
            target = _copy_seeds(src_seeds, tmp, label)
            try:
                setup(target)
                _expect_red(target, pack_id, label, needle)
            except SelftestError as exc:
                raise SelftestError(f"{label}: {exc}") from exc
            cases.append(label)

        def setup_a(target):
            path = os.path.join(target, "catalog/seeds/basestation-energy-pack/manifest.json")
            def mutate(data):
                if not isinstance(data, dict):
                    return False
                data["verification_level"] = "L3_HARDWARE"
                data.pop("verification_evidence", None)
                return True
            _mutate_json(path, mutate, "a_l3_without_evidence")

        def setup_b(target):
            profiles = os.path.join(
                target, "catalog/seeds/basestation-energy-pack/profiles")
            names = sorted(n for n in os.listdir(profiles) if n.endswith(".yaml"))
            if len(names) < 2:
                raise SelftestError(
                    "b_single_profile: fixture anchor (>=2 profiles) not found")
            for name in names[1:]:
                os.remove(os.path.join(profiles, name))

        def setup_c(target):
            path = os.path.join(
                target, "catalog/seeds/basestation-energy-pack/config/edge_point_mapping.yaml")
            _replace_once(path, "    name: GRID_AVAILABLE\n",
                          "    name: GRID_AVAILABLE_ORPHAN\n", "c_orphan_point")

        def setup_d(target):
            path = os.path.join(
                target, "catalog/seeds/building-retrofit-pack/config/edge_point_mapping.yaml")
            _replace_once(path, "    unit: degC\n    min: -50.0\n",
                          "    unit: K\n    min: -50.0\n", "d_unit_conflict")

        def setup_e(target):
            path = os.path.join(
                target, "catalog/seeds/basestation-energy-pack/config/edge_point_mapping.yaml")
            _replace_once(
                path,
                "    name: GRID_AVAILABLE\n"
                "    semantic_id: basestation-energy.input.grid_available\n"
                "    value_type: Boolean\n"
                "    access: RO\n",
                "    name: GRID_AVAILABLE\n"
                "    semantic_id: basestation-energy.input.grid_available\n"
                "    value_type: Boolean\n"
                "    access: RW\n",
                "e_rw_without_permission")

        def setup_f(target):
            path = os.path.join(target, "catalog/seeds/basestation-energy-pack/README.md")
            _replace_once(path, "- 不支持：", "- 说明：", "f_missing_label")

        def setup_g(target):
            path = os.path.join(target, "catalog/seeds/basestation-energy-pack/manifest.json")
            def mutate(data):
                if not isinstance(data, dict):
                    return False
                data["domain"] = "outside-spec-enum"
                return True
            _mutate_json(path, mutate, "g_domain_out_of_enum")

        def setup_h(target):
            manifest_path = os.path.join(
                target, "catalog/seeds/basestation-energy-pack/manifest.json")
            def mutate_manifest(data):
                if not isinstance(data, dict):
                    return False
                data["verification_level"] = "L2_SIM_E2E"
                return True
            _mutate_json(manifest_path, mutate_manifest, "h_index_evidence")

            index_path = os.path.join(target, "catalog/seeds/index.json")
            def mutate_index(data):
                if not isinstance(data, dict):
                    return False
                for seed in data.get("seeds", []):
                    if isinstance(seed, dict) and seed.get("name") == "basestation-energy-pack":
                        verify = seed.get("verify")
                        if not isinstance(verify, list):
                            return False
                        kept = [step for step in verify
                                if not (isinstance(step, dict)
                                        and step.get("kind") == "eapp-host-run")]
                        if len(kept) == len(verify):
                            return False
                        seed["verify"] = kept
                        return True
                return False
            _mutate_json(index_path, mutate_index, "h_index_evidence")

        def _append_source(path, snippet, label):
            if not os.path.isfile(path):
                raise SelftestError(f"{label}: fixture anchor {path} missing")
            with open(path, encoding="utf-8") as handle:
                text = handle.read()
            if not text.strip():
                raise SelftestError(f"{label}: fixture anchor {path} empty")
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(text + "\n" + snippet + "\n")

        def setup_i(target):
            path = os.path.join(
                target,
                "catalog/seeds/basestation-energy-pack/basestation_energy.c")
            _append_source(path, (
                "static int selftest_device_open(void) {\n"
                "    return open(\"/dev/ttyS0\", 0);\n"
                "}\n"), "i_core_device_open")

        def setup_j(target):
            path = os.path.join(
                target,
                "catalog/seeds/basestation-energy-pack/basestation_energy.c")
            _append_source(path, (
                "static int selftest_core_connect(void) {\n"
                "    return connect(0, 0, 0);\n"
                "}\n"), "j_core_connect")

        def setup_k(target):
            path = os.path.join(
                target,
                "catalog/seeds/basestation-energy-pack/basestation_energy.c")
            _append_source(path, (
                "static void *selftest_core_alloc(void) {\n"
                "    return malloc(16);\n"
                "}\n"), "k_core_malloc")

        def setup_l(target):
            path = os.path.join(
                target,
                "catalog/seeds/basestation-energy-pack/"
                "basestation_energy_app.c")
            _append_source(path, (
                "static int selftest_glue_connect(void) {\n"
                "    return connect(0, 0, 0);\n"
                "}\n"), "l_glue_connect_without_egress")

        try:
            case_wrap("a_l3_without_evidence", setup_a,
                      "basestation-energy-pack", "L3_HARDWARE requires")
            case_wrap("b_single_profile", setup_b,
                      "basestation-energy-pack", "at least 2 profiles")
            case_wrap("c_orphan_point", setup_c,
                      "basestation-energy-pack", "missing=")
            case_wrap("d_unit_conflict", setup_d,
                      "building-retrofit-pack", "unit conflict")
            case_wrap("e_rw_without_permission", setup_e,
                      "basestation-energy-pack", "requires manifest tags.write")
            case_wrap("f_missing_label", setup_f,
                      "basestation-energy-pack", "不支持")
            case_wrap("g_domain_out_of_enum", setup_g,
                      "basestation-energy-pack", "not in spec enum")
            case_wrap("h_index_evidence", setup_h,
                      "basestation-energy-pack", "eapp-host-run")
            case_wrap("i_core_device_open", setup_i,
                      "basestation-energy-pack", "/dev/")
            case_wrap("j_core_connect", setup_j,
                      "basestation-energy-pack", "forbidden connect()")
            case_wrap("k_core_malloc", setup_k,
                      "basestation-energy-pack", "forbidden malloc()")
            case_wrap("l_glue_connect_without_egress", setup_l,
                      "basestation-energy-pack", "app glue")
        except SelftestError as exc:
            print(f"❌ {TAG} selftest FAIL: {exc}", file=sys.stderr)
            return 1
    print(f"✅ {TAG} selftest ok: clean copy + {len(cases)} tamper cases rejected")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=REPO_ROOT,
                        help="repository root (default: this checkout)")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    if args.selftest:
        return selftest(root)

    results, global_errors = validate_tree(root)
    if global_errors:
        for err in global_errors:
            print(f"❌ {TAG} <root>: {err}", file=sys.stderr)
    ok_count = 0
    failed = bool(global_errors)
    for pack_id in sorted(results):
        errors, info = results[pack_id]
        if errors:
            failed = True
            for err in errors:
                print(f"❌ {TAG} {pack_id}: {err}", file=sys.stderr)
        else:
            ok_count += 1
            protocols = ",".join(info.get("protocols") or [])
            print(
                f"ok {pack_id}: domain={info.get('domain')} "
                f"protocols={protocols} level={info.get('level')} "
                f"profiles={info.get('profiles')}")
    total = len(results)
    if failed:
        print(f"{ok_count}/{total} domain packs ok", file=sys.stderr)
        return 1
    print(f"{ok_count}/{total} domain packs ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
