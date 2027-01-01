#!/usr/bin/env python3
"""Unit tests for tools/ts_eapp_strip.py.

Positive cases must strip deterministically and the stripped JavaScript must
execute under Node with the expected output (proving no TypeScript syntax
remains).  Negative cases cover every explicitly rejected construct; each must
fail with a file:line diagnostic and a non-zero exit code.

Node is a required prerequisite (the same prerequisite ci/scripts/check_eapp_ci.py
already enforces for the JS conformance vectors): if it is absent this test
fails by name instead of skipping.
"""

import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import ts_eapp_strip  # noqa: E402


def _require_node():
    node = shutil.which("node")
    if not node:
        raise RuntimeError("node not found (prerequisite missing for TS strip tests)")
    return node


def _run_js(node, js, tmp):
    path = os.path.join(tmp, "case.js")
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(js)
    proc = subprocess.run([node, path], capture_output=True, text=True, timeout=20)
    if proc.returncode != 0:
        raise AssertionError(
            f"stripped JS failed under node rc={proc.returncode}:\n"
            f"--- js ---\n{js}\n--- stderr ---\n{proc.stderr}"
        )
    return proc.stdout.strip()


POSITIVE = [
    (
        "annotations_interface_type_alias_import_type_generics",
        """
import type { External } from "./external";

interface Reading {
  readonly value: number;
  label?: string;
}

type Pair<T> = { first: T; second: T };

function scale<T extends number>(input: Pair<T>, factor?: number): number {
  const value: number = input.first as number;
  return value! * (factor ?? 2);
}

class Counter<T> {
  private readonly count: number = 0;
  public increment(step?: number): number {
    this.count += step ?? 1;
    return this.count;
  }
  protected raw(): number {
    return this.count;
  }
  public total(): number {
    return this.raw() as number;
  }
}

const result: number = scale<number>({ first: 4, second: 5 }, 3);
const counter: Counter<number> = new Counter<number>();
counter.increment(2);
counter.increment();
console.log(result * 10 + counter.total());
""",
        "123",
    ),
    (
        "non_null_optional_destructuring_arrows_ternary",
        """
type Config = { readonly base: number; readonly step?: number };
interface Meter { readonly reading: number; }
const cfg: Config = { base: 10, step: 5 };
const pick = <T>(items: T[], index: number): T => items[index]!;
const compute = (input: number, extra?: number): number => {
  const { base, step }: Config = cfg;
  return input + base + (extra ?? step!);
};
const value: number = compute(pick<number>([1, 2, 4], 2) as number, 2);
console.log(value >= 0 ? value : -value);
""",
        "16",
    ),
    (
        "class_members_getters_spread_object_method",
        """
class Accumulator {
  private total: number = 0;
  public add(value: number): this {
    this.total += value!;
    return this;
  }
  public get value(): number {
    return this.total;
  }
}
const helpers = {
  twice(n: number): number { return n * 2; },
  label: "acc",
};
const acc = new Accumulator();
acc.add(helpers.twice(3) as number).add(1);
const { label }: { label: string } = helpers;
console.log(`${label}:${acc.value}`);
""",
        "acc:7",
    ),
    (
        "optional_class_field_and_definite_assignment",
        """
interface Point { x: number; y?: number; }
class Holder {
  value!: number;
  note?: string;
  set(v: number): void { this.value = v; }
}
const h = new Holder();
h.set(9);
const p: Point = { x: h.value, y: undefined };
console.log(p.x!);
""",
        "9",
    ),
]


NEGATIVE = [
    ("enum", "enum Color { Red, Green }\n", 1),
    ("const_enum", "const enum Color { Red }\n", 1),
    ("namespace_values", "namespace Foo {\n  export const x: number = 1;\n}\n", 1),
    ("namespace_dotted", "namespace A.B {\n  export const x: number = 1;\n}\n", 1),
    ("module_declaration", 'module Foo {\n  export const x: number = 1;\n}\n', 1),
    (
        "parameter_property",
        "class A {\n  constructor(private x: number) {}\n}\n",
        2,
    ),
    (
        "parameter_property_readonly",
        "class A {\n  constructor(readonly x: number) {}\n}\n",
        2,
    ),
    ("decorator_class", "@sealed\nclass A {}\n", 1),
    (
        "decorator_method",
        "class A {\n  @measure\n  run(): void {}\n}\n",
        2,
    ),
    (
        "declare_module",
        'declare module "x" {\n  export const y: number;\n}\n',
        1,
    ),
    ("declare_const", "declare const x: number;\n", 1),
    ("bare_import", 'import { x } from "./m";\nconst y: number = 1;\n', 1),
    ("side_effect_import", 'import "./polyfill";\n', 1),
    ("dynamic_import", 'const m = import("os");\n', 1),
    ("bare_export", "export const x: number = 1;\n", 1),
    ("export_type", "export type X = number;\n", 1),
    ("implements", "class A implements B {}\n", 1),
    ("abstract_class", "abstract class A {}\n", 1),
    ("satisfies", "const x = 1 satisfies number;\n", 1),
    ("function_overload", "function f(x: number): void;\nfunction f(x: number): void {}\n", 1),
    ("index_signature", "class A {\n  [key: string]: any;\n}\n", 2),
    ("this_parameter", "function f(this: Window, x: number): void {}\n", 1),
]


def test_positives(tmp):
    node = _require_node()
    for name, source, want in POSITIVE:
        first = ts_eapp_strip.strip_types(source)
        second = ts_eapp_strip.strip_types(source)
        assert first == second, f"{name}: non-deterministic output"
        for banned in ("interface ", "type ", " as ", "import type"):
            if banned in ("import type", "interface ", "type "):
                assert banned not in first, f"{name}: residual {banned!r} in output"
        got = _run_js(node, first, tmp)
        assert got == want, f"{name}: got {got!r}, want {want!r}\n{first}"
        print(f"  ok positive {name}")


def test_negatives(tmp):
    script = os.path.join(HERE, "ts_eapp_strip.py")
    for name, source, want_line in NEGATIVE:
        try:
            ts_eapp_strip.strip_types(source)
        except ts_eapp_strip.StripError as exc:
            assert exc.line == want_line, (
                f"{name}: error line {exc.line} != {want_line} ({exc.message})"
            )
        else:
            raise AssertionError(f"{name}: expected StripError, stripped cleanly")
        path = os.path.join(tmp, f"negative_{name}.ts")
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(source)
        proc = subprocess.run(
            [sys.executable, script, path],
            capture_output=True,
            text=True,
            timeout=20,
        )
        assert proc.returncode != 0, f"{name}: CLI exited 0"
        needle = f"{path}:{want_line}: error:"
        assert needle in proc.stderr, (
            f"{name}: stderr missing {needle!r}: {proc.stderr!r}"
        )
        print(f"  ok negative {name} -> {proc.stderr.strip().splitlines()[0]}")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        test_positives(tmp)
        test_negatives(tmp)
    print(f"✅ test_ts_eapp_strip: {len(POSITIVE)} positive + "
          f"{len(NEGATIVE)} negative cases passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # named failure, never a skip
        print(f"❌ test_ts_eapp_strip: {exc}", file=sys.stderr)
        sys.exit(1)
