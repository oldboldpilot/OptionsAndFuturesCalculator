# Options & Futures Profit Calculator

@author Olumuyiwa Oluwasanmi

This is the short version: what every session needs on every turn. The full engineering record (each measurement, each
defect's history and the reasoning behind every rule) is `docs/ENGINEERING_NOTES.md`, byte-identical to the former 497 KB
CLAUDE.md. Code comments, migrations and docs that cite "CLAUDE.md" for a section mean that section there, under the same
heading. Find one with grep -n '^## ' docs/ENGINEERING_NOTES.md and read it by line range; never read the file whole.

## Architecture

- Frontend: a static Next.js export served by a Cloudflare Workers static-assets deployment (`frontend/wrangler.toml`) at
  optionsandfuturescalculator.com and www. Not Cloudflare Pages: `wrangler pages deploy` succeeds and changes nothing users see.
- Backend: Railway project fearless-amazement, service options-calculator-backend: the C++23 engine behind Envoy on :8080,
  public at api.optionsandfuturescalculator.com as gRPC-Web and JSON. Native gRPC works only through the TCP proxy
  tokaido.proxy.rlwy.net:34513, because Railway's HTTP edge strips HTTP/2 trailers.
- Railway PostgreSQL holds users, profiles, saved_strategies, state_assumptions and inference_jobs; self-hosted GoTrue runs
  against the same database (so `auth.users` is local).
- One port, three services: calculator.OptionsCalculator (`backend/proto/calculator.proto`), sensen.finance.Finance
  (`backend/proto/finance.proto`) and calculator.assistant.StrategyAssistant (`backend/proto/assistant.proto`). The mortgage
  assistant moved to nest-egg-loan (Railway service mfv-assistant) in 2026-10; nothing here serves it.
- The strategy assistant is a small encoder served in-process by sensen on CPU. With INFERENCE_QUEUE=sgee a busy replica spills
  to the sgee-queue-1/2/3 Raft cluster; PostgreSQL stays the system of record.

## Rules that decide correctness

- Money is a decimal STRING where sensen computes in BigDecimal (38 places) and a double where it computes in double. Never pin
  the digit count of a money string.
- Entitlement gates (`check_strategy_entitlement`, `check_assistant_entitlement`) live in the engine, never the proxy.
  PRO_GATE_MODE is enforce by decision. FINANCE_REQUIRE_KEY is engine-wide: read its section before changing it.
- Saved scenarios: row-level security through the NOLOGIN role ofc_app, entered with SET LOCAL ROLE per transaction; the
  subject comes only from a verified token subject.
- Ads: Google ad code ships only from `frontend/src/app/guides/[strategy]/layout.tsx`, and `frontend/src/config/ad-routes.ts`
  is an allowlist. A calculator screen is not publisher content.
- Measure, don't recall. A moved score is first a hypothesis about the harness: quote the holdout's sha256 and the harness.
- Evaluate a model on sensen, never llama.cpp, and assert exactly one engine holds :50051 (SO_REUSEPORT splits requests).

## Build and test

- Configure with the real compiler path, `-DCMAKE_CXX_COMPILER=/usr/local/bin/clang++` (clang 23, libc++), and keep ccache
  as the launcher; the ccache shim path breaks the std module lookup.
- Build the tests with ninja -C backend/build build_tests, then run ctest --test-dir backend/build. Plain `ninja` does not build the test binaries.
  Run one ctest per build directory and redirect its output to a file.
- Set `CCACHE_DISABLE=1` whenever a module interface changed and the binary will be measured, mutated or deployed: ccache does
  not hash imported module interfaces.
- Never initialise sensen's submodules recursively here; it opens a flag gate and breaks the shared std.pcm.
- After moving the sensen pin, run `scripts/sensen_module_closure.py --check`. A failure names a real module the slim
  groups do not build, so read it before spending a 5905-step build. But a PASS settles only the import graph: the walk
  follows `import` edges and a plain CALL is not one. Measured 2026-11-28 at pin 085fdd07e5 -- the walk was clean and
  `calculator_engine` then failed to link with 24 undefined `sensen::metal::*` references, because llama_model defines
  metalSequence unguarded and the linker pulls that object out of the archive through the call. Link before believing a
  pin. At this pin the walk reports two EXTRA modules, graph_search and semnet: `GROUPS ALL` selects the SEMNET group
  and nothing in this backend imports it, which is a property of ALL and not an omission. Those two are now DECLARED in
  `scripts/sensen_module_closure.py` with that reason, so the gate exits 0 on them while still failing on any other
  EXTRA, on either of them CEASING to be extra, and on everything else the checker reports;
  `scripts/check_sensen_closure_exceptions.py` is the control for that narrowness, in CI's policy job. sensen master was
  red on the check for 259 commits. THAT WALK IS ONLY ONE OF TWO CLOSURES, and until 2026-11-29 this gate checked the
  other one not at all: sensen's BUILD_SERVER_ONLY module list is hand-maintained and enforced by CMake on every
  configure, not by the slim walk, so a bump could leave it open while this script printed PASS -- which is how a
  production deploy died 2391 ms into configure on 2026-11-28 naming a module sensen_serve imports and the list omits.
  The gate now runs that real check too, by reconfiguring an already configured pin-check build directory rather than
  reimplementing the rule, because two implementations of one invariant can disagree. Measured 2026-11-29: 8.4 s for
  the reconfigure, 384 ms of it the check. It REFUSES when that directory is not configured instead of skipping, and
  it requires CMake's own "verified in N ms" line, because a configure that never ran the check prints no error either.
  BUMPED to 5a6f836140 on 2026-11-29, 981 commits on from 9a44ba5532, and the gate paid for itself
  on the first run: the tip was RED. sensen a1e8b95a77 (2026-11-28) moved the MCTS and
  metaheuristic Prolog predicates to discovered DI plugins, which introduced
  logic_foreign/logic_foreign_callback_port as the static seam they load through and gave it three
  importers, and listed it in no slim group. sensen's own full build stays green because it compiles
  every translation unit; every slim consumer taking LOGIC breaks, the mortgage assistant included
  (GROUPS ENCODER LOGIC SEMNET). Fixed upstream in sensen 5a6f836140 by listing the port beside its
  sibling. THE RULE THAT GENERALISES: a DI plugin refactor must register its new port in the group
  list as part of the same change, because the boundary moves a dependency from compile time to run
  time, where a reader no longer sees it and the linker still does. Verified at this pin -- both gate
  arms exit 0, 263 files, and calculator_engine links with zero undefined references under
  CCACHE_DISABLE=1. Note also that sensen master advanced 25 commits DURING that verification and
  the first push was rejected: re-measure after the rebase rather than carrying a green forward from
  the base you started on.
  BUMPED AGAIN to a0a837778d on 2026-12-05, 4761 commits on from 5a6f836140, and the gate was RED a
  second consecutive time -- 25 problems, in THREE shapes rather than one, which is the part worth
  carrying. (1) Six std-only leaves in no group: decode_gpu_sync, decode_site_profile,
  decode_telemetry, step_guard, cold_expert_slots and adapter_load_report. None imports a single
  sensen module, so none constrains its own placement; the group is decided entirely by who imports
  THEM, and their importers are the metal bodies FOUNDATION already lists. adapter_load_report could
  go nowhere else, its importers spanning FOUNDATION and LLM. (2) THREE FILES WERE NEW BODIES OF
  MODULES ALREADY LISTED -- metal_batch.cpp of sensen.metal_backend, metal_decode_telemetry.cpp of
  sensen.metal_decode, metal_moe_cold.cpp of sensen.metal_moe. Nothing was missing from the module
  list and all three interfaces were correct: a module can grow a translation unit without any
  import changing, so the import walk has nothing to report while the build quietly loses a
  definition, and it surfaces at LINK naming a symbol. That is a THIRD blind spot in the same gate,
  beside the known one that a plain CALL is not an import edge. (3) sensen.rational needed a group
  AND a layering edge: its imports (bigint, float256, scalar_math, float_types) are the set
  linear_algebra records, so MATH is where they put it, but its importer sensen.logic_numeric is in
  LOGIC, which did not DEPEND on MATH. LOGIC does now; nothing in MATH imports LOGIC, so no cycle.
  Fixed upstream in sensen a0a837778d, which IS the pin: master moved three times in 45 minutes
  during this bump (15 commits, then 13), so verifying master's tip and then pinning it is a race
  that invalidates itself before it finishes. Pin your OWN pushed fix commit instead -- it can never
  change and is an ancestor of master either way, which is why the previous pin was its fix commit
  too. Verified at that pin: both gate arms exit 0 with 266 -> 282
  files, scripts/check_sensen_closure_exceptions.py passes 10 arms with 0 failures, sensen's own
  tools/sensen_slim_closure.py reports the groups match the source tree, calculator_engine links
  with zero undefined references under CCACHE_DISABLE=1, and ctest is 215 tests, 0 failed. The 15 and 13 commits
  touched only src/solver_bench and src/sat_plugins/maxsat, neither of which the registry names
  (measured: 0 occurrences in the registry, in the engine's test build and in its ctest output), and
  the gate and link were still re-run rather than argued about from the diff, because the claim being
  certified names a SHA and a pin is state rather than a change.
- Optional shared compile cache, BMI-aware where ccache is not: configure with -DSENSEN_COMPILE_CACHE=ON. Measured
  73 s to 5 s for sensen_slim in a fresh build directory, byte-identical output. Off unless asked; the deploy image
  does not use it, so it changes nothing that ships.
- Load config/.env with `scripts/run_with_env.py`, never by sourcing it (the shell strips the JSON quotes).
- Frontend: `cd frontend && npm run build` (which runs `frontend/scripts/check-export.mjs`) and `npm test`.
- Docs: run `python3 tools/check_docs_claims.py` before committing a changed Markdown file; MISSING must be 0.

## Deploy

- Frontend: `cd frontend && npm run build && npx wrangler deploy`.
- Backend: `scripts/railway_deploy.sh`, which refuses a linked service other than the engine. Confirm the cutover from the
  deployment the script prints: its own log shows one "model is LOADED" line per replica and no ERROR lines, timestamped
  after the upload. A green healthcheck, or the log of the service rather than of the deployment, proves nothing.
- Deploy from a dedicated clean checkout, never from a lane worktree.

## Policy

- Code policy: `config/cpp_details.txt` (C++23 modules, import std, RAII, no C code, sanitizers with positive controls).
- Commits: author and committer Olumuyiwa Oluwasanmi <muyiwamc2@gmail.com>, no trailers of any kind, no AI or model names.
- Never print credentials, values from config/.env, or git remote URLs.

## Index of docs/ENGINEERING_NOTES.md

- System Architecture
- gRPC Surface
- Why the OPTIONS side computes in double and the MORTGAGE side does not
- A double published as a 38-place decimal, and a 30-year loan served as 361 months
- Strategy assistant
- Mortgage assistant
- Security posture: what is enforced, and what is only claimed
- Batch rent-vs-buy, and the ceiling that was never the engine
- Rent vs buy, and the zero that was not a silence
- Closing costs (ComputeClosingCosts)
- Saved scenarios, and the row-level security under them
- State assumptions, and why RLS is the WRONG tool here
- Pro tier and quota
- SGEE queue cluster (sgee-queue-1/2/3)
- The split fleet was tried and REVERTED — the weights are on the engine
- LLQ weight store: serving a model from its compressed image
- Memory, and what the Railway bill is actually buying
- P&L matrix price bounds, and the grid that must NOT be shared
- Option chain cache
- Advertising and the publisher-content policy
- Money is formatted in ONE place, and type="number" cannot group
- Theme tokens and the workspace layout
- Features & Capabilities
- Deployment Details
- import std; and the one std.pcm
- sensen builds without CUDA, and the slim list is hand-maintained
- The toolchain is clang 23, and what moving to it found
- The Railway host has AVX-512; the BASELINE deliberately does not
- Build Commands
- The assistants are doing EXTRACTION while served by an architecture that GENERATES
- The compile cache earns its place; the DI port split does not, here
- Brotli CVE-2026-111497: three surfaces, and only one of them apt can fix
- §179 and bonus depreciation: a discovered DI plugin, and why a figure is a LIST of authorities
