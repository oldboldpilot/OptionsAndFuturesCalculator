#!/usr/bin/env python3
"""Positive controls for the closure gate's verdict (scripts/sensen_module_closure.py).

    python3 scripts/check_sensen_closure_exceptions.py

WHY THIS EXISTS. That gate discounts two EXTRA findings the engine expects, because it builds
`GROUPS ALL` and imports nothing from SEMNET. A discount is how a gate goes quiet: the failure it
was built to catch still prints, and the exit status stops saying so. So every arm below feeds the
verdict function the EXACT text the checker prints, and asserts the status -- the live case passes,
and five different real problems still fail.

The third arm is the one that matters most over time: an exception whose condition has GONE must
fail, or a module that someone wired into the engine for real would stay discounted forever.

It needs no submodule, no toolchain and no build -- it imports the gate and calls it -- so it runs
in CI's policy job, where the backend suite deliberately does not.

@author Olumuyiwa Oluwasanmi
"""
import importlib.util
import pathlib
import subprocess
import sys

REPO = pathlib.Path(subprocess.run(["git", "rev-parse", "--show-toplevel"],
                                   capture_output=True, text=True, check=True).stdout.strip())
GATE = REPO / "scripts" / "sensen_module_closure.py"

_EXTRA = ("EXTRA: {} is built by the selected groups but nothing reachable from the roots "
          "imports it\n")
BOTH = _EXTRA.format("graph_search.cppm") + _EXTRA.format("semnet.cppm")

ARMS = (
    ("the live case: both declared EXTRAs and nothing else", BOTH, 1, 0),
    ("a NEW extra appears", BOTH + _EXTRA.format("amp.cppm"), 1, 1),
    ("a declared extra STOPS being extra, so the exception is stale",
     _EXTRA.format("semnet.cppm"), 1, 1),
    ("a MISSING module, with the declared EXTRAs still present",
     BOTH + "MISSING: numeric_lexer.cppm (module sensen.numeric_lexer) is reachable from the "
            "roots but not built: it is in no group\n", 1, 1),
    ("a layering violation",
     BOTH + "layering: sensen.text_encoder (group ENCODER) imports sensen.gemm from group "
            "RUNTIME\n", 1, 1),
    ("the checker failed for a reason that is not an EXTRA at all",
     "registry: numeric_lexer.cppm is listed in two groups\n", 1, 1),
)


def main() -> int:
    if not GATE.is_file():
        print(f"{GATE} is missing.", file=sys.stderr)
        return 2
    spec = importlib.util.spec_from_file_location("sensen_module_closure", GATE)
    gate = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gate)

    failures = 0
    for name, text, code, want in ARMS:
        got = gate.verdict(text, code)
        ok = got == want
        failures += not ok
        print(f"{'PASS' if ok else 'FAIL'}  exit={got} (want {want})  {name}", file=sys.stderr)

    # The declared set must not be empty, or every arm above would pass vacuously.
    if not gate.EXPECTED_EXTRA:
        print("FAIL: EXPECTED_EXTRA is empty, so the discount under test does not exist.",
              file=sys.stderr)
        failures += 1
    for mod, reason in gate.EXPECTED_EXTRA.items():
        if len(reason) < 20:
            print(f"FAIL: {mod} is discounted without a reason worth reading.", file=sys.stderr)
            failures += 1

    print(f"{len(ARMS)} arms, {len(gate.EXPECTED_EXTRA)} declared exception(s), "
          f"{failures} failure(s)", file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
