#!/usr/bin/env python3
"""The depreciation authority gate's own gate.

`check_depreciation_authorities.py` is the control on the manifest's supersession arrangement.
This is the control on the control: a gate that cannot fail is indistinguishable from a gate that
always passes, and the arrangement it guards -- "exactly one live citation per figure" -- is
precisely the kind of invariant a refactor can relax without anyone noticing, because relaxing it
makes every existing manifest pass.

So each case below MUTATES a copy of the real manifest to break one invariant and requires the
gate to FAIL, and the unmutated copy is required to PASS. Structure-only: nothing here touches
the network, so this runs as a ctest.

@author Olumuyiwa Oluwasanmi
"""

from __future__ import annotations

import copy
import json
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
GATE = HERE / "check_depreciation_authorities.py"
MANIFEST = (
    HERE.parent
    / "backend"
    / "src"
    / "depreciation_plugins"
    / "section179_us_federal"
    / "manifest.json"
)


def run_gate(manifest: dict, tmp: pathlib.Path) -> tuple[int, str]:
    path = tmp / "manifest.json"
    path.write_text(json.dumps(manifest, indent=2))
    out = subprocess.run(  # noqa: S603 - fixed argv, no shell
        [sys.executable, "-B", str(GATE), "--manifest", str(path)],
        capture_output=True,
        text=True,
        check=False,
    )
    return out.returncode, out.stdout + out.stderr


def year(manifest: dict, y: int) -> dict:
    for row in manifest["years"]:
        if row["year"] == y:
            return row
    raise AssertionError(f"no {y} row in the manifest")


def unsupersede_stale(m: dict) -> None:
    """Drop the `superseded_by` from the 2025 Rev. Proc. 2024-40 ceiling. Both citations then
    claim to be live and nothing says which governs -- the exact shape of a half-done update."""
    for c in year(m, 2025)["figures"]["section_179_limit"]:
        c.pop("superseded_by", None)


def supersede_everything(m: dict) -> None:
    """Mark the live citation superseded too. Zero live citations is a supersession recorded
    without its replacement, which must not resolve to the stale value."""
    for c in year(m, 2025)["figures"]["section_179_limit"]:
        c["superseded_by"] = "obbba-70306"


def unknown_authority(m: dict) -> None:
    year(m, 2026)["figures"]["section_179_limit"][0]["authority"] = "rp-does-not-exist"


def unknown_supersession_target(m: dict) -> None:
    year(m, 2025)["figures"]["section_179_limit"][0]["superseded_by"] = "no-such-act"


def missing_figure(m: dict) -> None:
    del year(m, 2026)["figures"]["section_179_suv_cap"]


def silent_unverified_branch(m: dict) -> None:
    """An unverified branch refuses at run time. Without a `derivation` the refusal has nothing
    to tell the caller to go and source, so the gate requires one."""
    for b in year(m, 2026)["bonus_schedule"]:
        if not b.get("verified"):
            b.pop("derivation", None)


def duplicate_branch_date(m: dict) -> None:
    row = year(m, 2025)
    row["bonus_schedule"][1]["acquired_on_or_after"] = row["bonus_schedule"][0][
        "acquired_on_or_after"
    ]


def impossible_branch_date(m: dict) -> None:
    year(m, 2025)["bonus_schedule"][0]["acquired_on_or_after"] = "2025-02-30"


def authority_without_url(m: dict) -> None:
    m["authorities"]["rp-2026-15"].pop("url", None)


def unknown_feature(m: dict) -> None:
    m["features"].append("carbon_credit")


def duplicate_year(m: dict) -> None:
    m["years"].append(copy.deepcopy(year(m, 2026)))


def silent_unverified_row(m: dict) -> None:
    """An inert row whose refusal says only "not verified" tells the caller nothing to act on,
    at the exact moment they are trying to find out why their tax year does not work."""
    year(m, 2027).pop("unverified_reason", None)


def non_numeric_value(m: dict) -> None:
    year(m, 2026)["figures"]["phase_out_threshold"][0]["value"] = "4,090,000"


CASES = (
    ("two live citations for one figure", unsupersede_stale, "exactly one required"),
    ("every citation superseded, none live", supersede_everything, "exactly one required"),
    ("citation names an authority that does not exist", unknown_authority, "unknown authority"),
    ("superseded_by names an authority that does not exist", unknown_supersession_target,
     "unknown authority"),
    ("a verified row missing a figure the plugin reads", missing_figure, "missing figure"),
    ("an unverified branch that does not say why", silent_unverified_branch, "does not say why"),
    ("two bonus branches starting the same day", duplicate_branch_date, "selection would be arbitrary"),
    ("a bonus branch date that is not a real day", impossible_branch_date, "calendar date"),
    ("an authority with no url", authority_without_url, "carries no url"),
    ("a feature the port cannot parse", unknown_feature, "cannot parse"),
    ("the same tax year twice", duplicate_year, "appears twice"),
    ("a figure value that is not a number", non_numeric_value, "no numeric `value`"),
    ("an inert row that does not say what it awaits", silent_unverified_row, "does not say why"),
)


def main() -> int:
    if not MANIFEST.exists():
        print(f"FAIL: no manifest at {MANIFEST}")
        return 1
    real = json.loads(MANIFEST.read_text())
    failures = 0

    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)

        # THE POSITIVE CONTROL FIRST. If the real manifest does not pass, every
        # mutation below would "fail correctly" for the wrong reason.
        rc, out = run_gate(real, tmp)
        if rc == 0:
            print("PASS: the real manifest passes the gate")
        else:
            print(f"FAIL: the real manifest does NOT pass the gate\n{out}")
            failures += 1

        for name, mutate, expect in CASES:
            m = copy.deepcopy(real)
            mutate(m)
            rc, out = run_gate(m, tmp)
            if rc == 0:
                print(f"FAIL: the gate ACCEPTED a manifest with {name}")
                failures += 1
            elif expect not in out:
                print(
                    f"FAIL: the gate rejected {name} but not for the stated reason; "
                    f"expected text {expect!r} in:\n{out}"
                )
                failures += 1
            else:
                print(f"PASS: the gate refuses {name}, naming the reason")

    print(f"\n{failures} failure(s)")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
