#!/usr/bin/env python3
"""
run_guard_selftest.py - Refutation Testing for Architecture & CI Quality Guards (AEP-792 / Issue #337)

Implements the "Testing the Gates" paradigm:
1. Executes every guard script against a valid test fixture (Good Fixture) -> MUST PASS (exit 0);
2. Executes every guard script against an invalid violation fixture (Bad Fixture) -> MUST FAIL (exit != 0);
3. Validates that no architectural guard script can become insensitive or silent.
"""

import importlib.util
import json
import re
import shutil
import sys
import os
import subprocess
import tempfile

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
FIXTURES_DIR = os.path.join(REPO_ROOT, "tests", "guards", "fixtures")
SCRIPTS_DIR = os.path.join(REPO_ROOT, "ci", "scripts")

TEST_MATRIX = [
    {
        "guard_name": "check_plane_isolation.py",
        "script": os.path.join(SCRIPTS_DIR, "check_plane_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_plane_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_plane_isolation"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_public_uv_boundary.py",
        "script": os.path.join(SCRIPTS_DIR, "check_public_uv_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_public_uv_boundary"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_public_uv_boundary"),
        "arg_flag": "--root",
        "expect_bad": "UV_BOUNDARY_VIOLATION"
    },
    {
        "guard_name": "check_public_uv_boundary.py (modules PUBLIC libuv)",
        "script": os.path.join(SCRIPTS_DIR, "check_public_uv_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_public_uv_modules"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_public_uv_modules"),
        "arg_flag": "--root",
        "expect_bad": "module links libuv as PUBLIC"
    },
    {
        "guard_name": "check_public_uv_boundary.py (uv_default_loop outside targets/*/app)",
        "script": os.path.join(SCRIPTS_DIR, "check_public_uv_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_public_uv_default_loop"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_public_uv_default_loop"),
        "arg_flag": "--root",
        "expect_bad": "uv_default_loop() is forbidden outside targets/*/app/"
    },
    {
        "guard_name": "check_public_uv_boundary.py (public header dependency leaks)",
        "script": os.path.join(SCRIPTS_DIR, "check_public_uv_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_public_header_leaks"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_public_header_leaks"),
        "arg_flag": "--root",
        "expect_bad": "forbidden third-party header include in a public header"
    },
    {
        "guard_name": "check_no_legacy_contract_docs.py",
        "script": os.path.join(SCRIPTS_DIR, "check_no_legacy_contract_docs.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_legacy_contract_docs"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_legacy_contract_docs"),
        "arg_flag": "--root",
        "expect_bad": "LEGACY_CONTRACT_DOC"
    },
    {
        "guard_name": "check_protocol_id_isolation.py",
        "script": os.path.join(SCRIPTS_DIR, "check_protocol_id_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_protocol_id_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_protocol_id_isolation"),
        "arg_flag": "--root",
        "expect_bad": "PROTOCOL_ID_OUTSIDE_CMD"
    },
    {
        "guard_name": "check_architecture_graph.py",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_cmake_cycle"),
        "arg_flag": "--root",
        "expect_bad": "TARGET_CYCLE"
    },
    {
        "guard_name": "check_architecture_graph.py (include cycle)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_include_cycle"),
        "arg_flag": "--root",
        "expect_bad": "INCLUDE_CYCLE"
    },
    {
        "guard_name": "check_architecture_graph.py (layer direction)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_layer"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        # W2-06: the components -> infra allowance is deleted from the live
        # matrix; this fixture proves a new include or link edge fails.
        "guard_name": "check_architecture_graph.py (components -> infra)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_components_infra"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (unregistered skip)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_skip"),
        "arg_flag": "--root",
        "expect_bad": "UNREGISTERED_PARSE_GAP"
    },
    {
        "guard_name": "check_architecture_graph.py (include direction and basename fallback)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_include_direction"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (forbidden header)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph_self_header"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_forbidden_header"),
        "arg_flag": "--root",
        "expect_bad": "FORBIDDEN_HEADER"
    },
    {
        "guard_name": "check_architecture_graph.py (ALIAS)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_alias"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (semicolon list)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_semicolon"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (bracket args and comments)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_brackets"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (macro include)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_include_macro"),
        "arg_flag": "--root",
        "expect_bad": "include-macro"
    },
    {
        "guard_name": "check_architecture_graph.py (comment between # and include)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_include_comment"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (// line continuation)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph_comment_continuation"),
        "bad_target": None,
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_architecture_graph.py (BOM, digraph and backslash continuation)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_include_phase2"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (quoted include containing '>')",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_quoted_gt"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (escaped '(' in a CMake command)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_escape_paren"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (keyword case sensitivity)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_keyword_case"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (list APPEND)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_list_append"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (PARENT_SCOPE)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_parent_scope"),
        "arg_flag": "--root",
        "expect_bad": "cmake-parent-scope"
    },
    {
        "guard_name": "check_architecture_graph.py (include relative to CMAKE_CURRENT_SOURCE_DIR)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_include_source_dir"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (CMAKE_MODULE_PATH)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_module_path"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (missing custom module)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_module_missing"),
        "arg_flag": "--root",
        "expect_bad": "cmake-module"
    },
    {
        "guard_name": "check_architecture_graph.py (quoted semicolon escape)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_quoted_escape"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (target ownership by definition file)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_unowned_target"),
        "arg_flag": "--root",
        "expect_bad": "cmake-unowned-target"
    },
    {
        "guard_name": "check_architecture_graph.py (module-internal fixtures dir)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_prune_path"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (cmake/CMakeLists.txt parsed)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_cmake_dir"),
        "arg_flag": "--root",
        "expect_bad": "cmake-unowned-target"
    },
    {
        "guard_name": "check_architecture_graph.py (composition_roots missing path)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_composition_roots_path"),
        "arg_flag": "--root",
        "expect_bad": "missing path"
    },
    {
        "guard_name": "check_architecture_graph.py (composition_roots stale path)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_composition_roots_stale"),
        "arg_flag": "--root",
        "expect_bad": "does not exist"
    },
    {
        "guard_name": "check_architecture_graph.py (forbidden_headers non-normalized files path)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_forbidden_files"),
        "arg_flag": "--root",
        "expect_bad": "not normalized"
    },
    {
        "guard_name": "check_architecture_graph.py (sources whitelist)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_sources"),
        "arg_flag": "--root",
        "expect_bad": "unknown source"
    },
    {
        "guard_name": "check_architecture_graph.py (duplicate sources entry)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_sources_duplicate"),
        "arg_flag": "--root",
        "expect_bad": "duplicate sources"
    },
    {
        "guard_name": "check_architecture_graph.py (duplicate matrix entry)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_duplicate_entry"),
        "arg_flag": "--root",
        "expect_bad": "duplicates an earlier entry"
    },
    {
        "guard_name": "check_architecture_graph.py (layer-qualified shared surface)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_shared_surface_layer"),
        "arg_flag": "--root",
        "expect_bad": "INCLUDE_CYCLE"
    },
    {
        "guard_name": "check_architecture_graph.py (IMPORTED/ALIAS case sensitivity)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_lowercase_options"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (variable target and link)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_variable"),
        "arg_flag": "--root",
        "expect_bad": "link foundation_base"
    },
    {
        "guard_name": "check_architecture_graph.py (include recursion)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_cmake_include"),
        "arg_flag": "--root",
        "expect_bad": "link foundation_base"
    },
    {
        "guard_name": "check_architecture_graph.py (include cycle)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_cmake_include_cycle"),
        "arg_flag": "--root",
        "expect_bad": "cmake-include-cycle"
    },
    {
        "guard_name": "check_architecture_graph.py (unparseable include)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_cmake_include_missing"),
        "arg_flag": "--root",
        "expect_bad": "cmake-include"
    },
    {
        "guard_name": "check_architecture_graph.py (layer-qualified cycle nodes)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_cycle_layers"),
        "arg_flag": "--root",
        "expect_bad": "modules/io -> adapters/io"
    },
    {
        "guard_name": "check_architecture_graph.py (other layer scan)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_other"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (ambiguous basename)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_ambiguous"),
        "arg_flag": "--root",
        "expect_bad": "include-ambiguous"
    },
    {
        "guard_name": "check_architecture_graph.py (unique basename owner)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_basename_owner"),
        "arg_flag": "--root",
        "expect_bad": "UNDECLARED_EDGE"
    },
    {
        "guard_name": "check_architecture_graph.py (ambiguous basename outside include roots)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_basename_ambiguous"),
        "arg_flag": "--root",
        "expect_bad": "include-ambiguous"
    },
    {
        "guard_name": "check_architecture_graph.py (declared but unregistered target)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_declared_target"),
        "arg_flag": "--root",
        "expect_bad": "cmake-declared-target"
    },
    {
        "guard_name": "check_architecture_graph.py (schema unknown key)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema"),
        "arg_flag": "--root",
        "expect_bad": "MATRIX_SCHEMA"
    },
    {
        "guard_name": "check_architecture_graph.py (schema missing section)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_missing"),
        "arg_flag": "--root",
        "expect_bad": "missing section known_skips"
    },
    {
        "guard_name": "check_architecture_graph.py (schema missing composition_roots)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_composition_roots"),
        "arg_flag": "--root",
        "expect_bad": "missing section composition_roots"
    },
    {
        "guard_name": "check_architecture_graph.py (schema dead file)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_file"),
        "arg_flag": "--root",
        "expect_bad": "file does not exist"
    },
    {
        "guard_name": "check_architecture_graph.py (schema bad JSON)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_schema_json"),
        "arg_flag": "--root",
        "expect_bad": "cannot read matrix"
    },
    {
        "guard_name": "check_architecture_graph.py (stale known skip)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_arch_graph_stale_skip"),
        "arg_flag": "--root",
        "expect_bad": "STALE_KNOWN_SKIP"
    },
    {
        "guard_name": "check_architecture_graph.py (self-owned forbidden header)",
        "script": os.path.join(SCRIPTS_DIR, "check_architecture_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_arch_graph_self_header"),
        "bad_target": None,
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_app_isolation.py",
        "script": os.path.join(SCRIPTS_DIR, "check_app_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_app_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_app_isolation"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_no_dynamic_memory.py",
        "script": os.path.join(SCRIPTS_DIR, "check_no_dynamic_memory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_dynamic_memory"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_dynamic_memory"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_no_dynamic_memory.py (rt-alloc-ok)",
        "script": os.path.join(SCRIPTS_DIR, "check_no_dynamic_memory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_rt_alloc_ok"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_rt_alloc_bare"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_no_dynamic_memory.py (rt-alloc-ok block comment)",
        "script": os.path.join(SCRIPTS_DIR, "check_no_dynamic_memory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_rt_alloc_ok"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_rt_alloc_block"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_stack_usage.py",
        "script": os.path.join(SCRIPTS_DIR, "check_stack_usage.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_stack_usage"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_stack_usage"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_stack_usage.py (opt-out)",
        "script": os.path.join(SCRIPTS_DIR, "check_stack_usage.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_stack_optout"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_stack_optout"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_dependencies.py",
        "script": os.path.join(SCRIPTS_DIR, "check_dependencies.py"),
        "good_target": os.path.join(REPO_ROOT, "ci", "dependencies.json"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_dependencies.json"),
        "arg_flag": "--file"
    },
    {
        "guard_name": "check_sbom.py",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom.py"),
        "good_target": REPO_ROOT,
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_sbom_links.py",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom_links.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sbom_links"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom_links"),
        "arg_flag": "--root",
        "expect_bad": "libmystery.a"
    },
    {
        "guard_name": "check_sbom_links.py (empty list)",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom_links.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sbom_links"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom_links_empty"),
        "arg_flag": "--root",
        "expect_bad": "linked-library list is empty"
    },
    {
        "guard_name": "check_sbom_links.py (path separator)",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom_links.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sbom_links"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom_links_path"),
        "arg_flag": "--root",
        "expect_bad": "bare artifact name"
    },
    {
        "guard_name": "check_sbom_artifacts.py",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom_artifacts.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sbom_artifacts"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom_artifacts_missing"),
        "arg_flag": "--root",
        "expect_bad": "libmissing.a"
    },
    {
        "guard_name": "check_sbom_artifacts.py (path escape)",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom_artifacts.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sbom_artifacts"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom_artifacts_path_escape"),
        "arg_flag": "--root",
        "expect_bad": "repo-relative directory inside the root"
    },
    {
        "guard_name": "check_sbom_artifacts.py (artifacts type)",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom_artifacts.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sbom_artifacts"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom_artifacts_bad_type"),
        "arg_flag": "--root",
        "expect_bad": "list of non-empty strings"
    },
    {
        "guard_name": "check_sbom_artifacts.py (artifact symlink)",
        "script": os.path.join(SCRIPTS_DIR, "check_sbom_artifacts.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sbom_artifacts"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sbom_artifacts_symlink"),
        "arg_flag": "--root",
        "expect_bad": "libevil.a"
    },
    {
        "guard_name": "check_python_lock.py",
        "script": os.path.join(SCRIPTS_DIR, "check_python_lock.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_python_lock"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_python_lock_missing_hash"),
        "arg_flag": "--root",
        "expect_bad": "has no --hash"
    },
    {
        "guard_name": "check_python_lock.py (unpinned)",
        "script": os.path.join(SCRIPTS_DIR, "check_python_lock.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_python_lock"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_python_lock_unpinned"),
        "arg_flag": "--root",
        "expect_bad": "not pinned to ==version"
    },
    {
        "guard_name": "check_python_lock.py (missing top-level)",
        "script": os.path.join(SCRIPTS_DIR, "check_python_lock.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_python_lock"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_python_lock_missing_top"),
        "arg_flag": "--root",
        "expect_bad": "missing or not marked"
    },
    {
        "guard_name": "check_python_lock.py (duplicate)",
        "script": os.path.join(SCRIPTS_DIR, "check_python_lock.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_python_lock"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_python_lock_duplicate"),
        "arg_flag": "--root",
        "expect_bad": "duplicate locked package"
    },
    {
        "guard_name": "check_python_lock.py (version)",
        "script": os.path.join(SCRIPTS_DIR, "check_python_lock.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_python_lock"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_python_lock_version"),
        "arg_flag": "--root",
        "expect_bad": "invalid pinned requirement"
    },
    {
        "guard_name": "check_exemptions.py",
        "script": os.path.join(SCRIPTS_DIR, "check_exemptions.py"),
        "good_target": os.path.join(REPO_ROOT, "ci", "exemptions.json"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_exemptions.json"),
        "arg_flag": "--file"
    },
    {
        "guard_name": "check_caller_allocated_storage.py",
        "script": os.path.join(SCRIPTS_DIR, "check_caller_allocated_storage.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_caller_storage"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_caller_storage"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_caller_allocated_storage.py (#412 ratchet new gap)",
        "script": os.path.join(SCRIPTS_DIR, "check_caller_allocated_storage.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_caller_storage"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_caller_ratchet_new_gap"),
        "arg_flag": "--root",
        "expect_bad": "CREATE_WITHOUT_CREATE_IN"
    },
    {
        "guard_name": "check_caller_allocated_storage.py (#412 ratchet stale baseline)",
        "script": os.path.join(SCRIPTS_DIR, "check_caller_allocated_storage.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_caller_storage"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_caller_ratchet_stale_baseline"),
        "arg_flag": "--root",
        "expect_bad": "STALE_CREATE_IN_BASELINE"
    },
    {
        "guard_name": "check_point_store_purity.py",
        "script": os.path.join(SCRIPTS_DIR, "check_point_store_purity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_point_store_purity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_point_store_purity"),
        "arg_flag": "--root",
        "expect_bad": "DUPLICATE_RESOLVER"
    },
    {
        "guard_name": "check_aggregate_boundary.py",
        "script": os.path.join(SCRIPTS_DIR, "check_aggregate_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_aggregate_boundary"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_aggregate_boundary"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_composition_root.py",
        "script": os.path.join(SCRIPTS_DIR, "check_composition_root.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_composition_root"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_composition_root"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_guard_path_independence.py",
        "script": os.path.join(SCRIPTS_DIR, "check_guard_path_independence.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_guard_path_independence"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_guard_path_independence"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_datahub_shadow_boundary.py",
        "script": os.path.join(SCRIPTS_DIR, "check_datahub_shadow_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_datahub_shadow_boundary"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_datahub_shadow_boundary"),
        "arg_flag": "--root",
        "expect_bad": "DATAHUB_SHADOW_BOUNDARY"
    },
    {
        "guard_name": "check_open_closed_plugins.py",
        "script": os.path.join(SCRIPTS_DIR, "check_open_closed_plugins.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_open_closed"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_open_closed"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_single_responsibility.py",
        "script": os.path.join(SCRIPTS_DIR, "check_single_responsibility.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_single_responsibility"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_single_responsibility"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_single_responsibility.py (multiline)",
        "script": os.path.join(SCRIPTS_DIR, "check_single_responsibility.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_single_responsibility"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_srp_multiline"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_component_boundary.py",
        "script": os.path.join(SCRIPTS_DIR, "check_component_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_component_boundary"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_component_boundary"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_product_build_graph.py",
        "script": os.path.join(SCRIPTS_DIR, "check_product_build_graph.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_build_graph"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_build_graph"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_product_symbol_isolation.py (non-domain symbol)",
        "script": os.path.join(SCRIPTS_DIR, "check_product_symbol_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_symbol_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_symbol_isolation_ecg"),
        "arg_flag": "--build",
        "expect_bad": "ecg_arrhythmia_detect"
    },
    {
        "guard_name": "check_product_symbol_isolation.py (cross-product symbol)",
        "script": os.path.join(SCRIPTS_DIR, "check_product_symbol_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_symbol_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_symbol_isolation_cross"),
        "arg_flag": "--build",
        "expect_bad": "dcu_698_init"
    },
    {
        "guard_name": "check_product_symbol_isolation.py (embedded domain token)",
        "script": os.path.join(SCRIPTS_DIR, "check_product_symbol_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_symbol_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_symbol_isolation_smartbox"),
        "arg_flag": "--build",
        "expect_bad": "handle_smartbox_eval_transformer_life"
    },
    {
        "guard_name": "check_product_symbol_isolation.py (iems-cli product)",
        "script": os.path.join(SCRIPTS_DIR, "check_product_symbol_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_symbol_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_symbol_isolation_iems_cli"),
        "arg_flag": "--build",
        "extra_args": ["--product", "iems-cli"],
        "expect_bad": "stage_ecg_anomaly_create"
    },
    {
        "guard_name": "check_product_symbol_isolation.py (edge-gateway product)",
        "script": os.path.join(SCRIPTS_DIR, "check_product_symbol_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_symbol_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_symbol_isolation_cross"),
        "arg_flag": "--build",
        "extra_args": ["--product", "edge-gateway"],
        "expect_bad": "dcu_698_init"
    },
    {
        "guard_name": "check_component_metadata.py",
        "script": os.path.join(SCRIPTS_DIR, "check_component_metadata.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_component_metadata"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_component_metadata"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_baseline_caps.py",
        "script": os.path.join(SCRIPTS_DIR, "check_baseline_caps.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_baseline_caps"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_baseline_caps"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_composition_root_budget.py",
        "script": os.path.join(SCRIPTS_DIR, "check_composition_root_budget.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_budget"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_budget"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_composition_root_budget.py (getenv outside config_load)",
        "script": os.path.join(SCRIPTS_DIR, "check_composition_root_budget.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_budget"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_budget_getenv"),
        "arg_flag": "--root",
        "expect_bad": "getenv() outside"
    },
    {
        "guard_name": "check_net_buf_alloc_timeout.py",
        "script": os.path.join(SCRIPTS_DIR, "check_net_buf_alloc_timeout.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_net_buf_timeout"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_net_buf_timeout"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_net_buf_alloc_timeout.py (null pool)",
        "script": os.path.join(SCRIPTS_DIR, "check_net_buf_alloc_timeout.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_net_buf_timeout"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_net_buf_null_pool"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_script_permissions.py",
        "script": os.path.join(SCRIPTS_DIR, "check_script_permissions.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_script_permissions"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_script_permissions"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_test_registration.py",
        "script": os.path.join(SCRIPTS_DIR, "check_test_registration.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_test_registration"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_test_registration"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_app_host_no_exec.py",
        "script": os.path.join(SCRIPTS_DIR, "check_app_host_no_exec.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_app_host_no_exec"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_app_host_no_exec"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_app_host_no_exec.py (data dir mount flags)",
        "script": os.path.join(SCRIPTS_DIR, "check_app_host_no_exec.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_launcher_data_mount"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_launcher_data_mount"),
        "arg_flag": "--root",
        "expect_bad": "MS_NOEXEC"
    },
    {
        "guard_name": "check_uv_stack_close.py",
        "script": os.path.join(SCRIPTS_DIR, "check_uv_stack_close.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_uv_stack_close"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_uv_stack_close"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_foundation_standalone.py",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_standalone.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_standalone"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_foundation_standalone"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_foundation_standalone.py (baseline entry)",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_standalone.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_standalone"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_foundation_standalone_stale"),
        "arg_flag": "--root",
        "expect_bad": "baseline entry"
    },
    {
        # Zero-backdoor policy: a pinned component private header is still
        # a forbidden include from targets/.
        "guard_name": "check_foundation_standalone.py (pinned component header)",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_standalone.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_standalone"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_foundation_standalone_pinned"),
        "arg_flag": "--root",
        "expect_bad": "private-header backdoor"
    },
    {
        # infra/ private headers are rejected on the same terms.
        "guard_name": "check_foundation_standalone.py (infra private header)",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_standalone.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_standalone"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_foundation_standalone_infra"),
        "arg_flag": "--root",
        "expect_bad": "private-header backdoor"
    },
    {
        "guard_name": "check_foundation_standalone.py (infra baseline entry)",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_standalone.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_standalone"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_foundation_standalone_infra_baseline"),
        "arg_flag": "--root",
        "expect_bad": "baseline entry"
    },
    {
        "guard_name": "check_dlt698_decode_arena.py",
        "script": os.path.join(SCRIPTS_DIR, "check_dlt698_decode_arena.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_dlt698_decode_arena"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_dlt698_decode_arena"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_stage_registry.py",
        "script": os.path.join(SCRIPTS_DIR, "check_stage_registry.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_stage_registry"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_stage_registry"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_app_abi_surface.py",
        "script": os.path.join(SCRIPTS_DIR, "check_app_abi_surface.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_abi_surface"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_abi_surface"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_app_abi_surface.py (v2 fixture)",
        "script": os.path.join(SCRIPTS_DIR, "check_app_abi_surface.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_abi_surface_v2"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_abi_surface_v2"),
        "arg_flag": "--root",
        "expect_bad": "dispatches it but"
    },
    {
        "guard_name": "check_app_abi_surface.py (v2 server dispatch)",
        "script": os.path.join(SCRIPTS_DIR, "check_app_abi_surface.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_abi_surface_v2"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_abi_surface_v2_no_dispatch"),
        "arg_flag": "--root",
        "expect_bad": "does not call app_host_v2_dispatch()"
    },
    {
        "guard_name": "check_crypto_boundary.py",
        "script": os.path.join(SCRIPTS_DIR, "check_crypto_boundary.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_crypto_boundary"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_crypto_boundary"),
        "arg_flag": "--root"
    },
    {
        # The negative fixture's baseline names a file that does not exist, so
        # a deleted header in public_structs.txt fails CI instead of lingering.
        "guard_name": "check_public_structs.py",
        "script": os.path.join(SCRIPTS_DIR, "check_public_structs.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_public_structs"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_public_structs"),
        "arg_flag": "--root",
        "expect_bad": "STALE_BASELINE"
    },
    {
        # Takes a captured build log instead of a source tree; the CI build step
        # tees it to build/build.log and runs this guard right after the build.
        "guard_name": "check_build_warnings.py",
        "script": os.path.join(SCRIPTS_DIR, "check_build_warnings.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_build_warnings", "build.log"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_build_warnings", "build.log"),
        "arg_flag": "--log"
    },
    {
        "guard_name": "check_strncpy_bounds.py",
        "script": os.path.join(SCRIPTS_DIR, "check_strncpy_bounds.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_strncpy_bounds"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_strncpy_bounds"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_ftell_checked.py",
        "script": os.path.join(SCRIPTS_DIR, "check_ftell_checked.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_ftell_checked"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_ftell_checked"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_alloc_null.py",
        "script": os.path.join(SCRIPTS_DIR, "check_alloc_null.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_alloc_null"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_alloc_null"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_sanitizer_perf_gates.py",
        "script": os.path.join(SCRIPTS_DIR, "check_sanitizer_perf_gates.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sanitizer_perf"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sanitizer_perf"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_app_export_dispatch.py",
        "script": os.path.join(SCRIPTS_DIR, "check_app_export_dispatch.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_app_export_dispatch"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_app_export_dispatch"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_sdk_signature.py",
        "script": os.path.join(SCRIPTS_DIR, "check_sdk_signature.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sdk_signature"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sdk_signature"),
        "arg_flag": "--root"
    },
    {
        # 负例是动态的：把真实 docs 复制到临时目录再改坏一行，
        # 见 main() 里的 "DCU 698 catalog" 段。
        "guard_name": "check_dcu_698_catalog.py",
        "script": os.path.join(SCRIPTS_DIR, "check_dcu_698_catalog.py"),
        "good_target": REPO_ROOT,
        "bad_target": None,
        "arg_flag": "--root"
    },
    {
        # W2-02 声明式注册表：生成头必须与 YAML 逐字节一致；
        # 动态改坏真实副本见 main() 里的 "DCU_698_REGISTRY" 段。
        "guard_name": "check_dcu_698_registry.py",
        "script": os.path.join(SCRIPTS_DIR, "check_dcu_698_registry.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_dcu_698_registry"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_dcu_698_registry"),
        "arg_flag": "--root",
        "expect_bad": "DRIFT"
    },
    {
        # DCU 产品线：覆盖账/向量索引/Profile 装配；负例经 --selftest 动态验证。
        "guard_name": "check_dcu_product_line.py",
        "script": os.path.join(SCRIPTS_DIR, "check_dcu_product_line.py"),
        "good_target": REPO_ROOT,
        "bad_target": None,
        "arg_flag": "--root"
    },
    {
        # Domain pack 规范守卫：负例经 --selftest 动态验证（复制 catalog/seeds
        # 后逐项篡改 manifest/profiles/mapping/README/index）。
        "guard_name": "check_domain_pack.py",
        "script": os.path.join(SCRIPTS_DIR, "check_domain_pack.py"),
        "good_target": REPO_ROOT,
        "bad_target": None,
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_ci_gate_parity.py",
        "script": os.path.join(SCRIPTS_DIR, "check_ci_gate_parity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_ci_gate_parity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_ci_gate_parity"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_ci_gate_parity.py (dropped argument)",
        "script": os.path.join(SCRIPTS_DIR, "check_ci_gate_parity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_ci_gate_parity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_ci_gate_parity_args"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_ci_gate_parity.py (dropped formal job)",
        "script": os.path.join(SCRIPTS_DIR, "check_ci_gate_parity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_ci_gate_parity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_ci_gate_parity_formal"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_formal_isolation.py",
        "script": os.path.join(SCRIPTS_DIR, "check_formal_isolation.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_formal_isolation"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_formal_isolation"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_ci_gate_parity.py (dropped environment assignment)",
        "script": os.path.join(SCRIPTS_DIR, "check_ci_gate_parity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_ci_gate_parity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_ci_gate_parity_env"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_privileged_test_runs.py",
        "script": os.path.join(SCRIPTS_DIR, "check_privileged_test_runs.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_privileged_test_runs"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_privileged_test_runs"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_acceptance_tasks.py",
        "script": os.path.join(SCRIPTS_DIR, "check_acceptance_tasks.py"),
        "good_target": os.path.join(FIXTURES_DIR, "acceptance_tasks", "good"),
        "bad_target": os.path.join(FIXTURES_DIR, "acceptance_tasks", "bad_missing"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_acceptance_tasks.py (nonzero)",
        "script": os.path.join(SCRIPTS_DIR, "check_acceptance_tasks.py"),
        "good_target": os.path.join(FIXTURES_DIR, "acceptance_tasks", "good"),
        "bad_target": os.path.join(FIXTURES_DIR, "acceptance_tasks", "bad_nonzero"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_test_io_eintr.py",
        "script": os.path.join(SCRIPTS_DIR, "check_test_io_eintr.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_test_io_eintr"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_test_io_eintr"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_test_io_eintr.py (MSG_DONTWAIT)",
        "script": os.path.join(SCRIPTS_DIR, "check_test_io_eintr.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_test_io_dontwait"),
        "bad_target": None,
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_test_io_eintr.py (EINTR branch)",
        "script": os.path.join(SCRIPTS_DIR, "check_test_io_eintr.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_test_io_eintr_branch"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_test_io_eintr_branch"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_protocol_selection.py",
        "script": os.path.join(SCRIPTS_DIR, "check_protocol_selection.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_protocol_selection"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_protocol_selection"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_protocol_selection.py (comments)",
        "script": os.path.join(SCRIPTS_DIR, "check_protocol_selection.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_protocol_selection_comment"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_protocol_selection_comment"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_iems_control_slave.py",
        "script": os.path.join(SCRIPTS_DIR, "check_iems_control_slave.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_iems_control_slave"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_iems_control_slave"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_iems_soc_policy.py",
        "script": os.path.join(SCRIPTS_DIR, "check_iems_soc_policy.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_iems_soc_policy"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_iems_soc_policy"),
        "arg_flag": "--root",
        "expect_bad": "legacy SOC literal"
    },
    {
        "guard_name": "check_iems_stdout_line_buffered.py",
        "script": os.path.join(SCRIPTS_DIR, "check_iems_stdout_line_buffered.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_iems_stdout_line_buffer"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_iems_stdout_line_buffer"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl"),
        "arg_flag": "--root",
        "expect_bad": "SLAVE_ENGINE_WRITE_ACL"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py (renamed gate)",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl_renamed"),
        "arg_flag": "--root",
        "expect_bad": "_renamed_gate"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py (inline gate with pointer arg)",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl_inline_ptr"),
        "arg_flag": "--root",
        "expect_bad": "_inline_gate"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py (static inline gate)",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl_inline"),
        "arg_flag": "--root",
        "expect_bad": "_inline_gate2"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py (K&R definition)",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl_knr"),
        "arg_flag": "--root",
        "expect_bad": "_gate_kr"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py (K&R indented declaration)",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl_knr_indent"),
        "arg_flag": "--root",
        "expect_bad": "_gate_kr_i"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py (K&R attribute line)",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl_knr_attr"),
        "arg_flag": "--root",
        "expect_bad": "_gate_kr_attr"
    },
    {
        "guard_name": "check_slave_engine_no_write_acl.py (K&R multi-line header)",
        "script": os.path.join(SCRIPTS_DIR, "check_slave_engine_no_write_acl.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_slave_engine_no_write_acl"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_slave_engine_no_write_acl_knr_multiline"),
        "arg_flag": "--root",
        "expect_bad": "_kr_gate"
    },
    {
        "guard_name": "check_iems_control_slave.py (hex literal)",
        "script": os.path.join(SCRIPTS_DIR, "check_iems_control_slave.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_iems_control_slave"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_iems_control_slave_hex"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_iems_command_egress.py",
        "script": os.path.join(SCRIPTS_DIR, "check_iems_command_egress.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_iems_command_egress"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_iems_command_egress"),
        "arg_flag": "--root",
        "expect_bad": "FAIL edge_api_write_tag_ex infra/uds_rpc/src/new_endpoint.c:2"
    },
    {
        # The `_ex` raw-io entry is egress too: a targets/iems caller must be
        # rejected, not silently allowed through the new API.
        "guard_name": "check_iems_command_egress.py (raw_io_ex)",
        "script": os.path.join(SCRIPTS_DIR, "check_iems_command_egress.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_iems_command_egress"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_iems_command_egress"),
        "arg_flag": "--root",
        "expect_bad": "FAIL edge_api_raw_io_ex targets/iems/app/raw_io_ex.c:2"
    },
    {
        "guard_name": "check_iems_safety_boundaries.py",
        "script": os.path.join(SCRIPTS_DIR, "check_iems_safety_boundaries.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_iems_safety_boundaries"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_iems_safety_boundaries"),
        "arg_flag": "--root",
        "expect_bad": "IEMS_WRITE_BOUNDARY targets/iems/app/iems_node.c"
    },
    {
        "guard_name": "check_acceptance_wrapper_signals.py",
        "script": os.path.join(SCRIPTS_DIR, "check_acceptance_wrapper_signals.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_acceptance_wrapper_signals"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_acceptance_wrapper_signals"),
        "arg_flag": "--root"
    },
    {
        "guard_name": "check_doc_references.py (missing path)",
        "script": os.path.join(SCRIPTS_DIR, "check_doc_references.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_doc_references"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_doc_references"),
        "arg_flag": "--root",
        "expect_bad": "文件不存在"
    },
    {
        "guard_name": "check_doc_references.py (missing symbol in ADR)",
        "script": os.path.join(SCRIPTS_DIR, "check_doc_references.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_doc_references"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_doc_references_symbol"),
        "arg_flag": "--root",
        "expect_bad": "符号不存在"
    },
    {
        "guard_name": "check_doc_references.py (missing path in ENDSTATE)",
        "script": os.path.join(SCRIPTS_DIR, "check_doc_references.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_doc_references"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_doc_references_endstate"),
        "arg_flag": "--root",
        "expect_bad": "文件不存在"
    },
    {
        "guard_name": "check_doc_references.py (missing path in app-platform)",
        "script": os.path.join(SCRIPTS_DIR, "check_doc_references.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_doc_references"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_doc_references_app_platform"),
        "arg_flag": "--root",
        "expect_bad": "文件不存在"
    },
    {
        "guard_name": "check_doc_references.py (comment-only symbol)",
        "script": os.path.join(SCRIPTS_DIR, "check_doc_references.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_doc_references"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_doc_references_comment_symbol"),
        "arg_flag": "--root",
        "expect_bad": "符号不存在"
    },
    {
        "guard_name": "check_doc_references.py (missing products path)",
        "script": os.path.join(SCRIPTS_DIR, "check_doc_references.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_doc_references"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_doc_references_products"),
        "arg_flag": "--root",
        "expect_bad": "文件不存在"
    },
    {
        "guard_name": "check_no_edge_io_tombstones.py",
        "script": os.path.join(SCRIPTS_DIR, "check_no_edge_io_tombstones.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_edge_io_tombstones"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_edge_io_tombstones"),
        "arg_flag": "--root",
        "expect_bad": "tombstone file is back"
    },
    {
        "guard_name": "check_no_edge_io_tombstones.py (absolute path)",
        "script": os.path.join(SCRIPTS_DIR, "check_no_edge_io_tombstones.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_edge_io_tombstones"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_edge_io_workspaces_path"),
        "arg_flag": "--root",
        "expect_bad": "absolute /workspaces/ path"
    },
    {
        "guard_name": "check_no_edge_io_tombstones.py (tests workspaces path)",
        "script": os.path.join(SCRIPTS_DIR, "check_no_edge_io_tombstones.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_edge_io_tombstones"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_test_workspaces_path"),
        "arg_flag": "--root",
        "expect_bad": "absolute /workspaces/edgeos/ path in tests/*.c"
    },
    {
        "guard_name": "config_inventory.py (missing file)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_inventory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_inventory"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_inventory_missing_file"),
        "arg_flag": "--root",
        "expect_bad": "missing file"
    },
    {
        "guard_name": "config_inventory.py (extra file)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_inventory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_inventory"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_inventory_extra_file"),
        "arg_flag": "--root",
        "expect_bad": "unexpected file"
    },
    {
        "guard_name": "config_inventory.py (hash mismatch)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_inventory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_inventory"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_inventory_hash_mismatch"),
        "arg_flag": "--root",
        "expect_bad": "sha256 mismatch"
    },
    {
        "guard_name": "config_inventory.py (invalid JSON)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_inventory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_inventory"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_inventory_invalid_json"),
        "arg_flag": "--root",
        "expect_bad": "parse error"
    },
    {
        "guard_name": "config_inventory.py (missing manifest)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_inventory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_inventory"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_inventory_missing_manifest"),
        "arg_flag": "--root",
        "expect_bad": "manifest not found"
    },
    {
        "guard_name": "config_inventory.py (malformed manifest)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_inventory.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_inventory"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_inventory_malformed_manifest"),
        "arg_flag": "--root",
        "expect_bad": "manifest not readable"
    },
    {
        "guard_name": "config_schema.py (unknown key)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_unknown_key"),
        "arg_flag": "--root",
        "expect_bad": "UNKNOWN_KEY unexpected"
    },
    {
        "guard_name": "config_schema.py (missing required)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_missing_required"),
        "arg_flag": "--root",
        "expect_bad": "MISSING_REQUIRED dev_class[0].devs[0].channel"
    },
    {
        "guard_name": "config_schema.py (bad reference)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_bad_reference"),
        "arg_flag": "--root",
        "expect_bad": "BAD_REFERENCE dev_class[0].devs[0].channel"
    },
    {
        "guard_name": "config_schema.py (plaintext secret)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_plaintext_secret"),
        "arg_flag": "--root",
        "expect_bad": "PLAINTEXT_SECRET pass"
    },
    {
        "guard_name": "config_schema.py (missing schema_version)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema_converted"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_missing_version"),
        "arg_flag": "--root",
        "expect_bad": "MISSING_SCHEMA_VERSION"
    },
    {
        "guard_name": "config_schema.py (missing template)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_missing_template"),
        "arg_flag": "--root",
        "expect_bad": "template not found"
    },
    {
        "guard_name": "config_schema.py (bad pub tag)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_bad_pub_tag"),
        "arg_flag": "--root",
        "expect_bad": "MissingTag"
    },
    {
        "guard_name": "config_schema.py (P2 unknown key)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_p2_unknown_key"),
        "arg_flag": "--root",
        "expect_bad": "UNKNOWN_KEY dev[0].blocks[0].sub_id[0].unexpected"
    },
    {
        "guard_name": "config_schema.py (P2 missing required)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_p2_missing_required"),
        "arg_flag": "--root",
        "expect_bad": "MISSING_REQUIRED pub_dev_list[0].tags"
    },
    {
        "guard_name": "config_schema.py (P2 bad type)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_p2_bad_type"),
        "arg_flag": "--root",
        "expect_bad": "TYPE_MISMATCH sample_rate"
    },
    {
        "guard_name": "config_schema.py (north map tuple type)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_north_map_bad_row"),
        "arg_flag": "--root",
        "expect_bad": "TYPE_MISMATCH pts[0].pointInfo[0][1]"
    },
    {
        "guard_name": "config_schema.py (rate_fig bad type)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "config_schema.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_config_schema"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_config_schema_rate_fig_bad_type"),
        "arg_flag": "--root",
        "expect_bad": "TYPE_MISMATCH [0].write.send_0"
    },
    {
        "guard_name": "convert_config.py (unknown key)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "convert_config.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_convert_config"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_convert_unknown_key"),
        "arg_flag": "--root",
        "expect_bad": "UNKNOWN_KEY unexpected"
    },
    {
        "guard_name": "convert_config.py (missing required)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "convert_config.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_convert_config"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_convert_missing_required"),
        "arg_flag": "--root",
        "expect_bad": "MISSING_REQUIRED dev_class[0].devs[0].channel"
    },
    {
        "guard_name": "convert_config.py (bad channel reference)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "convert_config.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_convert_config"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_convert_bad_channel"),
        "arg_flag": "--root",
        "expect_bad": "BAD_REFERENCE dev_class[0].devs[0].channel"
    },
    {
        "guard_name": "convert_config.py (missing schema_version)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "convert_config.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_convert_config"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_convert_missing_version"),
        "arg_flag": "--root",
        "expect_bad": "MISSING_SCHEMA_VERSION"
    },
    {
        "guard_name": "convert_config.py (plaintext secret in expected artifact)",
        "script": os.path.join(REPO_ROOT, "tools", "migration", "convert_config.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_convert_config"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_convert_plaintext_secret"),
        "arg_flag": "--root",
        "expect_bad": "PLAINTEXT_SECRET password"
    },
    {
        "guard_name": "check_plaintext_secrets.py (json plaintext)",
        "script": os.path.join(SCRIPTS_DIR, "check_plaintext_secrets.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_plaintext_secrets"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_plaintext_secret_json"),
        "arg_flag": "--root",
        "expect_bad": "cfg/app.json:2 key=password"
    },
    {
        "guard_name": "check_plaintext_secrets.py (pem private key)",
        "script": os.path.join(SCRIPTS_DIR, "check_plaintext_secrets.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_plaintext_secrets"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_plaintext_secret_pem"),
        "arg_flag": "--root",
        "expect_bad": "keys/leaked_private.pem:1"
    },
    {
        "guard_name": "check_plaintext_secrets.py (yaml plaintext)",
        "script": os.path.join(SCRIPTS_DIR, "check_plaintext_secrets.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_plaintext_secrets"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_plaintext_secret_yaml"),
        "arg_flag": "--root",
        "expect_bad": "cfg/app.yaml:1 key=pass"
    },
    {
        "guard_name": "check_plaintext_secrets.py (env plaintext)",
        "script": os.path.join(SCRIPTS_DIR, "check_plaintext_secrets.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_plaintext_secrets"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_plaintext_secret_env"),
        "arg_flag": "--root",
        "expect_bad": "cfg/app.env:1 key=API_TOKEN"
    },
    {
        "guard_name": "check_plaintext_secrets.py (outside allowlist)",
        "script": os.path.join(SCRIPTS_DIR, "check_plaintext_secrets.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_plaintext_secrets"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_plaintext_secret_outside_allowlist"),
        "arg_flag": "--root",
        "expect_bad": "other/two.json:2 key=client_secret"
    },
    {
        "guard_name": "check_plaintext_secrets.py (stale allowlist)",
        "script": os.path.join(SCRIPTS_DIR, "check_plaintext_secrets.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_plaintext_secrets"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_plaintext_secret_stale_allowlist"),
        "arg_flag": "--root",
        "expect_bad": "STALE_ALLOWLIST cfg/clean.json"
    },
    {
        "guard_name": "check_no_removed_products.py",
        "script": os.path.join(SCRIPTS_DIR, "check_no_removed_products.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_no_removed_products"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_no_removed_products"),
        "arg_flag": "--root",
        "expect_bad": "REMOVED_PRODUCT_REINTRODUCED"
    },
    {
        "guard_name": "check_no_removed_products.py (products/ tree)",
        "script": os.path.join(SCRIPTS_DIR, "check_no_removed_products.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_no_removed_products"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_no_removed_products_tree"),
        "arg_flag": "--root",
        "expect_bad": "products/smart_box|path reintroduced"
    },
    {
        "guard_name": "check_no_removed_products.py (targets/ tree)",
        "script": os.path.join(SCRIPTS_DIR, "check_no_removed_products.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_no_removed_products"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_no_removed_products_targets"),
        "arg_flag": "--root",
        "expect_bad": "targets/smart_box|path reintroduced"
    },
    {
        "guard_name": "check_no_removed_products.py (lockfile)",
        "script": os.path.join(SCRIPTS_DIR, "check_no_removed_products.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_no_removed_products"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_no_removed_products_lock"),
        "arg_flag": "--root",
        "expect_bad": "web/package-lock.json:"
    },
    {
        "guard_name": "check_management_plane.py (C TCP listener)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_tcp"),
        "arg_flag": "--root",
        "expect_bad": "MANAGEMENT_PLANE_TCP_LISTENER"
    },
    {
        "guard_name": "check_management_plane.py (extra go command)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_cmd"),
        "arg_flag": "--root",
        "expect_bad": "GO_CMD_NOT_CONSOLIDATED"
    },
    {
        "guard_name": "check_management_plane.py (Go SHM)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_shm"),
        "arg_flag": "--root",
        "expect_bad": "GO_SHM_REFERENCE"
    },
    {
        "guard_name": "check_management_plane.py (macro alias)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_macro"),
        "arg_flag": "--root",
        "expect_bad": "MANAGEMENT_PLANE_TCP_LISTENER"
    },
    {
        "guard_name": "check_management_plane.py (main package at go/cmd root)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_cmd_root"),
        "arg_flag": "--root",
        "expect_bad": "GO_CMD_NOT_CONSOLIDATED"
    },
    {
        "guard_name": "check_management_plane.py (runtime /dev/shm path)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_shm_runtime"),
        "arg_flag": "--root",
        "expect_bad": "GO_SHM_REFERENCE"
    },
    {
        "guard_name": "check_management_plane.py (pkg/shm subpackage)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_shm_v2"),
        "arg_flag": "--root",
        "expect_bad": "GO_SHM_REFERENCE"
    },
    {
        "guard_name": "check_management_plane.py (empty scan root)",
        "script": os.path.join(SCRIPTS_DIR, "check_management_plane.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_management_plane"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_management_plane_empty"),
        "arg_flag": "--root",
        "expect_bad": "MANAGEMENT_PLANE_SCAN_EMPTY"
    },
    {
        "guard_name": "check_tsan_policy.py (default fail-open)",
        "script": os.path.join(SCRIPTS_DIR, "check_tsan_policy.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_tsan_policy"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_tsan_policy_failopen"),
        "arg_flag": "--root",
        "expect_bad": "TSAN_POLICY_VIOLATION"
    },
    {
        "guard_name": "check_tsan_policy.py (unlisted named test fail-open)",
        "script": os.path.join(SCRIPTS_DIR, "check_tsan_policy.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_tsan_policy"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_tsan_policy_named"),
        "arg_flag": "--root",
        "expect_bad": "TSAN_POLICY_VIOLATION"
    },
    {
        "guard_name": "check_tsan_policy.py (fail-closed default missing suppressions)",
        "script": os.path.join(SCRIPTS_DIR, "check_tsan_policy.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_tsan_policy"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_tsan_policy_no_supp"),
        "arg_flag": "--root",
        "expect_bad": "TSAN_POLICY_VIOLATION"
    },
    {
        "guard_name": "check_codeowners.py",
        "script": os.path.join(SCRIPTS_DIR, "check_codeowners.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_codeowners"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_codeowners"),
        "arg_flag": "--root",
        "expect_bad": "CODEOWNERS_PATH_MISSING"
    },
    {
        "guard_name": "check_foundation_purity.py (allowlist)",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_purity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_purity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_foundation_purity_slave_plane"),
        "arg_flag": "--root",
        "expect_bad": "FOUNDATION_IMPURITY"
    },
    {
        "guard_name": "check_foundation_purity.py (business repo port)",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_purity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_purity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_foundation_purity_repo_port"),
        "arg_flag": "--root",
        "expect_bad": "dcu_repo_port.h"
    },
    {
        "guard_name": "check_port_bindings.py",
        "script": os.path.join(SCRIPTS_DIR, "check_port_bindings.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_port_bindings"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_port_bindings"),
        "arg_flag": "--root",
        "expect_bad": "business port in a non-consumer surface"
    },
    {
        "guard_name": "check_foundation_purity.py (no top-level include)",
        "script": os.path.join(SCRIPTS_DIR, "check_foundation_purity.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_foundation_purity"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_top_level_include"),
        "arg_flag": "--root",
        "expect_bad": "TOP_LEVEL_INCLUDE"
    },
    {
        # P0 #16 / D-60 SDK generation: a manual edit to the generated C header
        # (here the ABI version) must fail the byte-for-byte regeneration.
        "guard_name": "check_sdk_wit.py (tampered header)",
        "script": os.path.join(SCRIPTS_DIR, "check_sdk_wit.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_sdk_wit"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_sdk_wit"),
        "arg_flag": "--root",
        "expect_bad": "not the WIT-derived bytes"
    },
    {
        "guard_name": "check_hot_path_regressions.py",
        "script": os.path.join(SCRIPTS_DIR, "check_hot_path_regressions.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_hot_path_regressions"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_hot_path_regressions"),
        "arg_flag": "--root",
        "expect_bad": "HOT_PATH_REGRESSION"
    },
    {
        "guard_name": "check_console_security_wiring.py",
        "script": os.path.join(SCRIPTS_DIR, "check_console_security_wiring.py"),
        "good_target": os.path.join(FIXTURES_DIR, "good_console_wiring"),
        "bad_target": os.path.join(FIXTURES_DIR, "bad_console_wiring"),
        "arg_flag": "--root",
        "expect_bad": "CONSOLE_WIRING_VIOLATION"
    }
]

# The eight probes recorded in issue #410 ("8 injection experiments, only 3 caught").
# Each one is a real-world violation shape placed at the same relative path it
# would occupy in the repository, so the guards are exercised against reality
# rather than a sanitised snippet.
#
# `expected` is a ledger, not a wish:
#   "caught" -> the guard must reject it; a regression fails the build.
#   "gap"    -> the guard is known not to cover this shape yet. The owning issue
#               is recorded, and the test FAILS if the gap silently closes, so
#               the entry gets promoted to "caught" in the same PR.
INJECTION_MATRIX = [
    ("i01", "hub->shadow_table field penetration",
     "check_aggregate_boundary.py", "i01_aggregate_field_penetration", "gap", "#413"),
    ("i02", "library module calls datahub_init()",
     "check_composition_root.py", "i02_library_assembles_datahub", "caught", "#417"),
    ("i03", "plain malloc in a non-critical helper",
     "check_no_dynamic_memory.py", "i03_plain_heap_alloc", "gap", "#412"),
    ("i04", "single-line _create_in() that allocates",
     "check_caller_allocated_storage.py", "i04_single_line_create_in", "caught", "#411"),
    ("i05", "edge_core includes stream_engine_priv.h",
     "check_plane_isolation.py", "i05_core_includes_compute_priv", "caught", "#414"),
    ("i06", "multi-line _create_in() that allocates",
     "check_caller_allocated_storage.py", "i06_multiline_create_in", "caught", "#411"),
    ("i07", "_storage_t without alignas",
     "check_caller_allocated_storage.py", "i07_unaligned_storage", "caught", "#411"),
    ("i08", "_storage_t without _Static_assert",
     "check_caller_allocated_storage.py", "i08_missing_static_assert", "caught", "#411"),
]


MUTATION_PROBES = [
    {
        "label": "ALIAS resolution",
        "fixture": "bad_arch_graph_alias",
        "old": '    if "ALIAS" in kinds:\n        real = expand_token(args[2], env) if len(args) > 2 else None\n',
        "new": '    if "ALIAS" in kinds:\n        continue\n    if False:\n        real = expand_token(args[2], env) if len(args) > 2 else None\n',
        "marker": "UNDECLARED_EDGE",
    },
    {
        "label": "semicolon list split",
        "fixture": "bad_arch_graph_semicolon",
        "old": "    return [part for part in expanded.split(\";\") if part]\n",
        "new": "    return [expanded] if expanded else []\n",
        "marker": "UNDECLARED_EDGE",
    },
    {
        "label": "C comment strip before include scan",
        "fixture": "bad_arch_graph_include_comment",
        "old": "            strip_c_comments(normalize_c_source(read_text(path))).splitlines(), 1\n",
        "new": "            normalize_c_source(read_text(path)).splitlines(), 1\n",
        "marker": "UNDECLARED_EDGE",
    },
    {
        "label": "macro include gap",
        "fixture": "bad_arch_graph_include_macro",
        "old": "                if ident:\n",
        "new": "                if False:\n",
        "marker": "include-macro",
    },
    {
        "label": "variable expansion",
        "fixture": "bad_arch_graph_variable",
        "old": "        if name not in variables:\n",
        "new": "        if True:\n",
        "marker": "link foundation_base",
    },
    {
        "label": "forbidden header",
        "fixture": "bad_arch_graph_forbidden_header",
        "old": '                        "rule_id": "FORBIDDEN_HEADER",\n',
        "new": '                        "rule_id": "DISABLED_HEADER",\n',
        "marker": "FORBIDDEN_HEADER",
    },
    {
        "label": "matrix schema unknown key",
        "fixture": "bad_arch_graph_schema",
        "old": "    unknown = sorted(set(matrix) - TOP_LEVEL_KEYS)\n",
        "new": "    unknown = []\n",
        "marker": "MATRIX_SCHEMA",
    },
    {
        "label": "stale known skip",
        "fixture": "bad_arch_graph_stale_skip",
        "old": "    for key in known:\n        if key not in combined_skips:\n",
        "new": "    for key in known:\n        if False:\n",
        "marker": "STALE_KNOWN_SKIP",
    },
]


def run_mutation_probes():
    failures = []
    script = os.path.join(SCRIPTS_DIR, "check_architecture_graph.py")
    with open(script, encoding="utf-8") as handle:
        source = handle.read()
    print("\n" + "=" * 80)
    print("🧬 [MUTATION] Deleting one parser rule must silence its fixture")
    print("=" * 80)
    for probe in MUTATION_PROBES:
        if probe["old"] not in source:
            msg = f"❌ [MUTATION_DRIFT] {probe['label']}: mutation anchor no longer exists"
            print(msg)
            failures.append(msg)
            continue
        mutated = source.replace(probe["old"], probe["new"], 1)
        with tempfile.TemporaryDirectory(prefix="arch-mutation-") as tmp:
            mutated_path = os.path.join(tmp, "check_architecture_graph.py")
            with open(mutated_path, "w", encoding="utf-8") as handle:
                handle.write(mutated)
            target = os.path.join(FIXTURES_DIR, probe["fixture"])
            rc, out, err = run_cmd([sys.executable, mutated_path, "--root", target])
        combined = out + err
        if "Traceback" in combined:
            msg = f"❌ [MUTATION_CRASH] {probe['label']} crashed instead of disabling the rule"
            print(msg)
            failures.append(msg)
        elif probe["marker"] in combined:
            msg = (
                f"❌ [MUTATION_INEFFECTIVE] {probe['label']}: {probe['fixture']} still "
                f"reports {probe['marker']!r} after the rule was deleted (rc={rc})"
            )
            print(msg)
            failures.append(msg)
        else:
            print(
                f"  ✅ [MUTATION] {probe['label']}: deletion silences "
                f"{probe['marker']!r} (rc={rc})"
            )
    return failures


def load_guard_module(alias, filename):
    spec = importlib.util.spec_from_file_location(
        alias, os.path.join(SCRIPTS_DIR, filename)
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def check_live_ledgers(matrix=None):
    failures = []
    if matrix is None:
        matrix_path = os.path.join(
            REPO_ROOT, "ci", "baseline", "architecture_graph.json"
        )
        with open(matrix_path, encoding="utf-8") as handle:
            matrix = json.load(handle)

    sys.path.insert(0, SCRIPTS_DIR)
    plane = load_guard_module("plane_ledger_under_test", "check_plane_isolation.py")
    boundary = load_guard_module(
        "boundary_ledger_under_test", "check_component_boundary.py"
    )

    plane_module_matrix = set()
    for entry in matrix["allowed_component_edges"]:
        if "plane_isolation" not in entry.get("sources", []):
            continue
        if "include" not in entry.get("kinds", []):
            failures.append(
                f"❌ [ARCH_LEDGER] plane entry {entry['from_component']} -> "
                f"{entry['to_component']} lost its include kind"
            )
        key = (
            entry.get("from_layer"),
            entry.get("from_component"),
            entry.get("to_layer"),
            entry.get("to_component"),
        )
        # MODULE_ALLOWED is a module-only fallback; composition edges that
        # target adapters are declared in the matrix and enforced by the guard.
        if entry.get("to_layer") == "modules":
            plane_module_matrix.add(key)
    for entry in matrix["allowed_layer_edges"]:
        if entry.get("from_layer") == "modules" and entry.get("to_layer") == "adapters":
            failures.append(
                "❌ [ARCH_LEDGER] allowed_layer_edges grants modules -> adapters as a "
                "whole layer, which widens includes beyond check_plane_isolation; "
                "declare the pair in allowed_component_edges with kinds instead"
            )
    for entry in matrix["allowed_component_edges"]:
        if (
            entry.get("from_layer") != "modules"
            or entry.get("to_layer") != "modules"
            or "include" not in entry.get("kinds", [])
        ):
            continue
        sources = set(entry.get("sources", []))
        owners = plane.MODULE_ALLOWED.get(entry.get("from_component"), set())
        in_plane = entry.get("to_component") in owners
        if "preprocessor_closure" not in sources and not in_plane:
            failures.append(
                "❌ [ARCH_LEDGER] include permission "
                f"{entry.get('from_component')} -> {entry.get('to_component')} is "
                "neither in check_plane_isolation.MODULE_ALLOWED nor marked "
                "sources: [preprocessor_closure]"
            )
    plane_fallback = {
        ("modules", module, "modules", owner)
        for module, owners in plane.MODULE_ALLOWED.items()
        for owner in owners
    }
    if plane_fallback != plane_module_matrix:
        failures.append(
            "❌ [ARCH_LEDGER] check_plane_isolation.MODULE_ALLOWED differs from the "
            f"matrix plane entries: fallback={sorted(plane_fallback)} "
            f"matrix={sorted(plane_module_matrix)}"
        )

    components = {}
    files = {}
    for entry in matrix["forbidden_headers"]:
        if "component_boundary" not in entry.get("sources", []):
            continue
        if "files" in entry or "file" in entry:
            paths = entry.get("files", [entry.get("file")])
            for path in paths:
                files.setdefault(path, set()).add(entry["header"])
        elif "component" in entry:
            components.setdefault(entry["component"], set()).add(entry["header"])
    if components != boundary.COMPONENTS:
        failures.append(
            "❌ [ARCH_LEDGER] check_component_boundary.COMPONENTS differs from the "
            f"matrix: fallback={components} matrix={boundary.COMPONENTS}"
        )
    if files != boundary.FILE_FORBIDDEN:
        failures.append(
            "❌ [ARCH_LEDGER] check_component_boundary.FILE_FORBIDDEN differs from "
            f"the matrix: fallback={files} matrix={boundary.FILE_FORBIDDEN}"
        )

    if failures:
        return failures
    print(
        "  ✅ [ARCH_LEDGER] fallbacks match the matrix "
        f"({len(plane_module_matrix)} module plane pairs, "
        f"{len(components)} components, {len(files)} file rules)"
    )
    return []


LIVE_CHECK_SCRIPTS = [
    "check_plane_isolation.py",
    "check_protocol_id_isolation.py",
    "check_public_uv_boundary.py",
    "check_no_legacy_contract_docs.py",
    "check_uv_stack_close.py",
    "check_foundation_standalone.py",
    "check_dlt698_decode_arena.py",
    "check_datahub_shadow_boundary.py",
    "check_architecture_graph.py",
    "check_app_isolation.py",
    "check_caller_allocated_storage.py",
    "check_point_store_purity.py",
    "check_dependencies.py",
    "check_exemptions.py",
    "check_aggregate_boundary.py",
    "check_composition_root.py",
    "check_open_closed_plugins.py",
    "check_single_responsibility.py",
    "check_no_dynamic_memory.py",
    "check_stack_usage.py",
    "check_component_boundary.py",
    "check_product_build_graph.py",
    "check_no_removed_products.py",
    "check_component_metadata.py",
    "check_public_structs.py",
    "check_resource_discipline.py",
    "check_composition_root_budget.py",
    "check_baseline_caps.py",
    "check_sdk_wit.py",
    "check_net_buf_alloc_timeout.py",
    "check_script_permissions.py",
    "check_test_registration.py",
    "check_app_host_no_exec.py",
    "check_uds_bind_security.py",
    "check_stage_registry.py",
    "check_app_abi_surface.py",
    "check_crypto_boundary.py",
    "check_strncpy_bounds.py",
    "check_ftell_checked.py",
    "check_alloc_null.py",
    "check_sanitizer_perf_gates.py",
    "check_app_export_dispatch.py",
    "check_sdk_signature.py",
    "check_protocol_selection.py",
    "check_privileged_test_runs.py",
    "check_dcu_698_catalog.py",
    "check_dcu_698_registry.py",
    "check_dcu_product_line.py",
    "check_domain_pack.py",
    "check_iems_point_mapping.py",
    "check_backward_compat.py",
    "check_iems_control_slave.py",
    "check_iems_command_egress.py",
    "check_iems_safety_boundaries.py",
    "check_iems_stdout_line_buffered.py",
    "check_slave_engine_no_write_acl.py",
    "check_iems_strategy_classification.py",
    "check_acceptance_wrapper_signals.py",
    "check_sbom_artifacts.py",
    "check_python_lock.py",
    "check_doc_references.py",
    "check_head_tree_completeness.py",
    "check_no_edge_io_tombstones.py",
    "check_guard_path_independence.py",
    "check_management_plane.py",
    "check_tsan_policy.py",
    "check_codeowners.py",
    "check_foundation_purity.py",
    "check_port_bindings.py",
    "check_ci_gate_parity.py",
    "check_formal_isolation.py",
    "check_plaintext_secrets.py",
    "check_sbom.py",
    "check_test_io_eintr.py",
    "check_iems_soc_policy.py",
    "check_hot_path_regressions.py",
    "check_console_security_wiring.py",
]

LIVE_CHECK_EXEMPTIONS = {
    "check_acceptance_tasks.py": "root is the acceptance dir, not the repo root",
    "check_build_warnings.py": "requires --log <compiler build log>",
    "check_product_symbol_isolation.py": "requires --build <dir>",
    "check_sbom_links.py": "requires --linked-libs <file>",
    "config_inventory.py": "migration tooling; root is the migration input tree, exercised via fixtures",
    "config_schema.py": "migration tooling; root is the migration input tree, exercised via fixtures",
    "convert_config.py": "migration tooling; root is the migration input tree, exercised via fixtures",
}

# A live guard that reads no first-party file is proving nothing. These scripts
# gate data, workflows, docs or an external tool instead of scanning source, so
# a zero source scan is expected and recorded here rather than left implicit.
SCAN_SURFACE_EXEMPTIONS = {
    "check_baseline_caps.py": "reads ci/baseline caps, not source",
    "check_ci_gate_parity.py": "compares CI workflow files",
    "check_codeowners.py": "reads .github/CODEOWNERS rule paths, not source files",
    "check_dcu_698_catalog.py": "delegates the doc comparison to scripts/extract_dcu_698_catalog.py",
    "check_dcu_698_registry.py": "delegates schema verification to the external hx compiler",
    "check_dcu_product_line.py": "reads registry YAML, vector index and product profile, not source",
    "check_domain_pack.py": "reads catalog/seeds domain-pack manifests, profiles, mappings, READMEs, index and pack C sources, but not the six-layer source roots",
    "check_dependencies.py": "reads the dependency manifest named by --file",
    "check_exemptions.py": "reads the exemption ledger named by --file",
    "check_head_tree_completeness.py": "inspects the git tree, not source files",
    "check_iems_strategy_classification.py": "compares docs/design/strategy-classification.{md,tsv}",
    "check_no_legacy_contract_docs.py": "reads docs/manuals/*.md, not source files",
    "check_no_removed_products.py": "reads the product manifest and CI workflow",
    "check_privileged_test_runs.py": "reads .github/workflows",
    "check_python_lock.py": "reads requirements.txt and requirements.lock",
    "check_sanitizer_perf_gates.py": "reads a sanitizer build log and CMake flags",
    "check_sbom.py": "reads third-party manifests and SBOM policy",
    "check_sbom_artifacts.py": "reads build artifacts listed in the SBOM manifest",
    "check_script_permissions.py": "checks file modes of scripts and workflows",
}

# Runs a guard under an audit hook and records every path it opens or lists.
# The guard keeps its own argv and __main__ semantics; only the entry point
# moves, so a zero-file run cannot hide behind the wrapper.
SCAN_TRACE_BOOTSTRAP = r'''
import json
import os
import runpy
import sys

_trace_path = os.environ["EDGE_GUARD_SCAN_TRACE"]
_seen = set()


def _record(event, args):
    if event not in ("open", "os.listdir", "os.scandir") or not args:
        return
    try:
        path = os.fspath(args[0])
    except TypeError:
        return
    if isinstance(path, bytes):
        path = path.decode("utf-8", "surrogateescape")
    absolute = os.path.abspath(path)
    if absolute != _trace_path:
        _seen.add(absolute)


sys.addaudithook(_record)
_script = sys.argv[1]
sys.argv = sys.argv[1:]
sys.path.insert(0, os.path.dirname(os.path.abspath(_script)))
_code = 0
try:
    runpy.run_path(_script, run_name="__main__")
except SystemExit as exc:
    if isinstance(exc.code, int):
        _code = exc.code
    elif exc.code is not None:
        sys.stderr.write(str(exc.code) + "\n")
        _code = 1
finally:
    with open(_trace_path, "w", encoding="utf-8") as handle:
        json.dump(sorted(_seen), handle)
sys.exit(_code)
'''


def first_party_scan_roots():
    """The six layers plus the other first-party source trees guards legitimately scan."""
    if SCRIPTS_DIR not in sys.path:
        sys.path.insert(0, SCRIPTS_DIR)
    from c_source_scan import SIX_LAYER_ROOTS

    return SIX_LAYER_ROOTS + (
        "sdk", "go", "acceptance", "tests", "examples", "fuzz", "formal", "contracts",
    )


def read_scan_trace(path):
    if not os.path.exists(path):
        return set()
    with open(path, encoding="utf-8") as handle:
        return set(json.load(handle))


def first_party_scan_count(scanned, repo_root):
    prefixes = tuple(
        os.path.join(repo_root, root) + os.sep for root in first_party_scan_roots()
    )
    return len({path for path in scanned if path.startswith(prefixes)})


def check_live_scan_surface(scanned_by_script, exemptions=None, repo_root=REPO_ROOT):
    """Reject a live guard whose real tree scan reads zero first-party files."""
    exemptions = SCAN_SURFACE_EXEMPTIONS if exemptions is None else exemptions
    if not scanned_by_script:
        return ["[SCAN_SURFACE] no live guard scan traces were collected"]
    failures = []
    checked = 0
    for script_name in sorted(scanned_by_script):
        if script_name in exemptions:
            continue
        checked += 1
        count = first_party_scan_count(scanned_by_script[script_name], repo_root)
        if count == 0:
            failures.append(
                f"❌ [SCAN_SURFACE] {script_name} read no first-party file under the "
                "six layers, SDK, Go, acceptance or test trees; it would pass "
                "vacuously. Migrate its scan root or record an explicit exemption."
            )
    if not failures:
        print(
            f"  ✅ [SCAN_SURFACE] {checked} live guard(s) read first-party files; "
            f"{len(exemptions)} explicit exemption(s)"
        )
    return failures


def run_scan_surface_selftest():
    """Prove the checker rejects a dead pre-six-layer root and accepts a live layer."""
    dead_source = (
        "import os\n"
        "import sys\n"
        "root = sys.argv[2]\n"
        "for _dirpath, _dirnames, _filenames in os.walk(os.path.join(root, 'modules')):\n"
        "    pass\n"
        "sys.exit(0)\n"
    )
    live_source = (
        "import os\n"
        "import sys\n"
        "root = sys.argv[2]\n"
        "for dirpath, _dirnames, filenames in os.walk(os.path.join(root, 'components')):\n"
        "    for name in filenames:\n"
        "        if name.endswith('.c'):\n"
        "            open(os.path.join(dirpath, name), encoding='utf-8').read()\n"
        "sys.exit(0)\n"
    )
    with tempfile.TemporaryDirectory(prefix="guard-scan-meta-") as tmp:
        bootstrap = os.path.join(tmp, "bootstrap.py")
        with open(bootstrap, "w", encoding="utf-8") as handle:
            handle.write(SCAN_TRACE_BOOTSTRAP)
        fixture = os.path.join(tmp, "fixture")
        os.makedirs(os.path.join(fixture, "components", "demo", "src"))
        with open(
            os.path.join(fixture, "components", "demo", "src", "demo.c"),
            "w", encoding="utf-8",
        ) as handle:
            handle.write("int demo(void) { return 0; }\n")
        traces = {}
        for label, source in (("dead", dead_source), ("live", live_source)):
            script = os.path.join(tmp, f"{label}_root_guard.py")
            with open(script, "w", encoding="utf-8") as handle:
                handle.write(source)
            trace_path = os.path.join(tmp, f"{label}.json")
            rc, out, err = run_cmd(
                [sys.executable, bootstrap, script, "--root", fixture],
                env=dict(os.environ, EDGE_GUARD_SCAN_TRACE=trace_path),
            )
            if rc != 0:
                print(
                    f"❌ [SCAN_SURFACE_META] synthetic {label} guard failed to run:\n"
                    f"{out}{err}"
                )
                return 1
            traces[f"{label}_root_guard.py"] = read_scan_trace(trace_path)

        dead_failures = check_live_scan_surface(
            {"dead_root_guard.py": traces["dead_root_guard.py"]}, {}, fixture
        )
        if not dead_failures:
            print("❌ [SCAN_SURFACE_META] a dead modules/ scan root was accepted")
            return 1
        live_failures = check_live_scan_surface(
            {"live_root_guard.py": traces["live_root_guard.py"]}, {}, fixture
        )
        if live_failures:
            for message in live_failures:
                print(message)
            print("❌ [SCAN_SURFACE_META] a live components/ scan root was rejected")
            return 1
    print("  ✅ [SCAN_SURFACE_META] dead pre-six-layer root rejected; live six-layer scan accepted")
    return 0


def run_generate_sbom_selftest():
    """generate_sbom.py: live ledgers yield valid SPDX + CycloneDX with an
    Apache-2.0 root package; a corrupted ledger is rejected, not emitted."""
    script = os.path.join(REPO_ROOT, "ci", "generate_sbom.py")
    failures = []
    with tempfile.TemporaryDirectory(prefix="generate-sbom-") as tmp:
        out_dir = os.path.join(tmp, "out")
        rc, out, err = run_cmd(
            [sys.executable, script, "--root", REPO_ROOT, "--out", out_dir]
        )
        if rc != 0:
            failures.append(
                f"generate_sbom.py rejected the live ledgers:\n{out}{err}"
            )
        else:
            try:
                with open(os.path.join(out_dir, "sbom.spdx.json"),
                          encoding="utf-8") as handle:
                    spdx = json.load(handle)
                with open(os.path.join(out_dir, "sbom.cyclonedx.json"),
                          encoding="utf-8") as handle:
                    cyclonedx = json.load(handle)
            except (OSError, ValueError) as exc:
                failures.append(f"generate_sbom.py output is not valid JSON: {exc}")
            else:
                root_pkg = next(
                    (p for p in spdx.get("packages", []) if p.get("name") == "EdgeC"),
                    {},
                )
                if (root_pkg.get("licenseConcluded") != "Apache-2.0"
                        or root_pkg.get("licenseDeclared") != "Apache-2.0"):
                    failures.append(
                        "SPDX root package EdgeC license is not Apache-2.0 "
                        f"(concluded={root_pkg.get('licenseConcluded')!r}, "
                        f"declared={root_pkg.get('licenseDeclared')!r})"
                    )
                if len(spdx.get("packages", [])) <= 1:
                    failures.append("SPDX SBOM lists no components beyond the root")
                metadata = cyclonedx.get("metadata", {})
                root_licenses = (
                    metadata.get("component", {}).get("licenses", [])
                )
                if root_licenses != [{"license": {"id": "Apache-2.0"}}]:
                    failures.append(
                        "CycloneDX metadata.component licenses are not "
                        f"Apache-2.0: {root_licenses!r}"
                    )
                tools = metadata.get("tools", {})
                tool_components = (
                    tools.get("components", []) if isinstance(tools, dict) else []
                )
                if not any(
                    tool.get("type") == "application"
                    and tool.get("name") == "ci/generate_sbom.py"
                    for tool in tool_components
                ):
                    failures.append(
                        "CycloneDX metadata.tools is not the 1.5 "
                        f"{{components: [...]}} form: {tools!r}"
                    )
                if not cyclonedx.get("components"):
                    failures.append("CycloneDX SBOM lists no components")

        # Negative: corrupted ledgers must fail, never emit a partial SBOM.
        bad_root = os.path.join(tmp, "bad-root")
        os.makedirs(os.path.join(bad_root, "ci"))
        ledgers = {
            "dependencies.json": {"dependencies": []},
            "third-party.json": {"components": []},
            "local-components.json": {"components": []},
        }
        for label, mutate in (
            ("ledger entry missing fields",
             lambda data: data["dependencies.json"].update(
                 {"dependencies": [{"name": "broken"}]})),
            ("malformed ledger JSON", None),
        ):
            data = json.loads(json.dumps(ledgers))
            if mutate is not None:
                mutate(data)
            for filename, payload in data.items():
                path = os.path.join(bad_root, "ci", filename)
                with open(path, "w", encoding="utf-8") as handle:
                    if mutate is None and filename == "dependencies.json":
                        handle.write("{not json")
                    else:
                        json.dump(payload, handle)
            rc, out, err = run_cmd(
                [sys.executable, script, "--root", bad_root,
                 "--out", os.path.join(tmp, "bad-out")]
            )
            if rc == 0:
                failures.append(
                    f"generate_sbom.py accepted a corrupted ledger ({label})"
                )
            elif "SBOM_GENERATE" not in (out + err):
                failures.append(
                    f"generate_sbom.py rejected {label} without an explicit "
                    f"SBOM_GENERATE report:\n{out}{err}"
                )
    if failures:
        for message in failures:
            print(f"❌ [SBOM_GENERATE_SELFTEST] {message}")
        return 1
    print("  ✅ [SBOM_GENERATE_SELFTEST] SPDX + CycloneDX valid, root "
          "Apache-2.0, components listed; corrupted ledgers rejected")
    return 0


def check_live_check_coverage(matrix, live_scripts, exemptions):
    """Every TEST_MATRIX guard must also run against the live tree or be explicitly exempt."""
    failures = []
    names = {os.path.basename(entry["script"]) for entry in matrix}
    for name in sorted(names):
        if name in live_scripts or name in exemptions:
            continue
        failures.append(
            f"{name} is in TEST_MATRIX but not in LIVE_CHECK_SCRIPTS; "
            "add it to the live list or record an explicit exemption"
        )
    return failures


def run_cmd(cmd, env=None):
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, env=env)
    return proc.returncode, proc.stdout, proc.stderr

def main():
    print("=" * 80)
    print("🚀 [REFUTATION_TESTING] Running Architecture Guard Refutation Self-Tests (Testing the Gates)")
    print("=" * 80)

    skip_fixtures = False
    changed_file_list = os.environ.get("EDGEC_GUARD_CHANGED_FILES", "").strip()
    if changed_file_list and os.path.isfile(changed_file_list):
        with open(changed_file_list, encoding="utf-8") as handle:
            changed = {line.strip() for line in handle if line.strip()}
        if changed and not any(
            p.startswith(("ci/", "scripts/", "tools/scaffold.py", "tools/nd.py", "tests/guards/"))
            for p in changed
        ):
            skip_fixtures = True
            print("⚡ [REFUTATION_TESTING] Skipped guard fixture selftests (no ci/, scripts/ or guard-fixture changes); running all live guards...")

    if not skip_fixtures:
        total_tests = 0
        passed_tests = 0
        failures = []

        for item in TEST_MATRIX:
            guard_name = item["guard_name"]
            script = item["script"]
            arg_flag = item["arg_flag"]

            # 1. Test Good Case (Must Pass)
            total_tests += 1
            good_cmd = [sys.executable, script, arg_flag, item["good_target"],
                        *item.get("extra_args", [])]
            rc, out, err = run_cmd(good_cmd)
            if rc == 0:
                print(f"  ✅ [PASS] {guard_name} (Positive Assertion / Good Fixture passed as expected)")
                passed_tests += 1
            else:
                msg = f"❌ [FAIL] {guard_name} falsely rejected good fixture:\n{out}\n{err}"
                print(msg)
                failures.append(msg)

            # 2. Test Bad Case (Must Reject / Refutation)
            if item["bad_target"]:
                total_tests += 1
                bad_cmd = [sys.executable, script, arg_flag, item["bad_target"],
                           *item.get("extra_args", [])]
                rc_bad, out_bad, err_bad = run_cmd(bad_cmd)
                if rc_bad != 0:
                    expected = item.get("expect_bad")
                    if expected and expected not in (out_bad + err_bad):
                        msg = (
                            f"❌ [REGRESSION] {guard_name} rejected the fixture but did not "
                            f"report the expected reason {expected!r}; a deleted rule would "
                            "still look red for an unrelated reason.\n"
                            f"{out_bad}\n{err_bad}"
                        )
                        print(msg)
                        failures.append(msg)
                        continue
                    # #411: a passing "bad fixture" only proves the guard rejects *something*.
                    # For the caller-storage guard we also require the one-line-body
                    # regression fixture to be named, because that specific bypass used to
                    # slip through while the fixture still failed for another reason.
                    if guard_name == "check_caller_allocated_storage.py":
                        if "oneline_entity_create_in" not in (out_bad + err_bad):
                            msg = (
                                f"❌ [REGRESSION] {guard_name} no longer reports the one-line "
                                "placement constructor (oneline_entity_create_in)."
                            )
                            print(msg)
                            failures.append(msg)
                            continue
                    print(f"  ✅ [PASS] {guard_name} (Refutation / Bad Fixture correctly caught and rejected)")
                    passed_tests += 1
                else:
                    msg = f"❌ [REFUTATION_FAIL] {guard_name} failed to catch violation in bad fixture!"
                    print(msg)
                    failures.append(msg)

        failures.extend(run_mutation_probes())

        print("\n" + "=" * 80)
        print("🧱 [UV_BOUNDARY] strict zero ledger and foundation nm symbol proof")
        print("=" * 80)
        uv_guard = os.path.join(SCRIPTS_DIR, "check_public_uv_boundary.py")
        uv_good_root = os.path.join(FIXTURES_DIR, "good_public_uv_boundary")
        uv_spec = importlib.util.spec_from_file_location("uv_boundary_under_test", uv_guard)
        uv_module = importlib.util.module_from_spec(uv_spec)
        uv_spec.loader.exec_module(uv_module)

        with tempfile.TemporaryDirectory(prefix="uv-boundary-") as tmp:
            # A re-pinned entry in the retired ledger must fail, even when the tree is clean.
            strict_root = os.path.join(tmp, "strict-root")
            os.makedirs(os.path.join(strict_root, "foundation", "include"))
            with open(os.path.join(strict_root, "foundation", "include", "clean.h"),
                      "w", encoding="utf-8") as handle:
                handle.write("#ifndef CLEAN_H\n#define CLEAN_H\nint clean_value(void);\n#endif\n")
            os.makedirs(os.path.join(strict_root, "ci", "baseline"))
            with open(os.path.join(strict_root, "ci", "baseline",
                                   "check_public_uv_boundary.txt"), "w", encoding="utf-8") as handle:
                handle.write("foundation/CMakeLists.txt|zlog::zlog|1\n")
            total_tests += 1
            rc, out, err = run_cmd([sys.executable, uv_guard, "--root", strict_root])
            if rc != 0 and "strict zero-baseline" in (out + err):
                print("  ✅ [PASS] check_public_uv_boundary.py rejects a re-pinned ledger entry")
                passed_tests += 1
            else:
                msg = ("❌ [REFUTATION_FAIL] check_public_uv_boundary.py accepted a "
                       f"re-pinned strict-zero ledger entry:\n{out}{err}")
                print(msg)
                failures.append(msg)

            if not (shutil.which("cc") and shutil.which("ar") and shutil.which("nm")):
                print("  ⚪ [SKIP] cc/ar/nm unavailable; foundation nm fixtures not built")
            else:
                good_source = "int fixture_good(void); int fixture_good(void) { return 0; }\n"
                bad_uv_source = ("extern void uv_async_send(void *handle);\n"
                                 "void fixture_bad_uv(void *handle) { uv_async_send(handle); }\n")
                bad_zlog_source = ("extern int zlog_init(const char *path);\n"
                                   "int fixture_bad_zlog(const char *path) { return zlog_init(path); }\n")

                def build_foundation_tree(tag, overrides):
                    build = os.path.join(tmp, "build-" + tag)
                    for lib in uv_module.FOUNDATION_ARCHIVES:
                        source = overrides.get(lib, good_source)
                        stem = os.path.join(tmp, f"{tag}-{lib}")
                        src = stem + ".c"
                        obj = stem + ".o"
                        with open(src, "w", encoding="utf-8") as handle:
                            handle.write(source)
                        rc_cc, out_cc, err_cc = run_cmd(["cc", "-c", "-o", obj, src])
                        if rc_cc != 0:
                            raise RuntimeError(f"fixture compile failed: {out_cc}{err_cc}")
                        os.makedirs(os.path.join(build, "foundation"), exist_ok=True)
                        rc_ar, out_ar, err_ar = run_cmd(
                            ["ar", "rcs", os.path.join(build, "foundation", lib), obj])
                        if rc_ar != 0:
                            raise RuntimeError(f"fixture archive failed: {out_ar}{err_ar}")
                    return build

                good_build = build_foundation_tree("good", {})
                total_tests += 1
                rc, out, err = run_cmd([sys.executable, uv_guard, "--root", uv_good_root,
                                        "--build", good_build])
                if rc == 0 and "nm-clean" in (out + err):
                    print("  ✅ [PASS] check_public_uv_boundary.py --build accepts clean archives")
                    passed_tests += 1
                else:
                    msg = (f"❌ [FAIL] check_public_uv_boundary.py --build rejected clean "
                           f"archives:\n{out}{err}")
                    print(msg)
                    failures.append(msg)

                for tag, lib, source, symbol in (
                    ("bad-uv", "libedge_foundation.a", bad_uv_source, "uv_async_send"),
                    ("bad-zlog", "libedge_log.a", bad_zlog_source, "zlog_init"),
                ):
                    bad_build = build_foundation_tree(tag, {lib: source})
                    total_tests += 1
                    rc, out, err = run_cmd([sys.executable, uv_guard, "--root", uv_good_root,
                                            "--build", bad_build])
                    if rc != 0 and symbol in (out + err):
                        print(f"  ✅ [PASS] check_public_uv_boundary.py --build rejects {symbol}")
                        passed_tests += 1
                    else:
                        msg = (f"❌ [REFUTATION_FAIL] check_public_uv_boundary.py --build did not "
                               f"reject undefined {symbol} in {lib}:\n{out}{err}")
                        print(msg)
                        failures.append(msg)

        print("\n" + "=" * 80)
        print("🧾 [LEDGER_DECOY] A layer-decoy plane entry cannot buy a false clean ledger")
        print("=" * 80)
        with open(
            os.path.join(REPO_ROOT, "ci", "baseline", "architecture_graph.json"),
            encoding="utf-8",
        ) as handle:
            decoy_matrix = json.load(handle)
        decoy_matrix["allowed_component_edges"].append(
            {
                "from_layer": "adapters",
                "from_component": "edge_io",
                "to_layer": "modules",
                "to_component": "edge_core",
                "kinds": ["include"],
                "sources": ["plane_isolation"],
                "reason": "selftest decoy: same component names, different layer",
            }
        )
        total_tests += 1
        decoy_failures = check_live_ledgers(decoy_matrix)
        if decoy_failures and any("differs" in failure for failure in decoy_failures):
            print("  ✅ [PASS] layer-qualified plane comparison rejects the adapters decoy")
            passed_tests += 1
        else:
            msg = ("❌ [REFUTATION_FAIL] a decoy plane entry with the same component names "
                   f"but a different layer was accepted: {decoy_failures}")
            print(msg)
            failures.append(msg)

        with open(
            os.path.join(REPO_ROOT, "ci", "baseline", "architecture_graph.json"),
            encoding="utf-8",
        ) as handle:
            unmarked_matrix = json.load(handle)
        unmarked_matrix["allowed_component_edges"].append(
            {
                "from_layer": "modules",
                "from_component": "edge_core",
                "to_layer": "modules",
                "to_component": "edge_stream",
                "kinds": ["include"],
                "reason": "selftest decoy: include permission without a provenance marker",
            }
        )
        total_tests += 1
        unmarked_failures = check_live_ledgers(unmarked_matrix)
        if unmarked_failures and any(
            "preprocessor_closure" in failure for failure in unmarked_failures
        ):
            print("  ✅ [PASS] an unmarked modules include permission is rejected")
            passed_tests += 1
        else:
            msg = ("❌ [REFUTATION_FAIL] an include permission outside MODULE_ALLOWED "
                   f"without a provenance marker was accepted: {unmarked_failures}")
            print(msg)
            failures.append(msg)

        print("\n" + "=" * 80)
        print("🔬 [STRONG_MODE] Preprocessor closure catches what the text scan cannot see")
        print("=" * 80)
        strong_fixture = os.path.join(FIXTURES_DIR, "strong_mode_arch_graph")
        strong_commands = os.path.join(strong_fixture, "compile_commands.json")
        arch_script = os.path.join(SCRIPTS_DIR, "check_architecture_graph.py")
        total_tests += 1
        rc, out, err = run_cmd([sys.executable, arch_script, "--root", strong_fixture])
        if rc == 0:
            print("  ✅ [PASS] strong-mode fixture (text mode stays green on the angle include)")
            passed_tests += 1
        else:
            msg = f"❌ [FAIL] strong-mode fixture text mode rejected a clean tree:\n{out}\n{err}"
            print(msg)
            failures.append(msg)
        total_tests += 1
        rc, out, err = run_cmd([
            sys.executable, arch_script, "--root", strong_fixture,
            "--compile-commands", strong_commands,
        ])
        if rc != 0 and "UNDECLARED_EDGE" in (out + err):
            print("  ✅ [PASS] strong-mode fixture (preprocessor closure finds the first-party angle include)")
            passed_tests += 1
        else:
            msg = ("❌ [REFUTATION_FAIL] strong mode did not reject the angle-bracket first-party "
                   f"include (rc={rc}):\n{out}\n{err}")
            print(msg)
            failures.append(msg)

        with tempfile.TemporaryDirectory(prefix="strong-mf-") as tmp:
            fixture = os.path.join(tmp, "fixture")
            shutil.copytree(strong_fixture, fixture)
            depfile = os.path.join(tmp, "deps.d")
            commands = os.path.join(tmp, "compile_commands.json")
            with open(commands, "w", encoding="utf-8") as handle:
                json.dump(
                    [
                        {
                            "directory": fixture,
                            "file": "foundation/src/base.c",
                            "command": (
                                "cc -I modules/alpha/include -MD -MF "
                                f"{depfile} -MT base.o -c foundation/src/base.c"
                            ),
                        }
                    ],
                    handle,
                )
            total_tests += 1
            rc, out, err = run_cmd([
                sys.executable, arch_script, "--root", fixture,
                "--compile-commands", commands,
            ])
            if rc != 0 and "UNDECLARED_EDGE" in (out + err):
                print("  ✅ [PASS] -MF/-MD/-MT stripped, dependencies still reach stdout")
                passed_tests += 1
            else:
                msg = ("❌ [REFUTATION_FAIL] strong mode lost the closure when the command "
                       f"carried -MF (rc={rc}):\n{out}\n{err}")
                print(msg)
                failures.append(msg)

            total_tests += 1
            silent_commands = os.path.join(tmp, "silent_compile_commands.json")
            with open(silent_commands, "w", encoding="utf-8") as handle:
                json.dump(
                    [
                        {
                            "directory": fixture,
                            "file": "foundation/src/base.c",
                            "arguments": ["true"],
                        }
                    ],
                    handle,
                )
            rc, out, err = run_cmd([
                sys.executable, arch_script, "--root", fixture,
                "--compile-commands", silent_commands,
            ])
            if rc != 0 and "does not contain the TU source" in (out + err):
                print("  ✅ [PASS] a closure without the TU source fails closed")
                passed_tests += 1
            else:
                msg = ("❌ [REFUTATION_FAIL] an empty dependency closure did not fail "
                       f"closed (rc={rc}):\n{out}\n{err}")
                print(msg)
                failures.append(msg)

        print("\n" + "=" * 80)
        print("🧪 [FORMAL_ISOLATION_PATH] Testing the isolation guard under a path containing 'formal'")
        print("=" * 80)
        formal_guard = os.path.join(SCRIPTS_DIR, "check_formal_isolation.py")
        with tempfile.TemporaryDirectory(prefix="formal-isolation-path-") as tmp:
            shutil.copytree(os.path.join(FIXTURES_DIR, "good_formal_isolation"),
                            os.path.join(tmp, "product"))
            init_rc, _, init_err = run_cmd(["git", "-C", tmp, "init", "-q"])
            add_rc, _, add_err = run_cmd(["git", "-C", tmp, "add", "."])
            total_tests += 1
            if init_rc != 0 or add_rc != 0:
                msg = f"❌ [FIXTURE] cannot stage the formal isolation fixture: {init_err}{add_err}"
                print(msg)
                failures.append(msg)
            else:
                generated = os.path.join(tmp, "build-ci", "CMakeFiles")
                os.makedirs(generated)
                with open(os.path.join(generated, "CMakeSystem.cmake"), "w", encoding="utf-8") as f:
                    f.write(f'set(CMAKE_SOURCE_DIR "{tmp}")\n')
                rc, out, err = run_cmd([sys.executable, formal_guard, "--root", tmp])
                if rc == 0:
                    print("  ✅ [PASS] check_formal_isolation.py (generated tree under a 'formal' path ignored)")
                    passed_tests += 1
                else:
                    msg = ("❌ [FAIL] check_formal_isolation.py flagged a generated build tree in a "
                           f"checkout whose path contains 'formal':\n{out}\n{err}")
                    print(msg)
                    failures.append(msg)

                total_tests += 1
                with open(os.path.join(tmp, "product", "main.c"), "a", encoding="utf-8") as f:
                    f.write('#include "formal/cbmc/modbus_decode.c"\n')
                rc_bad, out_bad, err_bad = run_cmd([sys.executable, formal_guard, "--root", tmp])
                if rc_bad != 0:
                    print("  ✅ [PASS] check_formal_isolation.py (tracked formal/ include still rejected)")
                    passed_tests += 1
                else:
                    msg = ("❌ [REFUTATION_FAIL] check_formal_isolation.py accepted a tracked "
                           f"include of formal/:\n{out_bad}\n{err_bad}")
                    print(msg)
                    failures.append(msg)

        print("\n" + "=" * 80)
        print("🧪 [FORMAL_MANIFESTS] Testing manifest discovery, schema and registration refutations")
        print("=" * 80)
        total_tests += 1
        rc, out, err = run_cmd([
            sys.executable, os.path.join(SCRIPTS_DIR, "test_formal_manifests.py"),
        ])
        if rc == 0:
            print("  ✅ [PASS] test_formal_manifests.py (all manifest refutations caught)")
            passed_tests += 1
        else:
            msg = f"❌ [REFUTATION_FAIL] formal manifest tests failed:\n{out}\n{err}"
            print(msg)
            failures.append(msg)

        # 目录门禁不能只用一把小夹具：生成器对 26 个类与 400 行以上有断言，小夹具
        # 走不到那段逻辑。所以复制真实的 docs 到临时目录，改坏目录里一行，要求拒收。
        print("\n" + "=" * 80)
        print("📚 [CATALOG_GATE] Testing the 698 catalog gate on a real docs copy")
        print("=" * 80)
        catalog_guard = os.path.join(SCRIPTS_DIR, "check_dcu_698_catalog.py")
        with tempfile.TemporaryDirectory(prefix="dcu698-catalog-") as tmp:
            design = os.path.join(tmp, "docs", "design")
            fixtures = os.path.join(tmp, "tests", "fixtures")
            os.makedirs(design)
            os.makedirs(fixtures)
            for src, dst in (
                (os.path.join(REPO_ROOT, "docs", "698_parsed.md"),
                 os.path.join(tmp, "docs", "698_parsed.md")),
                (os.path.join(REPO_ROOT, "docs", "design", "DCU_698_OI_CATALOG.md"),
                 os.path.join(design, "DCU_698_OI_CATALOG.md")),
                (os.path.join(REPO_ROOT, "docs", "design", "DCU_698_OI_CATALOG.json"),
                 os.path.join(design, "DCU_698_OI_CATALOG.json")),
                (os.path.join(REPO_ROOT, "docs", "design", "DCU_698_CLASS_RECONCILIATION.md"),
                 os.path.join(design, "DCU_698_CLASS_RECONCILIATION.md")),
                (os.path.join(REPO_ROOT, "tests", "fixtures", "dcu_698_catalog_expected.h"),
                 os.path.join(fixtures, "dcu_698_catalog_expected.h")),
            ):
                shutil.copyfile(src, dst)

            total_tests += 1
            rc, out, err = run_cmd([sys.executable, catalog_guard, "--root", tmp])
            if rc == 0:
                print("  ✅ [PASS] check_dcu_698_catalog.py (unmodified copy accepted)")
                passed_tests += 1
            else:
                msg = f"❌ [FAIL] check_dcu_698_catalog.py rejected an unmodified copy:\n{out}\n{err}"
                print(msg)
                failures.append(msg)

            total_tests += 1
            catalog_md = os.path.join(design, "DCU_698_OI_CATALOG.md")
            with open(catalog_md, encoding="utf-8") as f:
                text = f.read()
            corrupted = re.sub(r"Classes: \d+\.", "Classes: 99.", text, count=1)
            if corrupted == text:
                msg = "❌ [FIXTURE] catalog header line changed shape; the corruption no longer applies"
                print(msg)
                failures.append(msg)
            else:
                with open(catalog_md, "w", encoding="utf-8") as f:
                    f.write(corrupted)
                rc_bad, out_bad, err_bad = run_cmd([sys.executable, catalog_guard, "--root", tmp])
                if rc_bad != 0:
                    print("  ✅ [PASS] check_dcu_698_catalog.py (corrupted copy rejected)")
                    passed_tests += 1
                else:
                    msg = "❌ [REFUTATION_FAIL] check_dcu_698_catalog.py accepted a corrupted catalog"
                    print(msg)
                    failures.append(msg)

        with tempfile.TemporaryDirectory(prefix="dcu698-conflict-") as tmp2:
            os.makedirs(os.path.join(tmp2, "docs"))
            parsed_md = os.path.join(tmp2, "docs", "698_parsed.md")
            shutil.copyfile(os.path.join(REPO_ROOT, "docs", "698_parsed.md"), parsed_md)

            with open(parsed_md, encoding="utf-8") as f:
                text = f.read()
            changed = re.sub(r"^30 06\s+24\s", "30 06   3  ", text, count=1, flags=re.M)
            total_tests += 1
            if changed == text:
                msg = "❌ [FIXTURE] 3006 row line changed shape; the conflict fixture no longer applies"
                print(msg)
                failures.append(msg)
            else:
                with open(parsed_md, "w", encoding="utf-8") as f:
                    f.write(changed)
                rc_conf, out_conf, err_conf = run_cmd([sys.executable, catalog_guard, "--root", tmp2])
                if rc_conf != 0 and "without a recorded decision" in (out_conf + err_conf):
                    print("  ✅ [PASS] check_dcu_698_catalog.py (unrecorded conflict rejected)")
                    passed_tests += 1
                else:
                    msg = ("❌ [REFUTATION_FAIL] catalog gate accepted a class conflict with no "
                           f"recorded decision:\n{out_conf}\n{err_conf}")
                    print(msg)
                    failures.append(msg)

        # 生成器按附录标题定位表格：源文档行号整体平移后仍须解析出同一目录，
        # 标题缺失或重复必须报错而不是静默丢行。
        total_tests += 1
        rc, out, err = run_cmd([
            sys.executable, "-I",
            os.path.join(REPO_ROOT, "tests", "test_dcu_698_catalog_source_window.py"),
        ])
        if rc == 0:
            print("  ✅ [PASS] test_dcu_698_catalog_source_window.py "
                  "(shifted source accepted, broken titles rejected)")
            passed_tests += 1
        else:
            msg = f"❌ [FAIL] 698 catalog source-window guard failed:\n{out}\n{err}"
            print(msg)
            failures.append(msg)

        total_tests += 1
        rc, out, err = run_cmd([
            sys.executable, "-I",
            os.path.join(REPO_ROOT, "tests", "test_dcu_698_catalog_method_sets.py"),
        ])
        if rc == 0:
            print("  ✅ [PASS] test_dcu_698_catalog_method_sets.py "
                  "(method-set gaps rejected, real catalog unchanged)")
            passed_tests += 1
        else:
            msg = f"❌ [FAIL] 698 catalog method-set guard failed:\n{out}\n{err}"
            print(msg)
            failures.append(msg)

        total_tests += 1
        rc, out, err = run_cmd([
            sys.executable, "-I",
            os.path.join(REPO_ROOT, "tests", "test_dcu_698_router_oad_catalog.py"),
        ])
        if rc == 0:
            print("  ✅ [PASS] test_dcu_698_router_oad_catalog.py "
                  "(zero-sequence OAD absent, every OAD OI in the catalog)")
            passed_tests += 1
        else:
            msg = f"❌ [FAIL] 698 router OAD catalog guard failed:\n{out}\n{err}"
            print(msg)
            failures.append(msg)

        # W2-02 声明式注册表：真实 YAML 与三个生成头复制后改坏任意一处，必须变红。
        print("\n" + "=" * 80)
        print("📜 [DCU_698_REGISTRY] Testing the declarative registry drift guard on a real copy")
        print("=" * 80)
        registry_guard = os.path.join(SCRIPTS_DIR, "check_dcu_698_registry.py")
        registry_files = (
            "targets/dcu/mappings/dcu_698_registry.yaml",
            "targets/dcu/generated/dcu_698_acl_gen.h",
            "targets/dcu/generated/dcu_698_counts_gen.h",
            "targets/dcu/generated/dcu_698_objects_gen.h",
        )
        with tempfile.TemporaryDirectory(prefix="dcu698-registry-") as tmp:
            for rel in registry_files:
                dst = os.path.join(tmp, rel)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copyfile(os.path.join(REPO_ROOT, rel), dst)
            def registry_run():
                rc, out, err = run_cmd([sys.executable, registry_guard, "--root", tmp])
                return rc, out + err
            def registry_reset(rel):
                shutil.copyfile(os.path.join(REPO_ROOT, rel), os.path.join(tmp, rel))
            def registry_mutate(rel, old, new):
                path = os.path.join(tmp, rel)
                with open(path, encoding="utf-8") as handle:
                    text = handle.read()
                if text.count(old) != 1:
                    return False
                with open(path, "w", encoding="utf-8") as handle:
                    handle.write(text.replace(old, new, 1))
                return True
            def registry_expect(label, rel, old, new, marker):
                nonlocal total_tests, passed_tests
                total_tests += 1
                if not registry_mutate(rel, old, new):
                    msg = (f"❌ [FIXTURE] check_dcu_698_registry.py: {label} anchor "
                           f"changed shape; the corruption no longer applies")
                    print(msg)
                    failures.append(msg)
                    return
                rc, out = registry_run()
                registry_reset(rel)
                if rc != 0 and marker in out:
                    print(f"  ✅ [PASS] check_dcu_698_registry.py ({label} rejected)")
                    passed_tests += 1
                elif rc == 0:
                    msg = f"❌ [REFUTATION_FAIL] check_dcu_698_registry.py accepted {label}"
                    print(msg)
                    failures.append(msg)
                else:
                    msg = (f"❌ [REGRESSION] check_dcu_698_registry.py rejected {label} "
                           f"without {marker!r}:\n{out}")
                    print(msg)
                    failures.append(msg)
            total_tests += 1
            rc, out = registry_run()
            if rc == 0:
                print("  ✅ [PASS] check_dcu_698_registry.py (unmodified copy accepted)")
                passed_tests += 1
            else:
                msg = (f"❌ [FAIL] check_dcu_698_registry.py rejected an unmodified "
                       f"copy:\n{out}")
                print(msg)
                failures.append(msg)
            registry_expect("generated counts drift",
                            "targets/dcu/generated/dcu_698_counts_gen.h",
                            "#define DCU_698_OBJECT_ROWS                (514u)",
                            "#define DCU_698_OBJECT_ROWS                (513u)", "DRIFT")
            registry_expect("generated ACL drift",
                            "targets/dcu/generated/dcu_698_acl_gen.h",
                            "k_dcu_698_acl_objects[150]", "k_dcu_698_acl_objects[149]", "DRIFT")
            registry_expect("YAML OI drift", "targets/dcu/mappings/dcu_698_registry.yaml",
                            "oi: 0x0010", "oi: 0x0011", "ERROR")
        # ---- Coverage floor gate: good info passes, low info fails ---------------
        print("\n" + "=" * 80)
        print("📈 [COVERAGE_GATE] Testing coverage floor sensitivity")
        print("=" * 80)
        coverage_script = os.path.join(SCRIPTS_DIR, "check_coverage.py")
        coverage_baseline = os.path.join(FIXTURES_DIR, "coverage_floor.txt")
        for label, sources, expect_rc in (
            ("good", [(os.path.join(REPO_ROOT, "ci", "coverage_fixture", "a.c"), 9, 10)], 0),
            ("bad", [(os.path.join(REPO_ROOT, "ci", "coverage_fixture", "a.c"), 5, 10)], 1),
            ("tests-excluded", [
                (os.path.join(REPO_ROOT, "tests", "fake_test.c"), 10, 10),
                (os.path.join(REPO_ROOT, "foundation", "src", "real.c"), 0, 10),
            ], 1),
        ):
            fd, info_path = tempfile.mkstemp(suffix=".info")
            with os.fdopen(fd, "w", encoding="utf-8") as f:
                for path, hit, total in sources:
                    f.write(f"SF:{path}\n")
                    for i in range(total):
                        f.write(f"DA:{i + 1},{1 if i < hit else 0}\n")
                    f.write("end_of_record\n")
            total_tests += 1
            rc, out, err = run_cmd([
                sys.executable, coverage_script, "--info", info_path,
                "--root", REPO_ROOT, "--baseline", coverage_baseline,
            ])
            os.unlink(info_path)
            if (expect_rc == 0 and rc == 0) or (expect_rc != 0 and rc != 0):
                print(f"  ✅ [PASS] check_coverage.py ({label} fixture, rc={rc})")
                passed_tests += 1
            else:
                msg = f"❌ [FAIL] check_coverage.py misjudged {label} fixture (rc={rc}):\n{out}\n{err}"
                print(msg)
                failures.append(msg)

        # ---- Backward compatibility: good fixture passes, bad fixture fails ------
        print("\n" + "=" * 80)
        print("🧬 [BACKWARD_COMPAT] Testing the single-root/frozen-contract guard")
        print("=" * 80)
        compat_guard = os.path.join(SCRIPTS_DIR, "check_backward_compat.py")
        for label, fixture, expect_rc in (("good", "good_backward_compat", 0),
                                          ("bad", "bad_backward_compat", 1)):
            total_tests += 1
            rc, out, err = run_cmd([
                sys.executable, compat_guard, "--root", os.path.join(FIXTURES_DIR, fixture),
            ])
            if (expect_rc == 0 and rc == 0) or (expect_rc != 0 and rc != 0):
                print(f"  ✅ [PASS] check_backward_compat.py ({label} fixture, rc={rc})")
                passed_tests += 1
            else:
                msg = (f"❌ [FAIL] check_backward_compat.py misjudged {label} "
                       f"fixture (rc={rc}):\n{out}\n{err}")
                print(msg)
                failures.append(msg)

        # W2-07 IEMS 点表单源：YAML/生成头/三张产品表任意一处改坏必须变红。
        print("\n" + "=" * 80)
        print("📜 [IEMS_POINT_MAPPING] Testing the single-source point-map guard on a real copy")
        print("=" * 80)
        pointmap_guard = os.path.join(SCRIPTS_DIR, "check_iems_point_mapping.py")
        pointmap_files = (
            "targets/iems/mappings/iems_modbus_mapping.yaml",
            "targets/iems/generated/iems_modbus_mapping_gen.h",
            "targets/iems/app/points/iems_point_model.c",
            "targets/iems/app/iems_driver_adapter.c",
            "targets/iems/mappings/iems_product_profile.c",
        )
        with tempfile.TemporaryDirectory(prefix="iems-pointmap-") as tmp:
            for rel in pointmap_files:
                dst = os.path.join(tmp, rel)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copyfile(os.path.join(REPO_ROOT, rel), dst)
            def pointmap_run():
                rc, out, err = run_cmd([sys.executable, pointmap_guard, "--root", tmp])
                return rc, out + err
            def pointmap_reset(rel):
                shutil.copyfile(os.path.join(REPO_ROOT, rel), os.path.join(tmp, rel))
            def pointmap_expect(label, rel, old, new, marker):
                nonlocal total_tests, passed_tests
                total_tests += 1
                path = os.path.join(tmp, rel)
                with open(path, encoding="utf-8") as handle:
                    text = handle.read()
                if text.count(old) != 1:
                    msg = (f"❌ [FIXTURE] check_iems_point_mapping.py: {label} anchor "
                           f"changed shape; the corruption no longer applies")
                    print(msg)
                    failures.append(msg)
                    return
                with open(path, "w", encoding="utf-8") as handle:
                    handle.write(text.replace(old, new, 1))
                rc, out = pointmap_run()
                pointmap_reset(rel)
                if rc == 0:
                    msg = f"❌ [REFUTATION_FAIL] check_iems_point_mapping.py accepted {label}"
                    print(msg)
                    failures.append(msg)
                elif marker not in out:
                    msg = (f"❌ [REGRESSION] check_iems_point_mapping.py rejected {label} "
                           f"without {marker!r}:\n{out}")
                    print(msg)
                    failures.append(msg)
                else:
                    print(f"  ✅ [MUTATION] {label}: deletion silences {marker} (rc={rc})")
                    passed_tests += 1
            pointmap_expect("YAML name drift",
                            "targets/iems/mappings/iems_modbus_mapping.yaml",
                            "name: VOLTAGE_PHASE_A", "name: VOLTAGE_PHASE_Z", "DRIFT")
            pointmap_expect("generated header drift",
                            "targets/iems/generated/iems_modbus_mapping_gen.h",
                            ", 1001u, 1u,", ", 1002u, 1u,", "DRIFT")
            pointmap_expect("point model dense drift",
                            "targets/iems/app/points/iems_point_model.c",
                            '.name = "VOLTAGE_PHASE_A", .tag_id = 1001, .dense_idx = 0',
                            '.name = "VOLTAGE_PHASE_A", .tag_id = 1001, .dense_idx = 1', "XCHECK")
            pointmap_expect("tag metadata name drift",
                            "targets/iems/app/iems_driver_adapter.c",
                            '.id = 1001, .name = "VOLTAGE_PHASE_A"',
                            '.id = 1001, .name = "VOLTAGE_PHASE_Z"', "XCHECK")
            pointmap_expect("product profile tag translation drift",
                            "targets/iems/mappings/iems_product_profile.c",
                            "*tag_id = 1001u;", "*tag_id = 9999u;", "XCHECK")
            total_tests += 1
            rc, out = pointmap_run()
            if rc == 0:
                print("  ✅ [PASS] check_iems_point_mapping.py (unmodified copy accepted)")
                passed_tests += 1
            else:
                msg = (f"❌ [FAIL] check_iems_point_mapping.py rejected an unmodified "
                       f"copy:\n{out}")
                print(msg)
                failures.append(msg)

        # ---- Scaffold: every extension template passes the guards ---------------
        print("\n" + "=" * 80)
        print("🧰 [SCAFFOLD] Testing the one-command secondary-dev scaffold")
        print("=" * 80)
        scaffold = os.path.join(REPO_ROOT, "tools", "scaffold.py")
        total_tests += 1
        rc, out, err = run_cmd([sys.executable, scaffold, "--selftest"])
        if rc == 0:
            print("  ✅ [PASS] tools/scaffold.py --selftest")
            passed_tests += 1
        else:
            msg = f"❌ [FAIL] tools/scaffold.py --selftest (rc={rc}):\n{out}\n{err}"
            print(msg)
            failures.append(msg)

        # ---- Affected selection: closure + fail-closed triggers --------------
        print("\n" + "=" * 80)
        print("🎯 [AFFECTED] Testing affected test/guard selection")
        print("=" * 80)
        affected = os.path.join(SCRIPTS_DIR, "run_affected.py")
        total_tests += 1
        rc, out, err = run_cmd([sys.executable, affected, "--selftest"])
        if rc == 0:
            print("  ✅ [PASS] ci/scripts/run_affected.py --selftest")
            passed_tests += 1
        else:
            msg = f"❌ [FAIL] ci/scripts/run_affected.py --selftest (rc={rc}):\n{out}\n{err}"
            print(msg)
            failures.append(msg)

        # ---- fanalyzer scope: vendored/generated diagnostics are not ours --------
        print("\n" + "=" * 80)
        print("🔬 [FANALYZER_SCOPE] Testing the analyzer finding filter")
        print("=" * 80)
        analyzer_path = os.path.join(SCRIPTS_DIR, "run_fanalyzer.py")
        spec = importlib.util.spec_from_file_location("run_fanalyzer_under_test", analyzer_path)
        analyzer = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(analyzer)
        diag = "{}:7:1: warning: unused parameter 'x' [-Wunused-parameter]"
        with tempfile.TemporaryDirectory(prefix="fanalyzer-scope-") as tmp:
            for label, path, expected in (
                ("vendored build tree", os.path.join(tmp, "build", "third-party", "up.h"), 0),
                ("vendored source", os.path.join(tmp, "third-party", "vendored.c"), 0),
                ("first-party source", os.path.join(tmp, "foundation", "src", "ours.c"), 1),
            ):
                total_tests += 1
                got = analyzer.findings(tmp, [("tu.c", diag.format(path))])
                if len(got) == expected:
                    print(f"  ✅ [PASS] fanalyzer scope ({label} -> {expected} finding(s))")
                    passed_tests += 1
                else:
                    msg = f"❌ [FAIL] fanalyzer scope misjudged {label}: {got}"
                    print(msg)
                    failures.append(msg)

        print("\n" + "=" * 80)
        print("🏗️  [BUILD_FRESHNESS] Testing the build-artifact freshness gate")
        print("=" * 80)
        freshness_guard = os.path.join(SCRIPTS_DIR, "check_build_freshness.py")
        if not shutil.which("ninja"):
            print("  ⚪ [SKIP] ninja is not installed; freshness fixtures need a real ninja")
        else:
            with tempfile.TemporaryDirectory(prefix="build-freshness-") as tmp:
                root = os.path.join(tmp, "root")
                build = os.path.join(root, "build")
                other_root = os.path.join(tmp, "other-root")
                os.makedirs(build)
                os.makedirs(other_root)
                source = os.path.join(root, "in.txt")
                with open(source, "w", encoding="utf-8") as f:
                    f.write("source\n")
                with open(os.path.join(build, "build.ninja"), "w", encoding="utf-8") as f:
                    f.write("rule stamp\n  command = cp ../in.txt out.txt\n"
                            "build out.txt: stamp ../in.txt\n")

                def write_cache(home):
                    with open(os.path.join(build, "CMakeCache.txt"), "w", encoding="utf-8") as f:
                        f.write(f"CMAKE_HOME_DIRECTORY:INTERNAL={home}\n"
                                "CMAKE_GENERATOR:INTERNAL=Ninja\n")

                def check():
                    return run_cmd([sys.executable, freshness_guard, "--root", root,
                                    "--build", build])

                write_cache(root)
                total_tests += 1
                build_rc, build_out, build_err = run_cmd(["ninja", "-C", build])
                if build_rc != 0:
                    msg = (f"❌ [FIXTURE] cannot produce a ninja log for the freshness fixture:\n"
                           f"{build_out}\n{build_err}")
                    print(msg)
                    failures.append(msg)
                else:
                    rc, out, err = check()
                    if rc == 0:
                        print("  ✅ [PASS] check_build_freshness.py (build with no pending work accepted)")
                        passed_tests += 1
                    else:
                        msg = f"❌ [FAIL] check_build_freshness.py rejected a current build:\n{out}\n{err}"
                        print(msg)
                        failures.append(msg)

                total_tests += 1
                write_cache(other_root)
                rc_root, out_root, err_root = check()
                if rc_root != 0 and "build artifacts are stale for the current tree" in (out_root + err_root):
                    print("  ✅ [PASS] check_build_freshness.py (build from another tree rejected)")
                    passed_tests += 1
                else:
                    msg = ("❌ [REFUTATION_FAIL] check_build_freshness.py accepted a build configured "
                           f"for another tree:\n{out_root}\n{err_root}")
                    print(msg)
                    failures.append(msg)

                total_tests += 1
                write_cache(root)
                os.utime(source, (4102444800, 4102444800))
                rc_bad, out_bad, err_bad = check()
                if rc_bad != 0 and "build artifacts are stale for the current tree" in (out_bad + err_bad):
                    print("  ✅ [PASS] check_build_freshness.py (pending work rejected)")
                    passed_tests += 1
                else:
                    msg = ("❌ [REFUTATION_FAIL] check_build_freshness.py accepted a build with "
                           f"pending work:\n{out_bad}\n{err_bad}")
                    print(msg)
                    failures.append(msg)

        print("\n" + "=" * 80)
        print("🧱 [ARCH_BUILD_LINK] Testing the arch runner's stray-build guard")
        print("=" * 80)
        total_tests += 1
        rc, out, err = run_cmd([os.path.join(SCRIPTS_DIR, "run_arch_gates.sh"), "--selftest"])
        if rc == 0 and "stray build dir and symlink rejected" in (out + err):
            print("  ✅ [PASS] run_arch_gates.sh (clean tree linked; stray build dir/symlink rejected)")
            passed_tests += 1
        else:
            msg = ("❌ [REFUTATION_FAIL] run_arch_gates.sh stray-build selftest failed:\n"
                   f"{out}{err}")
            print(msg)
            failures.append(msg)

        print("\n" + "=" * 80)
        print("🔐 [FORMAL_OUT_DIR] Testing the required formal output directory")
        print("=" * 80)
        no_env = {key: value for key, value in os.environ.items() if key != "FORMAL_OUT_DIR"}
        for script_name, extra in (
            ("check_formal.sh", ["--owner", "__guard_selftest__"]),
            ("check_formal_negative.sh", []),
        ):
            total_tests += 1
            rc, out, err = run_cmd(
                [os.path.join(SCRIPTS_DIR, script_name), *extra], env=no_env)
            if rc != 0 and "FORMAL_OUT_DIR is required" in (out + err):
                print(f"  ✅ [PASS] {script_name} rejects a missing FORMAL_OUT_DIR")
                passed_tests += 1
            else:
                msg = (f"❌ [REFUTATION_FAIL] {script_name} ran without FORMAL_OUT_DIR:\n"
                       f"{out}{err}")
                print(msg)
                failures.append(msg)

        with tempfile.TemporaryDirectory(prefix="formal-out-") as tmp:
            build_before = os.path.exists(os.path.join(REPO_ROOT, "build"))
            total_tests += 1
            rc, out, err = run_cmd(
                [os.path.join(SCRIPTS_DIR, "check_formal.sh"), "--owner", "__guard_selftest__"],
                env=dict(os.environ, FORMAL_OUT_DIR=tmp),
            )
            combined = out + err
            build_after = os.path.exists(os.path.join(REPO_ROOT, "build"))
            if (rc != 0 and "no manifest rows" in combined
                    and "FORMAL_OUT_DIR is required" not in combined
                    and build_after == build_before):
                print("  ✅ [PASS] check_formal.sh accepts an explicit FORMAL_OUT_DIR "
                      "and does not create a repo build dir")
                passed_tests += 1
            else:
                msg = ("❌ [REFUTATION_FAIL] check_formal.sh did not accept an explicit "
                       f"FORMAL_OUT_DIR or touched the repo build dir:\n{combined}")
                print(msg)
                failures.append(msg)

        print("=" * 80)
        print(f"📊 Refutation Test Results: {passed_tests}/{total_tests} passed (100% sensitivity)")
        print("=" * 80)

        # ---- Injection regression: replay issue #410's eight probes --------------
        print("\n" + "=" * 80)
        print("🎯 [INJECTION_REGRESSION] Replaying the 8 probes from issue #410")
        print("=" * 80)
        caught_count = 0
        gap_count = 0
        for probe_id, desc, guard, fixture, expected, issue in INJECTION_MATRIX:
            script = os.path.join(SCRIPTS_DIR, guard)
            target = os.path.join(FIXTURES_DIR, "injection", fixture)
            rc, out, err = run_cmd([sys.executable, script, "--root", target])
            caught = rc != 0
            if expected == "caught":
                if caught:
                    print(f"  ✅ [CAUGHT]  {probe_id}  {desc}  -> {guard}")
                    caught_count += 1
                else:
                    msg = (f"❌ [REGRESSION] {probe_id} {desc}: {guard} exited 0 on an injected "
                           f"violation. A guard that cannot catch its own regression probe is decorative.")
                    print(msg)
                    failures.append(msg)
            else:
                if caught:
                    msg = (f"❌ [GAP_CLOSED] {probe_id} {desc}: {guard} now catches it. Promote this "
                           f"entry from 'gap' to 'caught' and drop the {issue} reference.")
                    print(msg)
                    failures.append(msg)
                else:
                    print(f"  ⚪ [GAP]     {probe_id}  {desc}  -> {guard}  ({issue}, tracked)")
                    gap_count += 1
        print(f"📊 Injection coverage: {caught_count} caught / {gap_count} known gap(s) "
              f"of {len(INJECTION_MATRIX)} probes")

        if failures:
            return 1

    # Also run live check on actual codebase
    print("\n🔍 Running live architecture guards on active repository...")
    # Every guard is exercised against the live tree, including the two that used to be
    # fixture-only (`no_dynamic_memory`, `stack_usage`) - that omission is what let the
    # live violations in #410 hide (#411).
    # check_sbom_links.py is intentionally absent: it needs a post-build linked-libs
    # list (--linked-libs); a bare --root run would only pass by accident.
    # Each guard runs through SCAN_TRACE_BOOTSTRAP so the meta-check below can prove
    # it actually opened first-party files instead of scanning a dead root.
    guard_scans = {}
    with tempfile.TemporaryDirectory(prefix="guard-scan-") as scan_tmp:
        bootstrap = os.path.join(scan_tmp, "scan_bootstrap.py")
        with open(bootstrap, "w", encoding="utf-8") as handle:
            handle.write(SCAN_TRACE_BOOTSTRAP)
        for script_name in LIVE_CHECK_SCRIPTS:
            script_path = os.path.join(SCRIPTS_DIR, script_name)
            flag = "--file" if "dependencies" in script_name or "exemptions" in script_name else "--root"
            target = os.path.join(REPO_ROOT, "ci", f"{script_name.replace('check_', '').replace('.py', '')}.json") if flag == "--file" else REPO_ROOT
            trace_path = os.path.join(scan_tmp, script_name + ".json")
            rc, out, err = run_cmd(
                [sys.executable, bootstrap, script_path, flag, target],
                env=dict(os.environ, EDGE_GUARD_SCAN_TRACE=trace_path),
            )
            if rc != 0:
                print(f"❌ [LIVE_CHECK_FAIL] {script_name} reported violations on repository:\n{out}")
                return 1
            else:
                print(f"  ✅ [LIVE_PASS] {script_name}")
            guard_scans[script_name] = read_scan_trace(trace_path)

        scan_failures = check_live_scan_surface(guard_scans)
        if scan_failures:
            for message in scan_failures:
                print(message)
            return 1
        if run_scan_surface_selftest() != 0:
            return 1

    # Meta-check: a guard that only replays fixtures is not a gate. Prove the
    # checker rejects an omitted live entry, then enforce it on the real matrix.
    probe_matrix = [{"script": os.path.join(SCRIPTS_DIR, "check_plane_isolation.py")}]
    if not check_live_check_coverage(probe_matrix, set(), {}):
        print("❌ [LIVE_COVERAGE_META] omitted live guard was not detected")
        return 1
    print("  ✅ [LIVE_COVERAGE_META] omitted live guard is rejected")
    coverage_failures = check_live_check_coverage(
        TEST_MATRIX, set(LIVE_CHECK_SCRIPTS), LIVE_CHECK_EXEMPTIONS
    )
    if coverage_failures:
        for message in coverage_failures:
            print(f"❌ [LIVE_COVERAGE_META] {message}")
        return 1
    matrix_names = {os.path.basename(entry["script"]) for entry in TEST_MATRIX}
    print(f"  ✅ [LIVE_COVERAGE_META] all {len(matrix_names)} matrix guard(s) are live or explicitly exempt")

    # A gate that carries its own in-memory negative cases must replay them in
    # CI too, or a regressed gate passes the live table and nobody notices.
    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_iems_strategy_classification.py"),
        "--root", REPO_ROOT,
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_iems_strategy_classification.py "
              f"rejected its own negative cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_iems_strategy_classification.py --selftest")

    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_iems_command_egress.py"),
        "--root", REPO_ROOT,
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_iems_command_egress.py "
              f"rejected its own negative cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_iems_command_egress.py --selftest")

    # Build-dependent guard: live mode needs --build, so it runs from
    # run_arch_gates.sh; its in-memory negative cases replay here.
    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_global_state_placement.py"),
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_global_state_placement.py "
              f"rejected its own negative cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_global_state_placement.py --selftest")

    # Build-dependent guard: live mode needs --build, so it runs from
    # run_arch_gates.sh; its in-memory negative cases replay here.
    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_component_budgets.py"),
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_component_budgets.py "
              f"rejected its own negative cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_component_budgets.py --selftest")

    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_product_budgets.py"),
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_product_budgets.py "
              f"rejected its own negative cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_product_budgets.py --selftest")

    # SBOM generator (ci/, not a check_* guard): positive run on the live
    # ledgers plus corrupted-ledger rejection, replayed here so a format
    # regression (root license, CycloneDX 1.5 tools) cannot land silently.
    if run_generate_sbom_selftest() != 0:
        print("❌ [LIVE_SELFTEST_FAIL] generate_sbom.py selftest failed")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] generate_sbom.py (SPDX + CycloneDX)")

    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_uds_bind_security.py"),
        "--root", REPO_ROOT,
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_uds_bind_security.py "
              f"rejected its own negative cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_uds_bind_security.py --selftest")

    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_head_tree_completeness.py"),
        "--root", REPO_ROOT,
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_head_tree_completeness.py "
              f"rejected its own negative cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_head_tree_completeness.py --selftest")

    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "check_hot_path_regressions.py"),
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] check_hot_path_regressions.py rejected its own cases:\n"
              f"{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] check_hot_path_regressions.py --selftest")

    # E2E process-tree discovery must keep finding app-host as a grandchild
    # (launcher -> helper -> app-host, #652), not only as a direct child.
    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(REPO_ROOT, "tests", "e2e", "app_platform_e2e.py"),
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] app_platform_e2e.py descendant search rejected its "
              f"own fixtures:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] app_platform_e2e.py --selftest")

    for selftest_script in ("check_binary_hardening.py", "check_systemd_units.py",
                            "check_package_contents.py"):
        rc, out, err = run_cmd([
            sys.executable,
            os.path.join(SCRIPTS_DIR, selftest_script),
            "--selftest",
        ])
        if rc != 0:
            print(f"❌ [LIVE_SELFTEST_FAIL] {selftest_script} rejected its own fixtures:\n"
                  f"{out}{err}")
            return 1
        print(f"  ✅ [LIVE_SELFTEST_PASS] {selftest_script} --selftest")

    rc, out, err = run_cmd([
        sys.executable,
        os.path.join(SCRIPTS_DIR, "run_sanitizer_gate.py"),
        "--selftest",
    ])
    if rc != 0:
        print(f"❌ [LIVE_SELFTEST_FAIL] run_sanitizer_gate.py rejected its own synthetic cases:\n"
              f"{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] run_sanitizer_gate.py --selftest")

    gen_protocol_golden = os.path.join(REPO_ROOT, "tools", "fixtures",
                                       "gen_protocol_golden.py")
    rc, out, err = run_cmd([sys.executable, gen_protocol_golden, "--check"])
    if rc != 0:
        print(f"❌ [PROTOCOL_GOLDEN_CHECK_FAIL] committed fixtures drifted:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_PASS] gen_protocol_golden.py --check")
    rc, out, err = run_cmd([sys.executable, gen_protocol_golden, "--selftest"])
    if rc != 0:
        print(f"❌ [PROTOCOL_GOLDEN_SELFTEST_FAIL] generator rejected its own cases:\n{out}{err}")
        return 1
    print("  ✅ [LIVE_SELFTEST_PASS] gen_protocol_golden.py --selftest")

    # AGENTS.md 点名的脚本必须存在：文档指向不存在的守卫时，规则等于没写。
    ledger_failures = check_live_ledgers()
    if ledger_failures:
        for message in ledger_failures:
            print(message)
        return 1
    with open(os.path.join(REPO_ROOT, "AGENTS.md"), encoding="utf-8") as handle:
        doc_refs = sorted(set(re.findall(r"`([A-Za-z0-9_./-]+\.py)`", handle.read())))
    missing_refs = [
        ref for ref in doc_refs
        if not any(os.path.exists(os.path.join(base, ref))
                   for base in (REPO_ROOT, SCRIPTS_DIR, os.path.join(REPO_ROOT, "scripts")))
    ]
    if missing_refs:
        print(f"❌ [DOC_REFS] AGENTS.md references missing scripts: {', '.join(missing_refs)}")
        return 1
    print(f"  ✅ [DOC_REFS] {len(doc_refs)} AGENTS.md script reference(s) resolve")

    # Stage 3 catalog/contract checks: wired here (live, always) and in
    # ci.yml arch step + run_arch_gates.sh so they cannot rot silently.
    for label, argv in (
        ("validate_dict.py --self-test",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "semantic-dict", "validate_dict.py"), "--self-test"]),
        ("generate_dict.py --check",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "semantic-dict", "generate_dict.py"), "--root", REPO_ROOT, "--check"]),
        ("assemble.py --self-test",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "assembly", "assemble.py"), "--self-test"]),
        ("check_catalog.py --selftest",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "check_catalog.py"), "--root", REPO_ROOT, "--selftest"]),
        ("check_catalog.py",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "check_catalog.py"), "--root", REPO_ROOT]),
        # Six-language conformance + .eapp samples: only the selftest
        # replays here (this runner also executes inside CTest); the
        # live gate runs in the ci.yml arch step + run_arch_gates.sh.
        ("check_eapp_ci.py --selftest",
         [sys.executable, os.path.join(SCRIPTS_DIR, "check_eapp_ci.py"), "--root", REPO_ROOT, "--selftest"]),
        ("check_domain_pack.py --selftest",
         [sys.executable, os.path.join(SCRIPTS_DIR, "check_domain_pack.py"), "--root", REPO_ROOT, "--selftest"]),
        ("check_domain_pack.py",
         [sys.executable, os.path.join(SCRIPTS_DIR, "check_domain_pack.py"), "--root", REPO_ROOT]),
        # Southbound->mapping->northbound domain sample: negative
        # controls only here (mapping/dictionary drift must go red);
        # the live loopback gate runs in ci.yml arch step +
        # run_arch_gates.sh, where the pinned hx is available.
        ("check_e2e_domain_sample.py --selftest",
         [sys.executable, os.path.join(SCRIPTS_DIR, "check_e2e_domain_sample.py"), "--root", REPO_ROOT, "--selftest"]),
        ("import_catalog.py --selftest",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "importers", "import_catalog.py"), "--selftest"]),
        ("check_dict_ids.py --self-test",
         [sys.executable, os.path.join(REPO_ROOT, "examples", "dual-ecosystem-contract", "check_dict_ids.py"), "--root", REPO_ROOT, "--self-test"]),
        ("dual-ecosystem run_checks.sh",
         ["sh", os.path.join(REPO_ROOT, "examples", "dual-ecosystem-contract", "run_checks.sh")]),
        ("rt_detect.py smoke",
         [sys.executable, os.path.join(REPO_ROOT, "tools", "rt", "rt_detect.py")]),
        # Stage 4 free tools + SoC pre-certification ledger.
        ("dict_search.py --self-test",
         [sys.executable, os.path.join(REPO_ROOT, "tools", "free", "dict_search.py"), "--self-test"]),
        ("profile_check.py --self-test",
         [sys.executable, os.path.join(REPO_ROOT, "tools", "free", "profile_check.py"), "--self-test"]),
        ("profile_check.py (live profiles)",
         [sys.executable, os.path.join(REPO_ROOT, "tools", "free", "profile_check.py")]),
        ("check_soc.py --selftest",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "soc", "check_soc.py"), "--root", REPO_ROOT, "--selftest"]),
        ("check_soc.py",
         [sys.executable, os.path.join(REPO_ROOT, "catalog", "soc", "check_soc.py"), "--root", REPO_ROOT]),
        # Stage 6: hx (eureka) in CI. Only the selftest runs here:
        # this runner also executes inside CTest (asan/tsan/ubsan),
        # before ci.yml builds the pinned hx, so a live run would
        # fall back to a stale .local hx. The live check_hx_ci.py
        # runs in ci.yml/run_arch_gates after Build hx, with
        # EDGEC_REQUIRE_HX=1.
        ("check_hx_ci.py --selftest",
         [sys.executable, os.path.join(SCRIPTS_DIR, "check_hx_ci.py"), "--root", REPO_ROOT, "--selftest"]),
        # Blue Book Table 65 reactive labels: C=3..6 are +R/-R/QI/QII,
        # not Q1..Q4 (mislabel fixed 2026-12-29).
        ("check_obis_reactive_labels.py --selftest",
         [sys.executable, os.path.join(SCRIPTS_DIR, "check_obis_reactive_labels.py"), "--root", REPO_ROOT, "--selftest"]),
        ("check_obis_reactive_labels.py",
         [sys.executable, os.path.join(SCRIPTS_DIR, "check_obis_reactive_labels.py"), "--root", REPO_ROOT]),
    ):
        rc, out, err = run_cmd(argv)
        if rc != 0:
            print(f"❌ [STAGE3_CHECK_FAIL] {label} (rc={rc}):\n{out}{err}")
            return 1
        print(f"  ✅ [STAGE3_CHECK_PASS] {label}")

    print("\n🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!")
    return 0

if __name__ == "__main__":
    sys.exit(main())
