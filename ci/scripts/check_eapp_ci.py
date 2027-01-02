#!/usr/bin/env python3
"""Six-language SDK conformance + .eapp samples gate (x86_64 CI).

One command proves, on every CI run:
  1. SDK conformance for all six languages (c/cpp/go/js/python/rust)
     replaying the shared vectors (v1 where the language has a v1
     runner, v2 for all six);
  2. one .eapp sample per language (examples/extension_apps/lang/<lang>)
     with a schema-valid manifest, built and run against the fake host
     in catalog/eapp_harness.py with publish assertions;
  3. northbound MQTT and DL/T 698.45 master-station .eapp samples run
     against loopback fake peers (explicitly not real hardware/broker);
  4. the iems-demand-control domain .eapp (需量/防逆流/峰谷) built and
     run against the fake host with per-tick target assertions;
  5. the TypeScript script-profile seed (examples/extension_apps/lang/ts):
     tools/ts_eapp_strip.py strips main.ts deterministically, the manifest
     entry_sha256 matches the stripped product, and the embedded QuickJS
     host + fake host build and assert the published sliding average; plus
     tools/test_ts_eapp.py end-to-end tests for the one-command workflow
     (tools/ts_eapp.py init/build/sim/all, signed .eapp verify, tamper
     rejection, key non-overwrite); when no edgeos-pack binary exists the
     tests auto-build it into build-ts-eapp (~22s configure+target build);
  6. the waveform-pq domain .eapp (FFT harmonics/THD, unbalance, IEEE 1159
     events + fault capture) built and run against the fake host with
     stream_pull/publish/alarm assertions;
  7. taiqu-algo （台区算法包， TAIQU-001) manifest is schema-valid, the
     package builds warning-free, and its seeded synthetic regression
     (clean / unbalanced / loss+theft injections) stays in baseline;
  8. southbound-xbus (专有多从站串行总线 .eapp 范例) manifest is
     schema-valid, its loopback scenario suite and fd transport fault-
     injection suite build warning-free and pass plain + ASAN/UBSAN, its
     product binary passes --selftest and fails closed without a grant /
     with a fake grant, and the semantic mapping three-way check
     (xbus.h / edge_point_mapping.yaml / manifest.json) passes with its
     tamper selftest;
  9. the ess-pv-pack domain .eapp (工商业储能+分布式光伏: anti-reverse
     absorb/PV curtail, demand shave, VPP capacity) built and run
     against the fake host with per-tick publish assertions;
 10. taiqu-pack （配电台区 .eapp：线损/不平衡/光伏群调/有序充电）
     manifest is schema-valid and its fake-host three-tick scenario
     passes (bad quality fails closed); core hand-checks run via the
     catalog gcc-run verify step;
 11. the ev-station-pack domain .eapp (充电场站能量管理: OCPP 1.6J
     subset conversion, transformer-constrained allocation, TOU cap,
     billing energy, VPP capacity) manifest is schema-valid and its
     pure-C suite builds warning-free and passes plain + ASAN/UBSAN;
 12. the carbon-metering-pack energy/carbon .eapp (synthetic meters, TOU
     buckets, placeholder emission factors, offline report queue + loopback
     MQTT QoS0 broker) is built and run against the fake host with
     per-tick publish/report/queue assertions;
 13. the microgrid-pack park microgrid/source-grid-load-storage domain .eapp
     (grid-connected import/export coordination, island balance with
     tiered load shedding, island/resync debounce, black-start placeholder
     only) manifest is schema-valid and its fake-host six-tick scenario
     passes (grid disturbance hold -> island -> bad-quality invalid with
     mode preserved); core hand-checks run via the catalog gcc-run verify
     step;
 14. the coldchain-pack cold-chain group-control .eapp (up to 8 cold rooms:
     demand hysteresis, rotation/anti-short-cycle, valley precool, peak
     setpoint raise, peak-deferred defrost scheduling, high-temperature
     excursion recording) manifest is schema-valid and its pure-C suite
     builds warning-free and passes plain + ASAN/UBSAN;
 15. the building-retrofit-pack seed (BACnet/IP object read/write subset +
     loopback simulated device + bounded-retry rollback client + Modbus
     legacy register decode) manifest is schema-valid, its pure-C suite
     builds warning-free and passes plain + ASAN/UBSAN, and the semantic
     mapping three-way check (building_retrofit.h / edge_point_mapping.yaml /
     manifest.json) passes with its tamper selftest;
 16. the basestation-energy-pack domain .eapp (synthetic grid/genset/
     battery/PV hybrid power: backup estimate, genset anti-cycling,
     peak/valley/PV-surplus dispatch, outage alarms) is built and run
     against the fake host with per-tick publish/log assertions;
 17. the water-utility-pack （水务南向接入范例：恒压供水/泵组轮换/漏损率估算/
     水质越限报警） manifest is schema-valid and its fake-host three-tick
     scenario passes (bad quality fails closed); core hand-checks and
     UNCHECKED Modbus profiles run via the catalog verify steps;
 18. the irrigation-pack agricultural irrigation seed manifest is
     schema-valid and its pure-C suite (zones, moisture hysteresis,
     rotation, rain/frost/PV protections, sensor/pump faults) builds
     warning-free and passes plain + ASAN/UBSAN;
 19. the marine-pack vessel hybrid energy .eapp (synthetic genset/shore/
     battery inputs: mode, advisory battery power and load-shed tier,
     voyage fuel/energy/distance accumulators, estimated FPI/SFC) is built
     and run against the fake host with per-tick publish/log assertions;
     fake host, not a classification certificate and not marine hardware;
 20. the mining-oilgas-pack domain .eapp (油气/矿山站场用能与气体报警:
     pumpjack/compressor/vent-fan load aggregation, demand headroom +
     advisory shed, cumulative energy/peak, CH4/H2S alarm levels; alarm
     surface only, no control write) manifest is schema-valid and its
     pure-C suite builds warning-free and passes plain + ASAN/UBSAN.
 21. the datacenter-pack power-distribution .eapp (dual feeds/UPS/PDU
     monitoring, PUE, branch overload/unbalance alarms, configurable UPS
     runtime approximation) is built and run against the fake host with
     per-tick publish/log assertions (bad quality and read failure fail
     closed to status_code=1).

A missing toolchain is a named failure, never a silent skip: this gate
exists because JS/Rust v2 conformance sat red on main (ABI 2.1.0 bump
without updating the tests) while nothing in CI ran them.

Usage: python3 ci/scripts/check_eapp_ci.py [--root .] [--selftest]
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "..", "catalog"))


def _tool(name):
    path = shutil.which(name)
    if not path:
        raise RuntimeError(f"{name} not found (prerequisite missing)")
    return path


def _run(label, cmd, root, cwd=None, env_extra=None):
    env = dict(os.environ, EDGEC_SOURCE_DIR=root)
    if env_extra:
        env.update(env_extra)
    proc = subprocess.run(cmd, cwd=cwd or root, env=env,
                          capture_output=True, text=True, timeout=600)
    tail = (proc.stdout + proc.stderr).strip().splitlines()
    summary = tail[-1] if tail else ""
    if proc.returncode != 0:
        print(f"❌ [EAPP_CI] {label} failed rc={proc.returncode}")
        print(proc.stdout)
        print(proc.stderr, file=sys.stderr)
        return False
    print(f"  ok {label}: {summary}")
    return True


def conformance(root):
    """Replay shared vectors through every language SDK."""
    ok = True
    with tempfile.TemporaryDirectory() as tmp:
        c_exe = os.path.join(tmp, "test_sdk_conformance")
        built = True
        try:
            built = _run("conformance c build", [
                _tool("gcc"), "-Wall", "-Wextra",
                f"-I{root}/sdk/c", f"-I{root}/.local/linux-x86_64/include",
                f"{root}/tests/test_sdk_conformance.c",
                f"{root}/sdk/c/edge_app_sdk.c",
                f"{root}/.local/linux-x86_64/lib/libcjson.a",
                "-lpthread", "-lm", "-o", c_exe], root)
        except RuntimeError as exc:
            print(f"❌ [EAPP_CI] conformance c: {exc}")
            built = False
        ok &= built
        if built:
            ok &= _run("conformance c (v1+v2)", [c_exe], root)
        cpp_exe = os.path.join(tmp, "test_sdk_conformance_cpp")
        built = True
        try:
            built = _run("conformance cpp build", [
                _tool("g++"), "-std=c++17", "-pthread",
                f"-I{root}/sdk/cpp", f"-I{root}/.local/linux-x86_64/include",
                f"{root}/sdk/cpp/test_conformance_v2.cpp",
                f"{root}/.local/linux-x86_64/lib/libcjson.a",
                "-o", cpp_exe], root)
        except RuntimeError as exc:
            print(f"❌ [EAPP_CI] conformance cpp: {exc}")
            built = False
        ok &= built
        if built:
            ok &= _run("conformance cpp (v2)", [cpp_exe], root)
    try:
        ok &= _run("conformance go (v1+v2+events)", [
            _tool("go"), "test", "-count=1", "./..."], root,
            cwd=os.path.join(root, "sdk/go"),
            env_extra={"GOFLAGS": "-mod=mod", "GOPROXY": "off"})
    except RuntimeError as exc:
        print(f"❌ [EAPP_CI] conformance go: {exc}")
        ok = False
    try:
        node = _tool("node")
        for script in ("test_conformance.mjs", "test_conformance_v2.mjs",
                       "test_events.mjs"):
            ok &= _run(f"conformance js {script}", [
                node, os.path.join(root, "sdk/js", script)], root)
    except RuntimeError as exc:
        print(f"❌ [EAPP_CI] conformance js: {exc}")
        ok = False
    for script in ("test_conformance.py", "test_conformance_v2.py",
                   "test_events.py"):
        ok &= _run(f"conformance python {script}", [
            sys.executable, os.path.join(root, "sdk/python", script)], root)
    cargo_cache = os.path.join(tempfile.gettempdir(),
                               "edgec-eapp-cache", "cargo-sdk")
    os.makedirs(cargo_cache, exist_ok=True)
    try:
        ok &= _run("conformance rust (v2)", [
            _tool("cargo"), "test", "--offline",
            "--manifest-path", os.path.join(root, "sdk/rust/Cargo.toml")],
            root, env_extra={"CARGO_TARGET_DIR": cargo_cache})
    except RuntimeError as exc:
        print(f"❌ [EAPP_CI] conformance rust: {exc}")
        ok = False
    return ok


def samples(root):
    """Build+run the six language .eapp samples and northbound samples."""
    import check_catalog
    import eapp_harness

    ok = True
    manifests = [
        f"examples/extension_apps/lang/{lang}/manifest.json"
        for lang in ("c", "cpp", "go", "js", "python", "rust")
    ] + [
        "examples/extension_apps/northbound-mqtt/manifest.json",
        "examples/extension_apps/northbound-698/manifest.json",
        "catalog/seeds/iems-demand-control/manifest.json",
        "catalog/seeds/ess-pv-pack/manifest.json",
        "catalog/seeds/waveform-pq/manifest.json",
        "catalog/seeds/taiqu-pack/manifest.json",
        "catalog/seeds/carbon-metering-pack/manifest.json",
        "catalog/seeds/datacenter-pack/manifest.json",
        "catalog/seeds/microgrid-pack/manifest.json",
        "catalog/seeds/basestation-energy-pack/manifest.json",
        "catalog/seeds/water-utility-pack/manifest.json",
        "catalog/seeds/marine-pack/manifest.json",
    ]
    for manifest in manifests:
        errors = check_catalog.manifest_schema_errors(
            os.path.join(root, manifest))
        if errors:
            print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
            ok = False
        else:
            print(f"  ok manifest {manifest}")
    for name in ("lang-c", "lang-cpp", "lang-go", "lang-js",
                 "lang-python", "lang-rust",
                 "northbound-mqtt", "northbound-698",
                 "iems-demand-control", "ess-pv-pack", "waveform-pq",
                 "taiqu-pack", "carbon-metering-pack",
                 "datacenter-pack", "microgrid-pack",
                 "basestation-energy-pack", "water-utility-pack",
                 "marine-pack"):
        try:
            detail = eapp_harness.run_scenario(root, name)
            print(f"  ok {name}: {detail}")
        except Exception as exc:
            print(f"❌ [EAPP_CI] {name}: {exc}")
            ok = False
    return ok


def ts_quickjs(root):
    """TypeScript script-profile seed: strip -> QuickJS host -> assertions."""
    import check_catalog
    import eapp_harness

    ok = True
    manifest = "examples/extension_apps/lang/ts/manifest.json"
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    ok = _run("ts strip unit tests", [
        sys.executable, os.path.join(root, "tools", "test_ts_eapp_strip.py")],
        root) and ok
    try:
        detail = eapp_harness.run_ts_quickjs(root, manifest)
        print(f"  ok ts-quickjs-run: {detail}")
    except Exception as exc:
        print(f"❌ [EAPP_CI] ts-quickjs-run: {exc}")
        ok = False
    # One-command TypeScript .eapp workflow (init/build/sim/all + signed
    # package tamper rejection).  CI has no prebuilt edgeos-pack, so the test
    # triggers its auto-build into <root>/build-ts-eapp; configure + target
    # build is ~22s, acceptable for this gate.
    ok = _run("ts eapp one-command tests", [
        sys.executable, os.path.join(root, "tools", "test_ts_eapp.py")],
        root) and ok
    return ok


def _build_taiqu(root, tmp):
    exe = os.path.join(tmp, "taiqu-algo")
    pkg = os.path.join(root, "examples/extension_apps/taiqu-algo")
    built = _run("taiqu-algo build", [
        _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
        f"-I{pkg}/include",
        os.path.join(pkg, "src/taiqu_algo.c"),
        os.path.join(pkg, "src/main.c"),
        "-o", exe], root)
    return exe if built else None


def taiqu_algo(root):
    """TAIQU-001: manifest + build + synthetic regression vs baseline."""
    import check_catalog

    ok = True
    manifest = "examples/extension_apps/taiqu-algo/manifest.json"
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    with tempfile.TemporaryDirectory() as tmp:
        exe = _build_taiqu(root, tmp)
        if exe is None:
            return False
        regression = os.path.join(
            root, "examples/extension_apps/taiqu-algo/tools/regression.py")
        ok = _run("taiqu-algo synthetic regression",
                  [sys.executable, regression, "--bin", exe], root) and ok
    return ok


def southbound_xbus(root):
    """Southbound XBus example: manifest, loopback + transport suites (+san),
    product binary selftest/fail-closed checks, mapping."""
    import check_catalog

    ok = True
    pkg = os.path.join(root, "examples/extension_apps/southbound-xbus")
    manifest = os.path.join(
        "examples/extension_apps/southbound-xbus/manifest.json")
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    sources = [
        os.path.join(pkg, "src/xbus_frame.c"),
        os.path.join(pkg, "src/xbus_master.c"),
        os.path.join(pkg, "src/xbus_slave_sim.c"),
        os.path.join(pkg, "src/xbus_scenarios.c"),
        os.path.join(pkg, "tests/test_xbus.c"),
    ]
    transport_sources = [
        os.path.join(pkg, "src/xbus_frame.c"),
        os.path.join(pkg, "src/xbus_master.c"),
        os.path.join(pkg, "src/xbus_slave_sim.c"),
        os.path.join(pkg, "src/xbus_transport.c"),
        os.path.join(pkg, "tests/test_xbus_transport.c"),
    ]
    main_sources = [
        os.path.join(pkg, "src/xbus_frame.c"),
        os.path.join(pkg, "src/xbus_master.c"),
        os.path.join(pkg, "src/xbus_slave_sim.c"),
        os.path.join(pkg, "src/xbus_scenarios.c"),
        os.path.join(pkg, "src/xbus_transport.c"),
        os.path.join(pkg, "src/main.c"),
    ]
    mapping = os.path.join(
        pkg, "tools/check_mapping.py")

    def _expect_fail_closed(label, cmd, unset=(), extra_env=None):
        env = dict(os.environ, EDGEC_SOURCE_DIR=root)
        for key in unset:
            env.pop(key, None)
        if extra_env:
            env.update(extra_env)
        proc = subprocess.run(cmd, cwd=root, env=env, capture_output=True,
                              text=True, timeout=600)
        if proc.returncode == 0:
            print(f"❌ [EAPP_CI] {label}: expected non-zero exit, got 0")
            print(proc.stdout)
            return False
        tail = (proc.stdout + proc.stderr).strip().splitlines()
        summary = tail[-1] if tail else ""
        print(f"  ok {label}: rc={proc.returncode} ({summary})")
        return True

    with tempfile.TemporaryDirectory() as tmp:
        for label, extra in (("xbus build", []),
                             ("xbus asan/ubsan build",
                              ["-fsanitize=address,undefined"])):
            exe = os.path.join(tmp, "test_xbus_san" if extra else "test_xbus")
            built = _run(label, [
                _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                f"-I{pkg}/include"] + extra + sources + ["-o", exe], root)
            if not built:
                ok = False
                continue
            ok = _run(label.replace("build", "run"), [exe], root) and ok
        for label, extra in (
                ("xbus transport build", []),
                ("xbus transport asan/ubsan build",
                 ["-fsanitize=address,undefined"])):
            exe = os.path.join(
                tmp, "test_xbus_transport_san" if extra
                else "test_xbus_transport")
            built = _run(label, [
                _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                f"-I{pkg}/include"] + extra + transport_sources +
                ["-o", exe], root)
            if not built:
                ok = False
                continue
            ok = _run(label.replace("build", "run"), [exe], root) and ok
        main_exe = os.path.join(tmp, "southbound-xbus")
        built = _run("xbus main build", [
            _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
            f"-I{pkg}/include"] + main_sources + ["-o", main_exe], root)
        if not built:
            ok = False
        else:
            ok = _run("xbus main selftest", [main_exe, "--selftest"],
                      root) and ok
            ok = _expect_fail_closed(
                "xbus main no grant", [main_exe],
                unset=("EDGEC_DEVICE_FDS",)) and ok
            ok = _expect_fail_closed(
                "xbus main fake grant 99", [main_exe],
                extra_env={"EDGEC_DEVICE_FDS": "99"}) and ok
            ok = _expect_fail_closed(
                "xbus main unopened grant 9", [main_exe],
                extra_env={"EDGEC_DEVICE_FDS": "9"}) and ok
        ok = _run("xbus check_mapping",
                  [sys.executable, mapping], root) and ok
        ok = _run("xbus check_mapping selftest",
                  [sys.executable, mapping, "--selftest"], root) and ok
    return ok


def ev_station_pack(root):
    """EV charging station seed: manifest + pure-C suite (+san)."""
    import check_catalog

    ok = True
    pkg = os.path.join(root, "catalog/seeds/ev-station-pack")
    manifest = "catalog/seeds/ev-station-pack/manifest.json"
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    sources = [
        os.path.join(pkg, "ev_station.c"),
        os.path.join(pkg, "ev_station_test.c"),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        for label, extra in (("ev-station build", []),
                             ("ev-station asan/ubsan build",
                              ["-fsanitize=address,undefined"])):
            exe = os.path.join(
                tmp, "test_ev_station_san" if extra else "test_ev_station")
            built = _run(label, [
                _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                f"-I{pkg}"] + extra + sources + ["-o", exe], root)
            if not built:
                ok = False
                continue
            ok = _run(label.replace("build", "run"), [exe], root) and ok
    return ok


def coldchain_pack(root):
    """Cold-chain group control seed: manifest + pure-C suite (+san)."""
    import check_catalog

    ok = True
    pkg = os.path.join(root, "catalog/seeds/coldchain-pack")
    manifest = "catalog/seeds/coldchain-pack/manifest.json"
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    sources = [
        os.path.join(pkg, "coldchain.c"),
        os.path.join(pkg, "coldchain_test.c"),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        for label, extra in (("coldchain build", []),
                             ("coldchain asan/ubsan build",
                              ["-fsanitize=address,undefined"])):
            exe = os.path.join(
                tmp, "test_coldchain_san" if extra else "test_coldchain")
            built = _run(label, [
                _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                f"-I{pkg}"] + extra + sources + ["-o", exe], root)
            if not built:
                ok = False
                continue
            ok = _run(label.replace("build", "run"), [exe], root) and ok
    return ok


def building_retrofit_pack(root):
    """Building retrofit seed: BACnet subset + Modbus core, mapping check."""
    import check_catalog

    ok = True
    pkg = os.path.join(root, "catalog/seeds/building-retrofit-pack")
    manifest = "catalog/seeds/building-retrofit-pack/manifest.json"
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    sources = [
        os.path.join(pkg, "building_retrofit.c"),
        os.path.join(pkg, "building_retrofit_test.c"),
    ]
    mapping = os.path.join(pkg, "tools", "check_mapping.py")
    with tempfile.TemporaryDirectory() as tmp:
        for build_label, run_label, extra in (
                ("building-retrofit build", "building-retrofit run", []),
                ("building-retrofit asan/ubsan build",
                 "building-retrofit asan/ubsan run",
                 ["-fsanitize=address,undefined"])):
            exe = os.path.join(
                tmp, "test_building_retrofit_san" if extra
                else "test_building_retrofit")
            built = _run(build_label, [
                _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                f"-I{pkg}"] + extra + sources + ["-o", exe], root)
            if not built:
                ok = False
                continue
            ok = _run(run_label, [exe], root) and ok
        ok = _run("building-retrofit check_mapping",
                  [sys.executable, mapping], root) and ok
        ok = _run("building-retrofit check_mapping selftest",
                  [sys.executable, mapping, "--selftest"], root) and ok
    return ok


def irrigation_pack(root):
    """Irrigation seed: manifest + pure-C suite (+san)."""
    import check_catalog

    ok = True
    pkg = os.path.join(root, "catalog/seeds/irrigation-pack")
    manifest = "catalog/seeds/irrigation-pack/manifest.json"
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    sources = [
        os.path.join(pkg, "irrigation.c"),
        os.path.join(pkg, "irrigation_test.c"),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        for label, extra in (("irrigation build", []),
                             ("irrigation asan/ubsan build",
                              ["-fsanitize=address,undefined"])):
            exe = os.path.join(
                tmp, "test_irrigation_san" if extra else "test_irrigation")
            built = _run(label, [
                _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                f"-I{pkg}"] + extra + sources + ["-o", exe], root)
            if not built:
                ok = False
                continue
            ok = _run(label.replace("build", "run"), [exe], root) and ok
    return ok



def mining_oilgas_pack(root):
    """Mining/oil&gas seed: manifest + pure-C suite (+san)."""
    import check_catalog

    ok = True
    pkg = os.path.join(root, "catalog/seeds/mining-oilgas-pack")
    manifest = "catalog/seeds/mining-oilgas-pack/manifest.json"
    errors = check_catalog.manifest_schema_errors(os.path.join(root, manifest))
    if errors:
        print(f"❌ [EAPP_CI] manifest {manifest}: {'; '.join(errors)}")
        ok = False
    else:
        print(f"  ok manifest {manifest}")
    sources = [
        os.path.join(pkg, "mining_oilgas.c"),
        os.path.join(pkg, "mining_oilgas_test.c"),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        for label, extra in (("mining-oilgas build", []),
                             ("mining-oilgas asan/ubsan build",
                              ["-fsanitize=address,undefined"])):
            exe = os.path.join(
                tmp, "test_mining_oilgas_san" if extra else "test_mining_oilgas")
            built = _run(label, [
                _tool("gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                f"-I{pkg}"] + extra + sources + ["-o", exe], root)
            if not built:
                ok = False
                continue
            ok = _run(label.replace("build", "run"), [exe], root) and ok
    return ok



def selftest(root):
    """Negative controls: broken manifest / frame / scenario must fail."""
    import check_catalog
    import eapp_harness

    with tempfile.TemporaryDirectory() as tmp:
        bad = os.path.join(tmp, "manifest.json")
        with open(bad, "w", encoding="utf-8") as f:
            f.write('{"abi": 2, "id": "x"}')
        assert check_catalog.manifest_schema_errors(bad), \
            "incomplete manifest must be rejected"
    frame = eapp_harness.dlt698_frame(
        0x43, bytes([1, 2, 3, 4, 5, 6]), b"\x05\x01\x01\x20\x00\x02\x00\x00")
    parsed = eapp_harness.dlt698_parse(frame)
    assert parsed["ctrl"] == 0x43
    corrupted = bytearray(frame)
    corrupted[-4] ^= 0xFF
    try:
        eapp_harness.dlt698_parse(bytes(corrupted))
        raise AssertionError("corrupted 698 frame must be rejected")
    except eapp_harness.HarnessError:
        pass
    try:
        eapp_harness.run_scenario(root, "no-such-scenario")
        raise AssertionError("unknown scenario must be rejected")
    except eapp_harness.HarnessError:
        pass
    # TypeScript script profile: a manifest whose entry_sha256 does not match
    # the stripped JS product must be rejected before any build.
    with tempfile.TemporaryDirectory() as tmp:
        source = os.path.join(
            root, "examples", "extension_apps", "lang", "ts", "main.ts")
        with open(source, encoding="utf-8") as handle:
            main_ts = handle.read()
        with open(os.path.join(tmp, "main.ts"), "w", encoding="utf-8") as handle:
            handle.write(main_ts)
        forged = os.path.join(tmp, "manifest.json")
        with open(forged, "w", encoding="utf-8") as handle:
            json.dump({
                "abi": 2, "id": "forged-ts", "version": "1.0.0",
                "language": "ts", "execution_profile": "script",
                "entry": "main.js", "entry_sha256": "0" * 64,
                "limits": {"storage_kb": 16},
            }, handle)
        try:
            eapp_harness.run_ts_quickjs(root, forged)
            raise AssertionError("forged entry_sha256 must be rejected")
        except eapp_harness.HarnessError as exc:
            assert "entry_sha256" in str(exc), exc
    with tempfile.TemporaryDirectory() as tmp:
        exe = _build_taiqu(root, tmp)
        assert exe, "taiqu-algo must build for its regression selftest"
        regression = os.path.join(
            root, "examples/extension_apps/taiqu-algo/tools/regression.py")
        assert _run("taiqu-algo regression selftest",
                    [sys.executable, regression, "--bin", exe, "--selftest"],
                    root), "tampered taiqu baseline must be rejected"
    print("selftest ok: bad manifest, corrupted 698 frame, unknown "
          "scenario, forged TS entry_sha256 and tampered taiqu baseline "
          "are rejected")
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    if args.selftest:
        return 0 if selftest(root) else 1
    ok = True
    for label, check in (("conformance", conformance), ("samples", samples),
                         ("ts-quickjs", ts_quickjs), ("taiqu-algo", taiqu_algo),
                         ("southbound-xbus", southbound_xbus),
                         ("ev-station-pack", ev_station_pack),
                         ("coldchain-pack", coldchain_pack),
                         ("building-retrofit-pack",
                          building_retrofit_pack),
                         ("irrigation-pack", irrigation_pack),
                         ("mining-oilgas-pack", mining_oilgas_pack)):
        try:
            ok = check(root) and ok
        except Exception as exc:
            print(f"❌ [EAPP_CI] {label}: {exc}")
            ok = False
    if not ok:
        print("❌ [EAPP_CI] six-language conformance / .eapp samples failed")
        return 1
    print("✅ [EAPP_CI] 6/6 language conformance green; 6 language .eapp "
          "samples + MQTT/698 northbound + iems-demand-control + "
          "waveform-pq + ess-pv-pack + taiqu-pack + carbon-metering-pack + "
          "datacenter-pack + microgrid-pack + basestation-energy-pack + "
          "water-utility-pack + marine-pack samples built, ran, asserted; "
          "TS main.ts stripped and run on "
          "the QuickJS script host; taiqu-algo synthetic regression in "
          "baseline; southbound-xbus loopback suite + mapping check green; "
          "ev-station-pack OCPP subset + allocation/billing/VPP suite "
          "green; coldchain-pack cold-chain group control suite green; "
          "building-retrofit-pack BACnet subset + Modbus core suite + "
          "mapping check green; irrigation-pack zones/hysteresis/rotation/"
          "protections suite green; mining-oilgas-pack load/gas-alarm "
          "suite green")
    return 0


if __name__ == "__main__":
    sys.exit(main())
