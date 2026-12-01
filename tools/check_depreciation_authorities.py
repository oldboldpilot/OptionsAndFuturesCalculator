#!/usr/bin/env python3
"""check_depreciation_authorities.py -- the depreciation manifest's figures must still say
what their cited documents say.

A tax figure is not corrected, it is SUPERSEDED, and the superseded value stays true of its own
document forever. Rev. Proc. 2024-40 section 4.25 published the 2025 IRC 179 ceiling as
$1,250,000; the One Big Beautiful Bill Act then overrode it to $2,500,000 for that same tax year,
four months in. Both statements are still accurate about their own text. So
`section179_us_federal/manifest.json` stores each figure as a LIST of dated citations, exactly one
of which is live, and this script is the control on that arrangement.

TWO MODES, because they answer different questions and only one of them can run in CI.

  (default, offline, no network)  Is the manifest internally sound?
      - every citation names an authority that exists in the `authorities` map
      - every `superseded_by` names an authority that exists
      - every figure on a verified row resolves to EXACTLY ONE live citation
      - a verified row carries every figure the plugin reads
      - every bonus branch has a real YYYY-MM-DD date, the dates are distinct, and an
        unverified branch explains itself with a `derivation`
      - every authority carries a URL, because a figure whose source cannot be re-read is
        not sourced, it is remembered
      - the feature list is a subset of what the port knows

  (--online)  Does each live figure still appear in the document it cites?
      Fetches every authority once, converts it to text, and requires the figure's value --
      formatted the way a revenue procedure prints it, e.g. `$2,560,000` -- to appear, along
      with each fragment of the recorded `quote`. This is the check that catches a transcription
      slip and a figure that has quietly moved, and it is the reason the manifest records a quote
      at all. It needs the network, so it is never the default and never a ctest.

  (--discover)  Has the IRS published something newer?
      Probes the `irs-drop` numbering for a later revenue procedure in the same series as the
      ones already cited and reports any that mention passenger automobiles or section 179. A
      hit is NOT a failure -- it is a prompt to source the new year and add a supersession.

Exit status is 1 when any check in the modes that ran failed, 0 otherwise. `--json` prints a
machine-readable summary for a CI job that wants more than an exit code.

@author Olumuyiwa Oluwasanmi
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import pathlib
import re
import shutil
import subprocess
import sys
import urllib.error
import urllib.request

REPO = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_MANIFEST = (
    REPO / "backend" / "src" / "depreciation_plugins" / "section179_us_federal" / "manifest.json"
)

# The figures the plugin reads for every verified year. Kept here as the gate's own copy on
# purpose: if the plugin starts reading a sixth figure and nobody adds it here, the check that
# a row is COMPLETE would otherwise widen silently to whatever the manifest happened to carry.
REQUIRED_FIGURES = (
    "section_179_limit",
    "phase_out_threshold",
    "section_179_suv_cap",
    "luxury_first_year_with_bonus",
    "luxury_first_year_without_bonus",
)

# What `depreciation_rule_port` can parse. A manifest naming anything else is refused at load
# time, so naming it here too turns a run-time refusal into a gate failure before the deploy.
KNOWN_FEATURES = frozenset(
    {
        "section_179",
        "bonus_depreciation",
        "luxury_auto_cap",
        "gvwr_exemption",
        "suv_section_179_cap",
    }
)

# A generic client name. The cited documents are public IRS and US Code pages; nothing about who
# is asking belongs in the request.
USER_AGENT = "check-depreciation-authorities/1 (+tax table provenance gate)"


class Findings:
    """Failures are fatal, notes are not. Both are printed; only failures set the exit status."""

    def __init__(self) -> None:
        self.failures: list[str] = []
        self.notes: list[str] = []

    def fail(self, what: str) -> None:
        self.failures.append(what)

    def note(self, what: str) -> None:
        self.notes.append(what)

    @property
    def ok(self) -> bool:
        return not self.failures


def live_citations(citations: list[dict]) -> list[dict]:
    """Supersession is EXPLICIT: a citation carrying a non-empty `superseded_by` is out of the
    running. Resolution never compares dates, because a revenue procedure's own publication date
    is not reliably printed in it and an ordering rule on a field we cannot always fill would
    fail quietly. This mirrors `resolveFigure` in the plugin exactly; the two agreeing is what
    makes this gate meaningful."""
    return [c for c in citations if not str(c.get("superseded_by") or "").strip()]


def check_structure(manifest: dict, f: Findings) -> None:
    authorities = manifest.get("authorities") or {}
    if not isinstance(authorities, dict) or not authorities:
        f.fail("manifest has no `authorities` map")
        return

    for key, auth in authorities.items():
        if not str(auth.get("url") or "").strip():
            f.fail(f"authority `{key}` carries no url: a figure whose source cannot be re-read "
                   f"is remembered, not sourced")
        if not str(auth.get("name") or "").strip():
            f.fail(f"authority `{key}` carries no name")

    features = manifest.get("features") or []
    unknown = sorted(set(features) - KNOWN_FEATURES)
    if unknown:
        f.fail(f"manifest declares features the port cannot parse: {', '.join(unknown)}")

    years = manifest.get("years") or []
    if not years:
        f.fail("manifest declares no years")

    seen_years: set[int] = set()
    for row in years:
        year = row.get("year")
        if not isinstance(year, int):
            f.fail(f"a year row has a non-integer `year`: {year!r}")
            continue
        if year in seen_years:
            f.fail(f"tax year {year} appears twice; the later row would silently win")
        seen_years.add(year)

        if not row.get("verified"):
            # An inert row must say what it is waiting for: the plugin puts that text in the
            # refusal, so an absent reason makes the refusal useless at the exact moment someone
            # is trying to find out why their year does not work.
            reason = str(row.get("unverified_reason") or "").strip()
            if not reason:
                f.fail(
                    f"{year}: row is unverified and does not say why. The plugin surfaces "
                    f"`unverified_reason` in its refusal, so without one the caller is told only "
                    f"that the row is not verified."
                )
            else:
                f.note(f"{year}: row is UNVERIFIED and inert -- {reason}")
            continue

        figures = row.get("figures") or {}
        for name in REQUIRED_FIGURES:
            citations = figures.get(name)
            if not isinstance(citations, list) or not citations:
                f.fail(f"{year}: verified row is missing figure `{name}`")
                continue
            for c in citations:
                auth = str(c.get("authority") or "")
                if auth not in authorities:
                    f.fail(f"{year}/{name}: citation names unknown authority `{auth}`")
                sup = str(c.get("superseded_by") or "").strip()
                if sup and sup not in authorities:
                    f.fail(f"{year}/{name}: `superseded_by` names unknown authority `{sup}`")
                enacted = str(c.get("enacted_by") or "").strip()
                if enacted and enacted not in authorities:
                    f.fail(f"{year}/{name}: `enacted_by` names unknown authority `{enacted}`")
                if not isinstance(c.get("value"), (int, float)):
                    f.fail(f"{year}/{name}: citation has no numeric `value`")
            live = live_citations(citations)
            if len(live) != 1:
                f.fail(
                    f"{year}/{name}: {len(live)} live citations, exactly one required. "
                    f"Zero means a supersession was recorded without its replacement; more than "
                    f"one means two authorities disagree and nothing says which governs. The "
                    f"plugin refuses the whole year either way."
                )
            for c in citations:
                if str(c.get("superseded_by") or "").strip():
                    f.note(
                        f"{year}/{name}: {c.get('value')} from `{c.get('authority')}` superseded "
                        f"by `{c.get('superseded_by')}`"
                    )

        extra = sorted(set(figures) - set(REQUIRED_FIGURES))
        if extra:
            f.note(f"{year}: manifest carries figures the plugin does not read: {', '.join(extra)}")

        branches = row.get("bonus_schedule") or []
        if not branches:
            f.fail(f"{year}: verified row has no `bonus_schedule`")
        dates: set[str] = set()
        for b in branches:
            raw = str(b.get("acquired_on_or_after") or "")
            try:
                dt.date.fromisoformat(raw)
            except ValueError:
                f.fail(f"{year}: bonus branch date `{raw}` is not a YYYY-MM-DD calendar date")
                continue
            if raw in dates:
                f.fail(f"{year}: two bonus branches start on {raw}; selection would be arbitrary")
            dates.add(raw)
            if not isinstance(b.get("percent"), (int, float)):
                f.fail(f"{year}: bonus branch {raw} has no numeric `percent`")
            if str(b.get("authority") or "") not in authorities:
                f.fail(f"{year}: bonus branch {raw} names unknown authority "
                       f"`{b.get('authority')}`")
            if not b.get("verified"):
                if not str(b.get("derivation") or "").strip():
                    f.fail(
                        f"{year}: bonus branch {raw} is unverified and does not say why. An "
                        f"unverified branch refuses at run time, so the refusal has nothing to "
                        f"tell the caller to go and source."
                    )
                else:
                    f.note(
                        f"{year}: bonus branch {raw} at {b.get('percent')}% is UNVERIFIED and "
                        f"refuses at run time -- {b.get('derivation')}"
                    )


def fetch(url: str, cache: pathlib.Path) -> tuple[bytes | None, str]:
    """Fetched documents are untrusted input and are only ever read as text."""
    cache.mkdir(parents=True, exist_ok=True)
    name = re.sub(r"[^A-Za-z0-9._-]", "_", url.split("/")[-1] or "doc")
    target = cache / name
    if target.exists() and target.stat().st_size > 0:
        return target.read_bytes(), f"cached {target.name}"
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:  # noqa: S310 - fixed https sources
            data = resp.read()
    except (urllib.error.URLError, urllib.error.HTTPError, TimeoutError) as exc:
        return None, f"fetch failed: {exc}"
    target.write_bytes(data)
    return data, f"fetched {len(data)} bytes"


def to_text(url: str, data: bytes, cache: pathlib.Path) -> str:
    if url.lower().endswith(".pdf") or data[:5] == b"%PDF-":
        if not shutil.which("pdftotext"):
            return ""
        pdf = cache / (re.sub(r"[^A-Za-z0-9._-]", "_", url.split("/")[-1]) or "doc.pdf")
        pdf.write_bytes(data)
        out = subprocess.run(  # noqa: S603 - fixed argv, no shell
            ["pdftotext", "-layout", str(pdf), "-"],
            capture_output=True,
            check=False,
        )
        return out.stdout.decode("utf-8", "replace")
    text = data.decode("utf-8", "replace")
    text = re.sub(r"<(script|style)[^>]*>.*?</\1>", " ", text, flags=re.S | re.I)
    return re.sub(r"<[^>]+>", " ", text)


def normalise(text: str) -> str:
    """Whitespace in a PDF carries layout, not meaning; non-breaking spaces and the several
    dashes and quote marks a legal document uses carry neither."""
    text = text.replace(" ", " ").replace("’", "'").replace("‘", "'")
    text = text.replace("“", '"').replace("”", '"')
    text = text.replace("—", "-").replace("–", "-").replace("−", "-")
    import html as _html

    text = _html.unescape(text)
    return re.sub(r"\s+", " ", text)


def check_online(manifest: dict, cache: pathlib.Path, f: Findings) -> None:
    authorities = manifest.get("authorities") or {}
    texts: dict[str, str] = {}
    for key, auth in authorities.items():
        url = str(auth.get("url") or "")
        if not url:
            continue
        data, how = fetch(url, cache)
        if data is None:
            f.fail(f"authority `{key}`: {how} ({url})")
            continue
        text = normalise(to_text(url, data, cache))
        if not text.strip():
            f.fail(f"authority `{key}`: fetched but produced no text (is pdftotext installed?)")
            continue
        texts[key] = text
        f.note(f"authority `{key}`: {how}, {len(text)} chars of text")

    for row in manifest.get("years") or []:
        year = row.get("year")
        # UNVERIFIED ROWS ARE CHECKED TOO. A figure recorded for a year that is not served yet
        # is the one most likely to be promoted later by someone who assumes it was checked when
        # it was written down. Checking it now is what makes that assumption safe.
        inert = "" if row.get("verified") else " (inert row)"
        for name, citations in (row.get("figures") or {}).items():
            if not isinstance(citations, list):
                continue
            for c in live_citations(citations):
                key = str(c.get("authority") or "")
                text = texts.get(key)
                if text is None:
                    continue
                value = c.get("value")
                if not isinstance(value, (int, float)):
                    continue
                # A revenue procedure prints a grouped figure; the US Code prints the same
                # number the same way. Both spellings are accepted, and a bare digit run is
                # NOT, because `2560000` appearing somewhere would prove nothing.
                grouped = f"{int(value):,}"
                if grouped not in text:
                    f.fail(
                        f"{year}/{name}: {grouped} does NOT appear in `{key}`. Either the figure "
                        f"was transcribed wrongly or the document has changed; re-read it and "
                        f"record a supersession rather than editing the value in place."
                    )
                else:
                    f.note(f"{year}/{name}: {grouped} found in `{key}`{inert}")
                check_quote(f, f"{year}/{name}", c, text, key)

        for b in row.get("bonus_schedule") or []:
            if not b.get("verified"):
                continue
            key = str(b.get("authority") or "")
            text = texts.get(key)
            if text is None:
                continue
            percent = b.get("percent")
            if isinstance(percent, (int, float)):
                spellings = (f"{int(percent)} percent", f"{int(percent)}%")
                if not any(s in text for s in spellings):
                    f.fail(
                        f"{year}/bonus@{b.get('acquired_on_or_after')}: neither "
                        f"'{spellings[0]}' nor '{spellings[1]}' appears in `{key}`"
                    )
                else:
                    f.note(f"{year}/bonus@{b.get('acquired_on_or_after')}: "
                           f"{int(percent)}% found in `{key}`")
            check_quote(f, f"{year}/bonus@{b.get('acquired_on_or_after')}", b, text, key)


def check_quote(f: Findings, where: str, citation: dict, text: str, key: str) -> None:
    """The recorded quote is what makes a figure checkable by a human as well as this script.
    A quote is stored with `...` where a table's heading was elided and `/` between a table's
    rows, so each fragment is matched on its own -- requiring the whole span verbatim would fail
    on the elision rather than on a defect."""
    quote = str(citation.get("quote") or "").strip()
    if not quote:
        return
    fragments = [normalise(p).strip() for p in re.split(r"\.\.\.|/", quote)]
    for frag in fragments:
        if len(frag) < 12:
            continue
        if frag not in text:
            f.fail(f"{where}: quoted fragment not found in `{key}`: \"{frag[:90]}\"")


def check_discover(manifest: dict, cache: pathlib.Path, f: Findings) -> None:
    """Probe for a revenue procedure newer than the newest one cited. The IRS numbers these
    `rp-YY-NN`, so the series can be walked -- but only forward from what we already cite, and
    only far enough to notice, because this is a prompt and not an inventory."""
    cited = set()
    for auth in (manifest.get("authorities") or {}).values():
        m = re.search(r"/rp-(\d\d)-(\d+)\.pdf", str(auth.get("url") or ""))
        if m:
            cited.add((int(m.group(1)), int(m.group(2))))
    if not cited:
        f.note("no revenue procedure URLs to walk forward from")
        return
    newest_year = max(y for y, _ in cited)
    for yy in (newest_year, newest_year + 1):
        hits = 0
        for nn in range(1, 61):
            if (yy, nn) in cited:
                continue
            url = f"https://www.irs.gov/pub/irs-drop/rp-{yy:02d}-{nn}.pdf"
            data, _ = fetch(url, cache / "discover")
            if data is None:
                continue
            text = normalise(to_text(url, data, cache / "discover"))
            lowered = text.lower()
            if "passenger automobile" in lowered or "179(b)" in lowered:
                hits += 1
                f.note(
                    f"POSSIBLY NEWER: rp-{yy:02d}-{nn} mentions depreciation limits -- {url} . "
                    f"If it supersedes a cited figure, add the new citation and mark the old one "
                    f"`superseded_by`; do not edit a value in place."
                )
        f.note(f"walked the rp-{yy:02d} series: {hits} candidate(s)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--manifest", type=pathlib.Path, default=DEFAULT_MANIFEST)
    ap.add_argument("--online", action="store_true",
                    help="fetch each cited document and verify every live figure appears in it")
    ap.add_argument("--discover", action="store_true",
                    help="probe the IRS revenue procedure series for something newer")
    ap.add_argument("--cache-dir", type=pathlib.Path, default=None)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    if not args.manifest.exists():
        print(f"FAIL: no manifest at {args.manifest}", file=sys.stderr)
        return 1
    try:
        manifest = json.loads(args.manifest.read_text())
    except json.JSONDecodeError as exc:
        print(f"FAIL: {args.manifest} is not valid JSON: {exc}", file=sys.stderr)
        return 1

    cache = args.cache_dir or (pathlib.Path.home() / ".cache" / "ofc-depreciation-authorities")
    f = Findings()
    check_structure(manifest, f)
    if args.online:
        check_online(manifest, cache, f)
    if args.discover:
        check_discover(manifest, cache, f)

    if args.json:
        print(json.dumps({"ok": f.ok, "failures": f.failures, "notes": f.notes}, indent=2))
    else:
        for n in f.notes:
            print(f"note: {n}")
        for x in f.failures:
            print(f"FAIL: {x}")
        modes = ["structure"] + (["online"] if args.online else []) + (
            ["discover"] if args.discover else []
        )
        print(f"\n{args.manifest.name}: {len(f.failures)} failure(s) "
              f"[{', '.join(modes)}]")
    return 0 if f.ok else 1


if __name__ == "__main__":
    sys.exit(main())
