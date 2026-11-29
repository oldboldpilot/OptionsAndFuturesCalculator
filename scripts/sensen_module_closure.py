#!/usr/bin/env python3
"""Check this engine's sensen_slim against the modules backend/src imports.

    python3 scripts/sensen_module_closure.py            # report the closure and every file built
    python3 scripts/sensen_module_closure.py --check    # same checks, exit status for a gate

The module list is no longer in this repository. It is sensen's, as named groups
(backend/sensen/cmake/SensenSlim.cmake), checked by backend/sensen/tools/sensen_slim_closure.py,
so that a second service builds the same slim library from the same list instead of copying
~350 lines of it. This script is the thin call that points that checker at THIS engine's
sources: the roots are the `import sensen.*;` lines under backend/src, and the engine takes
every group.

Run it after every sensen bump. A module a listed one starts importing is a build break that
names the module and never the list ("module 'sensen.x' not found"); this names it first, with
the group it belongs in.

WHY THIS SCRIPT DECIDES THE EXIT STATUS INSTEAD OF PASSING THE CHECKER'S THROUGH.

The engine builds `GROUPS ALL` (backend/CMakeLists.txt, `sensen_add_slim_library`), and this check
mirrors that selection deliberately -- a check that walks a different group set than the build
answers a question nobody asked. But ALL includes groups the engine imports nothing from, and for
those the checker's EXTRA finding ("built by the selected groups, imported by nothing reachable")
is not a defect: it is the arithmetic of asking for every group. The checker is right to report it
and this consumer is the only place that knows it is expected, because `RETAINED` in sensen's
registry would assert it globally and so hide a real dead entry from a consumer that DOES root the
group.

So the exception is declared HERE, per module, with its reason, and the exit status is this
script's. An EXTRA outside the list below still fails. A listed module that has STOPPED being extra
also fails, because an exception that outlives its condition is how a gate goes quiet -- fix it by
deleting the entry.
"""
import os
import re
import subprocess
import sys

# Modules the engine BUILDS (GROUPS ALL) and imports nothing from. Each needs a reason, and each
# must still be reported by the checker -- this list changes the verdict, never the output.
EXPECTED_EXTRA = {
    "semnet.cppm": "SEMNET is built by GROUPS ALL; this engine holds no semantic net and the "
                   "net's adapters deliberately live outside the group",
    "graph_search.cppm": "the net's only sensen dependency, listed in SEMNET with it, so it is "
                         "unreachable here for exactly the same reason",
}

REPO = subprocess.run(
    ["git", "rev-parse", "--show-toplevel"],
    capture_output=True, text=True, check=True,
).stdout.strip()

TOOL = os.path.join(REPO, "backend", "sensen", "tools", "sensen_slim_closure.py")
OUR_SRC = os.path.join(REPO, "backend", "src")


def main() -> int:
    if not os.path.isfile(TOOL):
        print(f"{TOOL} is missing: the backend/sensen submodule is not checked out at a revision "
              "that carries the slim groups.", file=sys.stderr)
        return 2
    checking = "--check" in sys.argv[1:]
    mode = ["--check"] if checking else ["--report"]
    rest = [a for a in sys.argv[1:] if a != "--check"]
    run = subprocess.run(
        [sys.executable, TOOL, *mode, "--consumer-src", OUR_SRC, "--groups", "ALL", *rest],
        capture_output=True, text=True,
    )
    sys.stdout.write(run.stdout)
    sys.stderr.write(run.stderr)
    if not checking:
        return run.returncode
    return verdict(run.stdout + run.stderr, run.returncode)


def verdict(output: str, code: int) -> int:
    """The checker's findings, with this consumer's declared EXTRAs discounted.

    Returns the checker's own status when there is nothing to discount, so a failure this script
    does not understand is never softened into a pass.
    """
    extras = set(re.findall(r"^EXTRA: (\S+) ", output, re.MULTILINE))
    unexpected = sorted(extras - EXPECTED_EXTRA.keys())
    stale = sorted(EXPECTED_EXTRA.keys() - extras)
    other = [ln for ln in output.splitlines()
             if re.match(r"^(MISSING|layering|registry|roots:|FAIL:)", ln) and "FAIL: " not in ln]

    for f in unexpected:
        print(f"EXTRA is NOT expected here: {f}", file=sys.stderr)
    for f in stale:
        print(f"STALE EXCEPTION: {f} is no longer extra -- delete its entry in "
              f"{os.path.basename(__file__)} (reason on record: {EXPECTED_EXTRA[f]})",
              file=sys.stderr)
    for f in sorted(extras & EXPECTED_EXTRA.keys()):
        print(f"expected extra: {f} -- {EXPECTED_EXTRA[f]}")

    if unexpected or stale or other:
        print(f"FAIL: {len(unexpected) + len(stale) + len(other)} problem(s) this consumer does "
              "not expect.", file=sys.stderr)
        return 1
    if code != 0 and not extras:
        return code       # it failed for a reason that is not an EXTRA; keep its status
    print("PASS: the closure is exact apart from the declared, reasoned EXTRAs above.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
