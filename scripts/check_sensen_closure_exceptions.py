#!/usr/bin/env python3
"""Positive controls for the closure gate's verdict (scripts/sensen_module_closure.py).

    python3 scripts/check_sensen_closure_exceptions.py

WHY THIS EXISTS. That gate discounts two EXTRA findings the engine expects, because it builds
`GROUPS ALL` and imports nothing from SEMNET. A discount is how a gate goes quiet: the failure it
was built to catch still prints, and the exit status stops saying so. So every arm below feeds the
verdict function the EXACT text the checker prints, and asserts the status -- the live case passes,
and five different real problems still fail.\n\nThe gate grew a SECOND arm on 2026-11-29, for sensen's BUILD_SERVER_ONLY module list -- the closure the\nslim walk never looked at, and the one that actually failed a production deploy. Its arms are below\nthe slim ones, and the third of them is the counterpart of the stale-exception arm: a check that stops\nrunning must fail, because a configure that skipped it looks exactly like one that passed.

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

# ---------------------------------------------------------------------------
# The SECOND closure: SENSEN_SERVER_ONLY_MODULE_FILES, judged by server_only_verdict().
# ---------------------------------------------------------------------------
# CMake's own receipt that the check executed. The gate requires it, because a configure that
# skipped the check prints no error either, and reading that silence as a pass is what let
# deployment b5654bc1 reach Railway.
RECEIPT = ("-- sensen_check_module_closure(SENSEN_SERVER_ONLY_MODULE_FILES) verified in 384 ms "
           "(total: 384 ms)\n-- Configuring done (6.8s)\n")

# Verbatim from the build log of deployment b5654bc1 (2026-11-28). A control that paraphrases the
# text it is meant to recognise tests the paraphrase.
OPEN = """CMake Error at sensen/cmake/CheckModuleClosure.cmake:1135 (message):
  BUILD_SERVER_ONLY's module list (SENSEN_SERVER_ONLY_MODULE_FILES) is not
  transitively closed under import sensen.*:

    - server file sensen_serve.cpp imports 'sensen.agent.model_admission', which is NOT in SENSEN_SERVER_ONLY_MODULE_FILES

  Add the missing module(s) to SENSEN_SERVER_ONLY_MODULE_FILES in
  src/CMakeLists.txt, in dependency order (see the comments already there).
-- Configuring incomplete, errors occurred!
"""

SERVER_ARMS = (
    ("the live case: the check ran and the list is closed", RECEIPT, 0, 0),
    ("the closure is OPEN -- the exact text that failed the deploy", OPEN, 1, 1),
    ("the check NEVER RAN, so a clean configure proves nothing",
     "-- Configuring done (0.0s)\n-- Configuring done (6.8s)\n", 0, 1),
    ("the configure failed for a reason that is not the closure",
     RECEIPT + "CMake Error: could not find a compiler\n", 1, 1),
)


def main() -> int:
    if not GATE.is_file():
        print(f"{GATE} is missing.", file=sys.stderr)
        return 2
    spec = importlib.util.spec_from_file_location("sensen_module_closure", GATE)
    gate = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gate)

    failures = 0
    for label, arms, fn in (("slim", ARMS, gate.verdict),
                            ("server-only", SERVER_ARMS, gate.server_only_verdict)):
        for name, text, code, want in arms:
            got = fn(text, code)
            ok = got == want
            failures += not ok
            print(f"{'PASS' if ok else 'FAIL'}  [{label}] exit={got} (want {want})  {name}",
                  file=sys.stderr)

    # The declared set must not be empty, or every arm above would pass vacuously.
    if not gate.EXPECTED_EXTRA:
        print("FAIL: EXPECTED_EXTRA is empty, so the discount under test does not exist.",
              file=sys.stderr)
        failures += 1
    for mod, reason in gate.EXPECTED_EXTRA.items():
        if len(reason) < 20:
            print(f"FAIL: {mod} is discounted without a reason worth reading.", file=sys.stderr)
            failures += 1

    print(f"{len(ARMS) + len(SERVER_ARMS)} arms across both closures, "
          f"{len(gate.EXPECTED_EXTRA)} declared exception(s), {failures} failure(s)",
          file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
