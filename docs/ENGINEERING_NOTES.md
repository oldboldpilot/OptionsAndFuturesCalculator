# Options & Futures Profit Calculator - Master Architecture Guide

@author Olumuyiwa Oluwasanmi

This document outlines the system architecture, build commands, and deployment infrastructure for the Options & Futures Profit Calculator.

## System Architecture

```
[ Client Browser ]
      │
      ├──> Cloudflare Workers static assets (Frontend Web UI: Static Next.js Export)
      │      • Domain: https://optionsandfuturescalculator.com
      │      • WWW Alias: https://www.optionsandfuturescalculator.com
      │      • Verification URL: https://optionsandfuturescalculator.muyiwamc2.workers.dev
      │      • NOT Cloudflare Pages -- the Pages project still exists and still
      │        deploys, but NOTHING points at it. See Deployment Details.
      │
      ├──> Railway Container Ingress (gRPC-Web / HTTP Engine Proxy)
      │      • Public Custom Domain: https://api.optionsandfuturescalculator.com
      │      • Railway Service: options-calculator-backend
      │      • Engine: Native C++23 Options & Futures Engine + Envoy Proxy (Port 8080)
      │
      └──> Railway PostgreSQL Database
             • Internal Host: postgres.railway.internal:5432
             • Public TCP Proxy: monorail.proxy.rlwy.net:11453
             • Database: railway (Tables: users, profiles, saved_strategies)
```

## gRPC Surface

The engine serves **three** services on one port (`:50051` native, and through
Envoy's catch-all route as gRPC-Web). They are separate contracts, not separate
deployments. The route is a catch-all prefix precisely so a new service on this
port needs no proxy change — but each one must still be added to Envoy's
`grpc_json_transcoder` services list, which resolves methods by name.

| Service | Proto | Purpose |
| --- | --- | --- |
| `calculator.OptionsCalculator` | `backend/proto/calculator.proto` | This application's own API — strategies, legs, payoff curves, market data |
| `sensen.finance.Finance` | `backend/proto/finance.proto` | The general-purpose sensen financial library, exposed for reuse by other applications |
| `calculator.assistant.StrategyAssistant` | `backend/proto/assistant.proto` | Natural-language strategy parsing, served IN-PROCESS by a 692,175-parameter custom ENCODER (backend/models/strategy-encoder.gguf, 2.8 MB, gitignored, named by `STRATEGY_ENCODER_PATH`) through `sensen.encoder_assistant`. NOT a fine-tuned Qwen3-0.6B: that generation was superseded, and the 639 MB GGUFs in `backend/models/` are its weights |

> **MOVED 2026-10: the former fourth service, `mortgage.assistant.MortgageAssistant`, is no
> longer served by this engine.** It runs as the separate `mfv-assistant` Railway service built
> from the `nest-egg-loan` repository (formerly `mortgage-nest-egg`; its local checkout directory
> keeps the old name) at `services/mortgage-assistant`, which also holds the
> canonical `mortgage_assistant.proto`; `mortgagefvcalculator.com` has called it there since the
> client flip on 2026-10-08. Its sources, tests, Envoy transcoder entry, descriptor entry,
> Dockerfile fetch and `MORTGAGE_*` environment reads were deleted from this repository in one
> change. `ParseOperation` on `api.optionsandfuturescalculator.com` is answered by no service: gRPC-Web
> and native gRPC get UNIMPLEMENTED (12); JSON gets HTTP 200 with an empty body and `grpc-status: 2`
> ("Missing :te header") in the headers; it is never a 404 and never a crash (measured on the image
> built from the deleting tree; the table is under "Service: `mortgage.assistant.MortgageAssistant` --
> REMOVED" in `docs/api/GRPC_SURFACE.md`).
> **That also retires the client's old rollback.** At `nest-egg-loan` `3850847`, its
> assistant-backend selector falls back to this engine when `ASSISTANT_API_URL` /
> `ASSISTANT_SERVICE_TOKEN` are unset or one is unusable, and its docs name "unset the URL" as the
> rollback; from this deploy on that target is refused as above, so unsetting them degrades the
> assistant instead of restoring it (a fix is under way in that repository). Rolling back means
> redeploying `mfv-assistant`, or redeploying this engine's previous image (record its deployment id first).
> **Every other passage of this file that describes the mortgage assistant records what ran HERE
> before the move. It is history, and the file paths it names (`mortgage_assistant_service.cpp`,
> `mortgage_verification.cppm`, `mortgage_derivation.cppm`, `mortgage_grammar.cppm`,
> `proto/mortgage_assistant.proto`, `scripts/score_visitor_regression.py` and the rest of that set)
> no longer exist in this tree.** `git show --diff-filter=D --name-only 7d2a5a7` (the deleting commit, as
> committed on `lane/ofc-delete-mortgage`) lists every one, and its parent still holds them.

`sensen.finance.Finance` covers roughly fifty functions across sensen's
`financial.cppm`, `options.cppm` and `portfolio.cppm`: time value of money,
mortgage amortization (with tax deductions), HELOC, rental ROI, NPV/IRR/XIRR,
depreciation, bonds, T-bills, futures pricing and margin simulation, hedging,
commodity spreads, option pricing (trees, Black-Scholes with full Greeks, Monte
Carlo) and portfolio statistics/optimization.

**Numeric types are not uniform, and the difference is deliberate.** A field is
`string` where sensen computes in `BigDecimal` (an exact fixed-point decimal)
and `double` where sensen genuinely computes in `double`.

**THE MONEY SCALE IS 38 DECIMAL PLACES AND THE STORAGE WORD IS 256 BITS, as of
the sensen bump to `20c20a44` on 2026-09-23.** It was `__int128` at eighteen
places, and this file said so in four places. `BigDecimal::to_string()` emits
exactly `SCALE` digits, so **every money string on the wire grew from 18 decimal
places to 38** — a format change on the public Finance API, not merely an
internal one.

**It is a CORRECTION, not decoration, and that is the part worth keeping.**
Measured against the closed form at 80 digits on the canonical payment
(495,000 @ 0.5625%/mo × 360):

| | agrees with the closed form to |
| --- | --- |
| old, 18 places — `-3210.560578012665289866` | **13** decimal places |
| new, 38 places — `-3210.56057801266526493048779502036505463691` | **36** decimal places |

The figure this file quoted everywhere was **wrong past the 13th decimal
place**: its last five digits were rounding noise from the 128-bit
intermediate. Every recorded `-3210.560578012665289866` in this repository is
therefore stale, and is kept only inside dated session logs, which are history.

**Neither website changes what a user sees.** `mortgage-nest-egg` parses money
with `Number.parseFloat`, which truncates to float64 and then renders two
decimal places; optionsandfuturescalculator's own calculator is `double`-based
and never touches a `BigDecimal` string at all. The extra digits are consumed
by the parser, not displayed.

**IT IS DEPLOYED AND VERIFIED LIVE, as of deployment `9e842180` on 2026-09-23.**
The paragraph above described a change that was built, tested and pushed but
NOT shipped for most of a day. Against the production ingress:

```
POST /sensen.finance.Finance/ComputePayment {"rate":"0.005625","periods":360,"present_value":"495000"}
-> {"value":"-3210.56057801266526493048779502036505463691"}     38 places
```

Cutover was confirmed the way this file requires — **4 `model is LOADED` lines**
(2 replicas x 2 assistants), 2 `SIMD: runtime tier avx512` lines, **0 `[WARN]`
and 0 `[ERROR]`**, all timestamped after the upload — not by a green
healthcheck, which passes before a throw.

**THE ONE THING THAT BROKE WAS A CONSUMER TEST PINNING THE SCALE, and
`docs/FINANCE_API.md` had told callers not to.** That document says in as many
words: *"Parse these as decimal strings of UNSPECIFIED length … and do not pin
the count."* `mortgage-nest-egg`'s `closing-costs-contract.test.ts` asserted
`/^-?\d+\.\d{18}$/` against every money field, so the deploy turned it red —
a test failing because the engine became MORE accurate, which is the wrong
direction to fail in.

It was caught by a **pre-deploy baseline**, not by reading: the same suite was
run against production's old engine first (20/20), so the single post-deploy
failure was attributable rather than ambiguous. Run the consumer's contract
suite before shipping a wire change; a bare pass afterwards cannot tell you
whether it ever passed.

The replacement asserts the property instead of the literal, and is **stronger
than what it replaced**: money is a STRING (never a JSON number, the reason the
rule exists), precision may grow but never silently shrink, and **every money
field shares ONE scale** — which the per-field literal could not see at all. It
is mutation-checked in both directions and confirmed the live engine emits a
uniform 38 places across all 17 money fields.

**THE CONTRACT HAS FOUR COPIES ACROSS TWO REPOSITORIES, and three of them still
said 18.** `backend/proto/finance.proto` is authoritative;
`clients/mortgagefv/proto/finance.proto` is a byte-copy handed to the consumer;
`mortgage-nest-egg` vendors its own copy of both. The authoritative file and
both vendored copies still described money as *"BigDecimal's own
18-decimal-place string"* six days after the engine began emitting 38 — so they
agreed with each other and all disagreed with the deployed engine. This is the
`ALLOWED_OPERATIONS` lesson again: a copy in another repository has no
mechanism here that could keep it honest.

`scripts/check_vendored_protos.sh` now gates it, wired into the `policy` job of
`.github/workflows/ci.yml`. **It asserts BYTE-IDENTITY against
`backend/proto/`, deliberately rather than recording a checksum.** The consuming
repository already gates its copy with a recorded sha256, and that manifest went
stale for a month — it named `62baf6ec` for a file that had become `68199ac9`,
so `sha256sum -c` reported the CORRECT contract as corrupt and the natural
repair was to restore the stale one. A recorded value must be regenerated by
hand and the hand forgets; identity against the source of truth is DERIVED, so
there is nothing to forget. Same reasoning as `pending_enqueues_in_log()`
replacing a cached counter. It carries a positive control — comparing zero files
is a FAILURE, not a pass — and all three arms are mutation-checked.

**The backend suite is NOT run in CI** (a C++23-modules + sensen + gRPC build
does not fit a hosted runner), so this gate is the only automatic guard on the
contract. Do not skip it.

**What DID move is every recorded digest.** `PmiPolicyTest`'s five byte-identity
constants all changed, because it folds `to_string()` — and a digest that must
change on a formatting change cannot, by itself, say whether the arithmetic
changed. They were re-recorded only after `smoke_client … finance` re-verified
the answers against INDEPENDENT identities at rc=0 (schedule closure, the
closed-form annuity, bond price/yield inversion, NPV(IRR)=0, recast and
refinance linearity), and after that test's own directional section passed
unchanged. **Do not re-record a digest because the test went red; re-record it
because something that does not depend on the digest says the answer is right.** Money is a decimal string because rounding it to `double` compounds
over a 360-period amortization, and because this service is reachable from
browsers where JavaScript's `number` *is* a float64 — a `double` money field is
lossy on the client before anyone writes a line of code.

Gate: `backend/src/smoke_client.cpp` (`check_finance`) verifies the answers
against independent identities — put-call parity, price/yield inversion,
schedule closure, and the closed-form annuity formula — not against figures the
engine produced earlier.

**RAILWAY'S EDGE STRIPS HTTP/2 TRAILERS. That is the whole mechanism, and this
section said something materially different until 2026-08-29.**

It read: *"Native gRPC does not survive the Railway ingress … no corresponding
request appears in `railway logs` — only gRPC-Web reaches the container."* The
second half is FALSE, and being false is what kept it unfixed: it sent every
reader hunting a routing fault that does not exist.

Measured against the live domain with `curl --http2`:

```
HTTP/2 200
content-type: application/grpc
x-envoy-upstream-service-time: 0        <- Envoy PROXIED it; upstream ANSWERED
body: -1798.651575458257198999          <- the correct closed-form payment
grpc-status: <ABSENT>                   <- the only thing missing
```

The request reaches Envoy, reaches the engine, and the engine returns the RIGHT
ANSWER. `server: railway-hikari` then drops the HTTP/2 trailers, and native gRPC
carries `grpc-status` **only** in trailers — so the client sees a DATA frame
with END_STREAM and no status and reports `Stream removed`. Nothing is
mis-routed and nothing is down.

The same request as **gRPC-Web succeeds through the same edge**, because
gRPC-Web frames its trailers INTO THE BODY where no proxy can strip them.
Verified — the response ends `0x80 00000f grpc-status:0`. That is what gRPC-Web
is FOR, and it is why the browser path never had this problem.

**NATIVE gRPC NOW WORKS AGAINST PRODUCTION.** `GRPC_NATIVE_PORT=50443` is set,
Envoy binds a second listener with TLS (ALPN `h2`), and a Railway TCP proxy
fronts it:

```
tokaido.proxy.rlwy.net:34513  ->  container :50443
```

Verified end to end, and the trailer is the proof:

```
HTTP/2 200
content-type: application/grpc
grpc-status: 0                      <- SURVIVES; the HTTP edge strips this
body: -1798.651575458257198999
```

**ALL FOUR SERVICES WERE ON IT, not just Finance (the mortgage row below predates its move out of this engine).** There is one engine and one
Envoy, and the native listener routes `domains: ["*"]` / `prefix: "/"` to the
single `backend_grpc_service` cluster -- so enabling the endpoint once covered
optionsandfuturescalculator.com's own API as well as mortgagefvcalculator.com's.
Verified over the TCP proxy on 2026-08-29:

| service | native gRPC | evidence |
| --- | --- | --- |
| `sensen.finance.Finance` | ✅ | `ComputePayment` -> `-1798.651575458257198999` |
| `calculator.OptionsCalculator` | ✅ | `GetRiskFreeRate` 0.038625; `CalculateStrategy` maxProfit 10875, breakEven 587.25 |
| `mortgage.assistant.MortgageAssistant` | ✅ | reached; `PERMISSION_DENIED` from the Pro gate |
| `calculator.assistant.StrategyAssistant` | ✅ | reached; `PERMISSION_DENIED` from the Pro gate |

**Those two refusals are the point, not a gap.** A new PUBLIC port is exactly
where an entitlement gate would be bypassed if the gate lived in the proxy.
It does not -- `check_assistant_entitlement` and `check_strategy_entitlement`
run in the ENGINE, so they hold identically on gRPC-Web, on the JSON
transcoder and on this transport. Measured in both directions: a one-leg
`CalculateStrategy` is served anonymously and a two-leg one is refused
`PERMISSION_DENIED`, over the native endpoint.

The full `smoke_client … finance` suite passes against production over it,
which this file previously recorded as impossible. Run it as:

```
GRPC_DEFAULT_SSL_ROOTS_FILE_PATH=<tls.crt> \
GRPC_SSL_TARGET_NAME_OVERRIDE=grpc-native.optionsandfuturescalculator.com \
SMOKE_TLS=1 smoke_client tokaido.proxy.rlwy.net:34513 SPY finance
```

The certificate is SELF-SIGNED, deliberately: a Railway TCP proxy hostname is
not ours to obtain a public CA certificate for. It is a real TLS boundary --
`GRPC_ALLOW_PLAINTEXT` exists and is NOT used, because this port is reachable
from the public internet and authenticates with a long-lived API key header.

**A note on the Railway GraphQL API, because a wrong belief here cost time.**
This file said an `Unauthorized` from a write operation means the stored
credential is read-scoped. That was asserted again on 2026-08-29 and was WRONG:
the account token has full permissions, and `Not Authorized` came from sending
an EMPTY bearer. `~/.railway/config.json` stores it at **`user.accessToken`** --
`user.token` exists and is `null`, and there is no top-level `accessToken`, so
a fallback chain that tries those first silently yields "". Confirm auth with
`query{ me { email } }` before concluding anything about scope. The TCP proxy
was then created in one call with `tcpProxyCreate`.

**The dead TCP proxy was DELETED on 2026-09-19.** It was
`sakura.proxy.rlwy.net:56253 -> container :50052`. Nothing bound 50052 in the
engine container, but 50052 is SGEE's CONSENSUS port, so anything that later
bound it there would have been publicly reachable with no authentication.
Removed with `tcpProxyDelete`. The engine's only TCP proxy is now `tokaido`
(native gRPC, :50443), and the finance smoke suite passes over it.

**You cannot confirm a deletion by probing the old address.** The `*.proxy.rlwy.net`
edge hosts are shared: they accept a TCP connect on ANY port and then close it.
Measured after the delete, 56253 behaves exactly like 56254, 41777 and 12345,
none of which were ever ours. It behaved the same way BEFORE the delete, too.
The `tcpProxies` query is the evidence. A successful connect is not.

Three ways to reach production through the HTTP edge, and one that cannot work
there by construction:

| path | works | why |
| --- | --- | --- |
| gRPC-Web | ✅ | trailers in the body |
| JSON transcoder (`POST /<pkg>.<Svc>/<Method>`) | ✅ | no trailers involved; `auto_mapping` covers every RPC |
| Railway TCP proxy | ✅ | raw TCP, no HTTP edge in the path |
| native gRPC via the custom domain | ❌ | edge strips the trailer the protocol requires |
| native gRPC via the TCP proxy | ✅ | **now live** — `tokaido.proxy.rlwy.net:34513`, TLS, trailers intact |

`smoke_client` now PRINTS this when pointed at the public domain, rather than
failing with `Stream removed` and leaving the reader to re-derive it. The
lesson generalises past this repo: **`x-envoy-upstream-service-time` in a
response proves the request reached the proxy and the upstream answered.** Its
presence alongside a transport-level error means the failure is in the RESPONSE
path, not the request path — which is the opposite of where the original
diagnosis looked.

## Why the OPTIONS side computes in `double` and the MORTGAGE side does not

Asked directly on 2026-09-23: *"why is OFC not using BigDecimal, it is more
accurate?"* The short answer is that `BigDecimal` cannot price an option, and
the longer answer is that the two problems are different SHAPES, not different
products.

**sensen's numeric ladder, measured rather than recalled:**

| kind | types | exact? |
| --- | --- | --- |
| integer | `std::int64_t` → `Int256` → `bigint` (arbitrary) | yes |
| fixed-point money | `BigDecimal` = `Int256` scaled by 1e38 | yes, for `+ − × ÷` and INTEGER powers |
| floating point | `fp32_t`, `fp64_t`, **`fp128_t`** (`__float128`, ~34 significant digits) | no |
| arbitrary-precision float | **`BigFloat`** — significand is a `BigInt`, precision set by a `PrecisionContext` | no, but correctly ROUNDED, and the precision is yours to pick |
| IEEE binary256 | **`sensen::f256::IeeeFloat<binary256>`** (237-bit significand, ~71 decimal digits) | no |

**THE PARAGRAPH THAT WAS HERE SAID THE FLOAT LADDER TOPS OUT AT `fp128_t` AND
THAT THERE IS NO 256-BIT FLOAT. That was true when it was written and is now
wrong in both halves**, as of the sensen bump to `26f94ff2` on 2026-09-25:
`bigfloat.cppm`, `float256.cppm`, `pade.cppm`, `scalar_math.cppm` and
`special/foundation.cppm` landed the multiprecision epic. `grep` for `fp256_t`
still returns nothing, which is why the old claim survived — the type is spelled
`IeeeFloat<binary256>`, not `fp256_t`.

It matters because the old paragraph was the stated REASON for a design
decision, and a stale note recording why something is impossible is worse than
no note: it is the one a reader trusts instead of measuring. What is still true
is the narrower statement — **the 256 bits of `BigDecimal` are an INTEGER
width** — and `fp128_t` is still what `autograd.cppm` and `linear_algebra.cppm`
use, and is still not used by `options.cppm`.

**`BigDecimal` has no `exp`, no `ln`, no `sqrt` and no normal CDF** — still true
of `BigDecimal`, and **no longer true of the library**. `BigFloat` carries
`exp`, `log`, `sin`, `cos`, `atan`, `sqrt`, `cbrt`, `hypot`, `fma` and `pow`,
and `sensen::special` adds `erf`, `erfc`, `erfinv`, `lgamma` and `beta` on top
of it — so the normal CDF an option price needs now exists at any precision you
ask for. Read the rest of this section as an argument about INPUT PRECISION,
which is what it always rested on, and not about a missing function. The one
function that looks like an exception still proves the rule for `BigDecimal`
itself:

```cpp
[[nodiscard]] auto pow(double n) const noexcept -> BigDecimal {
    double base_d = to_double();          // 38 places -> ~15 significant digits
    double res_d  = std::pow(base_d, n);  // computed in double
    return BigDecimal(res_d);             // and dressed back up as 38 places
}
```

Option pricing needs exactly those functions on every node —
`u = exp(λσ√dt)`, `df = exp(-r·dt)` in `options.cppm`, evaluated ~10⁶ times in a
1000-step trinomial tree. Routing that through `BigDecimal` would produce
thirty-eight digits of which roughly fifteen are real: **false precision, which
is the same defect as the LIVE badge derived from request status** — a number
claiming an accuracy it does not have.

**`BigFloat` would NOT produce false precision, and options still stay
`double`.** That is the honest position after the epic: the objection above is
specific to `BigDecimal`'s `pow(double)` round-trip and does not reach `BigFloat`,
whose 256-bit `exp` is correctly rounded. What decides it is property 2 below —
an implied volatility is quoted to two to four significant figures, so nothing
downstream could tell the difference, and the output is rendered to the cent.
The lever is available and the reason not to pull it is a measurement about the
inputs, not a gap in the library. If that ever changes — a calibration surface, a
long-dated exotic where tree error genuinely bites — `BigFloat` is now a better
lever than `fp128_t`, because its precision is a parameter rather than a type.

**Two properties decide it, and the mortgage side has both:**

1. **Accumulation.** A 360-row amortization schedule carries the balance
   forward, so every rounding error compounds and the schedule must still
   CLOSE: `start − principal − end` is exactly `0E-38` on all 360 rows, and
   `smoke_client`'s finance suite asserts that closure. A payoff diagram has no
   such chain — each grid point is priced independently from spot, so there is
   nothing for an error to accumulate through.
2. **Input precision.** A loan is stated exactly: 495,000 at 0.5625% for 360
   months are the real numbers. An option's inputs are not — implied volatility
   is quoted to two to four significant figures and bid/ask to the cent.
   Computing to 34 or 38 places from a σ known to three figures is arithmetic
   theatre.

**`fp128_t` IS available and unused for options, and that is a real choice
rather than an oversight** — it would roughly double the significant digits
(~34 against ~15-17) and it does have transcendentals. It is not taken because
of property 2: nothing downstream could tell the difference, since the inputs
do not carry the precision and the output is rendered to the cent. If that ever
changes — a calibration surface, a long-dated exotic where tree error genuinely
bites — `fp128_t` is the lever, and the reason to pull it would be a measured
error, not a preference for bigger numbers.

**So the rule this file already states is right, and now has its reasoning:** a
field is a `string` where sensen computes in `BigDecimal` and a `double` where
sensen genuinely computes in `double`. Widening a double to a string would
claim a precision the engine never had.

## A double published as a 38-place decimal, and a 30-year loan served as 361 months

Found on 2026-09-25 while integrating sensen's finished multiprecision
arithmetic (`26f94ff2`) into both websites. **The integration is the smaller
half of this section; the measurement is the point.**

**A BUMP ON ITS OWN WOULD HAVE CHANGED NOTHING, and knowing that is what turned
this into real work.** `financial.cppm`, `bigdecimal.cppm`, `options.cppm` and
`portfolio.cppm` are **byte-identical** across all 417 commits from `fb01a47a`
to `26f94ff2` — the epic added modules rather than touching the finance surface.
So the question was never what the bump changes; it was what the new arithmetic
makes possible. Probing production answered it.

### Two RPCs emitted 38 decimal places and meant fourteen

Measured against the live ingress with an 80-digit `mpmath` reference:

| RPC | live engine | true value | real to |
| --- | --- | --- | --- |
| `ComputePeriods` | `360.00000000000057000000000000000000000000` | exactly `360` | **12 places** |
| `ComputeRate` | `0.00562500000000001000000000000000000000` | exactly `0.005625` | **14 places** |
| `ComputePayment` | `-3210.56057801266526493048779502036505463691` | — | **36 places** |

All three return `DecimalResponse` — the same shape, the same 38 places. Two of
them were zero-padded from the 13th digit on, and **the trailing zeros are not
exactness, they are the absence of information.** A caller cannot tell them
apart from `ComputePayment`'s, which are real; the uniform scale is precisely
what `mortgage-nest-egg`'s contract test asserts.

The cause is the rule this file already states, broken: `ComputeRate` and
`ComputePeriods` were computed by `sensen::rate_fn`/`nper_fn`, which **solve in
`double`**, and the handlers then widened that double into a decimal string.
Both functions are honestly typed for a caller that wants a double; the handler
was the lie. `ComputePayment` never touches a float, which is exactly why its
places are real.

**THE 18→38 SCALE WIDENING MADE IT THREE TIMES WORSE AND NOBODY SAW, because
that cutover was verified on `ComputePayment` alone.** At 18 places the padding
was 1–3 digits; at 38 it is 24–26. Sweep the class, not the instance — and the
class here is "every `DecimalResponse` RPC", of which there are seven.

Fixed by `sensen::rate_checked` / `nper_checked`, with **no double in the path
at all**: not the answer, not the seed, not the validation, not the stopping
rule. 256 bits of `BigFloat` significand (wider than binary256's 237) in a
`PrecisionContext` whose shortfall is *checked* rather than assumed, and
`BigInt` as the bridge back to `BigDecimal`.

**An earlier draft seeded Newton from `rate_fn` and was wrong for a reason worth
keeping:** a double seed cannot survive an exact refinement, which is true of
the *digits* and false of everything else — the double would still have decided
which inputs are admissible, which root is approached, and when to give up.

**EVERY EPSILON LEFT WITH THE DOUBLE.** `rate_fn` switches to a series below
`|r| < 1e-6` because the annuity quotient loses its leading digits in binary64,
and calls a derivative flat below `1e-12`. Both are statements about binary64,
neither about the problem. At 256 bits the only value needing its own arm is `r`
**exactly** zero, where the quotient is 0/0 rather than inaccurate. The one
remaining tolerance is DERIVED: a Newton correction below `10^-45` cannot move a
digit at `10^-38`.

**`BigDecimal`'s string constructor uses the LENIENT `parse`, not the strict
`try_parse` documented directly above it** — so it takes a mantissa and drops an
exponent silently. `BigFloat::to_string` emits scientific notation, so handing
it over turned `0.005625` into `5.625`: right digits, wrong by three orders of
magnitude, no error. Route `BigFloat → BigInt → positional digits` instead;
there is no exponent to lose. **This is a live trap for any caller**, not just
this one.

### The same float in an int32 field, where it cost a whole month

```
ComputePayoffTiming{balance 495000, rate 0.0675, payment <exact 360-month P&I>}
-> {"originalMonthsRemaining":361,"newMonthsRemaining":361,...}
```

A 30-year mortgage served as 30 years and one month, live. `total_paid` is the
payment times the month count, so the reported interest carried a 361st payment
too.

**TWO INDEPENDENT DEFECTS WERE STACKED, AND THE FUNCTION WAS THE BUG — NOT THE
PRECISION.** The true term is exactly 360; the double gives `360.0000000000008`,
an error of eight parts in 10¹⁶ that is invisible in anything quoted to the
cent. `std::ceil` is what converted it into a whole month. **Rounding to the
nearest period answers 360 from the double term as readily as from the exact
one**, so rounding is the fix and exactness is not what closes it.

`ceil` is wrong for a term on its own merits, before any float is involved: it
biases every non-integral term up by a period — a payment two cents short takes
360.000209 periods and reporting 361 months for a 67-cent final payment is the
worse answer — and it makes the result hostage to the input's last digit.

What the exact solver contributes here is narrower and worth stating separately:
it removes `ceil`'s systematic bias at source, and it takes the disagreement
between the two terms behind `months_saved` from `1e-13` to `1e-38`, so they can
no longer round apart. **`ceil` is kept, and named, for the PMI drop-off
month**, where the question genuinely is the first whole period at which a
balance has fallen below a threshold.

### The gate is an identity, and one mutation arm changed the diagnosis

Section 30 of `test_finance_service_validation` (20 checks) pins **no digits**:
it asks `ComputePayment` — an exact `BigDecimal` closed form — for the payment on
a known rate and term, hands that payment to the solver, and requires the solver
to recover what it was built from. The true answer is an INPUT, so there is no
reference to record and nothing to re-record when a formatting detail moves. It
recovers `0.005625` and `0.004` exactly at all 38 places.

Mutation-checked with `CCACHE_DISABLE=1`. Reverting both solvers to the double
path **reproduces all three production strings byte for byte, 361 included**,
and fails exactly the five dependent checks.

**ONE ARM PASSED AND CORRECTED THE ACCOUNT OF THE DEFECT.** Routing the exact
answer through `to_double()` changes nothing, because `0.005625` round-trips
through a 17-digit decimal. **The conversion was never the defect; the solver
was.** Believing that arm had proved the gate would have been wrong in the
direction that matters — this is why the arm gets run, not reasoned about.

**A SECOND ARM FAILED NOTHING AND THE CODE WENT.** An `|f|`-reduction
backtracking line search was written to make a hostile 90%-a-month seed
converge. It did not, and disabling it changed no gated outcome. Production
refuses `guess` 0.5 and 0.9 identically, so requiring convergence there would
have invented a contract — and the exact solver in fact converges from 0.5,
which production refuses, so asserting plain *parity* would have failed on the
improvement. The check asserts the property both arms share: **a hostile seed
may cost the answer and may never buy a wrong one.** Only the domain guard
survives, and what makes that safe is the residual verification in
`rate_checked`, which refuses an iterate that has not reached the root rather
than printing it.

Gated: `ctest` **117/117** with `CCACHE_DISABLE=1`, `smoke_client … finance`
rc=0, module closure clean (only its two documented false positives), and a
consumer **pre-deploy baseline of 20/20** against the old engine so anything
moving afterwards is attributable.

## Strategy assistant

**WHAT SERVES IT NOW.** A **692,175-parameter** custom ENCODER, trained from
scratch, running **in-process** on CPU: backend/models/strategy-encoder.gguf
(2,796,448 bytes, gitignored, named by `STRATEGY_ENCODER_PATH`), reached through
`sensen.encoder_assistant` from `backend/src/modules/encoder_queue.cppm`. It
EXTRACTS rather than generates — it names an operation and points at numeric
spans in the user's own text, and every value is computed from those spans, so it
emits no digit of its own. One GGUF carries the weights, the label schema and the
tokenizer. Its trainer is `agent/train/train_encoder.py` and its measurements of
record are the nine `docs/evidence/encoder-*` directories.

Read from the artefact on 2026-10-18, because a figure in prose is a measurement:

| | |
| --- | --- |
| `general.architecture` / `general.name` | `sensen-encoder` / "sensen tiny encoder (strategy)" |
| parameters / tensors | **692,175** / 35 |
| blocks / d_model / heads / ffn | 3 / 128 / 4 / 344 (swiglu) |
| context length / pooling | 160 / `cls` |
| attention | **bidirectional** (`causal = 0`) |
| tokenizer | wordpiece, 689 tokens |
| output heads | operation (48 classes), convention (29), (slot, map) pairs (2) |

**There is no output head over the vocabulary** — those three heads are the whole
output side. A generative model needs a vocab-sized projection; this has none, so
it cannot emit a token at all. That is the mechanism behind "emits no digit of its
own", and it is a property of the weights rather than of a prompt or a guard.
Compare the mortgage encoder in nest-egg-loan: same architecture and geometry, a
different LABEL SPACE (29 operations, 13 conventions, 110–129 pairs) and a larger
vocabulary — one design, two domains.

**THE GENERATION BELOW IS SUPERSEDED, and the rest of this section is its
record.** A fine-tuned Qwen3-0.6B (QLoRA, rank 16, 95.0% params exact-match) used
to convert a plain-English request into calculator parameters, Q8_0 on CPU,
fetched at image build time with the checksum pinned — it could not travel
through `railway up`, which enforces an upload deadline that 62 MB already
failed. Nothing serves those weights now. They are kept, and documented here,
because a number attributed to "the strategy model" has to be traceable to the
weights that produced it.

**The replacement hosting mechanism EXISTS and both models are deployed and
loaded.** This section said the opposite until 2026-08-12 — "no model is in the
deployed container", "each assistant answers `MODEL_UNAVAILABLE`" — and that was
stale, not merely imprecise. Verified against the running engine:

```
Loading GGUF model from /app/model/mortgage-assistant.gguf
Loading weights: layers=28, hidden=1024, vocab=151936, threads=48
Mortgage assistant ready: backend=sensen device=cpu
Mortgage assistant model is LOADED
```

Both assistants load the same way, from `/app/model/`, `backend=sensen
device=cpu`, at every boot. `MODEL_URL` / `MORTGAGE_MODEL_URL` point at a
private artifact host, with `MODEL_SHA256` / `MORTGAGE_MODEL_SHA256` set
alongside them.

They are set on `options-calculator-backend` itself. A split fleet that moved
them to a separate worker was tried on 2026-08-22 and reverted the next day —
see "The split fleet was tried and REVERTED" below before concluding the
weights live anywhere else.

The history, which still matters: the private HuggingFace repository the fetch
originally used was **deleted on 2026-08-05** at the owner's instruction — the
weights are proprietary trade secrets and do not belong on a third-party
registry, private or not. Do not re-upload to any model registry to "restore"
anything; the current transport replaced that deliberately.

What did NOT change, and is the part to hold on to:

- The model is fetched at IMAGE BUILD time with the checksum pinned. It cannot
  travel through `railway up`, which enforces an upload deadline that 62 MB
  already failed.
- A model is checksum-verified before anything uses it, staging is not
  verification, and the checksum that counts is round-tripped from wherever the
  bytes are actually served.
- An empty `MODEL_URL` is still a SUPPORTED build, not a broken one: that
  assistant answers `MODEL_UNAVAILABLE` and every other service is unaffected.
  One model, both, or neither is a valid image.
- `backend/Dockerfile`'s `backend/models/` build-context staging path still lets
  a LOCAL `docker build` use a locally held GGUF.

`docs/MORTGAGE_MODEL_DISTRIBUTION.md` carries the checksums. Its status banner
predates this correction — read this section first.

The full training-to-serving chain — dataset generation, the QLoRA-vs-full
comparison that decided the recipe, merge/export/quantize, the Dockerfile's
build-time fetch (and its secret-mount trap on Railway's builder), and every
serving constraint below in more detail — is documented end to end in
`docs/STRATEGY_ASSISTANT_PIPELINE.md`. This section is the short version.

The model serving today is pinned by `MODEL_SHA256` and its provenance —
recipe, hyperparameters, losses, wall clock, checksum, holdout score — is
§2b "Model of record" of that document; §4 has the procedure for swapping it.
It was trained 2026-08-03 from `unsloth/Qwen3-0.6B`, QLoRA rank 16, **4 epochs**
(`run_qlora.sh` overrides `train.py`'s `default=2.0`; reading that default as the
recipe produced a 2-epoch retrain scoring 5/16 against this model's 16/16).

**sensen is the standard for serving AND for conversion. llama.cpp is a
debugging and cross-checking tool only.** Its one legitimate role is being an
INDEPENDENT implementation for the parity probes (`backend/src/*_probe.cpp`) —
a reference that shared sensen's code would prove nothing. It is not a serving
alternative and not a conversion step:

- **Serving:** `ASSISTANT_BACKEND` defaults to `sensen` and production runs it.
  The production image is built `-DENABLE_LLAMACPP_BACKEND=OFF` (2026-08-04), so
  `ASSISTANT_BACKEND=llamacpp` there logs a build-configuration error and leaves
  the assistant unavailable rather than quietly substituting an engine. Every
  gate in this repo — the defect holdout, the baselines, the 95.0% params bar —
  is defined on the sensen path, so serving on llama.cpp would put production on
  an engine no gate covers.
- **Conversion:** `scripts/convert_to_gguf.sh` uses
  `sensen::convert_safetensors_to_gguf`, which writes Q8_0 directly from merged
  safetensors — one call, no f16 intermediate, **0.765 s** against a llama.cpp
  two-step that took minutes. Both score 16/16; sensen is the standard.
  `sensen.model_converter` is a universal hub (safetensors ↔ GGUF ↔ PyTorch ↔
  ONNX ↔ sensen-native), not just this one direction.
- **Evaluation:** measure candidates on sensen, never llama.cpp — a `llama-cli`
  score describes an engine that never handles a request. See
  `docs/guides/ASSISTANT_EVALUATION.md`.

Reaching for llama.cpp out of habit cost real work on 2026-08-03: it produced a
phantom regression that triggered an unnecessary retrain, and a conversion step
orders of magnitude slower than the one already in the tree.

Four things about it are load-bearing and easy to get wrong:

1. **The model requires its training system prompt.** Without it, it reverts to
   stock Qwen3 and emits no `<params>` block at all.
2. **Qwen3 emits a `<think>` block on every response, including correct ones.**
   The block being *empty* is the signal the system prompt took. Treating its
   presence as failure rejects every valid answer.
3. **`n_gpu_layers` must be 0 on a CPU build.** `GenerationConfig` defaults
   `compute_backend` to `AUTO`, which sensen counted as a GPU request; that
   enables `on_device_sampling`, a contract only the CUDA decode block honours,
   and the CPU path then casts a raw float logit to a token id. Fixed upstream
   in sensen and independently here, so it does not depend on the pinned commit.
4. **`repetition_penalty` must be 1.0, and "greedy" does not exempt you.**
   `sensen::Sampler::sample` applies the penalty to the logits **before** the
   greedy argmax, so `GREEDY` is argmax of *penalised* logits, not of the
   model's own. `GenerationConfig` defaults the penalty to **1.1** over a
   **64-token** window (`llm_interfaces.cppm:104,107`), so a caller who never
   asked for a penalty gets one on every decode. Worse, sensen's
   `applyRepetitionPenalty` compounded it **per occurrence** — a token seen *k*
   times in the window was divided by `penalty^k` — where HuggingFace and
   llama.cpp both deduplicate and penalise once per **unique** token. Both
   services now pin `config.repetition_penalty = 1.0F`
   (`assistant_service.cpp:660`, `mortgage_assistant_service.cpp:586`) as
   defence in depth even though the library is fixed, for the same reason the
   `n_gpu_layers = 0` line above it exists.

The per-occurrence compounding is fixed in sensen as of `fb2723cd`, but it is
recorded here because of how it presented — as everything except a sampler bug.

It is invisible on prose and lethal on JSON. Qwen3 tokenises **one digit per
token**, so on digit-dense structured output ASCII `'0'` lands in a 64-token
window 8–12 times, and `1.1^7 = 1.95` nearly halves that token's logit — more
than enough to drop the model's own top choice below a rival. Measured purely by
moving the penalty from 1.1 to 1.0, on two independent harnesses: params
exact-match **0/90 → 25/90** and **0/120 → 33/120**. Across 120/120 rows there
were **1,272** decode steps where the sampler disagreed with the raw argmax at
1.1, and **zero** at 1.0.

It also emitted **fullwidth zero (U+FF10)** inside numeric literals — a
*different token id* that escaped the penalty while ASCII `'0'` was being crushed
by `1.1^7`. 2/100 and 4/120 rows before the fix, **0** after. Mojibake in a
number reads exactly like decode corruption or a bad GGUF quantisation, and it
was neither: an independent llama.cpp rollout on the same GGUF agreed with
sensen at 8/30 in both directions. If you see a wrong digit or a strange
codepoint in generated JSON, **check the sampler before you blame the weights,
the quantisation, or the KV cache.**

**Greedy staying penalisable is a design choice, not the bug.** HuggingFace runs
its `LogitsProcessorList` before the greedy argmax and llama.cpp runs its
penalty sampler before its greedy sampler; sensen's ordering matches both. The
trap was the **1.1 default**, not the ordering — do not "fix" this by moving the
penalty after the argmax.

Two earlier worries about this fix were checked and are closed:

- **The DiffusionGemma concern is provably moot.** Diffusion sampling never
  reaches this code: it goes through `dlm::EntropyBoundSampler` /
  `sensen_cuda_eb_sample`, and `dlm.cppm` imports only `std`,
  `sensen.diffusion_core`, `sensen.cpu_features` and `sensen.parallel` — it
  cannot even name `Sampler`. (Its `MaskedUnmaskSampler` is its own type.) The
  chronology settles it independently: the penalty was introduced in `ad60b068`
  (2026-01-29) and the diffusion stack did not exist until 2026-06-11.
- **The options assistant's defect holdout is penalty-independent.** A/B on the
  same binary and the same model scores **6/14 params + 2/2 non-params at both
  1.1 and 1.0**. The penalty fix did not regress it, and its failures are the
  already-documented bare-futures-directive rows (`Long NQ`, `Short GC`, `gold
  outright long`). Its documented 13/16 differs from 6/14 by **harness
  denominator, not lost capability** — which is the whole reason every score in
  this file names its harness.

**Residual, untested:** the mirrored CUDA kernel `apply_rep_penalty_batch_kernel`
(`backend/sensen/src/cuda/cuda_llm_prefill.cu`) received the same dedup fix and
has not been compiled here. Every number above is CPU. The device-parity gates
(`test_gpu_batched_decode` Test 7, `test_gpu_argmax_softcap`) must run on a CUDA
build before that half is trusted.

**"No CUDA here" is a fact about THIS host, not about the project, and writing it
the other way has already produced a wrong conclusion.** The box this repository
is developed and deployed from — `oluwasanmi-fedora-server` — has an AMD
integrated GPU, no `/dev/nvidia*`, no `nvidia-smi` and no CUDA toolkit, so the
engine correctly builds `ENABLE_CUDA=OFF` and `sensen_slim` correctly excludes
every `qwen38` module (**no longer true — see the slim-list section below**). The
MULTI-GPU SERVER is a different machine, and it is
where the CUDA builds, the QLoRA training runs and the Qwen3.8 work happen. A
CUDA-only change is therefore **not ungateable — it is gateable somewhere else**,
and the honest note on one is "needs the GPU server", never "compiled by nobody".

Concurrency comes from sensen's iteration-level scheduler, not threads —
`generate()` cannot be called concurrently, because `FeedForwardNetwork` holds
`mutable` scratch per instance rather than `thread_local`, so parallel calls
corrupt hidden state silently. One owner thread, one fused `forwardBatch` per
step, ~20 MiB marginal per user.

Known limit: the training set restricts futures roots to `ES` and `NQ`, so
commodity queries are out of distribution — the model answers `CND` for a crude
crack spread, which is not an instrument. Symbol validation refuses that, and
`crack_321` is gated out of the UI (the calculator prices it correctly; the
assistant was never taught it). The deployed model also emits no `<params>` for a
bare futures directive (`Long NQ, 45 days, 2 contracts.`, `Short GC, ...`,
`gold outright long, ...`) — 3 of the 16 defect-holdout rows, measured 2026-08-03.

**Measure a candidate model on sensen, never llama.cpp** — see
`docs/guides/ASSISTANT_EVALUATION.md`. `ASSISTANT_BACKEND` defaults to `sensen`
and production runs it, so a `llama-cli` score describes an engine that never
handles a request. This is not theoretical: a `llama-cli` holdout scored the
deployed model 7/16 and triggered a retrain to fix a regression that did not
exist. Measured through the real RPC the same model scores **13/16**; the retrain
built to fix the phantom scored **5/16** and was not deployed.

Two traps make a bad measurement look like a model bug. Engines bind `:50051`
with `SO_REUSEPORT`, so several stale engines each holding a DIFFERENT model all
listen at once and the kernel splits requests between them — this produced a SPY
prompt answered with bond-futures text, which reads exactly like KV-cache bleed.
Assert `pgrep -x calculator_engi | wc -l` is 1 before trusting a number (the
`comm` name is truncated to 15 chars, so `pkill -x calculator_engine` matches
nothing). And symbol verification needs live market data; without it every model
scores identically because the refusal comes from the verification layer, not the
model — score `[assistant] raw model output`, which is logged before it runs.

## Mortgage assistant

> **THIS SECTION IS HISTORY (2026-10).** The mortgage assistant moved to the `nest-egg-loan`
> repository (`services/mortgage-assistant`, Railway service `mfv-assistant`) and was deleted from
> this engine; see the note under "gRPC Surface". What follows records how it was built, measured
> and broken while it lived here, and the lessons stand, but nothing below describes a service
> this repository builds, tests or deploys. The trainer and encoder tooling that fed its encoder
> (`agent/train/encoder_*.py`, the parity gates) remain here. The mortgage corpus builders that
> needed the verifier's source (`agent/dataset/build_mortgage_dataset.py`, `visitor_phrasing*.py`,
> `test_corpus_invariants.py`) and the corpus-wide sweeps (`dbg_grounding`, `dbg_derivation`,
> `scripts/sweep_corpus.py`) were DELETED, not moved: they exist in no other repository yet. They are
> preserved at `c850701` (`git show c850701:agent/dataset/build_mortgage_dataset.py`) and are being
> ported to `nest-egg-loan` (task #112); until that lands the mortgage corpus cannot be regenerated
> from a checkout of either repository.

### The assistant returns what the visitor STATED, and asks only for what it cannot do without

Reported 2026-10-06 as "terribly broken", and measured against PRODUCTION the same day with
`scripts/score_visitor_regression.py` over 272 visitor-phrased rows: **19 of 272 passed**. The
failures were not one defect. They were one CONTRACT -- "every declared field is present" -- and the
five places that obeyed it:

| symptom | cause |
| --- | --- |
| "amortize $350,000 at 6% over 30 years" came back with HOA 0, repairs 0, PMI 0 and a home value equal to the loan | the service REQUIRED every declared field and the model, taught to fill all of them, filled the unstated ones with conventions |
| the site's form was overwritten with those zeros | the site applies the answer as a form patch (`paramsToInputs`), so a field the visitor never gave replaced a figure they had |
| "Closing costs on 450k" asked "Over how many years?" | the question table named a field no closing-cost calculation takes |
| rent-vs-buy refused as "left out property_price", "left out X" on every sparse request | an OPTIONAL field was treated as missing, and the refusal NAMED the field |
| refinance and rent-vs-buy worded as advice were refused out of scope | the advice gate wanted two figures; "should I rent or buy a $450,000 house?" has one |
| the visitor saw `ComputePayment` and `"present_value"` | refusal and question text were built from operation and field names |

**The contract is now the opposite.** `ParseOperation` returns the fields the visitor STATED, or that
follow from what they stated (a loan from a price and a down-payment percent, a monthly rate from an annual
one, months from years) -- and OMITS everything else. It asks a clarifying question only for an input the
calculation is undefined without (`kEssentialFields` in `mortgage_verification.cppm`, one table, any-of groups,
variant-dependent for depreciation), and only when the visitor did not state it. Nothing is zero-filled,
defaulted or refused as "left out". The shaping is `shape_stated_params`, which classifies each emitted field
Stated / Defaulted / Unsupported: Defaulted is dropped, **Unsupported is KEPT so the grounding gate refuses it**
(the documented dangerous failure, `present_value = 304000` against a 495,000 utterance, must not be converted
into a silent omission), and a missing essential becomes a question. Refusals and questions carry
`operation` and `field` as machine-readable strings and a short plain-language message that never contains
either (`Refusal.operation=3`, `Refusal.field=4`, `Clarification.operation=2`, `Clarification.field=3`).

**It needed a new training corpus, not only a new serving layer, and the two had to move together.** The model
had learned to emit the full field set, so `agent/dataset/build_mortgage_dataset.py` now labels only stated
fields (`STATED_ONLY_OMITTABLE`), the visitor-phrasing generators (`visitor_phrasing.py`,
`visitor_phrasing_ops.py`: 55% of the corpus, sparse by default, with typos and unit suffixes) teach the shapes
people actually type, and `encoder_corpus.py` treats a field absent on both sides as agreement. The adopted model
is `mortgage-encoder-v5e.gguf` (sha256 `b03dcdeff5da7c18d0e0871457d54ef1a9e41b674fe9e3af496f2bb2af3434db`).

**Measured, local engine on this tree against production's 19/272: 265 of 272.** The seven that remain are
extraction errors of a 1.14M-parameter encoder, three of which serve a wrong or unstated VALUE (a literal given
to the wrong one of two fields: the per-field blindness this file records for the 20%-down and repair-budget
defects). `docs/evidence/visitor-regression/RESULTS.md` has every row, the raw model output behind each, the
candidate models (v5f scored higher on its own validation set and LOWER on the held-out one), and the arbitration
rule that was built, measured on those rows and reverted because it kept the wrong slot.

**FIVE LATENT DEFECTS WERE FOUND BY THE NEW SHAPE OF ANSWER, and no accuracy number could have seen them**, because
the old answers never exercised these paths on visitor phrasing: `std::to_chars` with no format picks the SHORTEST of fixed and scientific, so a round
figure rendered as `5e+05` and was refused downstream (`plain_decimal_text`); and a scaled literal (`-100k`)
returned early from candidate expansion before the cash-flow negation, so an outlay written with a minus and a
suffix could not ground. A bare condo ("a 300k condo") was read as HOA dues, "30 percent down" was not seen as a
deposit because the adjacency scan began after the word, and a derivation rule rewrote a stated price to the rent
because the rent was the only dollar-sign figure. Each is a test plus a mutation arm
(`scripts/mutation_arms_stated_only.py`).

**THE LARGER SWEEPS FOUND SEVEN MORE, all in the lexer and the derivation layer, none visible at the n=500 the gate runs.**
`GroundingCorpusSweepTest` and `DerivationCorpusSweepTest` at n=6,000 and n=25,000 are where they surfaced:
a SPACED hyphen was a minus sign (`Atlanta - 479k loan` lexed -479k, so the principal grounded nowhere); `5.375% down to
4.375%` was read as a 5.375% deposit; a HOA word claimed a figure on BOTH sides of it, so `$339,600 borrowed HOA $275/month` took
the loan for the dues (a word with its own figure after it also claimed the one before) and `$300 hoa dues, 286400`
took the loan for the dues (a word already claimed by the figure before it claimed the next one too), and an increment word before a figure
(`+1000 extra $300 HOA`) beat the HOA word right after it; `vacancy 10%` was only a vacancy when the word came AFTER the
figure; a no-deposit purchase (`$900,000, no down payment`) lost its home value; and the derivation layer rewrote a
stated annual rate or a non-monthly compounding (`40 years compounded yearly`) as months, turning 40 years into 480
periods beside an annual rate. Each has a test and a mutation arm; all 27 arms are RED against the final tree
(`docs/evidence/visitor-regression/mutation/arms_all_final.txt`). Counts at this tree: `test_mortgage_verification`
398 (431 after the 2026-10-07 residue fixes), `test_mortgage_derivation` 84 (87), `test_finance_service_validation` 351, `test_mortgage_assistant_service` 27, each 0
failures.

**WHAT THOSE SWEEPS FOUND, AND THAT IT IS NOW CLOSED (2026-10-07, branch `fix/derivation-residue`)** -- every residue row the
n=6,000 and n=25,000 samples printed is fixed at its cause, and both samples are clean (`corpus_sweeps.txt`, "AFTER lane
derivres"): 0 refused, 0 asked wrongly, 0 stated figures dropped, 0 rows corrupted, and the n=25,000 ask sweep (72,225
probes, which the first FAIL had always stopped short of) 0 asked wrongly. Five causes, none of them the model:

- **THREE DERIVATION REWRITES WERE ONE LEXER RULE, an increment word handed to the wrong figure.** `+250 extra $1,809.29`
  flagged BOTH figures as the increment (the word is one word from each), `886.6K loan extra 750` flagged the loan (two
  words before the word) and not only the 750, and `am i overpaying?\n$300,000 home` read 'overpaying' across the question
  mark (`prev_word` skipped up to three non-letters, and `?\n$` is three). The derivation layer then read the payment, the
  loan and the rent as the overpayment and rewrote the stated 250, 750 and 300,000. Now ONE WORD BELONGS TO ONE FIGURE, the
  nearest, a tie going to the figure before the word (as `+1000 extra $300 HOA` already had it), and a sentence break ends
  the look-back (`is_sentence_break`, one list, replacing two inline copies of it).
- **THE INSERTION GAP BELOW IS CLOSED FOR A DOUBLED AND A DROPPED LETTER** (`one_letter_slip_of`, inside `names_concept`, so
  every concept list has it). Measured over the 415,830-word dictionary and our corpus vocabulary: a doubled interior
  letter on gold of five or more letters collides with **0** English words; a dropped interior letter on gold of six or more
  collides with 6 (`anther`, `chare`, `chares`, `moths`, `monts`, `pament`), and at five letters with 12, which is why the
  floor is six. Every word of our corpus it newly accepts is a typo of a concept word. A substitution is still not a match.
  Two lists the sweep exposed were not going through `names_concept` at all: the vacancy words (`vaancy`) and the counting
  words that make "payments 1 to 13" a window rather than a range (`paymentts`, `monts`, and even the swap `monhts`).
- **A UNIT WORD IS BELIEVED ONLY INSIDE THE HORIZON THE VERIFIER ADMITS FOR THAT UNIT.** `cost 96,500 year 2 macrs` tagged
  96,500 as YEARS ('year' labels the 2), so the cost looked unstated and would have been asked about.
- **A BARE FIGURE IS CLAIMED ONLY WHEN NO FIGURE TAGGED FOR THE SLOT EXPLAINS THE VALUE.** In `payment 6; at a 6% rate` the
  rate took the bare 6 and left the 6% unclaimed, so the payment number looked unstated and was asked about.
- `dbg_derivation` now prints the utterance beside each `CORRUPT` line and `dbg_grounding` lists every asked row with
  `GROUNDING_ASKED=1`, so two builds can be diffed row for row (1,287 -> 1,283 at n=25,000: four rows stopped asking, none
  started).

**The existing holdout cannot be scored with the old comparator any more, and that is the point rather than a
regression.** Against `agent/dataset/data_mortgage/val.jsonl` (559 params rows in the copy in this tree, not the 560
this file quotes for an earlier regeneration) the old complete-answer comparator reads 61/559, because it counts every
deliberately omitted field as a miss. `score_encoder_served_rpc.py --stated-only` scores the new contract: a gold
field is stated when the oracle labelled a literal for it. Result **559/559** (447 exact, 112 deviating only by
`original_home_value`), against production's 557/559 on the same file. Those 112 are one documented decision: the
old corpus labelled `original_home_value` from the LOAN literal, which prices PMI against a house worth exactly the
loan -- the `$480,000 loan against a "$275 house"` of 2026-10-05.

**What the client must still do** (`mortgage-nest-egg`, not changed here). Send the original request as `utterance`,
the question as `prior_question` and the reply as `prior_clarification` -- the client sent the reply as the
utterance, so 12 of 14 second turns failed (`--two-turn-protocol site`). Merge the answer over the form's own values
before calling Finance: of 247 answered rows, 110 are rejected by name for an input the form already holds (payments
per year, appreciation and return assumptions, a holding period, a closing-cost rate). Stop writing `downPayment = 0`
and `homePrice = loan` when the answer did not contain them. Byte-copy `backend/proto/mortgage_assistant.proto`.
Deploy the client before the engine, because an engine that omits fields is only safe for a client that merges.

### A MISSPELLED ROLE WORD priced a $275 house, and both halves were latent

Found 2026-10-05 by sweeping misspellings against PRODUCTION rather than by
reading. Ten of eleven typo shapes were already correct -- British `amortise`,
`mortage`, `yeras`, `zero dowm` all parse -- which is exactly why the eleventh
needed a sweep to find:

```
"amortize 480000 at 6.5% for 30 years with 275 monthly HAO duse"
-> original_home_value = 275, monthly_hoa = 0                    200 OK
```

**A $480,000 loan against a $275 house.** That is an LTV of 174,545%, and it
drives PMI and every equity-derived figure in the schedule. Nothing in the gate
could object, and the reason is the one this file states everywhere: 275 IS a
literal of the utterance so M1 grounds it by identity, the money band admits
it, and **grounding is per FIELD** -- so no rule was ever asked whether 275 was
the dues. This is the documented dangerous failure (`present_value = 304000.00`
on a 495,000 utterance) reached through a new door.

**THE BASELINE IS WHAT MADE IT DIAGNOSABLE, and it isolated the discriminator
to one word.** Six phrasings against production before any change:

| utterance | `monthly_hoa` | `original_home_value` | |
| --- | --- | --- | --- |
| `275 monthly HAO duse` | 0 | **275** | wrong |
| `275 monthly hao dues` | 0 | **275** | wrong |
| `275 per month hoa duse` | 275 | 480000 | right |
| `275 a month HOA dues` | 275 | 480000 | right |
| `275 condo fee a month` | 275 | 480000 | right |
| `150 extar a month` | 0 (over = 150) | 480000 | right |

So `hoa duse` is FINE and `hao dues` is not: the lexer's scan only has to find
ONE hoa-word, so misspelling `dues` is harmless while misspelling `hoa` itself
leaves the figure ungoverned. **2 of 6 wrong**, which is the number the deploy
had to move to zero without touching the other four.

**TWO INDEPENDENT DEFECTS, AND NEITHER MOVES THE ANSWER ALONE.**

1. `is_hoa_word` and its nine siblings were EXACT lists, so `HAO` left
   `names_hoa` false and the subtractive rule that exists for precisely this
   never fired.
2. That rule's field list did not contain `original_home_value`. **Even
   correctly spelled, "HOA dues" would have left the 275 free to price the
   property** -- the half no accuracy number could ever see, because the model
   spells it right, so the hole sat in shipped code with no way to observe it.

**THE FUZZY THRESHOLD IS MEASURED, AND THE MEASUREMENT REJECTED THE PRIMITIVE
THIS TREE ALREADY HAD.** `sensen::ocr_math::token_levenshtein` is PLAIN
Levenshtein -- insert, delete, substitute, no transposition -- and every live
failure is a transposition, which it scores as **two**: `hoa/hao`, `dues/duse`,
`extra/extar`, `years/yeras`. So a Levenshtein threshold of 1 misses all of
them and 2 is the only one that reaches them. Counted over
`/usr/share/dict/words`, 415,830 distinct words, against all ten concept lists:

| rule | English words that collide |
| --- | --- |
| **one adjacent transposition** | **7**, across every list |
| Levenshtein <= 1, gold >= 5, same initial | **51**, on ONE list alone |

The 51 include `takes`~`taxes` -- which occurs **22 times in our own corpus** --
plus `overlay`~`overpay`, `congo`~`condo` and `condom`~`condo`. The 7 are `hao`
and `duse`, the two this exists to catch, plus `deus`, `oca`, `imp`, `riess`
and `helco`, none of which occurs beside a figure in a mortgage utterance. Over
our OWN corpus vocabulary (772 distinct words, 1,315,851 tokens) a
transposition collides with **nothing**.

The looser rule's one extra catch was `exta`~`extra`, and production already
answers that utterance correctly -- so it buys nothing measured and costs a word
that appears 22 times. Hence transposition only.

**A SINGLE DIFFERING POSITION IS DELIBERATELY NOT A MATCH.** That is a
substitution, and the substitution neighbourhood is where the real words live:
at three letters `hoa` would admit `how`, `hot` and `hoe`, and `how` opens every
second mortgage question. A swap of two adjacent letters is the typing error
people actually make and is almost never another word.

**APPLIED TO ALL TEN CONCEPT LISTS, not the one that was reported** -- the
sweep-the-class rule, and the increment list needed its own argument because
this file records that a false positive THERE is a wrong answer rather than a
refusal (it MOVES a literal). It is the tightest list of the ten: nothing in
415,830 words collides with `{more, extra, additional, another}`.
`is_hoa_mention_word`'s `condo` exclusion is fuzzy too, or the typo tolerance
would quietly undo it and send every condo request back to refusing.

**Mutation-checked with `CCACHE_DISABLE=1`, and the matrix is the finding:**

| arm | failures | which checks |
| --- | --- | --- |
| both halves present | 0 | -- |
| fuzzy matching removed | 2 | the two TYPO checks only |
| `original_home_value` removed | 2 | both PRICE-THE-PROPERTY checks only |

Gated: `test_mortgage_verification` **318 -> 331 checks / 0 failures**,
`test_mortgage_grammar` 139/0, the grounding sweep **4,819 rows / 0 refused**,
the ask sweep **13,143 probes / 0 asked wrongly** -- the over-matching
direction, which has no alarm -- and the derivation sweep **0 rows corrupted**.

**THAT "STILL OPEN" NOTE IS CLOSED, and it closed on the RETRAIN rather than on
anything in this section.** It read: *"`with 150 extar each month` returns
`monthly_overpayment = 0`: the 150 is dropped ... It needs a corpus row and a
retrain. Also unfixed and unmeasured: plural concept spellings (`condos`,
`extras`) are insertions, not transpositions, so this rule does not reach
them."* The diagnosis was right and the retrain it asked for shipped the same
day (`9e9c2b5`, deployment `3c4baf0c`). Measured against production
2026-10-05, after it:

| utterance | result |
| --- | --- |
| `with 150 extar each month` | `monthly_overpayment = 150` |
| `paying 150 extar a month` | `monthly_overpayment = 150` |
| `275 monthly HOA duess` | `monthly_hoa = 275`, `original_home_value = 480000` |
| `275 monthly condos fee` | `monthly_hoa = 275`, `original_home_value = 480000` |
| `150 extras a month` | `monthly_overpayment = 150` |

**THE PLURAL ROWS PASS FOR A REASON THAT IS NOT THIS RULE, and saying so matters
because the opposite reading would overstate what a transposition buys.** The
rule still does not reach an insertion. `HOA duess` grounds because the lexer's
scan needs only ONE concept word and `HOA` itself is spelled correctly;
`condos fee` grounds on `fee`, which is in the same word list; and `extras a
month` never needed the guard because the model claimed the 150 directly. So
the insertion gap WAS real as a PROPERTY of the matcher -- it was simply not
reachable from these utterances. It is closed for a doubled and a dropped letter as of 2026-10-07 (see the sweep
section above); `paymentts` and `vaancy` were the rows that reached it. A corpus that cannot exhibit a failure is not a
control for it, which this file records four times elsewhere.

### The solver layer: recency in the graph, and two logical defects in `reconcile`

`mortgage_derivation.cppm` lets the model stop doing arithmetic -- it names the
operation and which literal plays which slot, and sensen's Horn-clause engine
computes the value. Measured on the 563-row holdout, same v15 GGUF, one engine
per port, `raw_exact` quoted alongside because it is what proves the model did
not move:

| arm | raw_exact | served_exact |
| --- | --- | --- |
| shipped `5180fba` | 443 | 410 |
| + recency, ungated | 443 | 395 |
| + recency, gated on `prior_question` | 443 | 394 |
| **+ bounds guard + claimed fix** | **443** | **425** |

**EVERY NUMBER BEFORE 2026-09-14 IS INCOMPARABLE WITH EVERY NUMBER AFTER IT.**
`eval_grpc_mortgage.py` computed `question1` on every path, carried a comment
saying to echo it back, and did not pass it -- so `prior_question` was `""` on
every scored call. Echoing it changes the PROMPT, so it changes what the model
emits: `raw_exact` moved 449 -> 443 on identical weights. It also contradicted
its own docstring, which predicted the echo would recover 17 ComputeRentalRoi
rows; it cost 6 raw rows instead.

**Recency lives in the rule base, not around it.** Each literal is emitted with
the turn that stated it and `kRules` carries `superseded_*` clauses. The
comparison is strictly greater, so two literals in one turn do not supersede
each other and every single-turn row is unchanged by construction. The operands
of a rule are dated INDEPENDENTLY, which is the whole reason it is in the graph:
"redo it for $817,400" combines the revised price with the ORIGINAL turn's down
payment, a pairing present in neither turn alone.

**"more" is a role, not a magnitude.** While `$750 more a month` was an ordinary
`money` fact it paired with the opening turn's `10% down` and derived a **$675
mortgage** -- two real literals, exact arithmetic, and a rule that could not see
what "more" meant. `names_increment` routes it to `extra_money`, a kind no loan
or price rule mentions. Mutation-checked: removing the split reproduces the $675.

**`prior_question` is NOT the discriminator it looks like.** Gating recency on
"did this service ask a question?" is right semantically and wrong operationally
-- the field reflects WHAT THE MODEL DID. On a clarification row where the model
answers instead of asking it is empty, and the gate reads a clarification as a
revision. Twelve HELOC rows answering "what is your maximum LTV?" with `75%`
then let that 75 supersede a stated 8.33% and returned `annual_rate = 0.75 is
outside this assistant's interest-rate range` -- every one a row the model had
served perfectly.

Two fixes, neither about recency, both narrowing a guard rather than removing it:

- **The solver must never emit what the verifier will refuse.** A replacement
  re-enters validation, so an out-of-band value does not merely fail to help --
  it converts a correct answer into a refusal. `reconcile` asks
  `mv::slot_bound_violation`, the same `detail::bound_violation` G5 itself calls,
  rather than copying the band.
- **`claimed` counted fields that were going to be skipped anyway.** The tally
  was taken over ALL candidates while the skips are decided per field afterwards.
  On a rate revision both `annual_rate` and `pmi_annual_rate` derive the one new
  value; the model emitted `pmi_annual_rate` as the convention `0.0000`, which
  the zero rule skips regardless, yet it counted as a second claimant and vetoed
  the correct replacement. **This is why recency measured as doing nothing** --
  0 of 145 rows differed, the guard cancelling the rule exactly. The
  inconsistency was latent in shipped code and only surfaced when recency made
  two fields collide on one value.

**A FAILURE CLASS NO ACCURACY METRIC CAN SEE, and the gate that catches it.**
This layer can take an answer the model got RIGHT and make it wrong or refused.
Such a row still scores `raw_exact`, so `raw_exact` was byte-identical across a
19-row served regression. `DerivationCorpusSweepTest` feeds the layer GOLD as
though the model had emitted it perfectly and reports every field the layer then
rewrites. It needs no model and no engine, runs in 0.08 s, generates its corpus
from `CORPUS_MIX` so it re-derives itself when the corpus changes, and is
mutation-proven both ways. Its limit, stated because it was reached: it models
the SERVICE's decisions itself, so a divergence between the sweep's model and
the service's is exactly what it cannot see -- which is the `prior_question`
defect above.

It also found a defect that was ALREADY IN PRODUCTION:
`ComputeAmortizationBatch.term_months` is the array `[360,360]`, the rule base
derives the scalar `360`, `same_value` cannot parse the array and answers false,
and a correct two-element array was being replaced by a scalar. `reconcile` now
leaves any non-scalar emitted value alone.

Left undone deliberately: `ComputePayment` loan revisions (`redo it for
$817,400` with no down payment stated) derive nothing, because no rule maps a
lone money literal to a loan slot and adding one would turn rows the model
serves correctly today into refusals.

### The assistant was slow under CONCURRENCY, and the output head was why

Reported 2026-10-01 as "users say the AI mortgage assistant is slow". **Single
requests were never the problem and prefill was never the problem.** Measured on a
local engine, identical utterance, N simultaneous `ParseOperation` calls:

| batch | per-seq tok/s | aggregate tok/s | wall | prefill |
| --- | --- | --- | --- | --- |
| 1 | 64.8 | 64.8 (1.00x) | 1.04 s | ~110 ms |
| 4 | 32.1 | 128.3 (1.98x) | 2.20 s | ~110 ms |
| 8 | 18.0 | 144.2 (2.23x) | 4.36 s | ~110 ms |

**Continuous batching is implemented correctly and is not the defect.** What does
not amortise is the OUTPUT HEAD. The 28-layer body's weight read is shared across
the batch; `lm_head` is 1024 x 151,936 and is applied as N separate GEMVs, each
streaming the whole 158 MB quantised matrix -- 1.26 GB/step at N=8 against the
body's ~446 MB read once. `perf` put `dotQ8_0_AVX512` at **32.03%** of cycles.
**This is a small-model-huge-vocab problem specifically**; do not reason about it
from the layer count. Prefill is flat at ~110 ms because the system prompt is only
~92 tokens -- there was never much to cache.

**THE FIX IS TO STOP COMPUTING LOGITS NOBODY READS.** A grammar constrains most
decode steps to a median of **10** admissible tokens out of 151,936, so the full
projection computes ~151,926 logits per sequence per step in order to mask them.
`GEMM::matvecQuantizedRows` projects only the admitted rows;
`LLMPipeline::schedulerDecodeStepRestricted` carries per-sequence candidate lists;
the service gathers positionally against its own candidate list. lm_head's share of
cycles fell **32.03% -> 6.19%**, and the body's VNNI kernel is now 39.56% -- already
the 8x8 multi-register path, so near-optimal.

**IT IS AN IDENTITY, NOT AN APPROXIMATION, and only under an argmax policy.** The
caller checks all four of `Sampler::sample`'s pre-argmax transforms are no-ops
(logit bias, repetition, frequency/presence, DRY) before using it. Candidates are
gathered in ASCENDING id order, which is what makes the tie break identical:
`std::ranges::max_element` returns the FIRST maximum, so both paths resolve a tie to
the lowest admitted id. **Exact only while the admitted maximum is FINITE** -- if
every admitted logit is -inf or NaN the masked full argmax returns token 0, which
the mask had just disallowed, while the restricted path returns an admitted
candidate. Where they differ the restricted path is the one honouring the
constraint; neither state is reachable from a healthy forward pass.

**ORDERING IS LOAD-BEARING AND GOT IT WRONG FIRST.** A mask is only current once
`accept(consumed)` has advanced the automaton for the token being consumed, so the
mask must be computed AFTER the accept and BEFORE the projection. The first wiring
read the mask one step stale; the grammar then rejected the chosen token and dropped
itself, and the engine returned a refusal. Only the automaton advance was hoisted
ahead of the forward -- the position and context pushes stay where they were, which
is what keeps the KV indexing and RoPE positions identical.

**THE FIRST FIGURE WAS THE SYNTHETIC BEST CASE.** 1.58x at N=8 was measured with
eight copies of ONE utterance, which synchronises every sequence into the same
grammar state on the same step. Re-measured with eight DISTINCT utterances, two of
them under-specified so they get a clarifying question and never enter `<params>`
(25%, deliberately heavier than production's ~7.6%), arms interleaved over three
rounds:

| arm | median wall | range |
| --- | --- | --- |
| restricted OFF | 6.28 s | 6.26 - 6.30 |
| **restricted ON** | **4.07 s** | 4.03 - 4.12 |

**1.54x at N=8 mixed**, one sha across both arms, 0 of 8 rows differing. So the
synthetic batch overstated it by 0.04x, not by an order: the lm_head cost is per
(sequence, step), and six constrained sequences each save their own full projection
whatever the other two do. The 2.2 s effect is ~25x the run-to-run spread.

**THE HARNESS IS `scripts/measure_restricted_projection.py`, AND ITS FIRST RUN SAID
0.99x.** A leaked engine was still bound to its port with 5m48s of CPU in 131s
elapsed; engines bind `SO_REUSEPORT`, so the kernel split requests between it and
each freshly booted engine and both arms were partly served by the same binary --
and because the stale engine answered the readiness probe INSTANTLY, timing began
before any new engine had loaded. Only **one of six boots** logged its own parsed
switch. **A probe asking "did someone answer this port?" cannot tell your engine
from any engine.** It now REFUSES: zero engines and a free port before each boot,
then it waits for THAT engine to log both its parsed arm and `model is LOADED`,
asserts it is the only engine alive, and waits for the process to be gone on
teardown rather than sleeping. Hardening it turned 0.99x into 1.54x on identical
code. **A null result is as easy to believe wrongly as a positive one** -- 0.99x
agreed with a review's standing objection, which is the hardest kind of
contamination to catch.

**TWO GUARDS CAME FROM AN ADVERSARIAL REVIEW (Gemini 3.8 Flash High via `agy`), and
one of them was a latent crash.** `forwardBatchRestricted` had no CUDA check, so a
GPU batch would return FULL-WIDTH logits, pass the caller's `logits.size() ==
active.size()` count check, and index a ~10-element candidate list with a vocabulary
index. sensen refuses a GPU-served batch now; the service additionally checks each
restricted row's WIDTH against the candidate list it is indexed by, which closes the
class without enumerating backends. **That width check is UNREACHABLE on this build
and is marked so in the code** -- kept for the reason the `guess` grounding exemption
is kept, not as live coverage. The review also found `MORTGAGE_RESTRICTED_PROJECTION`
compared case-sensitively, so `False` and `OFF` both read as ON; it is
case-insensitive now and LOGS what it parsed at boot, which is what makes the
remaining "unrecognised defaults ON" choice defensible.

**`matvecQuantizedRows` WAS A CLIFF AND IS NOW THREADED.** `matvecQuantized`
spreads the matrix across `threadCount()` workers while the row version looped on
the calling thread, and its caller loops over sequences serially -- so a wide
candidate set lost the thread pool outright. The review proposed a threshold; a
threshold needs a tuned crossover constant, and threading the row set means there is
none. **The parallel branch is unreachable from this engine's workload** (median 10
rows is below the 32-row floor), so `test_llq_weight_store` forces the discriminator
itself via `setThreadCount` and requires bit-identity on both branches.
Mutation-checked to a single failing check: halving the parallel range fails only
"parallel (8 threads), wide set", while "parallel, narrow" still passes -- the
positive control proving the floor really does send a 10-row set down the serial
path. 97 -> **114 checks**.

**8-BIT KV CACHE WAS ALREADY ON, which is the answer to "use the paged attention kv
8 bit cache".** `SENSEN_KV_DTYPE` **defaults to Q8**, parsed once per process into a
function-local static, so it applies to BOTH assistants. An A/B of unset against
`q8` is therefore Q8 against Q8 -- a vacuous comparison, correctly reported as
UNMEASURED rather than as a pass. Its control is sound: `raw_exact` reproduced
**414/560** exactly. A real 8-bit-vs-16-bit accuracy gap needs the control arm
pinned to `fp16`, and no run here has done that. **Flash attention is likewise
already present on CPU:** `compute_attention_paged_flat` does the running max,
`exp(m - m_new)` rescale and online-softmax numerator, tiled over paged KV blocks;
only `lowbit_flash_attention.cppm` (sub-8-bit q4/q5/q6 KV) is CUDA-gated.

**NOT DEPLOYED.** Everything above is local. `MORTGAGE_ASSISTANT_MAX_CONCURRENT`
4 -> 8 is free and measured at ~12% (4.36 -> 3.84 s at N=8) and is worth bundling
with the engine; `numReplicas` 2 -> 4 costs money and is an owner decision.

### 27 of 27 reachable, verified end to end on 2026-09-05

| operation | production value | independent check |
| --- | --- | --- |
| `ComputeRate` | `0.004683340486983064` | closed-form rate fitting the payment, 5.62%/yr |
| `ComputePeriods` | `359.955447133832478720` | `-ln(1 - PV*r/PMT)/ln(1+r)` = 359.9554 |
| `ComputeDepreciation` | `5017.948717948718` | `(199400 - 3700)/39` exactly |

### All 27 reachable: the three stragglers, and why NONE of them was compute

`ComputeRate`, `ComputePeriods` and `ComputeDepreciation` were the last three
unreachable from the app. **Not one was blocked by arithmetic.** Each is a
handful of scalar flops that already runs on CPU in microseconds; what blocked
them was a CONTRACT mismatch and a GROUNDING refusal. Nothing here would be
changed by SIMD, by more cores, or by a GPU — and an earlier note in this file
saying they "stay unreachable until the corpus carries the sign, which needs a
retrain" was superseded the same week and is wrong. **The retrain would only
have changed what the MODEL EMITS; the serving layer can translate instead, and
does.**

**Compute was never the bottleneck, and it is worth stating with a number.**
Measured against production: all three return in **~71 ms**, of which the
arithmetic is one Newton solve (at most 100 iterations of three flops), one
log-ratio, and one subtract-and-divide. Effectively all of that is network,
TLS, Envoy and gRPC framing. There is nothing here for SIMD, more cores or a
GPU to do — sensen already vectorises where vectorising pays (the 0.6B
assistants decode on CPU through `sensen.cpu_features`), and none of these
three operations has a vector in it. **A reachability failure that looks like
a performance problem is neither; check what the layer REFUSED before asking
what it computed.**

- **`ComputeRate` / `ComputePeriods` — the TVM sign convention.** Both solve
  `PV*(1+r)^n + PMT*annuity(r,n) + FV = 0`, which with `FV = 0` has a root only
  when `PV` and `PMT` OPPOSE. A person says "$1,275,100 loan, $7,751.77/month"
  and so does the corpus, so the assistant was handing back parameters the RPC
  it NAMES refuses — an inconsistency inside our own system, since this
  service's whole contract is "the name of a Finance RPC plus that RPC's own
  parameters". `mortgage_verification.cppm::tvm_payment_needs_sign_flip` decides
  it and `mortgage_assistant_service.cpp` applies it to the OUTGOING params.

  **A translation, not a repair**, and the difference is that exactly one
  reading is admissible: the balance equation is HOMOGENEOUS, so flipping
  either leg gives the identical answer — measured, signing the payment and
  signing the present value both return `0.004683340486983064`. Same-signed
  with `FV = 0` has no valid reading at all, so nothing legitimate is being
  reinterpreted. Scoped to `FV == 0`, because a savings goal is legitimately
  same-signed.

  **The ENGINE still refuses, deliberately.** `check_tvm_solvable` is unchanged:
  the Finance service is a public API whose convention is documented, and
  `nest-egg-loan` — checked, in the other repository — **already sends
  `payment: -payment.value` at every call site**. So the engine is right, the
  client follows it, and only the corpus did not. That is what settled where the
  fix belongs.

- **`ComputeDepreciation` — a field the chosen METHOD never reads.**
  `DepreciationRequest` is one message serving four methods, and `finance.proto`
  restricts six of its eight fields in comments no consumer can see. G2b
  requires every declared field, so the model fills slots the method discards
  and grounding refuses the invented value: measured live, a straight-line
  request refused on `"factor" = 3`, where 2.0/3.0/1.5 all return
  `5017.9487179487178`. `kVariantInertFields` is the per-enum-value form of
  `kOperationExcludedFields`, and the service drops on it.

  **DERIVED FROM THE FUNCTION SIGNATURES, NOT FROM PROBING, and that caught a
  real error.** A probe varying one field at a time reported `salvage` INERT for
  `DECLINING_BALANCE`. It is not — `sensen::ddb` reads it twice, as the
  `cost <= salvage` guard and as the per-period floor — and the probe only
  looked at an early period where the book value sits far above it. Dropping it
  would have changed the answer for a late period. Mutation-checked in exactly
  that direction.

### MACRS served an unsupported class as ZERO

Found while building the depreciation table. `sensen::macrs` returned `0.0`
BOTH for "no charge in this year" and for "I have no table for that class",
which is unanswerable at the call site. Measured on production: 3/5/7/10-year
classes were correct throughout, and **15-, 20-, 27.5- and 39-year all came
back `{"value":0}` with a 200 OK.** A spot check using the common classes could
not have seen it.

15 and 20 are now in the table — standard Publication 946 half-year 150%
declining-balance rows, and **every table is asserted to sum to the whole
cost**, because a dropped or mistyped row shows up as a plausible charge in
some year rather than as an error. The two REAL-PROPERTY classes are REFUSED
rather than approximated: both use the MID-MONTH convention, whose first and
last years depend on the month placed in service — an input this message does
not carry, so a half-year table for them would be wrong by up to eleven
twelfths of a year's charge in both directions.

### Sweeping all 27 operations through the live chain, and what it found

`ComputeXirr` was found by probing three utterances. That is sampling, not
measurement, so on 2026-09-03 all **27** operations were run end to end against
production: one holdout utterance each from `val.jsonl`, through
`ParseOperation` with the partner key, then the resulting params dispatched to
the `sensen.finance.Finance` RPC the model named.

**24 of 27 complete. Three did not, and two were real defects.**

| operation | symptom | verdict |
| --- | --- | --- |
| `ComputePeriods` | **200 OK, `-119.70` periods** for a 30-year loan | wrong answer, fixed |
| `ComputeAmortizationBatch` | `"extra_payments" = 0 does not correspond to anything` | 100% refused, fixed |
| `ComputeDepreciation` | model emitted `factor = 3` where gold is 2.0 | model error; refusal is correct |

**The harness was wrong first, and saying so matters more than the fix.** The
first pass reported 22/27, with `ComputePayment` and `ComputeAmortization`
returning clarifications. Both are MULTI-TURN rows — "redo it for $274,500",
"what if I pay $750 more a month?" — and the extractor had taken the LAST user
turn, dropping the request that states the numbers. **129 of 600 holdout rows
are multi-turn.** `ParseRequest` carries `prior_clarification` and
`prior_question` for exactly this, and re-running with the turn roles right
moved 22 → 24. The model was behaving correctly and the measurement was not;
a harness bug reads exactly like a model bug.

### A 30-year mortgage served as MINUS TEN YEARS, with a 200 OK

`ComputeRate` and `ComputePeriods` both solve
`PV*(1+r)^n + PMT*annuity(r,n) + FV = 0`. With `FV = 0` that has a solution
only when `PV` and `PMT` have OPPOSITE signs — you borrow and you pay back.
The corpus emits BOTH POSITIVE, because "$1,275,100 loan, $7,751.77/month" is
how a person says it.

The two failed in opposite directions and only one was safe — **the same shape
as the XNPV bug above, on a different pair of operations:**

| | same-signed input | why |
| --- | --- | --- |
| `ComputeRate` | FAILED_PRECONDITION, `Newton-Raphson solver failed to converge` | true of the solver, useless to the caller |
| `ComputePeriods` | **200 OK with `-119.702968202252976128`** | a closed form has no solver to fail |

Measured against production. The answer is **359.955** — `-ln(1 - PV*r/PMT)/ln(1+r)`
to six figures — so a 30-year mortgage came back as minus ten years with
nothing in the response flagging it. Signing the payment returns
`359.955447133832478720`.

**The seed was the first suspect and was innocent.** `ComputeRate`'s `guess` is
dropped by the exclusion above, so the obvious hypothesis was that the engine's
default seed failed. It fails identically at 0.005 (the gold), 0.001, 0.01 and
0.1 — *no* seed converges, because no root exists. **Check whether the answer
exists before blaming the thing that looks for it.**

`check_tvm_solvable` refuses both, naming the convention.

- **Refused, never repaired.** Negating `payment` would answer the question the
  caller probably meant; this file's rule is that a repair with a plausible
  alternative reading is a guess wearing an answer's clothes — the same reason
  an inverted P&L matrix bound is refused rather than swapped.
- **Scoped to `FV == 0`, so it is not a sign heuristic.** With a non-zero
  future value the balance CAN hold with `PV` and `PMT` on the same side — a
  savings goal is exactly that shape — and a test asserts that case is
  admitted.
- **`ComputePeriods` also refuses a non-positive RESULT, and that is not
  redundant.** The formula has no solver to fail, so every other route to a
  meaningless term arrives as a number: a payment smaller than the first
  period's interest passes the sign rule and still never retires the loan.
  With the sign rule mutated out, the post-check still turns `-119.70` into a
  refusal — it is the safety net, and the pre-check is what makes the message
  useful.
- **`ComputePayment`, `ComputePresentValue` and `ComputeFutureValue` are
  untouched.** They EVALUATE a closed form rather than solving one, and their
  signed output IS the convention — `ComputePayment` returning `-3210.56` is
  correct and documented above.

Both operations stay unreachable from the app until the corpus carries the
sign, which needs a retrain. Turning a wrong answer into an honest refusal is
the same trade the XNPV fix made, and the same direction.

### The batch's plural convention fields, missed when the singulars landed

`ComputeAmortizationBatch` takes parallel arrays. `extra_payments` and
`pmi_rates` are the per-offer spellings of `extra_monthly_payment` and
`pmi_annual_rate` — **both singulars were exempt at 0 and neither plural was.**
A comparison utterance never mentions extra payments or PMI, so the model
correctly emits `[0, 0]` for both and every batch request was refused on
`"extra_payments" = 0 does not correspond to anything in the request`.

Exemption is per ELEMENT, which is what keeps it safe: `[0, 0]` is two exempt
zeros and `[0, 250]` must still ground the 250 — asserted in both directions,
including that the same `[0, 250]` passes once the utterance states the $250.
No corpus change and no retrain: the gold was already right.

**Three sweep-the-class misses in one day** — `guess` on two operations, the
two batch plurals, and `dates_to_seconds`' missing conversion. Each was a rule
applied correctly to one member of a family and never carried to the rest.

### `ComputeXirr` was 100% unreachable, on one invented constant

Measured against the live ingress on 2026-09-03, with the issued partner key.
Three dated-IRR utterances, three refusals, all identical:

```
"guess" = 0.25 does not correspond to anything in the request
          (the nearest figure you gave is 349)
```

`ComputeIrr` parsed. `ComputeRate` parsed. Only the dated sibling was dead, and
it had been dead since it existed.

**The corpus teaches `guess: 0.1` and the deployed model emits 0.25.** Nothing
whitelisted 0.25, so grounding refused it — correctly, by the rule as written.
`kConventionValues` exempts a field at ONE EXACT VALUE, deliberately: "a
whitelist of constants, not a whitelist of fields", because a field-level
exemption cannot also catch a user who DID state a value the model then
mangled.

**That reasoning is sound for every field it governs and does not reach a
solver seed, because no utterance can state one.** There is no user statement
about a Newton starting point for grounding to protect, so every value the
model puts there is invented by construction — enumerating them is whack-a-mole
against a model whose emissions the corpus does not control, and it lost.
`guess` is now exempt as a FIELD (`kUngroundedFields`, one entry).

Two things keep that from being a hole:

- **Bounds still apply.** G5 runs in `translate()` BEFORE grounding is ever
  consulted — the ordering `tax_escrow_months` and `loan_term_years` already
  document — so `guess` is still `SlotKind::Rate` and still refused if it is
  negative or above the 30% band. Exempt from appearing in the TEXT, not from
  being a rate.
- **A seed selects a root; it does not state one.** The documented dangerous
  failure — `present_value = 304000.00` on a 495,000 utterance, pricing a
  different loan — has no analogue. A bad seed converges to the same IRR or
  fails to converge, and the engine refuses honestly when it does.

**The 30% cap on the seed is STRICTER than the engine, and that was accepted on
a measurement rather than an argument.** Bounding the seed does not bound the
answer: `ComputeXirr` on `{-1000, +5200}` one year apart returns **4.2** — a
420% IRR — from a seed of 0.1, and identically with the seed omitted. Newton
does not need to start near the root.

**It is also the sweep-the-class lesson again.** `ComputeRate.guess` was
excluded from being REQUIRED and its two semantic twins were missed:
`finance_service.cpp` dispatches
`guess == 0.0 ? xirr(values, dates) : xirr(values, dates, guess)`, so omission
means "the engine's own starting guess" on `ComputeXirr` and `ComputeIrr`
exactly as `RateRequest`'s comment says. The proto now states it on all three
messages, and both are in `kOperationExcludedFields` and the generator's
`OP_EXCLUDED_FIELDS`. `BondRequest.yield_guess` is the fourth seed in the file
and is NOT in the assistant's label space, so the class is fully swept.

**CORRECTION, same day: the EXCLUSION is the load-bearing half, and the commit
message shipping this said the opposite.** It claimed "exclusion alone would
have fixed nothing" — reasoned from the verifier, where exclusion only stops
G2b REQUIRING a field and an emitted one is still grounded. That is true of the
verifier and false of the system, because
`mortgage_assistant_service.cpp` DROPS an excluded field **before** building
`verifiable.fields`, so it never reaches the verifier at all:

```cpp
if (mv::operation_excludes_field(operation, key)) { continue; }
```

Its own comment says why — *"Forwarding that seeds the solver with garbage.
Absent is what the proto asked for, and only this side can guarantee it."*
Confirmed by observation across the deploy: `guess = 0.25` appeared in the live
refusal before, and after the deploy `ParseOperation` returns no `guess` key at
all while `ComputeXirr` answers 20.2%, 9.0% and 10.3% on the three utterances
that were refused. **Reading one layer's rule and not the layer that calls it
is the same mistake this file records against `last_applied`, the LIVE badge
and Railway's SUCCESS.**

So the grounding exemption is UNREACHABLE from the service today — all four
operations that declare `guess` now exclude it. It is kept deliberately, and
the reason is a property rather than a hedge: *a solver seed is ungroundable by
construction* is true of the verifier as a library, `test_mortgage_verification`
asserts it against the verifier DIRECTLY rather than through the service, and
the next operation that declares a seed the engine genuinely needs FORWARDED
would otherwise land back here. Do not read it as live coverage of the
production path; the exclusion is what covers that.

Gated by `test_mortgage_verification` (120 checks, 11 new), including the exact
production value 0.25, an arbitrary 0.1734, a negative seed still refused, the
30% edge, and a corrupted `values` on the same request still refused — so the
exemption is proven not to license its neighbours. Mutation-checked: removing
the field exemption reproduces the live message verbatim, `(the nearest figure
you gave is 349)`, and fails 5 checks.


### "20% down" was priced as a 20% interest rate, and the gate said Proven

Reported from the app as "ParseOperation ignores the down payment", which is
true and is the less serious half. Probing four phrasings through the live
ingress on 2026-08-29 found this on the same utterance:

```
"amortization schedule for a 500000 home with 20% down at 6.5% for 30 years"
-> ComputeAmortization{annual_rate: 0.2000, loan_amount: 500000.00, ...}   200 OK
```

The model read the DOWN PAYMENT as the interest rate and discarded the stated
6.5%, and G3 admitted it because **20 -> 0.20 is an ordinary M2 candidate for a
rate slot**. A real field, a parseable value, every bound satisfied, and a 20%
mortgage priced. Grounding is per-field, so nothing asked WHICH percent.

**THE APP'S SUGGESTED FIX WOULD HAVE MADE IT WORSE, and the reason generalises.**
"The parser should emit `present_value = price - down`" was the right diagnosis
and, on that engine, would have turned a wrong answer into a REFUSAL: every
admissible map was UNARY, and 400000 appears nowhere in the utterance. That is
the "squeezed from both sides" failure this file records three times. **When a
client proposes a model change, check what the VERIFIER admits before agreeing.**

Two rules, pulling opposite ways, which is why they shipped together:

- **M0** — a percent the LEXER tagged as naming a down payment may not ground a
  **Rate** slot. Scoped to Rate and NOT Ratio: `down_payment_percent` on
  `ComputeClosingCosts` is a Ratio slot where 0.20 is exactly right. The same
  literal is correct in one slot and dangerous in another, which is why this
  could never be a magnitude heuristic. The existing closing-costs control,
  whose utterance says "10% down", is the regression guard.
- **M9** — the only BINARY map: `a - b` and `a x (1-p)` for a Money slot named
  `present_value` or `loan_amount`. Bounded deliberately — two field names, a
  literal the lexer already tagged, and a FALLBACK after every unary map fails.
  It adds exactly one candidate on the failing utterance, and a test asserts
  that a difference which is NOT a down payment stays ungrounded.

**The overflow guard I wrote first was wrong in the direction that hides
itself.** `p * pct` for a 500,000 house is 1e37 against a 1.3e36 ceiling, so it
rejected every realistic case and admitted only tiny ones — a guard that looks
conservative and is actually a silent feature-off switch. Splitting the multiply
into whole and fractional parts peaks at ~2e31 and needs no guard.

Both halves mutation-checked: deleting M0 reproduces the production symptom
verbatim (`Proven/None` on the 20% mortgage), deleting M9 reproduces both
refusals with their live message text.

**The corpus half is written and NOT retrained** —
`make_down_payment_extraction`, weight 0.045, both spellings, and six checks
pinning every spelling it emits against the lexer's word list (two lists, two
languages, two directories, nothing else connecting them). Until the retrain
runs on the GPU server the model still emits the gross price.

**THE "HONEST REFUSAL" HALF OF THAT CLAIM IS NO LONGER TRUE, AND IT FAILS IN THE
WRONG DIRECTION NOW.** This sentence read *"the live outcome for '500k with 20%
down' is an honest refusal naming the rate the user actually stated — the
direction to fail in"*. Measured against production on 2026-10-05:

```
"amortize a 600000 house with 20% down at 6.5% for 30 years with 0.8% PMI"
-> loan_amount = 600000, original_home_value = 600000, pmi_annual_rate = 0
                                                                   200 OK
```

**The down payment is not applied and the stated PMI is silently zeroed.** A
borrower who put 20% down is shown a schedule for a loan 25% LARGER than
theirs, and the mortgage insurance they asked about is dropped rather than
refused. Nothing in the response says either thing happened. That is a wrong
answer, not the refusal this paragraph promised.

It is the same per-field blindness, with M9 now making it worse rather than
better: 600000 grounds `loan_amount` by M1 identity because the user DID say
600000, so the gate has no basis to object, while the M9 candidate 480000 that
exists for exactly this shape simply goes unused — the model never names it.
`original_home_value` taking the same 600000 is a second, quieter error, since
`finance.proto` says of that field *"PMI drops off against this, not the loan"*,
so the schedule starts at 100% LTV where the borrower is at 80%.

**ALL THREE OF THOSE DEFECTS ARE GONE AS OF THE RETRAIN, measured against
production on 2026-10-05 after deployment `3c4baf0c`:**

```
"amortize a 600000 house with 20% down at 6.5% for 30 years with 0.8% PMI"
-> loan_amount 480000, original_home_value 600000, pmi_annual_rate 0.008
                                                            LTV 80%, 200 OK
```

So the down payment IS applied (600000 x 0.80), the property value is the price
rather than the loan, and the stated PMI is carried rather than zeroed. **The
paragraph above is kept because its DIAGNOSIS is what the retrain was aimed at**
-- `make_down_payment_extraction` was written for exactly this shape and this
file recorded it as "written and NOT retrained" -- and because the reasoning
about why a verifier rule could not have closed it is still correct and still
worth not re-litigating. What is no longer true is the "live outcome" it
reports and its closing sentence that the retrain "is a GPU-server task": it
ran. Do not quote the 600000/600000/0 row as current.

**The control that says it WAS the MODEL and not the serving layer:** stating the
two figures separately was answered correctly even before the retrain —

```
"amortize 480000 at 6.5% for 30 years, house is worth 600000, PMI 0.8%"
-> loan_amount = 480000, original_home_value = 600000, pmi 0.008   LTV 80%
```

and `"600000 home, 120000 down"` is an honest refusal on `loan_amount`. So the
defect is confined to a down payment expressed as a PERCENTAGE of a stated
price, which is precisely what `make_down_payment_extraction` was written to
teach and what has not been trained. **Do not reach for a new verifier rule
here:** the gross figure is genuinely stated, so any rule tight enough to
refuse it would have to refuse a legitimately stated loan beside an unrelated
percentage. The retrain is the fix, and it is a GPU-server task.

**`ComputeXnpv`/`ComputeXirr` DATES: DAYS ON THE WIRE, SECONDS IN THE ENGINE,
and until 2026-09-03 nothing bridged the two.** `financial.cppm`'s
`xnpv`/`xirr` divide by `31536000.0` — the comment says "Unix timestamp seconds
as date proxy" — while `finance.proto` documents `dates` as "day offsets from
an arbitrary common epoch". A factor of 86400, with no conversion anywhere.

The two operations failed in opposite directions, and only one was safe:

| | with day-numbers | why |
| --- | --- | --- |
| `ComputeXirr` | REFUSES, `Newton-Raphson flat derivative` | every `year_frac` collapses to ~0, so the derivative vanishes |
| `ComputeXnpv` | **200 OK with the UNDISCOUNTED SUM** | it is a plain sum; `pow(1+r, ~0)` is 1, so nothing is discounted |

Measured 2026-09-01: values summing to 1000 returned `999.9954`. Nothing in
that response says the discounting did not happen.

**COUNTING THE ARTIFACTS IS WHAT DECIDED THE FIX, and the first answer was
wrong.** On 2026-09-01 this was read as "the corpus is in the wrong unit", and
a span guard was shipped to `sensen::check_dated_span` refusing anything
spanning under one day OF SECONDS — which is correct for the library and made
the documented wire contract unusable. Four artifacts describe this field and
**three of them speak days**:

| artifact | unit |
| --- | --- |
| `finance.proto` `DatedCashFlowRequest` | days |
| `mortgage_verification.cppm` — `SlotKind::DayOffsets`, `kMaxDayUnits` 36,525 | days |
| the training corpus — "after 372 days" labelled `372.0` | days |
| `sensen::xnpv`/`xirr` | **seconds** |

The engine is the outlier, and it is a general-purpose library whose callers
hold real timestamps. So the WIRE stays in days and
`finance_service.cpp::dates_to_seconds` bridges once, at the service.

**Moving the wire to seconds would have cost a retrain and bought a worse
contract.** The assistant reads "after 372 days" and would have to emit
32,140,800 — a number the user never wrote, which is exactly the
label-not-derivable-from-its-input defect the grounding gate exists to refuse,
and which this file has already paid for three times. It also needed a ×86400
map added to a gate whose entire value is that it is small enough to read.
Days on the wire needed no corpus change, no verifier change and no retrain,
and it made the 213 existing `ComputeXnpv`/`ComputeXirr` corpus rows CORRECT
rather than regenerable.

**The 224-row note that said those rows were ungroundable was STALE, and it was
the thing arguing against the cheap fix.** It described a generator that said
"after 14 months" and derived a day grid at 30.44 days per month. Commit
`38730dd` rewrote that template to say "after 372 days" and label `372.0`, so
the literal is DAYS-tagged and grounds under M1 with no new map.
`test_mortgage_verification` has asserted exactly that on "after 349 days" the
whole time. **A stale comment recording why something is impossible is worse
than no comment: it is the one a reader trusts instead of measuring.**

**Both unit errors are now refused, in the caller's own unit, and the ranges do
not overlap** — which is what makes this a discriminator rather than a
magnitude heuristic. The longest schedule anyone discounts is a hundred years,
36,525 days; the shortest span a SECONDS grid can have is one day, 86,400.
Under one day nothing discounts; over 36,525 the caller read sensen instead of
the proto. Both bounds are stated in days, in one function.

Four details are load-bearing:

- **A lone cash flow is exempt from both.** It sits at t=0 and its present
  value IS its face value; refusing it would break a legitimate call to buy
  nothing.
- **The extent is max-minus-min, not last-minus-first**, so an unsorted vector
  is judged on what it actually spans.
- **`sensen::check_dated_span` stays, and is now UNREACHABLE from the service
  by construction** — a span of at least one day is at least 86,400 seconds,
  which is exactly its threshold. It is the library's own guard for direct
  callers, and the backstop that catches this conversion being dropped again.
  The mutation arm proves it: deleting the `× 86400` makes it fire.
- **The refusal names BOTH units** — what the field takes and what the caller
  appears to have sent. `xirr`'s old "Newton-Raphson flat derivative" was true
  of the solver and useless to the caller.

Gated by section 25 of `test_finance_service_validation` (11 checks), including
a training-corpus row sent exactly as the model emits it and checked against
the closed form, which is the one assertion written in the model's units rather
than the test's. Mutation-checked with `CCACHE_DISABLE=1`: deleting the
conversion reproduces the production symptom and fails six checks.

**Two other files were sending seconds and passing, which is how the unit
stayed undecided for so long.** `smoke_client.cpp` built its `ComputeHomeNpv`
cross-check grid at `31536000/12` per month and three validation checks used
`31536000.0` for one year. Both are now in days. The identity
`NPV(IRR) == 0` is SCALE-FREE, so it held against either unit as long as the
reconstruction and the request agreed with each other — it could never see
whether they agreed with the ENGINE. **An identity that survives a unit change
is not a unit test.**

**That mutation check silently passed THREE TIMES before it was believed**, and
the reason is in the build, not the code. See the ccache note under Build
Commands: `CCACHE_DISABLE=1` is required for any mutation check that edits a
module interface, because ccache hashes a consumer's SOURCE TEXT and not the
BMI it compiles against.

**`map<string,string>` ALSO MEANS A REPEATED FIELD ARRIVES AS A STRING, and
that broke four operations for as long as they existed.** The assistant has
nowhere to put a list: every value in `FinanceParams.params` is a string, so a
`repeated double` comes back as `values = "[-1000,1000,...]"`. A client passing
the map through verbatim -- which is the documented, correct handling for money,
and what `nest-egg-loan` did -- gets

```
values: invalid value "[-1000,1000,...]" for type TYPE_DOUBLE
```

so `ComputeNpv`, `ComputeIrr`, `ComputeXirr` and `ComputeXnpv` could be parsed,
grounded and dispatched and still never compute. `ComputeIrr` was routable from
the app the whole time and had never once worked. Fixed client-side on
2026-09-01 by unwrapping a JSON-array string for a repeated field at the one
seam that knows the declared wire type, upstream of the native-vs-gRPC-Web
split so both transports send identical bytes.

**The failure is invisible from either end.** The model's output is correct for
the contract it was given, the engine's refusal is correct for the bytes it
received, and only the seam between them is wrong -- which is why neither the
assistant contract test nor the client unit test could see it, and why the gate
that found it had to span parse -> route -> compute -> summarise in one test.

**A BYTE-IDENTITY GATE IS INVALID ON THIS RESPONSE, and it looks exactly like
the SGEE misrouting defect when you use one.** `FinanceParams.params` is a
protobuf `map<string,string>`, and a map has no defined iteration order — the
JSON transcoder emits its six keys in hash-bucket order, which varies between
processes and between runs. Measured 2026-08-29: 24 identical requests across
three runs produced **three different aggregate SHAs and one distinct answer**
after canonicalising with `sort_keys=True`.

That matters because the re-promotion gate recorded further down this file is
byte-identity across repeated runs, and applying it here reproduces the exact
signature of the lease-surface bug — same total, different bytes each run —
against a queue that is working correctly. **Canonicalise before hashing, or
compare the parsed object.** The strategy assistant has no map field and IS
byte-stable, so the two assistants need different gates.


> **TWO THINGS BELOW ARE NO LONGER TRUE OF THIS REPOSITORY.** The mortgage
> assistant MOVED to nest-egg-loan (Railway service `mfv-assistant`) in 2026-10
> and nothing here serves it, so it is not "in the same process"; and it is now a
> ~1M-parameter custom encoder, not a fine-tuned Qwen3-0.6B. Its model, training
> and serving chain are documented in that repository's
> docs/MODEL_TRAINING_AND_INFERENCE.md. What follows is the record of the
> superseded generation, kept for traceability.

A **second, different** fine-tuned Qwen3-0.6B, serving
`mortgage.assistant.MortgageAssistant` in the same process. It turns a
plain-English mortgage / time-value-of-money request into **the name of a
`sensen.finance.Finance` RPC plus that RPC's own parameters**. It computes
nothing; the Finance service runs the operation it names.

It reads `MORTGAGE_MODEL_PATH` and deliberately does **not** fall back to
`MODEL_PATH` — that names the STRATEGY weights, and loading them here puts a
model trained on option spreads behind a mortgage contract. One model, both, or
neither is a supported image.

Two things to hold on to before trusting its output:

- **THE MODEL OF RECORD IS v20, AND THIS LINE SAID v18 UNTIL 2026-09-29.** The
  v18 promotion below is real and stays as history; what was wrong is the claim
  about the PRESENT. Measured the way this section itself prescribes — in the
  container, not from a variable and not from a local pin:

  ```bash
  railway ssh --service options-calculator-backend -- sha256sum /app/model/mortgage-assistant.gguf
  # -> e885c57b0ca139476fd86c34694c9a130ceaba10335211ab4c15cfbf9dfa6024
  #    == backend/models/mortgagefv-assistant-v20-q8_0.gguf, staged 2026-09-27
  ```

  `MORTGAGE_MODEL_SHA256` on the Railway service agrees, and v18's recorded
  `a4439a6b…` matches `mortgagefv-assistant-v18-q8_0.gguf` — a real file, just
  not the deployed one. The strategy model is `eab97cf531b0…`.

  **THIS FILE ALREADY CONTRADICTED ITSELF, which is the tell to look for.** The
  section "A TAG IS A KIND, NOT A FIELD" measures "v20 Q8_0 through the real
  `ParseOperation`" — so one part of the document had moved to v20 while this
  headline still said v18. Two copies of one fact in one file, disagreeing, is
  the same defect as the four label-space tables and `ALLOWED_OPERATIONS`' fifth
  copy in another repository; being in the same file does not make it one copy.

  This line has now been stale three times over — it recorded v12 as of
  2026-08-28 while production served v15, then v18 while production served v20.
  The rule it states is right and keeps being proved by its own violation: the
  local `config/.env` pin is NOT evidence of what production runs (it was found
  matching v2 while Railway served v15), and neither is this sentence. **Only a
  checksum taken inside the container is**, and every promotion must re-read
  this line as part of the procedure rather than only appending a new table.

  All three models scored on the SAME holdout:
  `agent/dataset/data_mortgage/val.jsonl`, sha256 `849e8a349a2470b6...`, 600
  rows scored, 558 with params gold, 0 errors, one engine asserted on `:50051`,
  through the real `ParseOperation` RPC on the Q8_0 GGUF (`eval_grpc_mortgage.py`):

  | model | raw_exact | served_exact |
  | --- | --- | --- |
  | v15 (deployed) | 375/558 | 368 |
  | v17 | 405/558 | 387 |
  | v18 (promoted) | 411/558 | 393 |

  Paired exact-binomial McNemar:
  - **v15 vs v18 raw:** gained 36, lost 72, net −36 for v15, **p = 0.0007 REGRESSED** (v18 net +36)
  - **v15 vs v18 served:** gained 40, lost 59, net −19 for v15, **p = 0.0699**
  - **v17 vs v18 raw:** net −6 for v17, **p = 0.5811** (no significant change)
  - **v17 vs v18 served:** net −6 for v17, **p = 0.5446** (no significant change)

  So v18 **SIGNIFICANTLY beats the model that was deployed** (v15), and does **NOT
  significantly differ from v17** (which was never deployed).

  Per-operation, v15 → v18 raw:
  - `ComputeRentalCashFlow` **+30** (v15 could not serve it at all)
  - `ComputeDetailedAmortization` **+13**
  - `ComputeFutureValueDetailed` **+8**
  - `ComputeRentVsBuy` **+7**

  **The one regression direction v17 → v18, stated honestly:** `ComputePayment`
  51/62 → 33/62 raw, and `ComputeRefinance` 31 → 26. Against v15 this is not a
  regression; it is recorded because it is real and because a future retrain
  should watch it. **Update (2026-09-16):** the `ComputePayment` regression was
  **substantially this missing question rather than lost capability**. Asking
  means turn two now carries a real `prior_question`, so the model finally sees
  the two-turn shape the corpus trained it on. That recovered `ComputePayment`
  from 33/62 to **48/62** (above v15's 43 and near v17's 51).

  **Clarification rows:** BOTH v17 and v18 were near-zero on clarification rows
  (`asked_ok` 1/90 for v17 and 0/90 for v18; v15 asked on 15/90 like-for-like
  on `849e8a349a2470b6`, where an earlier quoted 32/89 was measured on a
  different holdout and is incomparable). Only a retrain restores the model's
  own asking. **This regression is NO LONGER OPEN:** it was fixed in the serving
  layer without a retrain on 2026-09-16. The serving layer already knows which
  field is missing because it just refused on it, restoring asking when it
  should from 0/90 to **49/90** on v18, lifting raw 411 → **428/558** and served
  393 → **413** (see "A field the user never stated is a question, not a refusal"
  below).

  **Promotion procedure executed exactly as `docs/MORTGAGE_MODEL_DISTRIBUTION.md`
  prescribes:**
  - Uploaded BESIDE v15 under its own key (`mortgagefv-assistant-v18-q8_0.gguf`).
    Upload took 18.9 s, 639,447,136 bytes.
  - Round-trip re-downloaded and re-checksummed (identical:
    `a4439a6be8b8ba8003b731076fc1e935372b574730d61bbc6f0e44d1aa210748`).
  - Rollback saved first and verified against the local v15 file, then pinned
    and deployed.

  **VERIFIED IN THE CONTAINER, not by a variable or a healthcheck:**
  ```bash
  railway ssh -- sha256sum /app/model/mortgage-assistant.gguf
  # -> a4439a6be8b8ba8003b731076fc1e935372b574730d61bbc6f0e44d1aa210748  /app/model/mortgage-assistant.gguf
  ```
  And functionally: a `ComputeRentalCashFlow` utterance now parses live,
  including `occupancy_rate 0.90` derived from "10% vacancy" (the complement
  map), which v15 scored 0 on.

  **The earlier promotion history, kept for the record:** v12 was promoted on
  2026-08-28 — QLoRA rank **64**, alpha 64, 4 epochs, on the grounded corpus. It
  measured **400/508 = 78.7% raw params exact-match** on a 543-row holdout
  proven disjoint from every training set involved. It replaced v6
  (`22c182e8…`), which measured **276/508 = 54.3%** on that same holdout: paired,
  v12 fixes **135** rows and breaks **11**. `ComputeRefinance` 9/38 → **38/38**,
  `ComputeDetailedAmortization` 23/48 → **48/48**, `ComputeHeloc` 27/30 →
  **30/30**, and `ComputeRentVsBuy` **0/18 → 8/18** — the previous model could
  not serve that operation at all. Sole regression: `ComputeDepreciation` −1.

  **RANK 16 WAS THE CEILING, and every earlier score in this file was measured
  against it.** Holding the corpus fixed and varying only the adapter:

  | r16 | r32 | r64 | r16 + grounded corpus | **r64 + grounded** |
  | --- | --- | --- | --- | --- |
  | 297/508 | 338/508 | 386/508 | 308/508 | **400/508** |

  Rank is worth roughly **eight times** what the corpus fix is worth, and it is
  not memorisation: `ComputePresentValue` goes **0/11 → 11/11** on nothing but
  adapter rank, with no convention involved and no corpus change. At r16 the
  adapter could not represent that distinction AT ALL. The "trade" recorded
  further down this file — gaining one operation while losing two — was one
  capability displacing another inside a saturated budget, and both recover
  with rank.

  **Two external reviews rejected this and were wrong.** The strongest
  objection — "emitting a static minus sign is rank-1, so forgetting a
  100%-consistent constant is not dimensional exhaustion" — is locally true and
  globally wrong, because the adapter budget is SHARED across all 27
  operations. A nine-minute retrain settled what an hour of reasoning did not.
  **Measure before arguing; the retrain is cheaper than the debate.**

  **EVERY COMPARISON ON THIS HOLDOUT FAMILY BEFORE 2026-08-28 IS SUSPECT.**
  Each corpus revision shuffles and splits independently, so a row that is val
  in one is TRAIN in another: **304 of 600** rows in the corpus-B holdout were
  byte-identical members of the older model's train split. That contamination
  SUBSIDISED THE OLDER MODEL — on the full set the newer one looked like a wash
  (p = 0.17); on the 277 clean rows it was ahead 45 to 21, p = 0.0043.
  `eval_grpc_mortgage.py --assert-disjoint-from` is repeatable, once per model
  being compared, and REFUSES by default rather than warning.

- **The legacy figure, kept for the history:** it measured 62.5% params
  exact-match (325/520) through the real RPC, on a
  holdout whose labels are POSSIBLE. **Quote that number, not the 27.8% this
  line carried until 2026-08-20, and not `evaluate.py`'s.**

  The 27.8% was never a property of the model. It was measured against a corpus
  in which `phrase_money` rendered `round(v)` into the utterance while the label
  kept `f"{v:.2f}"` — so a stated "$1,825" had to become `1824.51`, which is not
  recoverable from the input. Eight operations were a hard **0/98** for two
  independently trained models, which is what proves it is the data. Fixing the
  generator and re-scoring the SAME deployed weights, unchanged, moved them to
  49/98 and the pooled figure from 49.0% to **62.5%**; refusals fell 214 → 135.
  The model was always better than the number; the number was measuring an
  impossible target. See `agent/dataset/build_mortgage_dataset.py`'s
  `phrase_money` docstring and commit `c6bcc62`.

  This is the third time in this file that a score turned out to describe the
  harness rather than the model — after the strategy assistant's `llama-cli`
  phantom and the `evaluate.py` bf16 gap. **A low score is a hypothesis about
  the model; confirm it is not a statement about the measurement first.**
  `agent/train/evaluate.py` scores **transformers on the merged bf16
  intermediate** — an artefact that never ships — and reports 31.7% (59/186) for
  the same weights. What ships is the Q8_0 GGUF on sensen, and that is the 27.8%.
  An independent llama.cpp rollout on the same GGUF puts the raw-decode ceiling
  at 8/30, agreeing with sensen. Three harnesses, three denominators: cite which
  one produced a figure or the figure means nothing. This project has already
  eaten one unnecessary retrain from trusting the wrong harness (see the
  strategy-assistant `llama-cli` phantom above); the bf16-vs-Q8_0 gap is the
  same mistake wearing different clothes.

  That 25/90 is **post-`repetition_penalty` fix**. The same model on the same
  harness scored **0/90** before it — see item 4 of the strategy-assistant list
  above. A near-zero RPC score against a non-zero `evaluate.py` score is the
  signature of a serving-path defect, not a bad checkpoint; do not retrain on
  one.

  Its dangerous failure is a CORRUPTED VALUE — it emitted `5379.00` for a stated
  `5378.63`, which names a real operation, sits in a real field, parses,
  satisfies every bound, and prices a different loan. Nothing in the output is
  wrong on its own terms, so only the user's own utterance can falsify it.
- **`mortgage_verification.cppm` catches exactly that, and since `c873f9e` it IS
  wired into the serving path.** `mortgage_assistant_service.cpp` imports it and
  `ParseOperation` gates on the verdict: `Proven` is the only path to a
  `FinanceParams`, and `Unsafe` / `Indeterminate` refuse. Its five gates pass 72
  checks / 0 failures. Before that commit its only consumer was
  `test_mortgage_verification`, and `ParseOperation`'s own structural checks —
  which the test proves return Proven on `5379.00` — were all that guarded the
  RPC.

### Verified end to end against production, 2026-08-12

The whole mortgagefvcalculator.com backend path was exercised through the live
ingress. Envoy's `grpc_json_transcoder` covers all four services with
`auto_mapping: true`, so every RPC is reachable as
`POST /<package>.<Service>/<Method>` with a JSON body — which is how this was
checked without a browser, and how to check it again.

| check | result |
| --- | --- |
| `Finance/ComputePayment` (495000, 0.005625, 360) | `-3210.560578012665289866` |
| `ParseOperation`, anonymous | HTTP 403, code 7, the `kMortgageSurface` refusal |
| `ParseOperation`, partner key | HTTP 200 — the gate ADMITS |
| Both assistant models | LOADED at boot (see the model section above) |

The `ComputePayment` figure is the point of that first row: it is an exact
18-place `BigDecimal`, it matches the closed-form annuity payment computed
independently, and it matches the P&I the live site displays for its default
scenario. Three independent derivations of one number.

**The sign is NEGATIVE and the row is meant to be compared literally.** This
line recorded the magnitude until 2026-08-13, which reads as a mismatch the next
time anyone diffs it against a live call. `-3210.560578012665289866` is the
standard time-value-of-money convention — a payment against a positive present
value is a cash OUTFLOW, exactly as Excel's `PMT` returns it — and the site
displays the magnitude because a P&I figure is quoted unsigned. Re-checked
2026-08-13: the digits are identical to the recorded value and
`finance_service.cpp` has not changed since 2026-08-10, so the sign was dropped
in transcription rather than flipped in code.

**The admit direction was tested with the issued partner key**
(`config/keys/`, gitignored, `tier partner`, `scopes finance, assistant`,
origin-locked). Testing only the refuse direction proves nothing — a gate that
refuses everyone passes it.

**The verification layer earned its place on the very first admitted call.** The
model answered a 495000 utterance with `present_value = 304000.00`, and
`mortgage_verification.cppm` refused it:

> `"present_value" = 304000.00 does not correspond to anything in the request
> (the nearest figure you gave is 495000)`

That is the documented dangerous failure — a corrupted value that parses,
satisfies every bound, names a real field, and prices a different loan —
caught in production rather than in a test.

Two of three canonical utterances then parsed correctly:
`ComputePayment{rate 0.005000, periods 360, present_value 300000.00}` and
`ComputeAmortization{annual_rate 0.0450, term_months 180, loan_amount
200000.00}`. That is consistent with the documented 27.8% params exact-match:
expect refusals, and expect them to be honest.

### A false refusal, found in production and fixed

"Compute the future value of 1000 at 5% for 10 years" was refused with a message
that contradicts itself:

> `"periods" = 10 does not correspond to anything in the request (the nearest
> figure you gave is 10)`

`finance.proto` documents `rate` as PER-PERIOD and `periods` as a count of those
same periods — the pair is only meaningful together. The grounding gate checked
them **independently**: the rate grounded against any cadence in M3
`{1,2,4,12,26,52}`, while `periods` grounded against months by convention (a
hardcoded x12, with the identity candidate suppressed for a Years-tagged
literal). Right for a mortgage, wrong for the rest of the TVM surface, which
shares that same generic pair — so an annual rate with ten annual periods had no
admissible interpretation and a correct parse was refused.

**The naive fix is wrong and was not taken.** Admitting the identity candidate
would equally admit `periods = 30` against a MONTHLY rate — a thirty-month loan
answered as thirty years, which is the slip the suppression exists to catch.
Instead the cadence is INFERRED from the emitted rate
(`infer_periods_per_year`), and `periods` is grounded against that: x12 when the
rate was divided by 12, x1 when it is annual. One rule, both cases.

It **tightens** the gate as well as loosening it. An annual rate paired with
`periods = 360` used to be `Proven` — months grounded by convention while
nothing checked the rate against them — and is now refused. That hole was open
the whole time and nothing covered it.

`payment = 0` also joined the convention values, mirroring `future_value = 0`.
Without it a LUMP-SUM present/future-value question is refused on `payment` even
once `periods` grounds correctly.

All four combinations are asserted, because the fix had to loosen one direction
without loosening the other: annual/annual passes, monthly/monthly passes,
monthly-rate-with-`periods=30` refused, annual-rate-with-`periods=360` refused.
Mutation-checked — restoring the hardcoded x12 reproduces the production message
verbatim AND flips the mismatched pair back to `Proven`.

### Two grounding defects fixed: undiscounted payback rate and em dash sign

Found by pairing the RAW verdict against the SERVED one — the only view that can
see this class. The model is right, the user gets a refusal, and `raw_exact`
counts the row as correct, so no accuracy number moves. On the 600-row holdout
there were **64** such rows; **23** were refusals and the rest are documented
service transformations the harness does not model.

Two defects fixed in `mortgage_verification.cppm` on 2026-09-16:

1. **An UNDISCOUNTED payback has no rate.** `ComputePaybackPeriod` carries
   `discounted` and `rate` as a pair; with discounting off the engine never
   reads the rate, so the corpus teaches `rate: 0.0`. Grounding is per field, so
   nothing asked what the zero meant. Measured against production:

   ```
   "I'm putting $35,300 into equipment for my rental that saves me about $3,900 a year. how many years until it pays for itself?"
   -> "rate" = 0 does not correspond to anything in the request
      (the nearest figure you gave is 3900)
   ```

   with the model's output BYTE-IDENTICAL to the gold. **17 of 28 holdout rows**
   failed this way — every undiscounted one; the 11 that passed are the 11
   stating a discount rate.

   **NOT fixed via `kConventionValues`, which is (field, value) and GLOBAL:**
   `{"rate", "0"}` would exempt a zero rate on `ComputePayment` and every other
   TVM operation, where a fabricated zero prices a 0% loan. The licence is the
   model's own `discounted: false`, scoped three ways (operation, exactly-zero
   value, sibling field), each asserted.

2. **An em dash is not a minus sign.** `"Break out the deductible interest --
   35.55% bracket"` lexed `-35.55`, so map M2 offered `-0.3555` and the correct
   `0.3555` matched nothing:

   ```
   "annual_tax_rate" = 0.3555 does not correspond to anything in the request
   (the nearest figure you gave is 0.86)
   ```

   It spanned three operations and both literal tags — percent on
   `ComputeDetailedAmortization` and `ComputeClosingCosts`, money on
   `ComputeAmortizationBatch` — which is what marks it one LEXER defect rather
   than three generator ones. The single hyphen is untouched: carrying a real
   minus is what stops `"-$250,000"` and `"$250,000"` being the same literal.

Both verified live after deploy: the payback utterance now returns params
`{discounted: false, rate: 0}` instead of a refusal.

### GroundingCorpusSweepTest: the gate that should have caught both

`mortgage_verification.cppm` has claimed this property in a comment since
2026-08-05: the misuse spec's WU-M2 criterion, "every extraction label in the
generated training set grounds against its own utterance", with the four
families that legitimately do not, counted. **NOTHING EVER RAN IT.** The
criterion was checked once by hand and the corpus then moved underneath it.

New: **`GroundingCorpusSweepTest`** (`backend/tests/dbg_grounding.cpp`, registered
in `backend/CMakeLists.txt`, driven by `scripts/sweep_corpus.py --gate`). It is
`dbg_derivation`'s twin one layer down: no model, no checkpoint, no GPU, because
the corpus already contains the answer the model is being trained to give. It
generates from `CORPUS_MIX` so it re-derives itself when the corpus changes and
cannot go stale beside it.

It found the em-dash defect within a minute of first running.
Result: **2911 rows, 0 refused.** Known-ungroundable families are DECLARED with
reasons so a new one fails rather than joining them quietly.
`GROUNDING_WHY=1` makes it print the literals the lexer found and how each field
classified.

### A field the user never stated is a question, not a refusal

**The capability is gone from the weights:** v15 asked a clarifying question on
15 of 90 holdout rows that call for one, v17 on 1, v18 on 0. (A previously quoted
"32/89" for v15 was measured on a DIFFERENT holdout and is incomparable; 15/90 is
the like-for-like figure on `849e8a349a2470b6`.) Only a retrain restores the
model's own asking.

**The serving layer never needed it.** It already knows WHICH field is missing,
because it just refused on that field. Measured against production before the
fix:

```
"What's the payment on a $420,000 loan at 6.5%?"
-> "periods" = 180 does not correspond to anything in the request
   (the nearest figure you gave is 6.5)
```

where the corpus teaches "Over how many years?" on exactly that shape.

**THE DISCRIMINATOR IS THE LEXER'S TAGS, and it must be, because the opposite
case has to keep its refusal:**
- no literal of a compatible TAG -> the user never stated it -> ASK
- a compatible literal exists    -> the model mangled it     -> REFUSE

A Years-tagged "30" is not the user stating an interest rate. An UNTAGGED
literal is permissive everywhere, because a bare number is genuinely ambiguous
and this must fail toward the refusal it narrows rather than widen it. The case
that must stay a refusal is the documented dangerous failure:
`present_value = 304000.00` against a 495,000 utterance, which parses, satisfies
every bound, names a real field and prices a different loan.

**Applied to the BOUNDS verdict as well as the grounding one**, because an
absent term arrives as G3 ("periods" does not correspond) and an absent rate as
G5 (`annual_rate = 0.6` is outside this assistant's interest-rate range) on
utterances of the same shape. A field with no natural wording keeps its
refusal -- a question assembled from a proto field name reads like a stack
trace.

New: `ReasonCode::UnstatedField`, `VerificationVerdict::field`,
`mv::utterance_states_nothing_for()`, `mv::clarifying_question()`, and
`ModelOutputOutcome::Clarified` in `mortgage_assistant_service.cpp`.

**MEASURED on the 600-row holdout**, same engine, same weights, serving layer
only:

| arm | raw | served | asks when it should |
| --- | --- | --- | --- |
| v18 | 411/558 | 393 | 0/90 |
| **v18 + this fix** | **428/558** | **413** | **49/90** |

Paired: raw +17 gained and ZERO lost, p = 0.0000; served +20, p = 0.0000.
`answered-when-stated` stays 70/70, so nothing began asking on a complete
request.

**RAW MOVED ON A SERVING-ONLY CHANGE, which should be impossible, and that is
the finding worth recording.** Asking means turn two now carries a real
`prior_question`, so the model finally sees the two-turn shape the corpus
trained it on. This file already records the same effect in the other
direction -- echoing `prior_question` moved raw 449 -> 443 on identical weights.
Here it is worth +17, almost all of it `ComputePayment`: 33/62 -> 48/62, above
v15's 43 and near v17's 51. So the `ComputePayment` regression recorded against
v18 was **substantially this missing question rather than lost capability** --
the v18 promotion note is updated accordingly rather than deleted.

Per-operation raw across all four arms (n = 558 paired rows):
- **total:** v15 375, v17 405, v18 411, v18+fix 428
- **served:** v15 368, v17 387, v18 393, v18+fix 413
- **`ComputePayment` (n=62):** v15 43, v17 51, v18 33, v18+fix 48

**Verified live after deploy (deployment `2df30e70`):** three under-specified
utterances return clarifications ("Over how many years?", "What's the interest
rate?", "Over how many years?"), a fully-stated one still returns params, and the
two-turn exchange completes -- `prior_clarification` "30 years" yields
`periods 360, rate 0.005417, present_value 420000.00`.

`ctest` is **116/116**. Mutation-checked both directions: disabling the refinement
reproduces both production messages; making every field look unstated fails the
assertion that a corrupted value STAYS a refusal.

### A TAG IS A KIND, NOT A FIELD -- the other half of the asking fix

The section above restored asking from 0/90 to 49/90 and then stopped moving.
Re-measured on 2026-09-18 against the CURRENT holdout and the CURRENT model,
`asked_ok` was **46 of 86**, and the 40 that did not ask were not scattered --
they were three fields.

**EVERY FIGURE ABOVE IS ON A DIFFERENT HOLDOUT FROM THIS ONE.** The 0/90 and
49/90 were measured on `849e8a349a2470b6`; this is
`agent/dataset/data_mortgage/val.jsonl` sha256 `1aa3ce94c344217e12f7`, 600 rows,
**86 clarification and 68 modification** five-turn rows. `eval_grpc_mortgage.py`'s
own docstring said 81 and 61 and was stale. Quote the sha or the number means
nothing -- this file's oldest rule, and it cost a wrong denominator again.

**The defect:** `utterance_states_nothing_for` asked "does the utterance contain
any literal of a compatible TAG?" -- and a tag is a KIND (Money/Percent/Years),
not a field. `LiteralTag::Percent` says *this number is a percentage*; it does
not say WHICH percentage. So on

```
"My home is worth $1,047,400, I owe $576,500. I want to draw $46,900 from a
 HELOC at 9.6% over 20 years."
-> "max_ltv_rate" = 0.80 does not correspond to anything in the request
   (the nearest figure you gave is 9.6)
```

the stated INTEREST RATE made the utterance look like the user speaking about
the LTV cap, and the model's invented 80% conventional default was refused
instead of asked about. 18 rows. `annual_rate` against a stated tax bracket was
the same shape for 5 more.

**The discriminator is whether the literal is SPOKEN FOR.** A compatible literal
blocks the question only while no OTHER emitted field grounds against it -- the
9.6 is consumed by `annual_rate`, so it is not available to be what the user
said about the cap. `refine_unstated` now receives the emitted
`MortgageParamsInput`, which is the thing the two-argument form could not see.

**It preserves the documented dangerous failure BY CONSTRUCTION, not by
exception.** `present_value = 304000.00` against a 495,000 utterance is refused
because 495000 grounds NOTHING else -- `present_value` is the only Money slot on
that operation -- so it is unclaimed and still evidence.

**A CLAIM ONLY COUNTS ACROSS SLOT KINDS, and the first version got this wrong.**
Two slots of one kind are interchangeable enough that the user's single number
could belong to either. `loan_amount` and `original_home_value` are the case
that proves it: on "Amortize $467,500 at 5.96% over 15-year" they are the SAME
amount, so one consuming the 467500 made a mangled `loan_amount` look unstated
-- *"How much is the loan or the property worth?"*, asked of someone who had
just said. `recovery_period` against `life` is the same shape in YearCount.
**114 corpus rows**, found by the new gate below within a minute of it existing,
and invisible to every accuracy number there is.

Across kinds the opposite holds, and `classify_slot` is already where this
project decides it: `max_ltv_rate` is a **Ratio** and `annual_rate` a **Rate**
precisely because "ends in rate" misleads for one of them, and `annual_tax_rate`
is a Ratio for the same reason with 205 corpus rows behind it. The fix leans on
a distinction that was already argued and already tested.

**Measured, paired, one engine asserted on `:50051`, v20 Q8_0 through the real
`ParseOperation`:**

| | raw | served | asks when it should | answers when stated |
| --- | --- | --- | --- | --- |
| v20 + the fix above | 412/560 | 433 | **46/86** | 68/68 |
| **v20 + claimed-literal narrowing** | 414/560 | 435 | **69/86** | 68/68 |

**THE `served` AND `asked_ok` COLUMNS OF THAT SECOND ROW ARE RETIRED AS
UNQUOTABLE, as of 2026-09-30 — not withdrawn as wrong, and not deleted, because
they are what the asking work was gated on at the time.** Re-measured on the same
holdout sha, `raw` reproduces EXACTLY and the other two do not:

| | raw | served | asked_ok |
| --- | --- | --- | --- |
| this record (2026-09-18) | 414/560 | 435 | 69/86 |
| **three runs, two independently built binaries (2026-09-30)** | **414/560** | **431** | **64/86** |

`raw 414/560` reproducing to the row is the control that says the model and the
decode path are the same ones. What moved is `served` and `asked_ok`, and the
three candidate causes were eliminated rather than argued:

- **not the binary.** An engine built independently with `CCACHE_DISABLE=1` gives
  431/64, and a row-level diff against the other binary's run shows **0 of 560
  rows differing** in `raw_exact`, `served_exact` or `outcome`
  (`scripts/diff_eval_rows.py`).
- **not `313319e`.** Its 18-line weight-scope block was REMOVED entirely (service
  file taken from `git show 744352d:`, 0 `llq_weight_store` references) and the
  result is again 431/64, **0 of 560 rows differing**. Inert, row for row.
- **the serving code is byte-identical to the record commit.**
  `mortgage_verification.cppm` and `eval_grpc_mortgage.py` have not changed since
  `744352d`; every line that decides `asked_ok` is the one that produced 69/86.

**So what is missing is the RECORD'S HARNESS, and that is this section's own rule
one level up.** It opens by insisting *"Quote the sha or the number means
nothing"* — about the HOLDOUT — and then records a served/asked pair whose
measurement ENVIRONMENT is nowhere: the session log
(`docs/session_logs/session_2026-09-18_tag_is_a_kind_and_the_ask_sweep.md`) gives
`:50051` and the table and **no command, no env, no per-row JSON**. The holdout
sha was pinned and the harness was not. A figure whose harness is unrecorded
cannot be compared to one whose harness is, which is why these two are retired
rather than contradicted.

**CORRECTION 2026-10-03: THE FIGURES TO QUOTE ARE 414 / 463 / 64, AND THE 431 WAS THE
HARNESS.** Re-measured under this same script, one engine asserted on its own port, against
the recorded per-row evidence with `scripts/diff_eval_rows.py`:

| | baseline `q8_0-dense.json` (2026-09-30) | 2026-10-03 | rows differing |
| --- | --- | --- | --- |
| `raw_exact` | 414/560 | 414/560 | **0** |
| `asked_ok` | 64/86 | 64/86 | 0 |
| `served_exact` | 431 | **463** | **32, every one False -> True** |

**0 raw rows differing is the control that makes the other two readable**: the model and the
decode path are bit-identical, so nothing that moved is a capability change. The 32 are
`ComputePaybackPeriod` 16, `ComputePayment` 5, `ComputeXnpv` 5, `ComputeAmortizationBatch` 3,
`ComputeXirr` 2, `ComputeNpv` 1.

**They moved because `402b955` FIXED THE HARNESS, not the service.** Its own comment says it:
*"repr(0.0) is "0.0" and the SERVICE writes "0", so a gold float whose..."* -- a legitimate
convention zero compared as a STRING against the service's own spelling, and the commit
message enumerates `ComputeAmortizationBatch`, `ComputeXirr` and `ComputeNpv`, which is the
same set the row diff finds. The 431 was measured by the harness that predates it.

**THIS IS THE FIFTH TIME A SCORE IN THIS FILE DESCRIBED THE HARNESS RATHER THAN THE MODEL** --
after the `llama-cli` phantom that triggered an unnecessary retrain, the bf16-vs-Q8_0 gap,
`phrase_money`'s unrecoverable labels, and the extractor that took the LAST user turn. The
rule this file already states is the one that keeps catching it: a low or moved score is a
HYPOTHESIS about the model, and confirming it is not a statement about the measurement comes
first. Quote the holdout sha AND the harness, because this figure has now been invalidated by
a harness change twice.

**TWO WRONG EXPLANATIONS WERE ELIMINATED BEFORE THE RIGHT ONE, both by measurement.** The
first was my own env: re-running under this script, which asserts each variable against
`/proc/<pid>/environ`, reproduced 463 rather than the 431, so it was not the loader. The
second was the leading-dot lexer fix of `61eec69`, which lands in exactly this window and
changes the deployed verifier's lexer -- **0 of the 32 changed rows contain a leading-dot
decimal**, so it is ruled out rather than assumed innocent.

The older reading is kept below as history. Reproducible from
`scripts/measure_bit_width_arm.sh`, which forces `INFERENCE_QUEUE=local`, an empty
`DATABASE_URL`, `PRO_GATE_MODE=off` and `QUOTA_POLICY=` and asserts each against
`/proc/<pid>/environ` rather than against the command line that asked for them.
Evidence: `docs/evidence/bit-width-llq/q8_0-dense.*` and
`docs/evidence/ccache-dense-check/{clean-dense,no-weightscope}.*`.

The paragraph below is the 2026-09-18 reading of that row and is kept as history.

`asked_ok` **+23 and ZERO lost**, row-paired. `answered_ok` stays 68/68, so
nothing began asking on a complete request. raw/served move +2 with McNemar
**p = 0.7539 -- not significant**, gained 6 and lost 4, every one of them
`ComputeHeloc`: asking the LTV question changes turn two's `prior_question`, so
the model sees a different prompt and answers differently in both directions.
That is the same effect this file records at 449 -> 443 and at +17; **it is not
a capability change and must not be quoted as one.**

**The 17 rows still not asking are NOT this defect, and two of them are worth
naming.** 12 are the model answering with a full params block that verifies --
capability, not serving. The other 5 are `ComputeRentalRoi`, where the model
SWAPPED two fields: it put the stated "$1,400/month mortgage payment" into
`periodic_operating_expenses` and zeroed the payment. Those keep their refusal,
correctly -- but they keep it because `clarifying_question` has no wording for
`periodic_mortgage_payment`. **Do not add one to close the gap:** it would ask
the user for a figure they had just supplied. The swap is the per-field
blindness the 20%-down and repair-budget defects already record, and it is fixed
in the lexer, not here.

### The gate that finds the OTHER direction, which nothing could see

`GroundingCorpusSweepTest` gained an **ask sweep** in the same binary and the
same pass (`backend/tests/dbg_grounding.cpp`). The existing half proves the
verifier does not REFUSE its own gold; this half proves the layer above it does
not turn a refusal into a QUESTION about something the utterance states.

**The two fail in opposite directions and only one has an alarm.** Under-asking
surfaces as `asked_ok` and needs a model, an engine and a holdout -- 46/86 is
what sent anyone looking. **Over-asking surfaces as nothing at all:** the row is
a refusal either way, `raw_exact` cannot move, `served_exact` cannot move, and
the only symptom is a user being asked for a number they just gave. That is the
direction that gets a gate.

It is a MUTATION sweep, which is what makes it a test of the question rather
than of the corpus: every field with a clarifying wording is moved off-corpus
one at a time (x1.37, so the result is an ordinary ungrounded value rather than
an out-of-range one) and the verdict must stay a refusal. A mutation that still
verifies is counted and skipped. **1,355 probes, 0 asked wrongly**, and it found
the 114 above immediately.

Mutation-checked three ways, all with `CCACHE_DISABLE=1` because the edits are
to a module interface:
- deleting the same-kind guard reproduces **exactly 114** wrong asks;
- disabling claims entirely fails **5** unit checks -- the restored HELOC and
  tax-bracket questions -- while the ask sweep still passes, which is the
  signature that proves the claim rule is what restores asking;
- deleting the down-payment adjacency guard fails **nothing**. It is
  UNREACHABLE today and is kept, marked as such, for the reason the `guess`
  grounding exemption is kept: it states a property that outlives today's slot
  kinds. Do not read it as live coverage.

`ctest` **116/116**, `test_mortgage_verification` **235 checks / 0 failures**.

## Security posture: what is enforced, and what is only claimed

Measured on 2026-08-28, not recalled. The distinction between "we observed it"
and "it is enforced" is the whole content of this section.

**TLS to Postgres is now ENFORCED.** libpq's default is `sslmode=prefer`, which
negotiates opportunistically and falls back to plaintext SILENTLY. Production
carried no explicit sslmode, so the TLSv1.3/TLS_AES_256_GCM_SHA384 it was
observed using was luck, not policy. `pg::Connection::connect` now merges
`sslmode` as a later `PQconnectdbParams` keyword -- the same mechanism it
already used to force `connect_timeout` -- so it beats anything in
`DATABASE_URL`. Default `require`; `PGSSLMODE_OVERRIDE` relaxes it for a local
socket-only dev database.

**`require` encrypts and does NOT verify the certificate.** It stops passive
eavesdropping, not an active MITM, and that limit is stated rather than implied.
`verify-ca` and `verify-full` were tested against production and both fail --
*"Either provide the file or change sslmode to disable server certificate
verification"* -- because the runtime image ships no CA bundle. `require` is the
strongest level that works today.

**RLS now covers every per-user table.** Before: `saved_strategies` rls=t
force=t 1 policy; `users`, `profiles`, `inference_jobs` all rls=f force=f 0
policies. Migration `06` extends the migration-04 pattern to `public.users` and
`public.profiles`.

**Proven to FILTER, not merely to be enabled** -- the same standard section 0 of
`test_strategy_store_pg` sets, because behaviour cannot otherwise see it:

```
as postgres (superuser, bypasses RLS)  -> 2 rows
as ofc_app, subject = user1            -> 1 row
that user's view of the OTHER row      -> 0
ofc_app with NO subject set            -> 0     <- fail-closed
```

Both tables are EMPTY today, so this closed a LATENT exposure. It stops being
latent at the first signup, which is the wrong moment to find out.
`inference_jobs` stays untouched: a shared work queue, not per-user data.

**There is a FIPS GATE and there is no FIPS CLAIM, and the gap between those is
deliberate.** `FIPS_MODE=off|preferred|required` (default `off`). `required`
loads the OpenSSL `fips` and `base` providers, pins default properties to
`fips=yes` so every implicit fetch resolves there, and **exits non-zero before
binding the listener** if any step fails. All four paths are exercised,
including the one that matters: with no provider reachable, `required` exits 1
and `preferred` starts and says so.

No message it emits contains "certified", "validated" or "compliant". The API
can read a provider NAME; a name is not a certificate. Four measured facts bound
every claim:

- **Stock `ubuntu:24.04` ships NO fips provider** -- its `ossl-modules/` holds
  only `legacy.so` -- so `FIPS_MODE=required` would refuse to start in
  production today. That is correct behaviour and why the default is `off`:
  this is the mechanism, not the claim.
- **Public TLS is Railway's edge, not ours.** `envoy.yaml` contains no TLS
  configuration whatsoever. No honest claim reaches past "cryptography inside
  the application container" -- a property of the architecture, not a gap more
  code can close.
- **The engine has exactly ONE TLS stack.** `gRPC_SSL_PROVIDER=package` is
  FORCEd in `backend/CMakeLists.txt` (originally to fix a segfault from two
  libssl symbol sets in one process), so gRPC links system OpenSSL rather than
  its vendored BoringSSL. `nm -D` shows zero defined `SSL_*` symbols. A boundary
  containing two crypto libraries cannot be reasoned about at all.
- **Every algorithm in use is already FIPS-approved** -- SHA-512,
  HMAC-SHA-512 truncated to 256 bits, HMAC-SHA-256, `RAND_bytes` -- and the
  whole surface is two files, `api_key.cpp`/`.cppm`. sensen performs no
  cryptography at all. The gap was never algorithm CHOICE; it is module
  VALIDATION, and that needs a validated module, not more code.

One non-approved primitive exists and is unreachable: cpp-httplib carries an
`EVP_md5` helper for HTTP digest auth, which no upstream this engine calls uses.
Under `fips=yes` that fetch fails rather than silently computing an MD5.

**HIPAA, PCI-DSS, SOC 2, ISO 27001 and FINRA: none, and none claimed.** No PHI
is processed. No card data touches this backend -- Stripe holds it, and no
column in the schema matches card/PAN/CVV/IBAN/SSN/routing patterns -- which is
*de facto* out of scope, not an attestation.

## Batch rent-vs-buy, and the ceiling that was never the engine

`ComputeRentVsBuyBatch` takes up to 1000 `RentVsBuyRequest`s in one round trip.

**The bottleneck for bulk work was never compute.** A single scenario is an
O(years*12) walk bounded at 1200 steps. What bounds a bulk caller is the
INGRESS: Envoy's local rate limit is `max_tokens: 100, tokens_per_fill: 10,
fill_interval: 1s` -- ten requests per second per replica -- so a large sweep
spends hours there and competes with live traffic throughout.

**It is not a quota bypass, and the charge is what makes that true:** it charges
`cost_default()` PER SCENARIO. It buys freedom from the rate limit and from a
thousand round trips, and no compute for free.

**Per-scenario outcomes.** One malformed row returns its own error -- verbatim
the message the single-scenario RPC would give -- and the other 999 still
compute. `results` is positional, so nothing is ever filtered out, only marked.

**ONE implementation.** The single-scenario body was extracted to
`compute_rent_vs_buy_one`, which both RPCs call, so the shape dispatch, the
compounding bounds and every refusal are identical. This file already carries
the scar of a dispatch that was correct for one caller and inverted for another.

Parallelised through `sensen::parallel` -- not `tbb::parallel_for` directly, for
the MSVC global-module reason `financial.cppm`'s own batch documents. Slots are
allocated serially then filled in parallel: `add_results()` mutates the field,
writing distinct elements does not.

| n | serial | parallel only | **shipped** |
| --- | --- | --- | --- |
| 1 | 136us | 151us | **103us** |
| 10 | 163us | 230us | **130us** |
| 100 | 686us | 446us | **519us** |
| 500 | 3275us | 1250us | **1244us** (2.6x) |
| 1000 | 5736us | 1826us | **1909us** (3.0x) |

**Parallel ALONE was SLOWER below ~64 scenarios** -- a scenario is only
microseconds of work, so scheduling is the whole cost. Shipping it
unconditionally would have traded a regression for every small caller against a
win only bulk callers see. Below 64 the loop is serial, which is why the shipped
column beats both. The residual ~136us is fixed gRPC/protobuf overhead,
irreducible from inside the RPC.

**The gate is byte-identity, not a timing:** the 500-scenario aggregate SHA is
`f22e8f083630c4e4` on both paths.

**Adding it failed the label-space drift check in THREE places** -- the
generator's `EXCLUDE_RPCS`, `test_mortgage_grammar` and
`test_mortgage_verification` -- which is the four-tables lesson working as
intended. `ComputeRentVsBuyBatch` is excluded from the assistant's label space
on purpose: it is a bulk API, not an utterance, and no sentence grounds a
thousand scenarios.

**On programmatic SEO, which is what prompted the batch RPC.** Generating tens
of thousands of pages from one template with substituted numbers is the EXACT
pattern that got this site flagged by AdSense on 2026-08-16, at four orders of
magnitude more scale. Worse, `check-export.mjs`'s duplicate check is EXACT
STRING EQUALITY (`byText`), so pages differing only in numbers are not
identical and would sail through green. `MIN_WORDS = 600` and the `/guides/`
ad ALLOWLIST are the guardrails that do still hold. Distinct numbers are not
distinct prose, and only the second is publisher content.

## Rent vs buy, and the zero that was not a silence

`ComputeRentVsBuy` carries TWO mutually exclusive request shapes in one
message: the legacy composite `monthly_piti_and_maintenance`, and the seven
granular fields the amortising model needs. On 2026-08-27 it refused **100% of
assistant traffic** — both label shapes, every request a model can emit —
while the test suite was green.

**The mechanism is that this service has two callers who spell the same intent
differently, and neither is wrong.** A JSON caller through
`grpc_json_transcoder` OMITS what it does not use, so the field arrives as
`""`. The assistant CANNOT omit: `mortgage_verification.cppm`'s G2b refuses a
missing key, so a model emits every declared field and says "not this shape"
with the convention value `0` — which `kConventionValues` exempts from
grounding *precisely so that it can*. The dispatch tested `.empty()`, which is
true for the first caller and never true for the second.

Three components said "emit a zero" and the fourth said "omit". The verifier's
own comment recorded the intent — *"These exemptions are what let the DEPLOYED
model keep parsing rent-vs-buy unchanged, with no retrain: it omits all seven"*
— and that is still true of v2. It stopped being true the moment a corpus
taught all sixteen fields. **The dispatch was built against a model that no
longer exists.**

The fix is a TOTAL FUNCTION over the decision graph, not another predicate:
`classify_decimal_field` (five signals, no parsing, so it cannot itself fail),
`join_group_signal` (malformed > magnitude > convention), and
`decide_rent_vs_buy_shape`, exhaustive over the pair. **Absent and Zero are the
same statement.**

**Symmetry is the fix, not the predicate.** An earlier round keyed the legacy
side on `is_positive()` and was correctly rejected: `""`, `"0"` and `"-100"`
fell through to the amortising model, which invented a 30-year 0% loan of
`price - down` and answered 200 OK. Tested symmetrically those same inputs make
both sides say nothing and reach the "neither shape" refusal. The earlier
attempt failed because it tested ONE SIDE.

**Why no test caught it: every test built its request the way a C++ caller
would.** Section 24 of `test_finance_service_validation.cpp` enumerates all 20
cells of the dispatch's input space and sends bytes taken verbatim from the
training corpus. It also asserts as an EQUALITY that v2 (which omits the seven)
and a retrained model (which emits them as zeros) get the identical legacy
answer — if those diverge, the convention stopped being a convention.
Mutation-checked twice, each reproducing a different production symptom.

A negative composite is now refused too; `-100` previously returned 200 OK with
a verdict computed from it.

## Closing costs (`ComputeClosingCosts`)

mortgagefvcalculator.com grew a standalone, itemised closing-costs screen, and
`finance.proto` had closing costs only as SCALAR FIELDS inside `ComputeRefinance`
and `ComputeHomeNpv`. The assistant's job is to name an operation in its label
space, so there was nothing to name: the failure was STRUCTURAL, not a weak
model, and the grammar correctly refused every invented name.

`sensen::calculate_closing_costs` reproduces the live site exactly — subtotal
15,335.96, cash to close 60,335.96, 3.41% of price — and that agreement is
between two independent implementations, which is the point.

Four things are load-bearing:

1. **The percentages do not share a base.** Origination and discount points are
   shares of the LOAN; title and transfer tax are shares of the PRICE. Mixing
   them yields a plausible figure rather than an error, so `check_finance`
   recomputes EVERY line against its own base — the sum identity sees a dropped
   term, never a wrong base.
2. **A credit reduces the TOTAL, not the itemisation.** Measured on the live
   page: a 5,000 credit left the subtotal at 15,336 and moved the headline to
   10,336. Hence both `itemised_subtotal` and `total_closing_costs`; folding it
   into a line would stop the itemisation summing to its own subtotal.
3. **`down_payment_percent` may be exactly 1.0** — an all-cash purchase, no
   loan, but title/appraisal/recording/transfer/escrow still owed. The first
   version refused it on a comment claiming the loan would go negative, which is
   false at exactly 1.0.
4. **`prepaid_interest_days` is `optional int32`**, the only explicit-presence
   field in the file. Absent means the 15-day convention; an explicit 0 means
   zero days, which a closing on the last day of a month owes. A sentinel
   mapping 0 to 15 made that unrepresentable. **Adding it silently broke all
   three text-level proto parsers**, which strip `repeated ` but not
   `optional ` — reading the presence marker AS the type and dropping the field
   from the drift comparison rather than erroring.

`validate_closing_costs` is split out so the service answers `INVALID_ARGUMENT`
for a bad argument while direct sensen callers get the identical refusal from
the engine. One contract, two callers. A credit larger than the bill is the
deliberate exception and keeps `FAILED_PRECONDITION`: 100,000 is ordinary on a
larger closing and wrong only relative to a subtotal that cannot be known until
the itemisation runs.

### An operation must reach FOUR tables — and a FIFTH lives in the client

**There is a fifth copy, it is in a different repository, and it had drifted to
refusing THIRTEEN of the twenty-seven operations.** `nest-egg-loan`'s
`assistant-api.server.ts` carried a hand-written `ALLOWED_OPERATIONS` set naming
15. The model parsed the sentence, `mortgage_verification.cppm` admitted the
parse, `mortgage_assistant_service.cpp` dispatched it, the answer came back —
and the CLIENT then said "isn't an operation I can run from here".
`ComputeClosingCosts` was among them, so the feature that took three retrains to
reach 39/42 was unreachable from the app that asked for it. So were
`ComputeDetailedAmortization`, `ComputeMortgageRecast`, `ComputeNpv`,
`ComputeXirr`, `ComputeXnpv`, `ComputeDepreciation`, `ComputeCumulative`,
`ComputeInterestPayment`, `ComputePrincipalPayment`, `ComputePayoffTiming` and
`ComputePaybackPeriod`. Confirmed live 2026-09-01: `ComputeNpv` and
`ComputePrincipalPayment` come back from production `ParseOperation` and were
refused downstream.

It was wrong in the other direction too — it allowed `ComputeRecast`, which is
not an RPC. **A dead entry beside a missing one reads exactly like coverage.**

Fixed by DERIVING the client set from the committed `finance-proto.json`
descriptor, the same one its transport encodes against, minus a stated
exclusion for batch RPCs. A table that is derived cannot drift; one maintained
by hand in another repository has no mechanism that could keep it honest —
nothing in this tree can even see it. **When adding an operation, the count is
five, and the fifth is not in this repository.**

Its test asserted two cases while claiming to "keep the allow-list in sync",
both true throughout — the `ad-routes.test.ts` failure again: written from the
same list as the code, so it could only ask whether the list was IMPLEMENTED,
never whether it was COMPLETE.

### An operation must reach FOUR tables, and the fourth gates dispatch

`kLabelSpace`/`kOperationIds` and the slot classifier in
`mortgage_verification.cppm`, `kConventionValues`, and **a fourth copy of the
label space in `mortgage_assistant_service.cpp`** that refuses the operation
AFTER the verifier admits it. Eight fields classified `Unclassified` until they
were added to `kMoneyFields`, and an Unclassified slot makes `translate()`
return Indeterminate — so every parse would have been refused, which looks
exactly like a bad model.

**A verifier LOOSER than the engine it guards is not a safety property.** Its
Ratio ceiling is 1.5 and the engine caps shares at 1.0, so it would prove a
parse the engine then refuses and the caller gets a transport error where an
honest refusal belongs. `kUnitCappedRatioFields` closes that; the global 1.5
stays, because an LTV above 1.0 is real on an underwater loan. The mirror
mismatch also existed: the verifier refused `tax_escrow_months = 0` while the
engine accepts it, and loans without escrow accounts are ordinary.

### The tests were not wired, and wiring them found seven defects

`test_financial.cpp` lives in sensen's tree, which this repo builds
`BUILD_TESTS OFF ... FORCE`; `smoke_client` needs a running engine and is not a
ctest target. **Zero of 99 ctest tests touched this operation** while coverage
appeared to come from three places. Section 23 of
`test_finance_service_validation.cpp` closed it and failed 7 checks immediately:
every engine-level refusal reached clients as `FAILED_PRECONDITION` rather than
`INVALID_ARGUMENT`, because `fail()` maps engine errors that way.

### ExplainMortgage declared a HELOC and read none of it

`ExplainMortgageRequest` declares `heloc_drawn_amount`, `heloc_annual_rate` and
`heloc_term_years`. The handler read none of them, so a caller who modelled a
draw got an explanation of a scenario WITHOUT it — no refusal, nothing saying
so. Every one of the five tables was correct; none of them can see whether one
line in `finance_service.cpp` reads the field.

Fixed, and the HELOC's interest is now ITEMISED: `total_cost_of_ownership`
includes it, so an itemisation whose parts do not reach the total they sit under
is not an explanation.

Verified live: point 8 of the explanation reads
`"Interest on the HELOC: $19513.130659765329063914."`
and a request with no HELOC correctly emits no HELOC sentence.

### A protobuf reflection sweep over the descriptor: section 28 of test_finance_service_validation.cpp

A field can be in the proto, in the label space, in the slot classifier, in the
descriptor the client encodes against, and STILL be dropped — because the only
thing that makes it arrive is one line in `finance_service.cpp` reading it.
Nothing above that line can see that line's absence.

Section 28 of `backend/tests/test_finance_service_validation.cpp` is a
**PROTOBUF REFLECTION SWEEP**. For each of `DetailedAmortizationRequest`,
`RefinanceRequest` and `ExplainMortgageRequest` it takes a baseline every field
can influence, perturbs ONE field, and requires the response to change. A field
that cannot change any answer is unread or inert, and inertness must be DECLARED
with a reason rather than discovered.

It sweeps the **DESCRIPTOR**, not a list — a list here would be a sixth
hand-maintained copy of the contract and would omit the newest field. It found
the dropped HELOC fields in `ExplainMortgageRequest` above, plus
`annual_cost_growth` and `pmi_drop_off_ltv` which were read at four call sites
and had no service-level assertion anywhere.

Two lessons recorded in the test and carried into the docs:

- **A "dropped field" is first a hypothesis about the BASELINE.** The sweep
  reported `current_pmi_monthly` / `new_pmi_monthly` as unread; the baseline was
  300k against a 400k value, already under the 80% PMI drop-off, so both are
  genuinely inert there. The fix was the baseline (raising LTV to 85%), not an
  exemption.
- **The sweep catches a DROPPED field; only a signed assertion catches a
  MISROUTED one.** Wiring `annual_cost_growth` into the repairs slot still moved
  the response digest, and "flat 0.0 -> rising 1.43" satisfied a bare ratio
  check. The flat total is now pinned to its closed form first.

### The assistant was not broken. The CORPUS was, and it took three retrains to prove it

Held-out rows through the live ingress once scored **0/16 on closing costs and
0/24 across mixed operations**, and this section previously read that as a
broken model. It was a broken dataset, in three separate places, each of which
is the same defect: **a label carrying something the utterance does not
contain.** The model cannot extract what was never stated, and
`mortgage_verification.cppm`'s grounding gate then REFUSES what it invents — so
it is squeezed from both sides and learns to split the difference. That is the
documented "corrupted value" failure, and it is trained behaviour rather than
decode corruption.

The three, in the order they were found, with what each was worth measured
through the real `ParseOperation` RPC on the Q8_0 GGUF:

1. **`phrase_money` rounded away the cents the label kept.** A stated "$1,825"
   had to become `1824.51`. Eight operations were a hard **0/98** for two
   independently trained models. Fixing the generator and re-scoring the SAME
   deployed weights moved the pooled legacy figure **49.0% → 62.5%** with no
   retrain at all. Commit `c6bcc62`.
2. **`prepaid_interest_days` labelled the 15-day convention on utterances that
   never mention prepaid interest.** 21 of 26 held-out closing-cost failures
   were that field alone, every gold value 15 and every emission a number
   scraped from elsewhere (180, 30, 36, 150, 250).
3. **The closing-cost generator printed six decimal places for percents
   generated with `round(..., 4)`.** All 3270 labels ended in "00"; the model
   emitted the four-place convention it sees everywhere else, so rows that were
   numerically exact failed string equality — **0/42 string, 16/42 numeric**.

### Three retrains, and what each one actually proved

v4, v5 and v6 were all trained 2026-08-20 from `unsloth/Qwen3-0.6B`, QLoRA rank
16, 4 epochs, on the RTX 5090, and all measured against v2 on the SAME 520-row
legacy holdout, the same engine, one engine on `:50051`.

| | v2 (deployed) | v3 | v4 | v5 | **v6** |
| --- | --- | --- | --- | --- | --- |
| legacy raw exact / 520 | **325** | — | 320 | 317 | 313 |
| legacy served exact | **296** | — | 297 | 291 | 282 |
| closing costs, numerically correct / 42 | 0 | 7 | 16 | 15 | **39 (92.9%)** |
| closing costs served as params | 0 | — | 11 | 20 | **28** |
| vocabulary extension | none | 17 tokens, LoRA | 17 tokens, masked | 16 tokens, masked | **none** |

**v6 is the model to ship, and its legacy cost does not survive a significance
test:** paired McNemar against v2 on the row index is 40 lost / 28 gained, net
−12, **p = 0.182**. Against that it gains an operation v2 cannot express at all.

Three findings, each of which was a correct diagnosis of a real defect and two
of which were NOT the cause of the symptom:

- **The vocabulary extension WAS the legacy regression, and the mechanism is
  the parameter split rather than the tokens.** `--extend-vocab` calls
  `requires_grad_(True)` on the whole embedding, making it **155,582,464 of
  165,675,008 trainable parameters (93.9%)** and leaving the LoRA adapters at
  6.1%. Global gradient-norm clipping is then dominated by freshly-seeded rows
  and starves every adapter update. Removing it recovered the clean family from
  217 to 237 of 357, and trainable parameters to exactly **10,092,544**. The
  extension was never needed: the model spells `ComputeClosingCosts` as an
  ordinary BPE sequence, and v6's GGUF is byte-for-byte the same size as v2's.

  **A gradient mask does not fix this and measurably held while the regression
  happened** — all 151,669 pre-existing rows moved `0.000e+00`. The mask stops
  the weights moving; it cannot take them out of the optimizer.

- **An added token retokenises that string EVERYWHERE, including rows it was
  never meant to touch.** v4 added `annual_rate` because it is a
  ComputeClosingCosts field. It is also a field of six other operations —
  10,425 occurrences outside closing-cost rows, including the system prompt's
  own label-space listing — and HuggingFace splits added tokens out with a trie
  BEFORE BPE, so every one of them moved onto a single fresh row.
  `closing_cost_vocab` now excludes any candidate occurring outside a
  closing-cost row, tested as a SUBSTRING of raw row text rather than by
  JSON-key equality. Exactly one of seventeen is excluded.

  **This was a real defect and it was not the cause.** Removing it made the
  regression WORSE (v4 −23 rows, v5 −31), and the broken rows name
  `ComputeAmortization` — `ComputeDetailedAmortization`'s own sibling, nothing
  to do with retokenisation. Finding *a* bug is not finding *the* bug; the test
  is whether the number moves the way the mechanism predicts.

- **proto3 explicit presence is correct on the contract and useless as a
  label.** Omitting `prepaid_interest_days` is exactly what `optional` is for —
  absent means the convention, `value_or(15)` computes it. The model omitted it
  **0 times in 25 held-out rows whose gold omitted it**, 17 of them emitting a
  literal `0`, which is a different computation. 48% of training rows omitted
  the field; inference omitted it never. It fills every slot of a sixteen-field
  answer, so the only slot it can fill correctly is one the utterance grounds.
  Grounding it took closing costs 15/42 → **39/42**.

**Carried forward from v3, still true and not superseded by any of the above:**

- **A degenerate digit loop is NOT truncation, and raising the token budget
  makes it longer rather than fixing it.** Ten of v3's 42 closing-cost rows were
  scored as truncated and were not: the model emits a complete sixteen-field
  answer and then, at the final field, loops on `0` for 189 characters instead
  of closing the JSON. All ten land at 726-727 characters — the SAME total
  length — where a budget truncation cuts at an arbitrary point. There were
  **zero** such rows in 621 legacy decodes in the same run.
  `repetition_penalty` is pinned to 1.0 deliberately (1.1 compounded per
  occurrence and took params exact-match to 0/90), which leaves nothing damping
  a digit loop on the longest, most digit-dense output in the label space. Tell
  the two apart by the tail, not by the length alone.
- **v3's own regression was label BLURRING from putting LoRA on
  `embed_tokens`/`lm_head`.** 43 of its 63 newly-broken rows were
  `ComputeDetailedAmortization` (23) and `ComputeAmortization` (20), and 33 of
  63 named the WRONG operation. Paired McNemar p = 3.5e-05. A LoRA adapter on an
  embedding is a low-rank update to the WHOLE matrix, so every
  operation-name embedding moves. The masked variants in v4/v5 fixed that
  specific mechanism — and still regressed, for the parameter-split reason
  above.

**Unexplained and left open:** v6's formerly-poisoned family is 46/98 against
v5's 69/98. The vocabulary extension was helping those eight operations by ~20
rows while costing ~25 elsewhere, and that interaction is not accounted for by
anything above. It is the first thing to look at if this is picked up again.

### RE-PROMOTED 2026-08-20, and this time the queue is faster AND correct

`INFERENCE_QUEUE=sgee` is live again, after the root cause below was found and
fixed at the lease. The gate, on the same 16 rows that measured the defect:

| arm | run 1 | run 2 | run 3 | pattern |
| --- | --- | --- | --- | --- |
| new binary, `postgres` (control) | 11/16 | 11/16 | 11/16 | `.PPPPP.PP.P.P.PP` |
| new binary, **`sgee`** | **11/16** | **11/16** | **11/16** | **same pattern** |
| new binary, **`sgee`**, 16-way concurrent | 11/16 | 11/16 | — | same, **0 errors** |

Byte-identical to the local engine, to Postgres, and to itself across runs — the
reproducibility that was missing is back. And the queue now earns its keep:
**80 s against Postgres's 127 s** for the same sequential sixteen, and at 16-way
concurrency it absorbed every request in 20 s with **zero** `RESOURCE_EXHAUSTED`,
where a single local replica sheds 7 of 16 to its admission queue.

Cluster after the load, all three nodes: `last_applied == commit_index`,
`tick_errors 0`, `dlq_depth 0`, `apply_id_mismatches 0`, and `apply_rejections`
**0 and EQUAL across replicas** — the cross-replica comparison, not a comparison
against zero. Engine: **0 `[WARN]`, 0 `[ERROR]`, 0 foreign leases, 0
terminal-failure fallbacks.** That last group is the negative proof that matters:
the defence-in-depth branch never fired, so the broker is applying the filter.

**The deploy order was queue nodes first, engines second, and it is not
cosmetic.** All three nodes reported `live_tasks: 0` before anything moved, which
is the drain precondition — once the filter is live an untagged payload matches
no worker's filter and is handed to nobody. Nodes were rolled one at a time,
followers first and the leader last, so exactly one election happened.

**A control on the same binary came first, deliberately.** Deploying the new
engine while still on `postgres` and measuring 11/16 three times proves the code
change regressed nothing, so anything the flip changes is attributable to the
flip. Without it a good result reads as "the fix worked" and a bad one as "the
queue is still broken", and neither would be earned.

### The root cause, and why `INFERENCE_QUEUE=postgres` was the right holding position

**One variable, measured end to end on 2026-08-20.** The same 16 closing-cost
holdout rows, the same bytes, the same engine image, scored on which arm of
`ParseResponse`'s `outcome` oneof is set:

| arm | run 1 | run 2 | run 3 | row pattern |
| --- | --- | --- | --- | --- |
| local, `postgres`, 1 replica | 11/16 | 11/16 | 11/16 | identical every run |
| local, `postgres`, **375 concurrent background requests** | 11/16 | 11/16 | 11/16 | identical every run |
| production, **`sgee`**, 3 replicas | 4/16 | 7/16 | 7/16 | **different every run** |
| production, **`sgee`**, **1 replica** | 4/16 | 5/16 | 1/16 | **different every run** |
| production, **`postgres`**, 3 replicas | **11/16** | **11/16** | **11/16** | **identical, and identical to local** |

`.PPPPP.PP.P.P.PP` is the pattern local produces and the pattern production
produces on `postgres`. The two hosts now agree **row for row**, and production
went from a typical 6/16 to 11/16 — it was throwing away roughly **45% of the
model's answers**, not to a worse model but to the queue.

**`INFERENCE_QUEUE` is set to `postgres` on the Railway service as of
2026-08-20, and that is the fix.** The SGEE promotion recorded further down this
file is rolled back for the inference path. Do not re-promote it without
reproducing this table.

Four things about how this was found are worth more than the finding:

- **The elimination order was cheapest-first, and it mattered.** A 30-request
  periodicity probe (free, no config change) killed per-replica personality:
  lag-3 self-agreement **0.59 against 0.50 chance**, where three
  internally-deterministic replicas would give ~1.00. Then adding background
  load to the LOCAL engine — 375 concurrent requests sharing one prefix cache —
  killed batch shape and prefix-cache contamination together, because local
  stayed bit-identical through all of it. Only then was a live config touched.
- **Two external models were consulted and both were wrong, in the same
  direction.** Gemini 3.7 Flash High and GPT-5.3-Codex-High independently named
  shared prefix-cache / KV state under concurrent traffic, and both proposed the
  same decisive test: bypass the prefix cache in production. That would have
  cost a code change and a deploy to test a hypothesis the local control refutes
  for free. Both reasoned about what *could* break under concurrency; neither
  asked whether concurrency breaks it *here*.
- **`numReplicas: 1` was the test that pointed at the queue**, by exclusion. A
  single replica was MORE erratic (4, 5, 1), not less, so nothing about having
  three replicas explained it — which left the transport and the queue, and the
  queue is an env var.
- **ZERO `[WARN]` and ZERO `[ERROR]` throughout, on every SGEE run.** Every
  degrade branch in `SgeeAdmission` logs, so the fallback paths never fired.
  **SGEE was not degrading — it was returning wrong answers quietly.** That is
  strictly worse than a fallback, and it means "zero warns" proved the request
  was served by the cluster and proved nothing whatever about the answer.

**ROOT CAUSE FOUND: the SGEE lease is not partitioned by SURFACE, so the two
assistants steal each other's work.** The Postgres path carries the surface
through both halves and the SGEE path drops it entirely:

| | submit | lease |
| --- | --- | --- |
| Postgres | `PostgresAdmission(queue, **Surface**, local, deadline)` | `queue_->lease(**surface_**, worker_id_)` |
| SGEE | `SgeeAdmission(client, local, deadline)` | `client_.lease_blocking(worker_id_, visibility_ms_)` |

`SgeeLeaseSource`'s constructor takes no `Surface` and its `fill()` passes none
(`inference_admission.cpp`, `SgeeLeaseSource::fill`). `encode_prompt` writes
`{"prompt": ...}` and no surface tag, so the surface is not merely unused — it is
**not in the payload at all** and cannot be recovered downstream. Both services
then build a lease source against the SAME cluster, differing only in a worker
id (`::getpid() * 2 + 0` for strategy, `+ 1` for mortgage).

So the strategy assistant's owner thread can lease a MORTGAGE task, run that
prompt through the STRATEGY fine-tune, and complete it `OK`. The mortgage
grounding verifier then refuses parameters that came from a model trained on
option spreads — an honest refusal to a question that was never asked of the
right model.

It accounts for all four observations, which is what makes it the answer rather
than a candidate:

- **Zero `[WARN]`.** Nothing failed. The queue leased, the model decoded, the
  writeback completed, the RPC returned `OK` with a `Refusal` — every layer did
  exactly what it was built to do.
- **The failing row set changes run to run.** Which owner thread wins the race
  for a given lease is OS scheduling, so a different subset is stolen each time.
- **The total stays roughly constant.** Two workers poll, one is wrong, so about
  half of every batch is misrouted. Predicted 11 x 0.5 = 5.5; measured 4, 5, 7,
  4, 7, 7 — mean **5.7**.
- **One replica was no better** (4, 5, 1). Each process runs BOTH assistants, so
  halving the replicas does not change the ratio of wrong workers to right ones.
  This is exactly why `numReplicas: 1` failed to help and why that result
  pointed at the queue rather than at the fleet.

**The fix is to give the SGEE path the dimension the Postgres path already
has:** add `Surface` to `SgeeAdmission` / `SgeeLeaseSource`, write it into
`encode_prompt`, and make `fill()` release any lease whose surface is not its
own. Until then `INFERENCE_QUEUE=postgres` is the correct setting, and it is
what is deployed.

**Two external models found this independently and both were right** — Gemini
3.7 Flash High (via `agy`) and GPT-5.3-Codex-High (via `cursor-agent`), each
given the measurement and the file list and each reading the code themselves.
Both named the missing surface partition; both quoted the same two lines. That
is the opposite of the earlier consultation, where both were confidently wrong
about the prefix cache — and the difference is what they were given. The first
round got a prose description of symptoms and produced plausible mechanisms; the
second got **the isolated component plus the working control to diff against**,
and the control is what made it findable. "Diff the path that works against the
path that does not" is the instruction that turned two wrong answers into two
right ones.

**Do not read this as "SGEE is broken."** It is the queue for a *replicated task
log*, and the audit trail in `docs/SGEE_QUEUE_CLUSTER.md` is real work. What is
established here is narrower and completely certain: **routing model inference
through it costs 45% of the answers and all of the reproducibility**, and
Postgres was always the documented system of record and degrade target.

## Saved scenarios, and the row-level security under them

`SaveStrategy` / `ListStrategies` / `DeleteStrategy` on
`calculator.OptionsCalculator` let a Pro user name a position and reopen it
later. The stored unit IS a `StrategyRequest`, held as JSONB via protobuf's
`MessageToJsonString`/`JsonStringToMessage`, so the stored shape is the wire
contract and a field added to `StrategyRequest` needs no schema change.

**`Identity.id` could not be used to key the rows, and the reason is not
visible from reading it.** It falls back to the literal `"supabase-user"` when a
token verifies but carries no `sub`, and to `"licence"` on the licence path — so
two different people can share one `id`. It is also the KEY LABEL on the
API-key path (`acme-risk`), which names a site rather than a person, and
`KeyType` cannot separate those: a Supabase user and a publishable key are both
`Publishable`. Hence `Identity.subject`, set ONLY from a verified `sub`, empty
otherwise. Anything user-owned gates on it being non-empty.

**The subject check is NOT subject to `PRO_GATE_MODE`.** Every other gate in
`api_key.cpp` is commercial policy that Off/Warn may switch off; this one is
not. Without a subject there is no per-user key, and proceeding would write
every caller's scenarios into one shared bucket they could all read. Honouring
`Off` here would turn an entitlement switch into a data-leak switch. Gated by a
test that asserts UNAUTHENTICATED *with `PRO_GATE_MODE=off`*, mutation-checked.

**`calculator_service.cpp` still has ZERO reachable libpq symbols, and
`strategy_store` is split into two units to keep it that way.** The interface
(`strategy_store.cppm`) names no pg type and imports only `std`; `import pg;`
lives solely in `strategy_store.cpp`, whose imports are not re-exported. A
single-file module would have satisfied the compiler and silently destroyed
that invariant for every RPC in the file, pricing included. Verified on the
built objects, not by reading:

```
nm -uC calculator_service.cpp.o | grep -c 'pg::'  -> 0
nm -uC strategy_store.cpp.o     | grep -c 'pg::'  -> 13
nm -uC pg.cppm.o                | grep -c 'PQ'    -> 18
```

### The FK: migration 03 said "impossible", was WRONG, and 05 restores it

`01_init.sql` created `saved_strategies.user_id` as `UUID REFERENCES
public.users(id)` and asked for it to be "repointed at `auth.users(id)`".
Migration `03` argued that repoint was impossible because `auth.users` is in
Supabase's Postgres while this table is in Railway's, and a foreign key cannot
cross a database — so it made `user_id` TEXT and accepted "deleting a user no
longer cascades" as a necessary cost.

**The premise was false.** Auth here is SELF-HOSTED GoTrue on Railway
(`supabase-auth-production-c656.up.railway.app`, which the production frontend
is built against) running against **this** database. Measured:

```
SELECT nspname FROM pg_namespace ...   -> auth, public
SELECT to_regclass('auth.users')       -> auth.users
```

— and that is also why the role list contains `supabase_auth_admin` and
`authenticator`. There was never a boundary to cross. Migration `03` reasoned
from the PRODUCT'S NAME rather than from the connection string and wrote the
conclusion down as settled; its banner now carries a correction pointer rather
than being quietly edited, because the mistake is the instructive part.

Migration `05` converts `user_id` back to `uuid` and restores
`REFERENCES auth.users(id) ON DELETE CASCADE`. Deleting an account now reaps its
scenarios, with no webhook and no sweep — gated by
`test_strategy_store_pg` section 8, which saves two scenarios, deletes the auth
user, and asserts both are gone; mutation-checked by dropping the constraint.

Three consequences worth holding on to:

- **The `::uuid` cast in the policy RAISES on a malformed value** rather than
  matching nothing, so a non-uuid subject would surface as a database error
  instead of a fail-closed empty. `strategy_store.cpp` therefore validates the
  subject is a uuid BEFORE any statement runs — the cast is safe by
  construction, not by hope.
- **RLS refuses a foreign `user_id` before the FK ever sees it.** Rehearsed on
  the live database: inserting another user's row as `ofc_app` fails with "new
  row violates row-level security policy", and only bypassing RLS reaches the
  FK's own refusal. Outer guard first.
- **A deleted account with a still-valid token is a real state**, not a
  theoretical one — an access token outlives the account by up to an hour. That
  FK violation is mapped to `StoreError::UnknownUser` → `UNAUTHENTICATED`
  ("This account no longer exists. Sign in again."), because "temporarily
  unavailable, try again shortly" is the opposite of true for an account that is
  gone.

Migration 05 is guarded on `auth.users` existing, so a bare local database with
no GoTrue still applies cleanly. That guard is a place a control could silently
go missing, so section 0 of the test asserts the constraint EXISTS wherever
`auth.users` does. Its orphan cleanup runs UNCONDITIONALLY rather than only
inside the type-conversion branch — scoping it to the conversion made the
migration succeed once and fail every time after, which is the worst shape a
migration can have.

### RLS: `ENABLE ROW LEVEL SECURITY` alone would have been inert

The engine connects as `postgres`, and measured on the live database:

```
SELECT rolsuper, rolbypassrls FROM pg_roles WHERE rolname = current_user;
-> t | t
```

**Postgres always bypasses row security for a superuser or a BYPASSRLS role.**
`FORCE ROW LEVEL SECURITY` does not help — it only removes the TABLE OWNER's
exemption, never a superuser's. So enabling RLS and writing a policy would have
produced something `\d` displays and that filters nothing: worse than no RLS,
because it reads as protection.

Migration `04` instead creates **`ofc_app`, a NOLOGIN, NOSUPERUSER, NOBYPASSRLS
role**, and the store drops into it **per transaction** with `SET LOCAL ROLE`.
A superuser may `SET ROLE` to anything; inside that transaction `current_user`
IS the unprivileged role, so the bypass no longer applies and the policy
genuinely filters. It reverts at COMMIT/ROLLBACK, so a pooled connection is
never handed on with reduced privilege.

NOLOGIN is load-bearing: nothing ever connects AS `ofc_app`, so it needs no
password. That is what makes this work with **no new secret, no second
connection string, and no Railway env change** — the two alternatives (repoint
`DATABASE_URL`, or give the store its own URL) both need a password this
repository must not carry, and the first also serves the inference queue, so a
missed grant would take the assistants down rather than one feature.

The subject travels as a transaction-local GUC:

```
BEGIN;
SELECT set_config('app.current_user_id', $1, true);   -- bound param, is_local
SET LOCAL ROLE ofc_app;                               -- constant, no params
<the query>
COMMIT;
```

Three details are load-bearing. `set_config` runs BEFORE the role drop, so the
GUC is written by the privileged role. `is_local => true` makes the setting die
with the transaction — a session-level setting here would be a cross-user leak
with a very long fuse across a connection pool. And `SET LOCAL ROLE` cannot take
a parameter, which is exactly why the role is a compile-time constant while the
subject is bound.

The policy fails CLOSED: `current_setting(..., true)` is NULL when unset, and
`nullif(..., '')` collapses an empty subject to NULL too, so forgetting to set
it yields nothing rather than everything. `WITH CHECK` is present as well as
`USING` — `USING` alone would let a caller INSERT a row under someone else's
`user_id` and merely be unable to see it.

**Proven to be real defence in depth, not decoration.** Deleting the
application's own `WHERE user_id = $1` from `list` and `remove` and re-running
`test_strategy_store_pg`: **before RLS that mutation failed 3 and 6 checks; with
RLS all 27 still pass**, cross-user isolation included. The database alone
carries the guarantee.

`test_strategy_store_pg` section 0 asserts the POSTURE directly — `relrowsecurity`,
`relforcerowsecurity`, the policy's existence, and that `ofc_app` is neither
superuser nor BYPASSRLS — because behaviour cannot see it: the application's own
WHERE clause produces identical results whether or not RLS exists, so dropping
the policy would leave every other check green. Same lesson as the AdSense
denylist: assert what is in force, not what the code intends.

**`inference_jobs` is deliberately untouched** — a shared work queue, not
per-user data; RLS there would break both assistants for no confidentiality
gain. `public.users`/`public.profiles` likewise: both empty and unread, and
enabling RLS on a table with no policy denies ALL access, which would sit
dormant and then break whatever first used them.

Gates: `test_calculator_service` (62 checks, in-memory fake store, no libpq),
`test_strategy_store_pg` (31 checks, real Postgres, NOT registered with
`add_test` — returns 77 when `DATABASE_URL` is unset rather than passing
vacuously), and `saved-scenarios.test.ts` (12 checks). The frontend routes the
two refusals by gRPC STATUS CODE — UNAUTHENTICATED offers sign-in,
PERMISSION_DENIED offers checkout — never by message text, and the test varies
the wording while holding the code fixed, mutation-checked by transposing the
two codes.

**`buildStrategyRequest` is EXTRACTED, not duplicated.** Saving has to send
exactly what pricing sends or a reopened scenario prices differently from the
one saved; two copies would agree the day they were written and drift on the
first field added to `Leg`.

## State assumptions, and why RLS is the WRONG tool here

`RefreshStateAssumptions` / `GetStateAssumptions` on `sensen.finance.Finance`
carry the weekly US Census ACS refresh that used to live in the mortgagefv web
app. Fifty rows of per-state housing assumptions — median price, median rent and
a derived property-tax rate — behind fifty programmatic SEO pages.
`docs/STATE_ASSUMPTIONS_HANDOFF.md` is the client-facing contract.

**The table is in THIS database, and the handoff said otherwise.** It described
`public.state_assumptions` as already existing with the backend writing it —
true, but in the *app's* Supabase, for which this backend holds no connection
string. The only hosted-Supabase material in `config/.env` belongs to an
unrelated product and is not even a libpq URL. Migration `07` creates and seeds
it here. Reason from CONNECTION STRINGS rather than product names; migration 03
reasoned from the product's name once and wrote a false conclusion down as
settled.

**RLS is largely theatre on this table, and the reason matters more than the
conclusion.** Every other RLS migration in this tree protects TENANCY — rows
belong to a subject, scoped by it. This table has no tenants: fifty rows of
public Census aggregates that anyone may read. There is no confidentiality to
protect, only INTEGRITY. What actually does that work, strongest first:

1. **CHECK constraints** carrying the plausibility bounds. They bind EVERY
   writer including `postgres` and a hand-typed psql session — strictly stronger
   than an RLS `WITH CHECK`, which binds only policy-scoped roles. Measured:
   `median_price = 5` as superuser is refused.
2. **A column-scoped `GRANT UPDATE`** to `ofc_refresh` (NOLOGIN, NOSUPERUSER,
   NOBYPASSRLS) on exactly six columns. `insurance_annual`, `state_income_tax`
   and `note` are unwritable BY THE DATABASE, so a refresh cannot destroy
   hand-authored content even if this code tries. Proven: writing an editorial
   column as `ofc_refresh` is `permission denied`, as is DELETE.
3. **A role separate from `ofc_app`**, which gets SELECT only — a
   saved-strategies bug cannot write census columns, and vice versa.

**And the honest limit, which INVERTS saved_strategies.** There, forgetting the
subject GUC fails CLOSED. Here the connection is SUPERUSER, so a failed
`SET LOCAL ROLE` fails OPEN. `state_refresh.cpp` therefore refuses to run the
UPDATEs if the role drop errors — that refusal is the only thing making the
column grant mean anything at runtime.

**HIPAA does not apply and is not claimed.** Public aggregate Census housing
data about states: no PHI, no covered entity. Asserting otherwise would be a
false compliance claim, the same thing `fips_mode.cppm` refuses to make about
FIPS. What the intent DOES translate to is implemented: per-row provenance
(`data_source` / `data_year` / `refreshed_at`), a `job_runs` audit row, least
privilege, integrity at rest, and a key that is never logged.

### The first live run wrote NOTHING and reported success

Fifty rows validated, fifty UPDATEs issued, transaction committed,
`states_updated = 0`. The RLS SELECT policy named `ofc_app` and not
`ofc_refresh`, and **under RLS an UPDATE must first SEE the row.** Nothing
errored — an UPDATE matching zero rows is an ordinary UPDATE.

Two fixes, because one was not enough. The policy became `TO PUBLIC`, which is
what this data is. **And a zero-write run now rolls back and returns a
refusal** — the count was in the response the whole time, and a weekly job
reporting `ok` is one nobody reads. The success channel has to be wrong for the
failure to surface.

### The write was open to anyone, and quota is not authorisation

`RefreshStateAssumptions` is the ONE write on a service that is otherwise
entirely read-only, and it shipped with only a `CHARGE` in front of it — which
meters volume and authorises nothing. Found while writing the handoff sentence
describing which credential the admin button needs, and finding the honest
answer was "none".

**`data_year` is what makes that serious.** Every bound the validator enforces is
a PLAUSIBILITY bound, and a 2015 ACS vintage satisfies all of them — so an
anonymous caller pinning an old year rewrites all fifty states with decade-old
figures nothing downstream can distinguish from current ones. The rows would
carry honest provenance saying 2015, which no reader checks. Not a crash and not
a refusal: quiet, plausible, wrong data on the site.

Now **partner only** — not `authenticated`, not `pro`. The admin trigger is a
SERVER-side call from the app holding the issued partner key; a Pro subscriber is
a customer of the calculator, not an operator of it. Written as
`!_id.authenticated` the gate would pass an anonymous-vs-signed-in test and still
let every subscriber rewrite the site, so `test_state_assumptions_gate` exercises
the refuse direction with a VALID pro key, and is mutation-checked against
exactly that variant.

**It does NOT honour `PRO_GATE_MODE`**, for the same reason the saved-scenarios
subject check does not: every other gate here is commercial policy that Off/Warn
may switch off, and this one is an integrity control. It applies with more force,
because the blast radius is not one user's rows. `GetStateAssumptions` stays
open — public aggregates, nothing to authenticate.

### Design points that earned themselves

- **Candidate vintages are DERIVED from the clock**, not hardcoded. The handoff
  specified `[2023, 2022]`; derived candidates found **2024** — a full vintage
  newer — and the literal would have rotted every January with a failure that
  reads as an upstream outage.
- **An aborted run does NOT touch `refreshed_at`.** Bumping it on a run that
  wrote nothing makes every downstream staleness check lie — the LIVE-badge
  defect in a different costume.
- **Out-of-bounds values are REFUSED, never clamped**, and counted in
  `states_rejected`. A clamped value is a number nobody measured that nothing
  downstream can distinguish from one that was.
- **`refreshed_at` is a STRING, not a `Timestamp`.** An absent value must be
  distinguishable from `1970-01-01`, and with a numeric timestamp it is not.
- **The API key is a QUERY PARAMETER** (Census's design), so the fetch never
  logs the URL it built. `market_data.cppm` logs host+path on error, which is
  right there and would leak the key here; that shape is deliberately not reused.
- **A refusal travels as `OK` with `ok=false`**, not as a transport error — a
  caller must tell "the site is serving last week's numbers" apart from "the RPC
  did not happen", and a status code collapses those. `NotConfigured` is the
  exception (`FAILED_PRECONDITION`): an engine with no `CENSUS_API_KEY` is a
  supported build, exactly like an empty `MODEL_URL`.

### Scheduling: catch-up, not a calendar, on both replicas

A six-hourly tick asks "has a run succeeded in the last eight days?". A calendar
slot is missed whenever a deploy lands on the hour, and a missed weekly slot is a
week of staleness nothing reports; asking about the OUTCOME cannot miss.

Both replicas run the timer, made safe by `pg_try_advisory_lock` rather than by
electing a leader — Railway replicas share a hostname and have no stable
identity, as this file documents at length. The loser takes the `ABORTED` path.
The sleep is **interruptible**: `sleep_for` would hang a deploy for six hours.

### `finance_service.cpp` takes INJECTED hooks, and that was forced

`state_refresh`'s implementation unit imports `pg`, and `finance_service.cpp` is
compiled into two pricing test targets that deliberately carry no libpq. Merely
taking the ADDRESS of `state_refresh::run_refresh` there broke their link — so
`RegisterFinanceService` takes `StateRefreshHooks` and only `main.cpp` names the
implementation, the pattern `calculator_service` already uses with
`IStrategyStore`. The finance service is now testable without a database, which
it was not before. An unset hook is a SUPPORTED state answering
`FAILED_PRECONDITION`, not a crash.

Gates: `test_state_refresh` (19 checks, interface only, no libpq — with
`static_assert`s that fail the BUILD if the `constexpr` helpers stop being
constant-evaluable) and `test_state_assumptions_gate` (6 checks, a real
in-process server, both directions). The gate test is a SEPARATE binary because
`KeyRegistry` is a Meyers singleton reading `FINANCE_API_KEYS` once at first
use, so one process holds one key configuration for its life.

## Pro tier and quota

Entitlement flows through Supabase `auth.users.app_metadata.tier` (never
`user_metadata`, which is browser-writable) or a signed licence
(`HMAC-SHA512[0:32]`, base64url). `profiles.tier` is dead; nothing reads or
writes it.

**`PRO_GATE_MODE` is `enforce`, by decision, in Railway and in `config/.env`.**
An earlier version of this file said `warn` — observe-only, logging would-denies
without denying, "until a live checkout round trip is proven." That was stale in
both halves: the live value was already `enforce` when it was read on
2026-08-06, and the owner confirmed `enforce` as the intent the same day. It is
not waiting on anything, and changing it is not a documentation edit.

Two gates, both live, **both verified against production in both directions**:

| gate | free | Pro |
| --- | --- | --- |
| `check_strategy_entitlement` (`CalculateStrategy`) | 1 leg | 2+ legs |
| `check_assistant_entitlement` (the strategy assistant; the mortgage assistant's own gate left with it, 2026-10) | — | every call |

Anonymous 2-leg → `PERMISSION_DENIED`. The same request with a signed licence →
`maxProfit 1275, maxLoss -725, breakEven 587.25` on a 580/600 bull call spread,
which is the closed-form answer for a 7.25 debit. **Verify the ADMIT direction,
not only the refuse direction** — a gate that refuses everyone passes a
refuse-only test, and this one stands in front of the product's entire reason to
exist.

`check_assistant_entitlement` was shared by two assistants on purpose: its
rationale is the cost asymmetry of running a 0.6B model at all, which is not a
property of which model it is. Only the copy and the log label are per-surface
(`kStrategySurface`, and `kMortgageSurface` until it left with that service in
2026-10; `kStrategySurface` is the only instance now) — see the struct's comment for
why the message is stored whole rather than templated.

What enforce means at the two client surfaces, neither of which is a backend
concern and both of which are now user-visible:

- optionsandfuturescalculator.com is a multi-leg calculator, so an anonymous
  visitor is refused on every strategy except a lone call or put. That refusal
  renders as `UpgradePrompt` — heading **"Needs Pro"**, the engine's own
  sentence, and the checkout buttons — rather than through the error branch
  under "Unavailable" in loss red, which is what it did until 2026-08-06.
  `useCalculatorStore` discriminates on the gRPC **status code** (7), never on
  the message text, which was reworded twice in a single day.
- mortgagefvcalculator.com USED to get `PERMISSION_DENIED` on every anonymous
  `ParseOperation` from this engine, so that integration needed a Pro credential before
  the assistant did anything at all. That call no longer reaches this engine (the
  assistant runs in `nest-egg-loan`); the `sensen.finance.Finance` RPCs the site
  also uses are ungated and unchanged.

Task #44 — a live $0 Stripe round trip — remains unproven and needs owner
authorization, because it puts a real card on an account shared with other apps.
Enforce is live independently of it.

### Exercising the key and quota gates LOCALLY, and the loader that made it possible

**BOTH GATES WERE SILENTLY OFF IN EVERY LOCAL RUN, and the cause was the
shell, not the code.** `FINANCE_API_KEYS` and `QUOTA_POLICY` are BARE JSON in
`config/.env`:

```
FINANCE_API_KEYS={"<sha512>":{"id":...,"scopes":["finance","assistant"]}}
```

The value is unquoted, so `set -a; . config/.env` treats every `"` as a quoting
metacharacter and DELETES it. Measured 2026-09-22: `QUOTA_POLICY` is 316 bytes
in the file and **286** in the environment — exactly its 30 double quotes gone —
and `{anonymous_tier:anonymous,...}` is not JSON, so the engine logs
`QUOTA_POLICY is not valid JSON; quotas stay DISABLED` and serves everything.
Confirmed against the engine that had been running since the previous session
by reading `/proc/<pid>/environ`: `FINANCE_API_KEYS len=293` against the file's
319. **Nothing was broken and nothing warned** — a local run simply measured an
engine with both controls off while looking entirely healthy.

`scripts/run_with_env.py` parses the file itself and `execve`s, so no shell ever
sees the values. `scripts/probe_key_and_quota.py` is the gate that proves the
loader worked and that the controls do what they claim; it speaks NATIVE gRPC
with a generic channel and hand-encoded protobuf, so `x-api-key` and `origin`
are fully under its control.

**Railway is NOT affected** — it sets the container environment directly, with
no shell in the path. Both variables arrive there at their full 319/316 bytes,
verified through the API. This was only ever a local-loader defect, which is
precisely why it survived: production was correct the whole time.

**`FINANCE_REQUIRE_KEY` is UNSET, so the key gate runs in OBSERVE — in
production too.** Measured both directions on a local engine, and the honest
reading is that on the finance surface **the API key is identification and
metering, not access control**:

| case | Observe (production) | `FINANCE_REQUIRE_KEY=enforce` |
| --- | --- | --- |
| valid key, no origin | OK | OK |
| valid key + allowed origin | OK | OK |
| valid key + FOREIGN origin | **OK** | `PERMISSION_DENIED` not registered for this site |
| bogus key | **OK** | `UNAUTHENTICATED` unrecognised API key |
| no key at all | **OK** | `UNAUTHENTICATED` no API key supplied |

That is consistent with the design stated above — the Finance RPCs are
deliberately ungated and the Pro gate is what protects the assistants — but
write it as what it is: in Observe an **origin-locked publishable key is not
origin-locked**, because the binding is only consulted on the enforcing path.

### `FINANCE_REQUIRE_KEY=enforce` WOULD TAKE THE CALCULATOR DOWN, and the name hides it

Measured 2026-09-23, after "fix the FINANCE_REQUIRE_KEY issue". Three
independent facts, each verifiable on its own:

1. **`KeyRegistry::authenticate()` is called by ALL FOUR services** —
   `finance_service.cpp`, `calculator_service.cpp`, `assistant_service.cpp` and
   `mortgage_assistant_service.cpp`. Despite its name this is an **engine-wide**
   switch, not a Finance-service one.
2. **`FINANCE_API_KEYS` holds exactly ONE key**, `mortgagefvcalculator`
   (`tier partner`, `scopes [finance, assistant]`, origin-locked). **There is no
   key for optionsandfuturescalculator.com at all.**
3. **The calculator frontend sends no key.**
   `frontend/src/lib/licence.ts::authMetadata()` sets `x-api-key` only from a Pro
   **licence** (`if (info)`), so it returns `{}` for every anonymous visitor. The
   site's "own publishable key" exists only in that function's comment and in
   `docs/API_SECURITY.md` §5 — it was never issued, configured or sent.

Under Enforce, `Outcome::NoKey` returns `UNAUTHENTICATED`. So the flip refuses
**every anonymous visitor to optionsandfuturescalculator.com, on all four
services**, while mortgagefvcalculator.com — server-side, key attached, no
`Origin` — keeps working perfectly. **The site that breaks is not the one the
variable is named after**, which is what makes this worth a section rather than
a line. `enforce` has exactly one precondition: issue the calculator its own
publishable key and ship it in the bundle.

**A SECOND defect, and it is the one with no alarm.** `docs/API_SECURITY.md`
said Enforce was `FINANCE_REQUIRE_KEY=1` until 2026-09-23. `1` is **Warn**,
which SERVES every request. An operator following the security document — the
one you would read when deciding to switch the gate on — would have got a gate
that refuses nobody, with the boot banner reading `WARN (serving, logging what
enforce would do)` and every probe green. `FINANCE_API.md`, `BUSINESS_API.md`
and `MORTGAGEFV_INTEGRATION.md` all carried the correct table throughout, so it
was one stale copy beside three right ones.

**Nothing in the test suite referenced `FINANCE_REQUIRE_KEY`**, which is how the
document and the code drifted with no mechanism that could notice. The mapping
is now a pure exported function, `auth::parse_require_mode`, gated by section 10
of `test_api_key_entitlement` (15 checks, 90 total). Pure deliberately:
`KeyRegistry` is a Meyers singleton reading the environment once at first use,
so pinning three modes through the registry would cost three binaries — which is
exactly why `test_state_assumptions_gate` is its own. Mutation-checked with
`CCACHE_DISABLE=1`: making `1` mean Enforce reproduces the documented lie and
fails exactly those 2 checks and nothing else.

Unrecognised values — including `Enforce`, `ENFORCE`, `true`, `yes`, `on`, `3`
and `" enforce"` — all fall back to **Observe**, asserted, so a typo in a deploy
variable cannot start refusing production traffic. `pro_gate_mode()` carries the
identical mapping and was swept: its documentation is correct everywhere.

**FACT 2 AND FACT 3 ABOVE WERE CLOSED THE SAME DAY: the calculator now HAS its
own publishable key.** Issued 2026-09-23 with `calculator_engine issue-key` —
`id optionsandfuturescalculator`, publishable, **tier `anonymous`**, scopes
`[calculator, finance]`, origin-locked to the apex, `www` and the `workers.dev`
host, no expiry. `FINANCE_API_KEYS` now holds two keys; the
`mortgagefvcalculator` entry was asserted byte-identical before and after, and
nothing was rotated. It reaches the browser as `NEXT_PUBLIC_FINANCE_API_KEY`,
baked into the static export beside `NEXT_PUBLIC_SUPABASE_ANON_KEY`, and
`authMetadata()` sends it whenever there is no Pro licence to send instead.

**THE TIER IS THE FIELD THAT COULD HAVE THROTTLED THE SITE 50x, SILENTLY, IN
OBSERVE MODE.** `quota.cpp` buckets by caller id, so one key shared by every
visitor is ONE bucket — a per-caller tier would cap the entire site at that
tier's rate. `free` is 120 req/min against anonymous's 6000. And this lands
regardless of `FINANCE_REQUIRE_KEY`, because `api_key.cpp` assigns the
identity's id, tier and limits at lines 818-823, **before** the origin check,
the scope check, or the mode check. **The auth switch is not the immediate
surface of a new key; the quota bucket is.**

Measured rather than reasoned, on a local engine with a deliberately tiny policy
(anonymous 5/min, free 2/min) chosen so the tiers are distinguishable by
BEHAVIOUR rather than by re-reading the config that set them:

| caller | served before refusal | engine's own refusal |
| --- | --- | --- |
| the site key | 4 | `quota exceeded for tier 'anonymous'` |
| unkeyed | 5 | `quota exceeded for tier 'anonymous'` |

The refusal naming `anonymous` is the tier assertion. The unkeyed caller still
holding its full allowance after the keyed bucket was spent is the ISOLATION
assertion — and that isolation is the actual win today: before this key, the
site's traffic shared `~anonymous` with any third party pointing at the host.

Verified under `FINANCE_REQUIRE_KEY=enforce`, the only mode where origins and
scopes are consulted: allowed origin admitted, **foreign origin
`PERMISSION_DENIED`**, bogus key and no key both `UNAUTHENTICATED`, `calculator`
scope admitted, `assistant` scope refused. The assistant exclusion is
deliberate — that surface is Pro-only and a subscriber sends their LICENCE,
which is verified by signature and never consulted against the registry, so the
scope list cannot reach them.

**No user-visible behaviour changes.** `Outcome::Ok` and `Outcome::NoKey` both
fall to the `default:` arm of `strategy_outcome_clause`, so a two-leg strategy
still refuses with the identical "Multi-leg strategies are a Pro feature" copy
and the identical `PERMISSION_DENIED` the frontend routes on.

**Deploy order does not matter, which is unusual enough to state.** In Observe an
unrecognised key returns before the id is assigned, so a frontend shipped ahead
of the registry lands in `~anonymous` — exactly today's behaviour — and a
registry updated ahead of the frontend knows a key nobody sends. There is no
window in either direction.

Gated by `frontend/src/lib/site-key.test.ts` (5 checks), mutation-checked twice:
removing the site-key branch fails exactly the 2 behaviour checks, and making
the assignment unguarded fails exactly the degrade check. That degrade check is
the one that matters — a build without the variable must send NO header rather
than an empty one, because an empty `x-api-key` is `Outcome::Malformed` and not
`Outcome::NoKey`, which are different refusals the day the gate is enforced.

**THE TWO GATES ARE ORDERED, and the order changes the error a user sees.**
Under Observe an anonymous `ParseOperation` is refused by the PRO gate, with the
`kMortgageSurface` message pointing the caller at the free Finance RPCs. Under
Enforce the KEY gate refuses first and that redirection is never reached. Both
are correct; a test asserting only the `PERMISSION_DENIED` shape reports the
enforcing engine as broken, which is exactly what the first run of the probe
did.

**The ADMIT direction is now covered too, which is the half a refuse-only test
cannot see.** The issued partner key carries `scopes [finance, assistant]`, and
with it `ParseOperation` passes BOTH gates and stops at inference instead
(locally `DEADLINE_EXCEEDED`, because no weights are present). Assert
"not `PERMISSION_DENIED`/`UNAUTHENTICATED`", not a success payload — what comes
back after the gates is a statement about the model, not about entitlement.

**QUOTA: the key SELECTS THE TIER, and the buckets reconcile to the request.**
With a deliberately tiny policy (anonymous 4/min, partner 10/min) and 14
requests each way:

| caller | served before refusal | refusal |
| --- | --- | --- |
| unkeyed | 1 | `quota exceeded for tier 'anonymous' on ComputePayment (request rate); retry in 15s` |
| the partner key | 7 | `quota exceeded for tier 'partner' on ComputePayment (request rate); retry in 6s` |

**Those counts are exact, and that is the real finding.** 4 minus the 3 earlier
unkeyed probe calls is 1; 10 minus the 3 earlier keyed calls is 7. Two separate
per-caller buckets, metered precisely, with the tier taken from the key registry
even though `QUOTA_API_KEYS` is unset (`Quotas ENABLED: 4 tiers, 0 keys`) — so
`QUOTA_API_KEYS` is a SECOND, independent way to assign a tier, not the only
one. A burst that only hammered anonymously would have passed against an engine
that metered everyone identically.

Note the policy's top-level key is **`anonymous_tier`**, not `default_tier`.

`quota.cpp` collapses **every unkeyed caller into one shared `~anonymous`
bucket**. A per-user-looking anonymous limit is therefore a site-wide limit; it
is sized as what it is:

| tier | req/min | compute-units/hr | scope |
| --- | --- | --- | --- |
| anonymous | 6000 | 120,000 | shared, but **per replica** — see below |
| free | 120 | 3,600 | per caller, **per replica** |
| pro | 600 | 240,000 | per caller, **per replica** |
| partner | 2400 | 1,200,000 | per caller, **per replica** |

**Every number in that table is multiplied by the ENGINE's replica count, and
the service instance sets `numReplicas: 2`** (lowered from 3 on 2026-08-21 for cost —
see the memory section above) (raised from 2 on 2026-08-10). `callers_` is an in-process
`std::unordered_map` behind a process mutex (`quota.cpp:82`), a Meyers singleton
with no persistence of any kind, so each replica refills its own buckets. The
effective anonymous ceiling is **18,000 req/min at three replicas**, not 6000,
and which replica a caller lands on decides whether they are refused. Every
other row multiplies the same way: free 360, pro 1800, partner 7200. An earlier version of this
file called the anonymous bucket "shared site-wide" full stop; that was written
before `numReplicas: 2` arrived in `9445ac5` and was wrong from that commit
onward. Envoy's local rate limit (100 tokens, 10/s refill, `envoy.yaml:105-127`)
is per-replica for the same reason — it is a per-container sidecar, not a
cross-replica balancer.

**`numReplicas: 3` is intentional** (raised from 2 on 2026-08-10; 2 was
confirmed intentional on 2026-08-08 for the reasons below, and all of them still
apply). The reason is crash and host-failure availability for two live sites
plus capacity headroom — **not** deploys. Railway's blue/green deploy overlap is gated on `/healthz` at the
*deployment* level and gives zero-downtime releases identically at one replica,
so "we need 2 for deploys" is a wrong argument that has already been made once
in this repository. What 2 replicas genuinely buys: `start.sh:185-189` exits the
container when either the engine or Envoy dies, so at one replica every crash is
a full outage for both sites lasting restart plus the 20 s
`healthcheckInitialDelay`; and `restartPolicyMaxRetries: 3` means a
crash-looping deployment stops being restarted at all, which is survivable at
two replicas and a hard outage at one.

**Why three rather than two, as of 2026-08-10 — and what it does NOT buy.**
Three is for plain availability and capacity headroom: one more simultaneous
container loss survivable, and one more instance absorbing the crash-restart
window that `restartPolicyMaxRetries: 3` can otherwise turn into a hard outage.

It buys **nothing toward running a consensus cluster**, and the first version of
this note claimed otherwise. Raft across Railway *replicas of one service* is
structurally impossible here, for reasons that have nothing to do with how many
there are:

- **No stable per-replica address.** `<service>.railway.internal` resolves to a
  randomly chosen replica IPv6, not to a node. `RAILWAY_REPLICA_ID` is a UUID in
  each container's own environment, for logging — peers cannot query it, and
  there is no ordinal index (the feature request for one is open, uncommitted).
  A `dig` against the internal name does return one record per replica, so the
  current address SET is discoverable, but nothing binds an address to a durable
  identity across a restart.
- **Volumes cannot be attached to a service with `numReplicas > 1` at all.**
  Railway disallows the combination. So there is nowhere for a node to persist
  its Raft log, currentTerm or votedFor — the exact state Raft must fsync before
  replying to any RPC. This is also why the Postgres substrate is not merely the
  better choice for durable work but the ONLY one available while replicas are
  in use.
- **Every deploy is a whole-cluster replacement.** Railway's zero-downtime
  release is a blue/green cutover at the *deployment* level: an entirely new set
  of containers is stood up, health-gated, then traffic cuts over and the old set
  disappears together. Raft's reconfiguration protocol is designed for
  incremental single-node membership change, not for its whole quorum being
  swapped at once.

Railway's own idiom for N individually-addressable, durable peers is **N
separate services**, each with its own volume and its own stable
`*.railway.internal` name — which is how their MongoDB replica-set template is
built. That is a materially different topology from a `numReplicas` bump, and it
is not what this service is.

The known costs, all accepted, and now scaling by three rather than two: the
quota multiplication above, ~3x model memory once weights are deployed,
per-replica assistant admission queues (one replica can answer
`RESOURCE_EXHAUSTED` while another's owner thread idles), and ~3x Alpaca calls
with independently-tripping circuit breakers. Container cost rises by half
again over two replicas. None is a correctness
break — every RPC is stateless per request and there is no durable local state
to split-brain, because there is no volume. The admission-queue fragmentation is
what the shared inference queue is being built to fix.

### An enforcing gate made the post-deploy probe accuse the engine

Measured 2026-11-26, against production, while verifying the live sites.

`scripts/probe_live_engine.py` is the only thing that can check the DEPLOYED
engine, and it reported:

    VERDICT: FAILED
      - field 15 absent — OLD ENGINE
      - calendar P&L still flat — legs on a single clock

Both lines were false. The engine was correct and current. What actually
happened is that a calendar spread is TWO legs, multi-leg is Pro, `PRO_GATE_MODE`
is enforce, and the probe was anonymous — so the call came back grpc-status 7
with the engine's own message, "Multi-leg strategies are a Pro feature ... This
position has 2 legs", and NO message frame at all. The probe read only the body,
found no field 15 in zero bytes, and blamed the build.

Three separate defects let a refusal impersonate a regression, and each is a
class worth recognising elsewhere:

  1. **grpc-status arrives in the HTTP HEADERS on a trailers-only response.**
     A gRPC-Web call that fails before producing a message has no trailer frame
     to read. Anything that parses only the body cannot see why it failed. The
     probe now reads the status BEFORE it reads any field.
  2. **In proto3 a double equal to 0.0 is not written to the wire.** "No tag for
     field 15" and "field 15 == 0" are the same bytes, so "ABSENT" was never
     evidence of an old build. It now prints the presence set and says
     "absent OR 0.0".
  3. **A length-delimited field's length is a varint, not a byte.** The walk
     read it as one byte. Measured on a live 43,539-byte single-leg response the
     old walk produced 1 bogus tag out of 1070 and the corrected walk 0 — so
     this one is LATENT, not the cause here, because every repeated element
     happens to be under 128 bytes. It is fixed anyway: the first `PnLPoint` or
     `MatrixCell` that grows past that would desynchronise the whole walk.

The exit codes are now three, because "nothing is wrong" and "I could not look"
are different claims: 0 LIVE, 1 FAILED, 3 INCOMPLETE. Anonymous runs get 3 and
name the remedy; `--api-key` runs the calendar checks for real; `--skip-pro` accepts
the reduced coverage explicitly and returns 0. A bogus key returns 1, which is
the positive control that the gate can still fail — verified, not assumed.

The general rule, which this repo has now paid for twice: **a gate must report
the cause it measured, not the cause it was built to look for.** The first
version of this check could only say OLD ENGINE, so that is what it said about
an entitlement refusal. A gate that names the wrong cause is worse than no gate:
it gets deleted after the second false alarm, and it hides the real failure in
between.

## SGEE queue cluster (`sgee-queue-1/2/3`)

The N-separate-services topology described just above is no longer hypothetical.
Three services in the same project and environment — `sgee-queue-1`,
`sgee-queue-2`, `sgee-queue-3` — each run **one** replica of
`backend/Dockerfile.queue-node` with **its own `/data` volume**, and together
they are one Raft cluster. Do not "simplify" this into one service with
`numReplicas: 3`: Railway forbids volumes with replicas, and replicas share a
hostname, so the peers could not address each other.

**It is a non-authoritative mirror. Postgres remains the system of record**, and
`docs/SGEE_QUEUE_CLUSTER.md` carries the evidence for why.

### The ENCODERS now go THROUGH the queue (2026-10-07), and what that costs

**The finding that prompted it, measured in production:** with `INFERENCE_QUEUE=sgee`, ~120
assistant calls advanced the three nodes' `last_applied` by **10** -- housekeeping. Both workers'
encoder branch `return`ed before `configure_inference_queue()` and the service called
`EncoderAssistant::parse()` in-process, so `admission_` was consulted only for DECODER prompts. The
banner said `INFERENCE_QUEUE=sgee`; the encoders never saw it. The queue existed and nothing connected
the encoder to it -- a configuration that reads as true and is not, which is this file's oldest shape.

**ROUTING, DECIDED BY THE OWNER 2026-10-07: IN-PROCESS FIRST, SPILL TO THE QUEUE ONLY WHEN THE REPLICA
IS BUSY.** The first routing sent every request to the queue first; measured at the deployed 300 ms
heartbeat that was ~570 ms per request against ~1 ms in-process, to share work no caller was waiting on.
`EncoderService::answer` now runs the chain in this process while fewer than `ENCODER_LOCAL_MAX_IN_FLIGHT`
(default **8**) chain executions are in flight on the replica, and only above that does a request spill,
if the assistant has a queue slot free (`ENCODER_QUEUE_MAX_IN_FLIGHT`, default 1, 0 = never submit); with
no slot it is answered in-process anyway. **"Busy" is a MEASURED signal, not a configured rate:**
`EncoderBackend` counts the chain executions in flight, and that count includes work leased FROM the queue
(a core spent on another replica's parse is a core this replica's own request does not have). The default
is where one replica stops scaling, measured by `scripts/encoder_local_sweep.sh` (p50 stays within ~2x of
idle and throughput is at its peak at 8 concurrent, on the strategy surface; throughput stops growing after 8; see `kDefaultLocalMaxInFlight` for the table). It is a property of the HOST: re-run the sweep on the
machine the engine serves from before trusting the number there. `ENCODER_LOCAL_MAX_IN_FLIGHT=0` makes every
request busy, i.e. the old queue-first routing, and is how the tests and the benchmark exercise the queue
path at a concurrency of one. **Re-measured after the change** (`scripts/encoder_queue_bench.sh`, one fresh cluster per heartbeat, three
alternating rounds, medians, p50 / p95 ms; load average 4-10 from other work on the host). L is the
in-process floor (`INFERENCE_QUEUE=local`), A is `sgee` at the DEFAULT bounds, Q is `sgee` with
`ENCODER_LOCAL_MAX_IN_FLIGHT=0` (the first routing):

| heartbeat | surface | c | L in-process | **A default** | Q queue-first |
| --- | --- | --- | --- | --- | --- |
| 50 ms | strategy | 1 | 0.35 / 0.49 | **0.32 / 0.47** | 151.01 / 151.60 |
| 300 ms | strategy | 1 | 0.35 / 0.54 | **0.33 / 0.51** | 896.60 / 906.84 |

At one caller the default routing is the in-process floor (0.3 ms) at BOTH heartbeats, with
0 spilled and 63 in-process of 63 in every cell, against 151 ms and 897 ms for queue-first. (Mortgage rows
of this table were dropped when that surface left this engine; the run that produced them is in this
file's history.) The queue is still reachable: at 24 callers the default spilled at most 1 request in 243,
and that request is the `max` column without touching p95. The engine-level
mutation shows the number is a property of the ROUTING and not of the host: with `answer_below` forced to
report busy, the SAME default engine on a 300 ms cluster answers 42 of 42 requests through the queue (0
in-process, the cluster log +130), at **p50 572 ms / p95 904 ms**, against 0.83 / 1.16 ms, 0 spilled and
the log +0 unmutated.

**What was built, and it is one path rather than a parallel one.** `encoder_queue.cppm`:
`EncoderBackend` is an `InferenceBackend` whose `answer()` is the only code that runs the chain and
decides what its outcome means. Local mode calls it directly; the queue's worker and the queue's own
degrade path call it through `submit()`. A request travels as the `prompt` string the queue already
carries (JSON of the three `ParseRequest` fields); the answer returns as the result `text` (a verdict
plus the SAME `<params>...</params>` block the decoder produces), so `interpret_model_output` and
everything after it is unchanged. `LeaseRunner` drains the same `SgeeLeaseSource` /
`PostgresLeaseSource` a decoder's owner thread would -- surface filter and write-back included, none
reimplemented -- into the inline-executing encoder. `EncoderService` owns the encoder side of one
assistant (backend, bound, runner) so their lifetimes are one lifetime and every assistant shares the
one definition. (When this was written both the strategy and the mortgage assistants were wired; the
mortgage one now lives in nest-egg-loan.) Each replica is both a submitter and a worker of its own
surface.

**`assistant_runtime.cppm` holds how an assistant's Worker joins the queue, ONCE.** The two Worker
classes carried the same seven members and ~150 lines around them; diffed after substituting the
surface's name, `configure_sgee_queue` differed by ONE integer (the worker-id parity) and
`configure_inference_queue` by comments only -- one piece of knowledge written twice, then a third time
as five more helpers (`local_executor`, `remote_deadline`, `install_lease_source`, `encoder_answer`,
`encoder_enabled`) added with the encoder. `AssistantRuntime` owns the decoder or the encoder, the
Postgres pool and queue, the lease source, the stand-in backend of a weightless replica and the
admission object; a Worker now keeps only what really differs (how its model is chosen and loaded). The
two services deleted 612 lines and gained 63 (net -549) against a 320-line runtime that is mostly the
comments both copies carried. The mortgage Worker has since been deleted with its service; the runtime stays.

**A chain refusal and `<NONE>` are ANSWERS that complete the task.** They are deterministic, and a
failed task would burn its attempts on re-leases that cannot change the outcome and leave the submitter
polling a Dead task -- the defect-3 lesson ("a rejection is an answer") applied at the payload level.
A worker handed a task that is not an encoder task (a decoder prompt) fails it BY NAME. A fleet must
still run one backend kind per surface: the surface filter cannot tell an encoder task from a decoder
one, and a decoder replica leasing an encoder task would decode JSON.

**HOW TO READ `last_applied` AS THE PROOF.** A queued request is three replicated writes: enqueue,
lease, complete. Measured on a local three-node cluster, 96 sequential requests moved `last_applied` by
**289 / 290 / 291** (3 x 96 = 288 plus one or two housekeeping entries). A delta near zero over real
traffic is exactly the 2026-10-07 production finding. The engines say the rest in their own logs, one
line per request, ONE of three: `<surface> encoder answered in-process` (idle, or busy with no queue slot
free), `<surface> encoder spilled to the queue and was answered by it` (submit side) and `<surface>
encoder answered locally after the shared queue degraded` (the queue failed and the admission object
answered for itself); plus one per leased job executed, `<surface> encoder executed leased job #N on this
replica` (worker side, `N` is a per-process counter). Summed across replicas, executed == spilled; and a
burst sent to ONE engine (queue-first lever) was executed 49/47 and 41/55 by the two.

**THE FIRST VERSION OF THAT LINE LIED, and the review that found it is the reason the fourth exists.**
Every degrade branch of `SgeeAdmission` / `PostgresAdmission` ends in `return local_.submit(...)`, whose
outcome for an encoder is `ok = true` with a decodable answer -- the same bytes a queue success has --
so a request answered right here was logged as the queue having answered (then `answered through the
shared queue`, now `spilled to the queue ...`), and `queued ==
executed` was false by exactly the number of fallbacks, in the one situation (the queue is down) in
which an operator reads it. The cluster test did not notice: it asserted `fallbacks == 0` beside
`queued == N`, a second counter covering for the first. `InferenceOutcome::degraded` is now stamped in
the ONE function each admission degrades through (`degrade_to_local`), and the cluster-down section
asserts that the through-the-queue count stayed FLAT and that every fallback has a matching degraded
line. A count of what happened is only as honest as the layer that knows what happened.

**WHAT THE QUEUE COSTS, and it is not the polling.** Every queue operation is a replicated write; the
leader serialises them and each costs about a Raft heartbeat. Local three-node cluster (measured on
the mortgage surface before it left this engine; the cost is the queue's, not the surface's), p50 / p95 ms, throughput in requests per second:

| Raft heartbeat | callers | in-process | queue, unbounded | queue, default bound |
| --- | --- | --- | --- | --- |
| 10 ms | 1 | 1.0 / 1.2 | 30 / 48 (31 rps) | not measured |
| 10 ms | 24 | 3.2 / 6.1 | 728 / 1138 (30 rps) | not measured |
| **50 ms** (SGEE default) | 1 | 0.8 / 1.1 | 102 / 152 (9 rps) | 151 / 152 (7 rps) |
| 50 ms | 8 | 1.3 / 2.2 | 604 / 954 (13 rps) | 1.3 / 1.8 |
| 50 ms | 24 | 3.0 / 4.9 | 1704 / 2359 (13 rps) | 3.0 / 4.8 |
| **300 ms** (DEPLOYED) | 1 | 0.8 / 1.1 | **573 / 3289 (1-2 rps)** | **571 / 600 (2 rps)** |
| 300 ms | 8 | 1.4 / 2.1 | 2401 / 3299 (3 rps) | 1.4 / 2.0 |
| 300 ms | 24 | 3.1 / 5.2 | 5695 / 6317 (4 rps), deadline expiries | 3.2 / 5.5 |

Median over three alternating rounds, one cluster per heartbeat, box load average ~1.
At one caller a queued request is three heartbeat-bound writes, so its latency is quantised to the
heartbeat (75 or 150 ms at 50 ms; the 102 vs 151 above are the same code on two clusters). "Default
bound" at 8 and 24 callers is mostly the replica answering for itself, which is the point of it.
The unbounded 300 ms row's p95 of 3289 ms at ONE caller is the collapse persisting: the previous
cell's timed-out requests left hundreds of orphan tasks that the cluster was still working off at
3 writes per ~150 ms, and the next round's single caller queued behind them.

**At the deployed heartbeat an encoder parse through the queue costs ~0.6 s instead of ~1 ms, and the
queue saturates at ~3 requests per second.** The owner decided the queue is how the service scales
across backends, and that is what is built; this is the price, measured, so the decision is made with
it in view. Two levers existed: a lower `SGEE_HEARTBEAT_MS` on the nodes (the `heartbeat * 2 <=
election_base` rule leaves room under 1500 ms; whether the election churn that motivated 300 ms returns is
an operations question that was not asked), and routing in-process unless the replica is busy. THE OWNER
TOOK THE SECOND (see "ROUTING" above): the table in this paragraph is now the cost of a SPILL, paid only by
a request that arrived at a busy replica, and no longer the cost of every request.

**THE POLL INTERVALS WERE MEASURED AND LEFT ALONE.** The brief's lever was the submitter's 25 ms poll
and the lease tick. A 2..25 ms doubling poll with a 10 ms idle tick gave the SAME c=1 latency as the
original 25 / 50 ms -- p50 150.9 vs 150.7, 80.3 vs 75.4, 69.4 vs 75.9 over three alternating rounds on
one cluster, the values quantised by the heartbeat -- at three times the idle CPU of the two engines
(2.8-3.2 % against 0.8-1.2 % of a core). Three heartbeat-bound writes per request dwarf any interval.
Several lease lanes per replica were tried too (1 / 4 / 8): no throughput change, because the writes
are serialised at the leader, and more idle CPU. Removed.

**THE QUEUE BOUND (`ENCODER_QUEUE_MAX_IN_FLIGHT`) EXISTS BECAUSE UNBOUNDED, THE QUEUE COLLAPSES.** Past its ceiling a request
waits out the 2 s deadline, is answered in-process anyway, and leaves an ORPHAN task that a worker
executes later for nobody -- three more writes, in the one resource that was already saturated, which
delays the next request further. So each assistant on a replica keeps at most
`ENCODER_QUEUE_MAX_IN_FLIGHT` (default **1**) requests on the queue and answers the overflow itself. Measured: the bound removes every
deadline expiry at every heartbeat tried, and an overload run (24 callers) moves the cluster log by
exactly three writes per executed request -- no orphans. The cost is that under concurrency most
requests are NOT carried by the queue, which is the right outcome for a 1 ms task against a 3-30 rps
ceiling and the wrong one if the intent is to demonstrate sharing under load: the sharing proof uses
one caller at a time. `ENCODER_QUEUE_MAX_IN_FLIGHT=64` restores the unbounded behaviour measured above.

**THE SWITCHES ARE READ STRICTLY, as every operator switch in this tree is.** `ENCODER_QUEUE_MAX_IN_FLIGHT`
was parsed silently: `=abc`, `=0` and `= 64` all became 1 with no line anywhere, so an operator who set it
had no way to learn it had not taken. Now, for it and for `ENCODER_LOCAL_MAX_IN_FLIGHT`, an unset value is
the default; `0` is a VALUE (queue: the assistant never submits and answers every request itself while its
runner still executes what others submit; local: every request is busy, i.e. queue first); and anything
that is not a whole number stops the engine at boot naming the variable and the value. The effective
bounds are logged once per assistant (`answers in-process, and spills to the shared queue only when N are
already executing here -- at most M at a time`).

**BLUE/GREEN MIXED BUILDS ON ONE QUEUE, and nothing could see it.** The lease filter partitioned by
surface only, which is right for a decoder (every replica of a surface runs the same weights) and wrong
for anything whose answer is a function of the build that computed it. Railway stands the new containers
up and health-gates them while the old ones still carry traffic, all against the same queue, so about
half of the old engines' encoder tasks were executed by the NEW binary before cutover -- and an old
binary parses a new renderer's keys through an unknown-key rejection that turns the row into a refusal.
The lane's own cluster test could not see it: every engine in it was one binary. Fixed by routing on
the build: an encoder task carries `"route":"<surface>/<model digest>.<executable digest>"`, and a
worker's lease filter is that same string (`RouteTag`, one function writes and matches it), so old and
new cohorts each lease only their own and same-build replicas still share. **Both digests are DERIVED
from bytes** -- the GGUF the chain loaded (weights, schema, tokenizer) and `/proc/self/exe` (the chain's
code and the renderer) -- because the alternative was a hand-bumped "renderer version" constant, and a
recorded value that must be regenerated by hand is the one that goes stale; the same reasoning that
makes `check_vendored_protos.sh` compare bytes and `pending_enqueues_in_log()` derive its count. A
replica that cannot read either file ISOLATES itself behind a random fingerprint rather than falling
back to sharing: unable to establish what it is, it answers its own requests and executes no one
else's. The surface is part of the route string because the broker's filter is ONE byte substring; a
filter naming only the build would let the same build lease another surface's task. The Postgres queue
applies it in its lease query (`payload->>'route' = $4`, extracted text, because jsonb re-renders its
input and a byte filter would silently never match). A decoder carries no build, and its payload is
byte-identical to what it was.

**The remote deadline for an encoder is 2 s, not the decoder's 90 s:** the local answer costs a
millisecond, so waiting a minute and a half on a stopped cluster would cost the visitor more than the
answer it is waiting to avoid.

**AN INSTRUMENT LESSON THAT COST A RUN: engine stdout redirected to a file is block-buffered.** The
first accounting run counted 79 executions for 96 requests and 16 mortgage executions "during" the
strategy burst; the work was all done, the lines had not been flushed. `stdbuf -oL -eL` on the engine
makes the counts exact (48 / 48). The same trap is recorded for the queue nodes, and it applies to any
test that counts log lines from a process whose stdout is not a terminal.

**A FAILED BIND WAS A SEGV, FOUND BY THAT BENCHMARK.** One engine lost its port between the port
window being reserved and the engine binding it; `BuildAndStart()` returned null, `RunServer()`
dereferenced it, and the bring-up -- which certified readiness from the weights-loaded banner, printed
BEFORE the listener binds -- carried on with a dead engine and reported 120 transport errors.
`main.cpp` now exits 1 naming the address (`EngineBindFailureTest`, RED on the old engine: status 139),
and the bring-up waits for a TCP connect to the port, not for the banner.

Gated by `test_encoder_queue` (103 checks, hermetic: codec, one-place semantics, two runners sharing a
queue, degrade and its accounting lines, refusal-completes-task, the bound, the strict switch, the
fingerprint, a throwing lease source, `AssistantRuntime`'s availability and its unbuildable-queue paths,
and the routing: idle never touches the queue, busy spills, leased work counts as busy, the local bound is
never exceeded, 0 on either bound), `test_inference_admission` (the route codec), the real-Postgres
`test_inference_queue_pg` (the route in the lease query; not a ctest) and `EncoderQueueClusterTest` (a
real three-node cluster and real engines with the real weights, now including a second BUILD on the same
queue; ~3 min; exits 77 when the encoder GGUFs or python gRPC are absent). Against the pre-change engine the cluster test fails 21 checks. Mutation-checked, each arm
failing exactly the checks that name it: `answer()` ignoring the queue (7), no local fallback (2), a
refusal reported as a failed task (2), an executor that throws leaving a promise broken (abort), a
decoder prompt accepted as a task (2), the bound admitting everyone (2), a slot never released (2);
and at engine level the service not handing the encoder to the queue, the mortgage worker leasing
under the STRATEGY surface, and neither layer degrading.

The review-fix arms (2026-10-07), each reverted with `CCACHE_DISABLE=1`, rebuilt and restored byte for
byte: the admission not stamping `degraded` (3 checks: the flag, the through-the-queue count, the
degraded count); the reader ignoring the flag (2); the lease runner's `fill()` unguarded (abort,
`fill boom`); a typo coerced to the default (9); `0` coerced to the default (1); the route ignoring the
build (3); the route dropping the surface (1); the fingerprint ignoring the executable (2), the model
(1) or sharing when unreadable (1); the Postgres route clause made inert (3 of the 153 real-database
checks -- a first arm that DELETED the clause left `$4` unreferenced, Postgres refused every lease and
57 checks failed, which proves the arm and not the filter, so it was thrown away); and, at engine level,
the runtime tagging with the surface alone, which reproduces the defect in the cluster test as
`the other build executed 43 of A's 96 tasks` and `A and B executed 52 of the other build's`.

The routing arms (2026-10-07), same discipline: **"busy always true"** fails 18 checks (the idle replica
submits 10 of 10 to the queue, the two routes are never both used) and, at ENGINE level, reproduces the
original defect exactly (above: p50 572 ms, 42 of 42 spilled); "busy never true" (the bound never
consulted) fails 16 (the local peak reaches 24 against a bound of 2); work leased from the queue not
counted as busy fails 1; the queue slot never released fails 1. A first version of the "busy always
true" arm did not FAIL, it HUNG: the test waited with an unbounded `while (!entered)` for a state the
mutated code never produces, the driver timed out after 900 s and the mutated file was left on disk
until the driver's `finally` ran. A test that waits for the code under test to do something must bound
the wait (`wait_until`, 2 s), or a wrong implementation reports nothing.

**SANITIZERS (owner rule 2026-10-07).** OFC has no sanitizer switch of its own: `SGEE_SANITIZE` is SGEE's
overlay and, embedded, it does not reach this repository's targets or the ONE `std.pcm` they share (a BMI
built without the flags is refused by every consumer built with them). What works is putting the flags in
`CMAKE_CXX_FLAGS` itself, which `sensen_canonical_flags()` APPENDS to, so the std module, every BMI and
gRPC's ~3000 translation units agree -- and sensen already expects it (`CMAKE_CXX_FLAGS MATCHES
"fsanitize=address"` at `sensen/CMakeLists.txt:1776`). Two SEPARATE build directories, never `build-lane`:

```
cmake -S backend -B backend/build-asan -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=/usr/local/bin/clang++ \
  -DCMAKE_C_COMPILER=/usr/local/bin/clang -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DFETCHCONTENT_SOURCE_DIR_<DEP>=<existing _deps/...-src> ... \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" -DCMAKE_C_FLAGS=<same> \
  -DCMAKE_EXE_LINKER_FLAGS=<same> -DCMAKE_SHARED_LINKER_FLAGS=<same>        # and -fsanitize=thread for build-tsan
CCACHE_DISABLE=1 SKIP_CLANG_TIDY=1 ninja -j5 -l 28 -C backend/build-asan test_encoder_queue test_inference_admission ...
```
(TSan cannot be combined with ASan.) The full dependency closure is rebuilt instrumented, tens
of minutes each on a loaded host. Results on the routing change, all **0 reports**: ASan+UBSan+LSan
(`detect_leaks=1`, `detect_stack_use_after_return=1`) over `test_encoder_queue` (103 checks),
`test_inference_admission` (51), and the real-Postgres `test_inference_queue_pg` (153) and
`test_inference_admission_pg` (32); TSan over `test_encoder_queue` and `test_inference_admission`, which
carry the concurrency (`InFlightCount`, `LeaseRunner`, the busy tests, `AssistantRuntime`).
**Positive controls, in the SAME instrumented binaries:** a planted `p[4]` read of a `new int[4]` fired
`AddressSanitizer: heap-buffer-overflow` (and UBSan's bounds report), a planted never-freed array fired
`LeakSanitizer: 400 byte(s) leaked`, a planted `1 << 40` fired UBSan's `shift exponent 40 is too large`,
and a planted unsynchronised counter in two threads fired `ThreadSanitizer: data race`; the plants were
removed and the binaries rebuilt before the clean runs. **TSan found one real report, and it was not in
the new code:** `test_inference_admission`'s shutdown test read the `unique_ptr<GatedEchoBackend>`
variable from two helper threads while `backend.reset()` wrote it, ordered only by two `sleep_for`s (TSan:
"As if synchronized via sleep"). The unchanged lines predate this lane; the threads now hold a reference to
the backend instead of the variable.

**One thing the cluster test cannot reach:** `SgeeLeaseSource::fill`'s post-lease build check (the
defence in depth for a broker that ignores the filter) fires only when the broker is wrong, and the
real broker is right. It is the same branch, extended with `foreign_owner`, that already guarded the
surface; it is exercised by reading, not by a gate.

### The queue nodes went FIVE WEEKS stale, and nothing was watching them

Rolled to `f73cb606` on 2026-09-28. The previous deployment on all three was
**2026-08-20** — the SGEE re-promotion — so every SGEE fix merged since then
(the clang 23.1.2 unblock, the `FencingToken` ODR split, the boot-time compiler
banner) was in the engine's *submodule pointer* and in no running node.

**The engine is only a CLIENT of this cluster, which is what let it drift.**
Every deploy gate in this file is written against `options-calculator-backend`:
`model is LOADED` counts, the SIMD tier, the cutover banner. None of them reads a
queue node, so five weeks of engine deploys all passed while the thing executing
the inference was a five-week-old binary. **A gate that only covers the service
you deploy most often is how the other services rot.**

**It could not have been rolled sooner, and the blocker was invisible from the
error.** All three uploads failed with `File system loop found:
.../backend/sensen/third_party/ggml_mmvq/ggml-cuda points to an ancestor`.
`deploy/queue-node/deploy.sh` pruned only DANGLING symlinks (`find -xtype l`); a
symlink whose target is `.` is not dangling, it is a **loop**, and `find`/`tar`
refuse to walk it. Fixed in `34daa25` by resolving each link and removing any
whose target is an ancestor of its own directory. Stage 112 MB -> 98 MB.

**Rolled 2 -> 3 -> 1, followers first and the leader last**, because node 1 held
leadership at the baseline — so the roll costs exactly one election rather than
three. Measured: terms converged to **3802 with `leader_hint=3` on all three**,
`last_applied` 834146/834146/834153 (the spread is line timestamps, not lag),
**0 `[ERROR]`**, and every `[WARN]` a Raft leadership transition, which is what
three restarts are supposed to produce.

**`Built by: clang 23.1.2, libc++ _LIBCPP_VERSION=230102, C++23` on all three**
is the cutover proof, and it works for **exactly this one deploy** — the marker
exists because no previous node binary could emit it, and this file already
records that such a marker has a shelf life of one deploy. The next roll needs a
different discriminator.

End to end afterwards: production `ComputePayment` returns the recorded
`-3210.56057801266526493048779502036505463691`, both front ends 200, and a live
`ParseOperation` through the partner key parses `ComputePayment{rate 0.005417,
periods 360, present_value 420000.00}` — the whole engine -> lease -> decode ->
writeback -> verifier chain. The engine logs **0 WARN / 0 ERROR** with no
`SgeeAdmission` degrade branch firing, which is the negative proof that matters
because a degraded request returns the same answer.

**That zero was nearly a lie.** `grep -c '\[WARN\]'` returned 0 on all three
nodes and was read as healthy; the logger pads the level, so the text is
`[WARN ]` and the pattern matched nothing. `\[WARN *\]` found 1/3/2. Assert a
positive control on the same pattern family before quoting a zero.

**The first deployment crash-looped, and how it presented is the lesson.** All
three nodes died on an uncaught `std::bad_variant_access` seconds after boot,
while **Railway reported every deployment SUCCESS** — the healthcheck passes
before the throw, so `railway status` is not evidence a service is running; read
the logs for repeated boot banners. It was invisible for a whole deployment
cycle because the node never flushed stdout: in a container that is a pipe and
therefore fully buffered, so eight boot lines never reached the log stream at
all. The cause was a data race on `ReplicatedQueueRuntime::inbound_` — the gRPC
transport delivers frames on its **own** drain thread, while the runtime's
header argued no lock was needed. That argument is about *reentrancy* and is
correct; it says nothing about *concurrency*, and it held only while the sole
transport was the in-process one. Fixed, but **not confirmed fixed in place** —
it never reproduced locally, and the local three-node durability test passes
with the race present.

**The cluster was then down for a day on a different defect (2026-08-12), and
that one is the sharper lesson.** `DurableAppender::create` treated a failed
`io_uring_queue_init` as fatal, turning a COMPILE-time capability into a
RUN-time requirement — and container runtimes block `io_uring_setup` by seccomp.
`TaskBroker::open` ends by sweeping leases that expired while the process was
dead, and that sweep is the **first** caller of `begin_batch`, so a node that
died holding a lease could never reopen its own WAL. It ran for weeks because
`sweep_expired` returns early when nothing has expired.

Three things about it are worth carrying to any similar diagnosis:

- **It presented as a corrupt WAL and was nothing of the kind.** The log read
  cleanly every time; only the WRITE failed. Wiping the volumes would have
  "fixed" it, destroyed the only evidence, and left a defect that would re-brick
  the rebuilt cluster the first time a node died mid-lease.
- **All three failed identically and simultaneously**, which rules out
  independent disk corruption and points at replicated state — the expired-lease
  set is the same on every node.
- **Four layers each widened the error until it said nothing:**
  `WalError` (six values) → `QueueError::WalError` → `ConsensusError::QueueError`
  → "failed to create driver". Every one of those types already had a
  `to_string`. A day of downtime produced the single word `QueueError`.

Fixed by making the ring a runtime optimization (`create()` leaves the flag
false, `commit()` dispatches on it), and gated by `QueueNodeBlockingIoTest`,
which forces the fallback with `SGEE_FORCE_BLOCKING_IO=1` — no other test could
reach that path, because the async backend works on every developer and CI host.
The Win32 IoRing and IOCP branches carried the identical defect and are fixed
the same way. See `docs/SGEE_QUEUE_CLUSTER.md`.

**The promotion audit ran on 2026-08-12. The precondition it was waiting on now
passes, and it found a different blocker.** The tuned Raft timing cured the
churn — term 2981 held across the sampling window, `last_applied` in lockstep,
the leader's `sweep_successes` climbing. But two of three nodes carried
`tick_errors` (108 and 121) that turned out to be *divergence detectors firing*,
and `apply_committed` was consuming the whole committed batch before applying any
of it — so a failure abandoned every entry behind it, permanently, while
`last_applied` still reported the node caught up. That number is Raft's cursor,
not a count of anything the broker applied, so **three nodes agreeing on it is
not evidence their state machines agree.** Fixed in SGEE `fbcd2d63` with a
peek/mark pair, plus `commit_index` published beside `last_applied` on `/statusz`
because the gap is the only way to tell caught-up from stalled. Promotion needs
the fix deployed and the audit re-run. See `docs/SGEE_QUEUE_CLUSTER.md`.

**ROLLED BACK 2026-08-20, ROOT-CAUSED, AND RE-PROMOTED THE SAME DAY.**
`INFERENCE_QUEUE` is `sgee` again — see "RE-PROMOTED 2026-08-20" above for the
gate. The account below is what the rollback found, and it is kept because the
defect it describes is the reason the lease is now partitioned by surface.

**What the rollback measured:** serving
inference through SGEE cost 45% of the mortgage assistant's answers and all of
its reproducibility — production scored 4/16, 7/16, 7/16 on a fixed holdout with
a different row set each run, and 11/16 three times identically the moment the
queue was flipped back. See "RESOLVED: the SGEE queue path was the cause" above
for the full table and for why zero `[WARN]` did not catch it. Everything in the
rest of this section is the history of the promotion and is retained because the
defects it records are real; the promotion itself is not in force.

**`INFERENCE_QUEUE=sgee` was LIVE on the engine from 2026-08-13** — promoted,
rolled back to `postgres` the same day on three defects, and re-promoted once
all three were fixed, deployed and verified **under concurrent load**. Postgres
remains the system of record and the degrade target.

**The rollback is the part worth remembering.** The original flip was verified
with ONE request, and a single request cannot put two leases in flight — it was
structurally incapable of reaching the defect that broke this, so reading its
logs more carefully would never have helped. Six real requests found the first
defect in minutes; the re-promotion was gated on 24 concurrent ones. When a
check passes, ask what its shape excluded.

The promotion itself was carried out in five staged deploys
(`docs/superpowers/plans/2026-08-12-sgee-queue-promotion.md`). It needed five
because the queue had no way to return an ANSWER: `CompleteRequest` carried no
result, `Task` had no result field, and there was no RPC to read a task back at
all. A submitter on one replica could not learn the outcome of a job executed on
another, which is the whole reason `PostgresAdmission` exists — so this was a
protocol change, never a configuration flip.

Verified at the flip: 6 `model is LOADED` (3 replicas × 2 assistants), 3
mortgage + 3 strategy logging `INFERENCE_QUEUE=sgee`, all three nodes agreeing
`last_applied == commit_index`, `tick_errors: 0`. A real `ParseOperation`
through the live ingress with the partner key answered in **2.18 s** with
**zero** degrade-path warnings — and that last clause is the whole proof, because
a degraded request returns the same answer. Every fallback branch in
`SgeeAdmission` logs; silence is what distinguishes "served by the cluster" from
"served locally after the cluster failed".

**That verification was still not enough, and the gap was in what it measured.**
It was ONE request. A single call cannot put two leases in flight, so it could
not reach the concurrency defect below no matter how carefully it was read. Six
real requests found it in minutes.

**Re-promotion gate, 2026-08-13 — use this shape, not the single call.** 24
concurrent `ParseOperation`s through the live ingress (8 then 16), all HTTP 200,
against: `last_applied == commit_index` on all three, `tick_errors: 0`,
`apply_rejections` **equal across replicas and unchanged**, term stable (no
election churn), and **0 `[WARN]` / 0 `[ERROR]` in the engine**. That last one is
the negative proof, and it is checked on the right predicate: every degrade
branch in `SgeeAdmission` calls `logger::...warn()`, so zero warns is the
statement. Do not grep for hand-picked phrases — an earlier pass matched nine
lines that were all benign, six being the boot INFO announcing that a fallback
*exists* and three being Envoy's header-map dump containing `x-envoy-degraded`
as a header NAME.

**Defect 1 — propose-vs-apply skew on `lease()`.** `earliest_leasable()` reads
APPLIED state, so two concurrent `lease()` calls on the leader picked the SAME
task and proposed it twice. Followers logged `tick_errors` 5 and `dlq_depth` 2
while the leader showed 0/0 — divergence, presenting as `broker_error=Corrupt`.
`enqueue()` twenty lines above had always compensated for exactly this with a
proposed-but-unapplied counter; `lease()` never did. Fixed with
`proposed_leases_unapplied_`.

**Defect 2 — mutate-then-validate bricked all three nodes.** `apply_one` called
the *choosing* `broker_.lease()` and checked the resulting id against the
command's afterwards, so every retry of an unapplicable entry consumed one more
pending task until the queue was empty forever. Fixed with
`TaskBroker::lease_specific`, which leases the task it was NAMED and is
idempotent on an already-leased one.

**Defect 3 — a rejection is an answer, and retrying it froze the cluster.** With
defect 2 fixed, all three nodes were STILL stuck at `last_applied` 29285 with
`commit_index` past 29700 and `tick_errors` in the tens of thousands. `fbcd2d63`
had correctly stopped a failed apply from consuming the batch behind it — and
thereby made *every* apply failure stall, including ones that can never resolve.
A `BrokerLease` naming a task the local broker cannot lease (swept to the DLQ,
already terminal, never seen) was retried forever.

The distinction the fix rests on: **a committed entry is a FACT every replica
must CONSUME at its index, but whether it has an EFFECT is the state machine's
business. The transition must be TOTAL — a rejection is an answer, not a refusal
to answer.** `is_deterministic_rejection` splits them: `UnknownTask`,
`NotLeased`, `QueueEmpty`, `StaleFencingToken`, `PayloadTooLarge` and
`InvalidArgument` are computed from replicated state, so every replica reaches
the same answer from the same bytes and recording "no effect" converges exactly
as recording an effect does. `WalError` and a decode failure are statements
about THIS replica's local storage, say nothing about the command, and still
stall — writing a local disk fault into replicated history would be the worse
error. Both directions are gated
(`ReplicatedBroker_DeterministicRejection_IsConsumedNotRetriedForever` and the
existing `0xEE` decode test), and the first is mutation-checked: making
`UnknownTask` retryable reproduces the production stall.

**Defect 4 — the ROOT CAUSE of the divergence: the lease deadline was computed
from each replica's own clock.** `TaskBroker::lease_specific` set
`deadline = cfg_.clock_ms() + window` at APPLY time, and `BrokerLease` carried
the window but **not the instant it is measured from**. `BrokerSweep` carries the
LEADER's `now_ms` and is compared against those per-replica deadlines, so a sweep
landing between them expired a task on the leader that was still Leased on the
follower.

**The driver is replication delay, not clock skew.** A follower applies a
committed entry tens of milliseconds after the leader, so its deadline is later
by exactly that delay with perfectly synchronised clocks. NTP cannot help; the
fault is computing anything replicated from a local clock at apply time. This is
the SAME defect as `BrokerEnqueue::enqueue_ms`, fixed the same day, twenty lines
away in the same file — one instance was found and its sibling was not.

Shipped readers-first in two stages, because `BrokerLease`'s body is exactly 24
bytes and the per-tag size check IS the versioning: Stage 1 accepts 24 and 32 and
changes no bytes on the wire (the encoder emits 24 while the field is zero,
mirroring `BrokerComplete`'s empty-result rule); Stage 2 is the one-line writer
flip. Both shapes are fixed width, so there is no dead zone.

**The existing test harness could not have caught it, and that is the lesson.**
`Cluster` gives every node ONE virtual clock, so anything computed from
`cfg_.clock_ms()` at apply time is identical on every replica in the harness and
different on every replica in production — a test written there passes whether or
not the bug exists. The fix required teaching the harness per-node clock SKEW
before the property could even be stated.
`ReplicatedBroker_VisibilityDeadlineIsTheLeadersOnEveryReplica` is
mutation-checked, and two traps live inside it: zero is the "no timestamp
carried" sentinel, so a skewed clock clamping to zero reproduces the bug's
signature from the harness rather than the code; and the mutation check first
"passed" against a **stale binary**, because `ninja`'s output was piped to
`grep -c` and `ctest` ran before the relink finished.

**What it was costing:** node 1 was the last replica never rebuilt and it was the
leader, so every engine writeback failed and **every inference request fell back
to local execution** while returning correct answers and HTTP 200. 12 writeback
warnings before the rebuild, 0 after; 16 concurrent requests went 10.09 s ->
8.65 s. Its snapshot was 355,772 bytes against the rebuilt nodes' 26–48 KB.

**The only exit from that stalled state is wiping the volumes**, which destroys
the evidence and re-bricks the rebuilt cluster the next time it happens — the
same trap as the io_uring outage. `/statusz` now publishes `apply_rejections`
beside `commit_index`; **compare it ACROSS replicas, not against zero.** Equal
totals are the healthy state and unequal totals mean the state machines
diverged, which agreement on `last_applied` cannot rule out — that number is
Raft's cursor, not a count of anything the broker did.

**Defect 5 — the id skew's ROOT CAUSE: the leader predicted a TaskId from a
local counter instead of from the log.** `enqueue()` computed
`broker_.next_task_id() + proposed_enqueues_unapplied_`. The first term reflects
only **applied** state; the second counted only proposals **this** leader had
made since the last term change. An enqueue entry that is already in the log,
will certainly apply, and was proposed by somebody else is in neither — which is
precisely what a new leader inherits, and nothing gates `enqueue()` on
`last_applied == commit_index`.

Found by reading production, not code. Node 1's log shows nine elections with
`last_applied` frozen at 34298, then:

```
DIVERGENCE: applied BrokerEnqueue as id 538 but the leader logged id 426 (total 1)
```

**+112 on the FIRST mismatch and on all 128 that followed** — 112 being the size
of the leader's unapplied enqueue backlog at the moment it predicted. Both
counters then advance in step, so the offset never closes. At an identical
`last_applied` of 36753 the three nodes' live sets were 0 / 16 / 93.

**The comment on that detector blamed the wrong thing, and the detector was
still right.** It cited a rolling deploy of mismatched payload bounds — a real
path, since fixed — but that cannot be this: `TaskBroker::enqueue`'s only
pre-reserve bound is `payload.size() > kMaxUserBytes`, a constant applied to
bytes carried in the command, so every replica computes it identically. When an
instrument fires, its stated cause is a hypothesis, not a finding.

`pending_enqueues_in_log()` replaces the counter, reading **one byte** per tail
entry (the command tag is the first byte of the body) over the
`last_applied..last_log_index` window. It also removes the term-change reset:
a truncated proposal leaves the log, so a **derived** quantity is right by
construction where a **cached** one had to be invalidated by hand — and that
hand-invalidation was wrong in both directions, forgetting committed proposals
that would certainly apply while `apply_one` decremented for enqueues this
leader never proposed. Same lesson as defect 4: a replicated decision must be
derived from replicated state, not from a local counter shadowing it.

It stops NEW skew and reconciles nothing. An already-diverged replica still
needs its volume wiped and rebuilt.

**Two digests now answer that properly, and they answer DIFFERENT questions.**
`apply_digest` folds `(index, command tag, outcome, assigned id)` into a
running splitmix64 hash — O(1) per entry, so it can run on every apply. It is
**only comparable between nodes at equal `last_applied`**, and it resets at
every boot, so it compares a node against its peers within one process lifetime,
never across a restart. `state_digest` hashes replicated task CONTENT in sorted
id order — O(tasks), refreshed on the `stats_interval` cadence — and detects
divergence that has ALREADY happened, which is the question `apply_digest`
cannot answer because a node that booted at a different index folded a different
range.

**Both are published as hex STRINGS, deliberately.** A 64-bit digest exceeds
JavaScript's exact integer range, so a JSON number would be rounded by `jq` and
by every browser — two different digests would compare EQUAL. A divergence probe
that reports agreement because its transport lost precision is worse than no
probe.

**`state_digest` excludes every per-replica field** — `fencing_token` (a locally
minted WAL LSN), `visibility_deadline_ms` (a local clock), `lease_owner` — **and
every TERMINAL task**. This is load-bearing rather than fastidious: a digest that
included them would differ on healthy nodes, fire constantly, be disbelieved, and
get switched off.

**The terminal-task exclusion was learned the hard way, and it is the most
important line here.** `state_digest` originally hashed every task in the index.
Completed and Dead tasks are reclaimed by `evict()`, which keeps a task only
while `now_ms - terminal_ms < retention_ms` — and **compaction is LOCAL, running
on every node regardless of leadership**
(`replicated_queue_runtime_driver.cppm`). Each replica therefore drops terminal
tasks against its OWN clock at its OWN compaction moment, and two perfectly
healthy replicas hold different terminal sets by design. The digest was measuring
local retention timing and calling it divergence.

**So `dlq_depth` is NOT a divergence signal either, and never was.** It counts a
locally-evicted set. The 3 / 0 / 3 and 3 / 0 / 20 readings say nothing about
whether the state machines agree.

Their first live use, on 2026-08-13, is what exposed this — by producing a result
that could not be true. Three nodes disagreed; a follower **rebuilt from scratch
out of the leader's own snapshot still disagreed at an identical
`last_applied`**, which is impossible for genuine divergence. The instrument was
wrong, not the cluster. `state_digest` now hashes only the LIVE set (Pending +
Leased), gated by `StateDigest_IsInsensitiveToLocalRetention` and
mutation-checked against the production symptom.

Known limit, accepted: a divergent RESULT on an already-completed task is
invisible to it. It has to be — a completed task may be evicted on one replica
and not the other, so no hash over completed tasks is comparable across replicas
at all, and an incomparable number is worse than a missing one.

What survived as a real signal is `apply_rejections` on the followers
(`BrokerLease:NotLeased`), which is about LIVE tasks and cannot be explained by
retention. `docs/SGEE_QUEUE_CLUSTER.md` carries the full account, the preserved
snapshots and the rebuild procedure.

**Stage 1 (readers) and Stage 2 (writers) are a two-phase deploy and the order
is not negotiable.** The `BrokerComplete` frame carries no version byte and no
length prefix — it is `[tag u8][fields]`, so the per-tag exact-size check IS the
versioning — and since `fbcd2d63` a frame a node cannot decode is no longer
silently dropped: `apply_committed` stops without marking it, `last_applied`
freezes, and the node retries the same entry forever. Writers before readers is
therefore **a stalled node per un-upgraded replica**, not a degraded window.
Stage 1 shipped readers for all three formats (index snapshot, WAL
`TaskCompleted`, replicated `BrokerComplete`) and wrote nothing new.

Two shapes are told apart by SIZE alone, which forces a **refused dead zone** —
9..11 bytes for the WAL record, 17..19 for the command body. Reading one as a
short v2 would build a length out of whatever bytes happened to follow, which is
indistinguishable from a real one. An empty result is deliberately encoded as
the v1 shape, so an empty result and a v1 record are the same bytes: the same
fact, written the same way, still readable by a binary that predates v2. The
consequence worth knowing is that the Stage-2 writer flip is **inert** on a
cluster that is not yet recording results.

**The queue replicates results, not error text, and that is a decision.** A
failure is signalled by the task reaching terminal state `Dead`. Carrying an
error string would mean widening `BrokerFail` — a fixed 16-byte command with no
second shape any deployed node can read — plus two more WAL payloads and another
snapshot version, a second full readers-first cycle for a diagnostic the worker
already logs. A proto field the replicated log silently dropped would read as an
answer.

`INFERENCE_QUEUE=sgee` selects `SgeeAdmission`/`SgeeLeaseSource`, mirroring the
Postgres pair with the same degrade-never-hang contract. It POLLS `GetTask`
because SGEE has no await — the same shape the Postgres path already degrades to
whenever its `pg_notify` hint does not arrive, so the two share failure modes
rather than adding a set. **Postgres remains the system of record and the
fallback target** for a full deploy cycle after the flip.

**`SGEE_PEERS` on the ENGINE means the client queue port, 50053.** The nodes'
variable of the same name means consensus, 50052. Copying one onto the other
yields a process that connects to a real port, speaks the wrong protocol at it,
and fails like a network problem. Both ports carry the same mTLS credentials —
"both ports or neither", since protecting consensus while leaving the port that
ACCEPTS WORK open would secure the vote and not the queue — so the engine needs
`SGEE_TLS_CA_CERT_B64` / `SGEE_TLS_CERT_B64` / `SGEE_TLS_KEY_B64`, which are
all-or-nothing and log loudly rather than downgrading to plaintext.

Four things are easy to get wrong here:

- **`SGEE_PEERS` means two different things.** The nodes read it and dial
  **consensus, port 50052**; `backend/src/modules/sgee_queue_client.cpp` reads
  the same variable name and dials the **client queue, port 50053**. Copying one
  service's value onto the other yields a process that connects to a real port,
  speaks the wrong protocol at it, and fails like a network problem.
- **`SGEE_NODE_ID` and `SGEE_PEERS` have no image default, deliberately.** Three
  nodes that all default to id 1 form three single-node clusters that each
  accept writes, and nothing in the logs says so.
- **The deploy stages its own upload** (`deploy/queue-node/deploy.sh`). Railway
  reads `railway.json` from the root of the upload. The engine no longer has one:
  its `dockerfilePath`, replica count and healthcheck now live on its Railway
  service instance (the root file was deleted on 2026-11-24), so this stage's
  file is the only one a queue node can read, and the queue nodes themselves have
  NOT been migrated off Config as Code (Railway stops reading it on 2026-12-01).
  Before the deletion the root file described the *engine* — `backend/Dockerfile`,
  `numReplicas: 3`. Railway's
  per-service escape hatches (`railwayConfigFile`, `rootDirectory`) are not
  reachable from the CLI. The stage also mirrors `.dockerignore`'s `backend/`
  exclusions to stay under the upload deadline, and retries: `railway up` timed
  out every time at 144 MB and still roughly one attempt in three at 59 MB.

  **Its failure diagnostic lied twice on 2026-08-12 and now discriminates.** It
  printed `railway logs --service`, which replays a dead session's scrollback —
  the SSL handshake errors it showed were timestamped three hours *before* the
  deployment it was blaming — and it called every failure a healthcheck failure,
  pointing a reader at a container that had never started. The discriminator is
  the newest deployment's **`imageDigest`**: absent means no image was produced,
  so no container ran and it is a BUILD failure (`railway logs --build <id>`);
  present means the container started and did not stay up
  (`railway logs --deployment <id>`). Nothing else available there tells the two
  apart, and guessing sent a whole diagnosis in the wrong direction.
- **The queue image has its OWN toolchain trip-wires, and neither names its
  cause.** Both were latent from the `import std;` conversion and both surfaced
  on the first Stage-1 deploy:
  - `Dockerfile.queue-node` must name clang by its **versioned** path.
    sensen resolves the libc++ std module as
    `dirname(dirname(CMAKE_CXX_COMPILER))/share/libc++/v1/std.cppm`, so
    `/usr/bin/clang++` — a symlink to exactly the right compiler — resolves it to
    a `/usr/share` path that does not exist, `std_module_precompile` is never
    declared, and every `import std;` in the tree dies with "module 'std' not
    found". `backend/Dockerfile` was fixed for this in `bd11d00`; the queue image
    was missed and cost a deploy.
  - It must also pass **`-lc++abi` explicitly**, which is NOT redundant with
    `-stdlib=libc++`. A from-source libc++ installs `libc++.so` as a linker
    script — `INPUT(libc++.so.1 -lc++abi -lunwind)` — so the ABI library arrives
    unasked; apt.llvm.org ships a plain symlink and nothing pulls it in. It stays
    invisible until an object references a C++ ABI symbol directly (sgee's
    `grpc_transport` does, via `__cxxabiv1::__vmi_class_type_info`'s vtable), and
    then `ld` reports the failure against **`libstdc++.so.6`** — the only C++
    runtime that *was* reachable — which reads as a standard-library mix-up and
    is not one.
- **`/healthz` is LIVENESS ONLY, and must stay that way.** `is_healthy()`
  checks running + ticked + ticked recently. It says nothing about leadership,
  and `ReplicatedQueueRuntimeDriver`'s comment claimed for months that it
  required "EITHER leading OR a leader_hint" — it never did, and implementing
  what that comment described would be a self-inflicted outage. Railway restarts
  a container and gates a deploy cutover on `/healthz`, and its zero-downtime
  release replaces the **whole set** of containers at once, so every node in the
  new set starts with no leader until they find each other and elect. A health
  check requiring a leader would 503 from all three during exactly that window:
  the cutover would never complete, the nodes would be killed and restarted, and
  the cluster could never form quorum. "Is there a leader?" is answered by
  `is_leader` / `leader_hint` on `/statusz`, where a 503 does not kill the node.
- **`SGEE_QUEUE_TOKEN` authenticates CONSENSUS, not the queue port.**
  `TaskQueueService`'s constructor takes no token at all, so anything that can
  reach 50053 can enqueue. On Railway that port is inside the project's private
  network, which is a boundary, not an authentication — **do not attach a public
  domain to it.** Until it was fixed, the token was parsed and applied to
  nothing; `tests/integration/queue_node_auth_test.sh` is what stops that
  regressing, and it discriminates (mismatched tokens must fail to elect).

`limits_for_tier()` falls back to the *anonymous* allowance for a tier it does
not recognise. The live `QUOTA_POLICY` defines `pro`; the example in
`docs/FINANCE_API.md` does not. **Do not "fix" the live policy by copying the
doc.**

The fallback direction is deliberate — an entitlement naming a tier that was
renamed must not become unlimited access — but it used to be **silent**, and the
refusal still carried the *requested* tier name. "quota exceeded for tier `pro`"
against the anonymous allowance reads as pro's own limit being hit, and sends an
operator to raise a number that is not the one in force. Two changes, since
2026-08-12:

- the refusal is labelled `pro (undefined in QUOTA_POLICY; anonymous limits)`,
  following the marker convention `(per-key)` already used for the same reason —
  a label names where the NUMBER came from, not what the caller asked for;
- the first occurrence of each unknown tier logs an error naming it. Once per
  distinct name, not per request: the condition is a misconfiguration that
  persists, so the hundredth line says nothing the first did not.

`load_policy` already rejects a `QUOTA_API_KEYS` entry naming an unknown tier,
so `admit` cannot reach this state. **`admit_identity` can**, and that is the
whole point: it takes the tier from a *verified* identity — Supabase
`app_metadata.tier` or a signed licence — and neither is checked against
`QUOTA_POLICY`, because they are issued somewhere else entirely.

`tests/test_quota_tier_label.cpp` (`QuotaTierLabelTest`) gates it, and asserts
**where each caller is cut off**, not just the string: `pro` gets 5 req/min and
`anonymous` 2, so an undefined tier being refused on its *third* request is what
proves the anonymous number is the one actually applied. Mutation-checked both
ways — dropping the marker fails one check, applying it unconditionally fails
four.

## The split fleet was tried and REVERTED — the weights are on the engine

**`options-calculator-backend` carries both models on every replica, and that is
the intended state.** A split fleet — model-less engine replicas submitting to a
single `assistant-worker` that held the weights — was built, deployed and
verified working on 2026-08-22, then **reverted the next day**. The
`assistant-worker` service is deleted. `MODEL_URL` / `MORTGAGE_MODEL_URL` belong
on the engine.

It worked: the production holdout returned 11/16 on the identical
`.PPPPP.PP.P.P.PP` pattern from a fleet where no replica held weights, engine
replicas ran at **0.10 GiB** each, and the fleet was 2.05 GiB = $22/mo against
2.96 GiB = $31/mo with weights local.

**It was reverted because it halved parallel execution to buy $10/month.** Two
model-carrying replicas decode concurrently; one worker does not. Measured on
the 16-row holdout, concurrent wall time:

| | concurrent (16 requests) |
| --- | --- |
| 2 replicas, weights local | 32.0 s |
| split fleet, 1 worker | **65.7 s** |
| 2 replicas, weights local (restored) | 38.4 / 37.8 / 35.1 s |

A clean 2x when executors halved, and recovery when restored. **Do not
re-introduce a single-worker split without a throughput budget that says the
capacity is spare.**

**The methodology lesson is the more valuable half, and it was paid for twice.**
The decision to ship the split rested on a "latency cost" computed from ONE
sequential run before and ONE after (79.7 s -> 113.0 s, reported as ~1.4x). On
repeated runs the SAME configuration that produced 79.7 s measured 131.4 s,
138.8 s and 116.9 s — a 22 s spread across three runs, far larger than the
33 s the queue was being blamed for, and all of it ABOVE the split fleet's own
113.0 s. The
sequential figure does not track configuration and never supported the claim.
Correctness here was gated on repeated byte-identical runs; the performance
claim was n=1. **Apply the same evidence bar to a throughput number as to a
correctness one, or do not quote it.**

What survives and is worth keeping:

- `NoLocalBackend`, the submit-only paths, and `AssistantRuntime::holds_model()` are still
  in the tree and still correct — a replica with no weights CAN serve the
  assistant RPCs through the queue. Nothing enables it today.
- **`AssistantRuntime::holds_model()` vs `available()` is load-bearing regardless.** The
  first is "are the weights in THIS process", the second is "can this replica
  serve the RPC at all". The startup banner must read the first: it keyed on
  `available()` for one build, so a model-less replica logged `model is LOADED`
  and the documented cutover check `grep -c 'model is LOADED'` would have
  reported weights the fleet did not hold.
- **`ENGINE_GRPC_PORT`, never `PORT`.** The gRPC listener is configurable so two
  engines can run on one host — without it they both bind 50051 and
  `SO_REUSEPORT` makes the kernel SPLIT requests between them rather than
  failing the second bind. But Railway injects `PORT=8080` into this service and
  **8080 is ENVOY's listener**; Envoy proxies to the engine on 50051. Reading
  `PORT` would put the engine on Envoy's own port and leave Envoy proxying to
  nothing — a full outage for both sites, from a variable whose name means the
  opposite of what it looks like here.
- `deploy/assistant-worker/` is kept as a working template for a second engine
  service, with the two traps that each cost a build recorded in it:
  `backend/models/` must exist in the upload (the Dockerfile `COPY`s it — exclude
  only the `.gguf` files), and `BUCKET_ACCESS_KEY_ID` /
  `BUCKET_SECRET_ACCESS_KEY` are required or the image falls through to a
  `wget` the private bucket rejects and fails minutes later with a checksum
  error that never mentions credentials.

## LLQ weight store: serving a model from its compressed image

Written 2026-09-30. `sensen.lossless_quant` (LLQ) was real, gated and fast and was
**in no binary**: `nm -C calculator_engine | grep -c lossless_quant` was **0**, so
every LLQ speed figure was a kernel microbenchmark and no request had ever been
served from an LLQ-held weight. It is **519** now, and a real generation has run
through it.

**THE MODULE IS `sensen.lossless_quant`, IN NAMESPACE `sensen::llq`, AND THE STRING
`sensen.llq` APPEARS IN NO SYMBOL.** A grep for it returns 0 whether or not the
codec is linked -- the same shape as grepping `Class::method` for a module symbol.
Grep `lossless_quant` or `LlqGemv`. `cpu_simd_int8_gemv` stays at 0 and is correct:
LLQ does not import it and nothing here needs it.

| `nm -C calculator_engine \| grep -c` | before | after |
| --- | --- | --- |
| `lossless_quant` | 0 | 519 |
| `LlqGemv` | 0 | 131 |
| `llq_weight_store` | 0 | 72 |
| `rotary_embedding` (control: already linked) | 50 | 50 |

### It is OFF unless an operator opts in

```
MORTGAGE_WEIGHT_STORE = dense (default) | llq | llq-fused
STRATEGY_WEIGHT_STORE = dense (default) | llq | llq-fused
```

Two variables with no fallback between them, for the reason `MORTGAGE_MODEL_PATH`
does not fall back to `MODEL_PATH`. An unrecognised value (`LLQ`, `lql`, `llq `)
**stops the process at boot** rather than reading as `dense`: a typo must not
silently serve the path the operator meant to leave. `main` prints
`Weight store: MORTGAGE_WEIGHT_STORE=... STRATEGY_WEIGHT_STORE=...` on every boot,
so a cutover check can read it. Asked for LLQ and did not get all of it (nothing
adopted, or any weight refused) and the assistant is **unavailable**, never served
dense -- the `ASSISTANT_BACKEND=llamacpp` rule.

`llq` covers **Q8_0 and BF16**. Two things follow from that and both are refusals:
**`llq-fused` is the tier to SERVE, for both widths**, and `llq` is the identity
reference rather than a serving option: it rebuilds the dense words from the image
and then runs the ordinary kernel over them, which is strictly more work for the
same bytes read and can only be slower. A bandwidth win exists only where the GEMV
consumes the packed image directly. An **F16** model adopts nothing and is
therefore **refused at boot** -- see "The 16-bit tier" below for why serving it
would be a wrong number rather than a slow one.

### The seam, and the sensen patch behind it

sensen's Q8_0 kernels receive one thing that identifies a weight: the address of
its dense column-major buffer. `GEMM::registerQ8WeightSource` associates a
`Q8WeightSource` with it and the two Int8 slice front doors consult it;
`GEMM::setQuantTransposeObserver` is told about each weight as it is transposed at
load, **with the GGUF row-major bytes still alive**, which is where the image is
built. Nothing above the kernel -- attention, the feed-forward network, the model
class -- knows. The bodies that carried the old names are renamed `...Dense` and
are otherwise untouched; with nothing registered a front door costs one acquire
load.

**THE LANE BRANCH NOW CARRIES master's CODEC VERBATIM PLUS ONE ADDITION, and the
split matters for who owns what.** `src/lossless_quant.cppm` and
`src/lossless_quant_kernels.cpp` were taken **byte for byte from
`origin/master`** -- the same move `973e6e0c` made from `f2f97ebf`, and legitimate
for the same measured reason: both files import only `std`, `sensen.cpu_features`
and `sensen.parallel` and include one header, and that dependency set is
**identical on master and on the pin**, so they are drop-in. That is what brings
`rowBf16FusedAvx512Vbmi2` and the bf16 four-chain kernels (sensen `30666a13`) onto
the pin without the full bump, whose two blockers are unchanged.

The ONE thing added on top is `LlqGemv::runBf16Slice`, because master has no
row-range bf16 GEMV and the slice level is the only place per-worker row ranges
exist. It is deliberately a faithful restriction of `runBf16`: same per-row body,
same arguments, serial because the caller already owns a range. **A reimplemented
row body would have needed its own identity proof; a restricted one inherits
`runBf16`'s.**

**The 16-bit half is a SECOND registry and a second front door, deliberately, and
the separation is the safety property.** `Bf16WeightSource`,
`registerBf16WeightSource` and `Bf16SourceCounters` mirror the Q8 set, and the
front door is `matvecQuantizedTiledSlice` -- the per-worker slice entry every
16-bit decode and prefill call already funnels through (`matvecQuantizedTiled`'s
`parallel_for`, `matvecQuantizedBatch`, and `matvecFusedGateUpSlice`'s fallback),
with its old body renamed `matvecQuantizedTiledSliceDense`. One registry keyed on
a buffer address could NOT have served both formats: an F16 and a bf16 weight have
the same width and the same dense layout, so `qtype` is the only thing that can
tell them apart, and it is tested **before any atomic load** -- which makes it both
the discriminator and the cheap exit for every model that is not bf16.

The 16-bit dense layout is a plain element transpose (`quantBlockValues` is 1 and
`quantBlockBytes` 2 for F16/BF16), so `materialise` writes element (col, t) at
`((col * w) + t) * 2` and the unchanged kernel then runs on the tile -- the same
by-construction identity argument as the Q8 tier, resting on
`LlqBf16Matrix`'s round trip being exact for every bf16 value. The decode is
row-wise (a row's exponent codes are one packed bit-field run) and the kernel wants
column-major, so the source stages `w` rows row-major and transposes once; doing
both at once would write `k` values at a `w*2`-byte stride and touch a cache line
per column.

**THE PIN IS PUBLISHED AS OF 2026-09-30 and this paragraph's headline is corrected
rather than deleted, because the reasoning below is still why the pin has the shape
it does.** `llq-on-85f02fdc` is pushed to both sensen remotes as
`lane/llq-on-85f02fdc`, so `1cadb685` is fetchable and this repository can be
checked out by anyone. The seam is ALSO on sensen master now (`124ab33f`), carried
across with `git am` so its authorship date survives -- `origin/master` had no
`registerQ8Weight` and no `findQ8Weight` at all, so a bump would have DELETED the
seam silently and with a green build, since its absence only shows when something
tries to register a weight.

**THE FULL BUMP TO MASTER IS DONE as of 2026-10-01: the pin is
`6aca1b9265e5`, on sensen MASTER, and this project's commit is `4e64664` on
`origin` and `gitea` alike.** Both blockers below were real and neither was a code
fix; the account of each is kept because it is why the repair has the shape it
does, and because the second one's *attribution* was wrong in a way that stopped
the fix for weeks. `external/tbqwf` is optional in sensen now (`SENSEN_TBQWF=AUTO`
presence-detects, and configure NAMES the targets that therefore do not exist), so
tbqwf was never the obstacle. What was:

 1. **TWO `add_library(sgee)` IN ONE PROJECT.** sensen now consumes SGEE for Raft
    and adds it as a subproject; this engine has embedded SGEE at
    `backend/external/SGEE` since the inference queue was built. Configure dies
    with `add_library cannot create target "sgee" because another target with the
    same name already exists ... CMP0002`, and the same for `sgee_capi` and
    `sgee-gen`. `SENSEN_USE_SGEE OFF` clears it -- but see (2), which that exposes.
    Adopting one target for both is NOT free either: the versions skew (this
    engine at `b241317e`, sensen expecting `65912da8`).

    **Measured on `origin/master` = `24db2ed7` (2026-09-30): sensen's top-level
    `CMakeLists.txt` does not itself call `add_library(sgee)`.** It has five
    `sgee` matches -- four comment lines and one `include(cmake/SensenSGEE.cmake)`
    at line 2810 -- so the duplicate target can only arrive from the `external/SGEE`
    submodule that file adds when `SENSEN_USE_SGEE` is ON, and `SENSEN_USE_SGEE OFF`
    is still the documented lever. A report that the grep "returns empty" is wrong
    on the letter; the useful form of the claim is that the collision is
    CONDITIONAL on that option, not unconditional on the include.
 2. **THE `std.pcm` FLAG UNION IS NOT WHAT THIS FILE SAYS IT IS.** With sensen's
    SGEE off, the build stops on `precompiled file 'std.pcm' was compiled with the
    target feature '+aes' but the current translation unit is not`, and the same
    for `+pclmul`. Deleting the BMI does not help -- the REBUILT one has them too.

    **THE ATTRIBUTION IN THIS ITEM WAS WRONG, AND IT WAS WRONG IN THE WAY THAT
    STOPS A FIX: it named a source that cannot produce half the error.** It read
    *"the flags come from abseil's `randen_hwaes` inside gRPC, which puts `-maes
    -msse4.1` on its own target, and they reach the `std.pcm` rule's scope"*.
    Measured on this build tree on 2026-09-30, three facts kill that:

    - abseil defines `ABSL_RANDOM_HWAES_X64_FLAGS` as **`-maes;-msse4.1`**
      (`GENERATED_AbseilCopts.cmake:227`) and **never `-mpclmul`** -- so it cannot
      explain the `+pclmul` half of the error at all.
    - abseil applies its copts with `target_compile_options(${_NAME} PRIVATE ...)`
      (`CMake/AbseilHelpers.cmake:275`). A PRIVATE per-target option **cannot
      reach another directory's `CMAKE_CXX_FLAGS`**, which is what sensen's
      `std_module_precompile` rule is built from. The mechanism named was not
      available.
    - **sensen MASTER's own `CMakeLists.txt:2003`** appends `-maes -mpclmul` to
      `CMAKE_CXX_FLAGS` in sensen's own directory scope -- both features, the
      exact pair the error names -- and the pinned `1cadb685` appends **neither**
      (`git grep maes\|mpclmul` on each). sensen's scope is where its std.pcm rule
      lives, so this source reaches it and abseil's does not.

    So the `import std;` section's claim that the one `std.pcm` is "built from the
    union of what every subproject compiles with, so a BMI mismatch cannot arise"
    is **false whenever a subproject edits `CMAKE_CXX_FLAGS` after this repo has
    set `CANONICAL_FLAGS`** -- which sensen master does and the pinned sensen does
    not. It is not about gRPC.

    **The repair is what sensen master itself argues for, and it is NOT the
    baseline-raising owner call this file recorded.** Its comment at 1988-2002 says
    `-maes -mpclmul` are absorbed into the floor rather than reached at run time,
    that *neither instruction set touches floating point* -- so the stated reason
    for the `-march=x86-64-v3` floor, cross-host FP parity and durable-replay
    determinism, is untouched -- and that every v3-class CPU has both. That is why
    they are safe in the floor where `-mavx512f` deliberately is not.

    **BOTH PARAGRAPHS THAT STOOD HERE ARE WITHDRAWN, AND `backend/CMakeLists.txt`
    IS THE AUTHORITY.** They said `CANONICAL_FLAGS` carries `-maes -mpclmul` as of
    2026-10-01, and that the pair "emits zero instructions" on the linked engine.
    Measured 2026-10-03: `CANONICAL_FLAGS` does NOT carry them, and that file says
    at line 95 in as many words that they "ARE DELIBERATELY *NOT* HERE, AND THIS
    BLOCK RECORDS A MISTAKE RATHER THAN A RULE". The change was made, found to be
    wrong, and reverted; this file kept the announcement.

    **THE "ZERO INSTRUCTIONS" MEASUREMENT WAS A BROKEN GREP, which is the part
    worth keeping.** It counted `\baesenc\b` and `\bpclmul` -- but under
    `-mavx/-mavx2` the assembler emits the VEX forms `vaesenc` and
    `vpclmullqlqdq`, and `\b` cannot match between `v` and `a`. The correct
    pattern finds **32** and **756**. So the flags were not inert: `-mpclmul`
    defines `__PCLMUL__` for every dependency built with the floor, abseil's CRC32
    gates on exactly that, and **abseil's x86 dispatch has no runtime guard** --
    its `default:` returns the accelerated implementation for any unrecognised
    CPU, so on a host without PCLMUL the failure is SIGILL rather than a slow
    path. A negative grep needs a positive control, which this file says elsewhere
    and which that audit did not do.

    **IT IS FIXED AT THE SOURCE, and the fix is ON MASTER.** sensen gates the
    append on TBQWF actually being embedded
    (`NOT SENSEN_TBQWF STREQUAL "OFF" AND EXISTS external/tbqwf/CMakeLists.txt`),
    and TBQWF is not embedded here -- so the pair is never added and no mismatch
    arises. Verified byte-identical at that gate on both the pinned lane commit
    and master `98033199`.

    **SO A `std.pcm` MISMATCH ON A BUMP TODAY IS A HARNESS FAULT, NOT MASTER'S.**
    Measured 2026-10-03: a bump script that ran `git submodule update --init
    --recursive` POPULATED `external/tbqwf` (107 entries), which opened that gate,
    put `+aes`/`+pclmul` into the shared `std.pcm`, and made clang refuse every
    OFC translation unit -- reproducing the exact diagnostic this item records.
    `git submodule deinit -f external/tbqwf` and deleting the stale `std.pcm`
    clears it. **Do not recursively initialise sensen's submodules here**, and read
    the `SIMD floor:` line the gate prints at configure time before blaming the
    pin: it says which branch was taken.

    **WHY IT WAS INVISIBLE UNTIL THE BUMP, stated because the obvious reading is
    wrong:** sensen is GREEN STANDALONE, and that is consistent with the blocker
    rather than evidence against it. Standalone, sensen's own scope both sets the
    flags and builds the `std.pcm`, so floor and BMI are the same flag set and
    nothing can mismatch. Only the EMBEDDED build splits them. This is the
    `CMAKE_SOURCE_DIR` lesson again -- a submodule bump must be built in the
    embedded configuration, because that is the one nobody upstream compiles.

Everything below this block is the original account and still accurate. The LLQ commits live in sensen
`f2f97ebf`, whose top-level CMake `add_subdirectory()`s `external/tbqwf`
unconditionally -- a web framework this engine has no use for and whose commit is
not fetchable here. `sensen.lossless_quant` imports only `sensen.cpu_features` and
`sensen.parallel`, so two commits were made on the existing `85f02fdc` pin:
`973e6e0c` takes `lossless_quant.cppm`, `lossless_quant_kernels.cpp` and
`cuda/lowbit_pack_math.h` **byte for byte** from `f2f97ebf`, and `1cadb685` is the
seam in `gemm_kernels.cppm`. Both must be pushed to the sensen remote (or replaced
by a real bump, once the tree can carry tbqwf) before anyone else can check this
repository out. The first build attempt died on `cuda/lowbit_pack_math.h`, a header
the module includes that the closure script cannot see.

### Two modes, with DIFFERENT promises

- **`llq`** -- materialise the slice's rows from the image into a Q8_0 tile and run
  sensen's **existing** kernel on it. The kernel sees the bytes it always read, so
  the output is **byte-identical to dense by construction**. That makes it the
  accuracy-neutral REFERENCE, and **not a tier to serve**: it reads the same bytes
  as dense and pays a decode on top, so it can only be slower, and the measured
  0.91x (8-bit) and 0.56x (16-bit) are that cost rather than a property of LLQ.
- **`llq-fused`** -- `LlqGemv::runInt8Exact` gives one exact integer per 32-weight
  block and the float combine follows. **Not bit-identical**, and it cannot be made
  so: sensen's dense tile keeps an 8-lane FMA accumulator and reduces once at the
  end, and a per-block integer total has already thrown the lanes away. The integer
  part is exact; the float order differs.

**BF16 BREAKS THE TRADE-OFF ABOVE, and that is the single most useful fact about
the 16-bit tier.** Its `llq` arm is byte-identical for the materialise reason --
the tile holds the GGUF's own bf16 words, because `LlqBf16Matrix`'s plane split
round-trips every bf16 value exactly, subnormals, infinities and NaN payloads
included (asserted). Its **`llq-fused` arm is ALSO bit-identical**, which the Q8_0
fused arm can never be: rebuilding a bf16 word from an exponent plane and a raw
sign|mantissa plane is a **BIT JOIN, not arithmetic**, so there is no accumulation
to reorder and the fused kernel sums the same floats in the same canonical order
as the dense one. sensen `30666a13` says so in its title ("bit-identical") and
`runBf16`'s own comment states the canonical order it shares with `runBf16Dense`.

So at 16 bits **fused execution, bit-identical output and 26% fewer bytes hold
together**, where at 8 bits fusing costs identity. The gate therefore does NOT get
relaxed when the bf16 tier moves from `llq` to `llq-fused`: if identity fails
there, that is a defect to report, not a property of the tier.

### What was measured at 8 bits, on the deployed model

(The 16-bit tier has its own section below; this one is Q8_0 throughout.)

`backend/models/mortgagefv-assistant-v20-q8_0.gguf`, sha256 `e885c57b...fa6024`,
Q8_0 at 8.500 bits/weight, 12 real single-turn prompts from `val.jsonl` (sha
`1aa3ce94...`), greedy, `repetition_penalty` 1.0, 96 new tokens.

| | 196 per-layer weights |
| --- | --- |
| as Q8_0 | 467,927,040 B |
| as LLQ | 468,271,104 B (**+0.07%**) |
| outliers | **0**, base width 8 on every one |

**At 8 bits LLQ is byte-neutral and this is not a size win**, as measured before
this work. Decode throughput, interleaved 3 rounds, fresh process per run, machine
**shared** (load average 8-27 from other work; the load is recorded per run):

| threads | dense (prod default) | dense, fusion off | `llq` | `llq-fused` |
| --- | --- | --- | --- | --- |
| 4 | 59.16 | 58.89 | 50.52 | 54.14 |
| 8 | 62.88 | 62.45 | 56.22 | 60.28 |
| 16 | 62.62 | 62.20 | 58.96 | 60.15 |

Decode tok/s, median; prefill is 344 -> 340 (4t), 464 -> 446 (8t), 533 -> 518 (16t)
for dense-without-fusion -> `llq`. **`dense, fusion off` is the only dense arm
comparable to LLQ**: an LLQ store requires `SENSEN_QKV_FUSION=0`, and the fused Q+K+V
buffer is a second copy whose address no source is registered for -- with fusion on
three of seven per-layer projections would silently keep serving dense while the run
reported LLQ. Decode is flat from 4 to 16 threads. ~60 tok/s over ~633 MB of weights is
~38 GB/s IF every byte is read once per token -- arithmetic, not a measured
bandwidth -- which is consistent with a bandwidth-bound decode, and with 8-bit LLQ,
which reads the same bytes, not being able to win.

**Identity.** `llq`: aggregate token SHA over all 12 prompts (996 generated tokens)
**identical to dense**, `57bbcb65...`, at every thread count. With `--release-dense`
returning **467,144,704 B** of dense weight pages to the OS (RSS 1.897 -> 1.441 GB)
the SHA is **still identical**: those tokens came from the image and from nothing
else. Through the real service (`ParseOperation` on two engines, one per
`MORTGAGE_WEIGHT_STORE`), **40 of 40** responses are identical. `llq-fused`: **10 of
12** prompts identical at token level (prompts 1 and 9 diverge at tokens 15 and 45),
**38 of 40** `ParseOperation` responses identical. That is a measured fact about one
model, not a bound.

**NOT COVERED: the token embedding and the tied `lm_head`.** One of 197 Q8_0 tensors
and **26%** of the weights (155,582,464 of 595,984,384). sensen holds them row-major
and reads them through a different kernel, so a rate from this path describes 74% of
the weight stream. The harness counts Int8 slice calls in the front doors: in the 12-prompt
`llq` run 1,097,600 of 1,097,600 were answered from an image and 0 by the dense
kernel.

### Three arms at 8 bits: fused is PARITY, and the reason is the byte count

Measured 2026-09-30, three arms alternating, `SENSEN_QKV_FUSION=0` throughout,
slice counts equal at **398,272** and the paths provably disjoint
(source/dense counters 398,272/0 against 0/398,272):

| arm | decode tok/s | token sha |
| --- | --- | --- |
| dense | 49.49, 48.47 | `a1168d29480d` |
| `llq` | 44.52, 44.65 | `a1168d29480d` |
| `llq-fused` | 48.22, 47.41 | **`fbaa459f8bf3`** |

Fusing recovers **7.2%** of the materialise cost and still does not reach dense,
and the sha differs exactly as `runInt8Exact`'s reduction order predicts.

**That is the expected outcome at 8 bits, not a defect, and the reason is in the
size table above: base 8-of-8 with ZERO outliers means no bytes are saved, so a
fused kernel has nothing to go faster reading.** `llq` is slower because it reads
the same bytes *and* pays a decode; `llq-fused` removes the decode and arrives
back at roughly where the bytes put it.

**DO NOT read a bf16 result the same way.** At 16 bits the image is **26%
smaller**, which is the whole difference between a tier that cannot win and one
that can. The 8-bit row is what makes the 16-bit row interesting rather than
redundant.

**`llq-fused`'s ACCURACY at 8 bits is an open question, not an identity**, because
the sha differs: `docs/evidence/fused/` is measuring it on the full 560-row
holdout, to be compared row-level against dense's 414/431. Until that lands, the
Q8_0 fused tier is measured for speed and unmeasured for cost, and "parity on
throughput" is not a reason to offer it.

### The harness, and why `llq_used` is measured

`llq_throughput_probe` (one configuration per process) records the model, its
sha256, the dominant quantisation and **measured** bits per weight, the store,
whether LLQ was used, the thread count, prompt and generated token counts, prefill
and decode rates **separately** (the streaming callback stamps the first token, which
belongs to prefill) and an aggregate token SHA. `scripts/llq_throughput_sweep.py`
interleaves arms and refuses to start unless exactly one engine holds `:50051`.

`llq_used` is **derived from the kernel counters, not from the scope's report.** The
scope says an image was built and registered; only a counter says a kernel read it.
An LLQ run in which the dense kernel answered any slice exits 3 with
`FATAL ... did NOT measure LLQ, and its rate is the dense rate`.

**It now sums BOTH registries' counters, and reading only the Q8 pair would have
reported every bf16 run as having measured nothing.** The two tiers have separate
front doors, so a bf16 run that served every slice from an image leaves
`q8SourceCounters()` at 0/0 -- which `llq_used` would read as false and the probe
would then refuse a correct run. Summing is safe because a weight has exactly one
source type, so no slice is counted twice.

**It runs THREE arms by default -- `dense llq llq-fused` -- and
`scripts/llq_paired_summary.py` REFUSES the table unless two things hold.** Equal
slice counts across arms, because identical tokens with a different number of
kernel calls is a different amount of work rather than a different weight store
(the QKV-fusion contamination was caught exactly that way); and one token sha per
arm, the same across arms. A two-arm `dense` vs `llq` table was the wrong
comparison to begin with: `llq` is the reference, not a serving tier.

**`scripts/measure_llq_paired_probe.sh` is the paired driver for the 16-bit tier,
and `measure_llq_paired_throughput.sh` cannot be used there.** That script drives
the real engine and `eval_grpc_mortgage.py`, which is the stronger instrument and
is what Q8_0 used; at 16 bits a bf16 model decodes at single-digit tok/s (see the
throughput section) and a 100-row RPC sweep does not finish in a usable time. The
probe measures the two things that matter -- an aggregate token sha256 over every
generated token, and the rates -- one process per arm. It passes
`--count-coverage` on **both** arms so the DENSE arm carries a positive control:
`dense_calls > 0` proves the dense kernel really ran there, where the default 0/0
is indistinguishable from counting being switched off.

**Comparing two engines' `ParseOperation` responses byte for byte is invalid**: the
params are a protobuf `map<string,string>`, whose iteration order differs between
processes (this file records it above). Same sizes, same entries, different bytes --
22 of 24 "differed" before `scripts/probe_weight_store_parity.py` compared the
canonical form. Its `--self-test` proves equal-when-permuted and different-when-one-
digit-changes.

### Mutation arms, each restored, each with `CCACHE_DISABLE=1`

| arm | symptom reproduced |
| --- | --- |
| observer adopts and reports but never registers | scope says **196 adopted**; harness exits 3, dense answered 608,384 of 608,384, `llq_used:false`, rate 60.6 (the dense figure) |
| sensen front door never consults the registry | 7 checks fail (every bit-identity arm); harness exits 3 at 61.7 tok/s; with `--release-dense` the token SHA becomes `6deced41...` against `1c75bd1a...` |
| group-size check removed from `adopt` | group 64 **and** group 0 images are adopted (2 checks fail) |
| Q8_0 block scale taken from the next block | 16 checks fail |

**A group size other than 32 is refused, not reinterpreted**, for a concrete reason:
a Q8_0 block is 32 codes and one fp16 scale. A group-64 image holds half the scales,
so rebuilding blocks from it would have to invent the rest, and the arithmetic would
then be a different model with no error anywhere. `adopt` accepts exactly 8 source
bits, group 32, fp16-exact scales.

### The 16-bit tier: bf16, NOT F16, and the only width where fewer bytes pay

Added 2026-09-30. `MORTGAGE_WEIGHT_STORE=llq` now serves a **BF16** model from an
LLQ image as well as a Q8_0 one. **This is where the compression the codec was
built for actually appears**, and the 8-bit row is what proves it had to:

| tier | source bytes | LLQ bytes | bits/weight | outliers |
| --- | --- | --- | --- | --- |
| Q8_0 (deployed v20) | 467,927,040 | 468,271,104 | 8.5000 -> **8.5062** (+0.07%) | **0** |
| BF16 (v20 from merged bf16) | 880,803,840 | 650,878,944 | 16.0000 -> **11.8234** (**-26.1%**) | 13,528,736 |

**The two rows differ for a reason about the FORMAT, not about the codec.** Q8_0
already spends exactly 8 bits on a value whose scale was fitted per 32-weight
group, so there is no redundancy an exponent code can find -- every panel chose
base 8 with zero outliers and the image came out LARGER by its own headers. A
bf16 word is a different shape: `sign(1)|exponent(8)|mantissa(7)`, and the
exponent field is nearly constant across a weight matrix. Measured on
`blk.0.ffn_gate.weight`: **26 distinct exponents of 256**, range 98..125. So the
exponent plane codes in **3..4 bits** across the model and the 7-bit mantissa plus
sign is stored raw -- about 12 bits where bf16 spends 16.

**The 64-row PANEL is what gets the base down to 3..4, and that is visible in the
gap between two measurements here.** A whole matrix spans 26 exponents, which needs
five signed bits; the model measures 3..4 because each panel is encoded
independently, with its own centre, and 64 rows span fewer octaves than 3072 do.
The unit test's synthetic matrix -- deliberately seeded with subnormals, infinities
and NaN payloads, whose exponent fields are 0x00 and 0xFF -- measures base 5..5 for
exactly that reason. Panelling was inherited from the Q8 tier for slice locality
and it turns out to pay a second time in compression.

**`bits_per_weight` is computed from the BYTE COUNTS and never from the base
width**, and for bf16 that distinction is half the number: the base range names
the *exponent plane* only, so quoting `3..4 bits` as bits/weight would omit the 8
raw sign|mantissa bits entirely. `Report::llq_bits_per_weight()` divides
`llq_bytes` by `adopted_weights`, and a unit check asserts the measured figure
sits **above** the base width and **under** 16.

**F16 IS NOT SERVED, AND THAT IS A MEASUREMENT ABOUT THE CODEC RATHER THAN A
GAP LEFT FOR LATER.** `LlqBf16Matrix::fromBits` extracts bits 7..14 as "the
exponent" and histograms them over 256 buckets -- those are **bf16's** field
widths. An IEEE half is `sign(1)|exponent(5)|mantissa(10)`, so on an F16 word
those eight bits are the top three mantissa bits joined to the five exponent bits.
Handing F16 bits to it would **encode without error**, would still round-trip
exactly (it is a bit join either way), and would produce an image whose
"bits/weight" describes a field split the format does not have. Nothing would
fail. That is precisely the shape of defect this file records against the LIVE
badge and against `ComputeRate`'s 38 zero-padded places: **a number claiming to
be about something it is not.**

So the refusal is structural in two places at once, and a test pins both:

- `llq_weight_store`'s observer offers only `Q8_0` and `BF16` to a tier; an F16
  weight is counted `left_dense`. Because asking for LLQ and adopting **nothing**
  is an error rather than a fallback, **an F16 model does not start under an LLQ
  store** -- it is refused at boot, not served quietly from the dense path.
- sensen's new front door consults the bf16 registry **only when
  `qtype == QType::BF16`**. The two formats share a width and a dense layout, so
  no property of the buffer could tell them apart; the qtype is the only
  discriminator there is, and it is checked before any registry load (which also
  makes it the cheap exit for every non-bf16 model).

Serving F16 would need its own plane split with F16's field widths -- a 32-bucket
exponent histogram and a 2-byte raw plane for sign plus 10 mantissa bits. **That
is a codec change in sensen and it is NOT done.**

**THE SERVED bf16 TIER IS `llq-fused`, and getting there needed one sensen
addition.** `LlqGemv::runBf16` computes **every** row, and the slice level is the
only place per-worker row ranges exist -- so a whole-matrix GEMV would have
recomputed the whole matrix in every worker. `runBf16Slice` runs `runBf16`'s
per-row body over `[r_start, r_end)` and is always serial because the caller
already owns a worker's range. **The per-row computation is untouched, which is
what carries the bit-identity claim over unchanged** rather than requiring a new
one: `y[i]` equals `runBf16`'s `y[r_start + i]`, and so equals `runBf16Dense`'s.

`materialise` is kept as the fallback and as the identity reference, and
`Mode::Llq` sources DECLINE the fused path (asserted) -- otherwise `llq` would
quietly serve the fused kernel and the two tiers would stop being
distinguishable, which is the measurement defect this module exists to prevent.

### Where the 16-bit gain comes from, against sensen's own compression evidence

sensen master carries `docs/technical/LLQ_COMPRESSION_EVIDENCE.md` (`a8e272cb`),
which sets the fair baseline as **LLQ bytes ÷ the same values stored densely** and
models a coded plane as `bits/weight ≈ B + f·c`, paying while `f < (S − B)/c`. The
bf16 result sits inside that framework and **extends it rather than filling a row
in it**, because that document has no 16-bit row and frames its 8-bit case as
needing heavy tails.

**The image splits exactly, and the split is the explanation:**

| | bytes | bits/weight |
| --- | --- | --- |
| dense bf16 (440,401,920 weights) | 880,803,840 | 16.0000 |
| raw sign\|mantissa plane | 440,401,920 | **8.0000** (one raw byte per weight, by construction) |
| coded exponent plane | 210,477,024 | **3.8234** (source field is 8 bits) |
| **LLQ total** | **650,878,944** | **11.8234** |

So the 26.10% saving is **entirely** the exponent field going 8 → 3.8234 bits, a
ratio of **0.4779**, while the mantissa and sign are stored untouched. By the
evidence document's own baseline — identical values, bit-exact — that is
legitimate LLQ compression, and it is a larger gain than any row that document
records (its best lossless case is 4-bit per-row at ≈0.91 of dense S = 4).

**Its model applies to the exponent plane, and the honest statement is
CONSISTENCY, not confirmation.** With S = 8, the measured outlier fraction
f = 13,528,736/440,401,920 = **0.030719**, and a CSR residual costing c = 24 bits
(u16 index + i8 delta), `B + f·c = 3.8234` implies **B_avg = 3.086**. That is
*derived from* the measured plane size, so quoting "predicted equals measured"
would be circular. What it is worth: 3.086 falls inside the **independently
reported base range of 3..4** and sits near 3, which is what a mostly-base-3 model
should give; and the payoff condition is satisfied with a wide margin —
`f < (S − B)/c = 0.2047` against a measured `f = 0.0307`.

**THE MECHANISM IS A THIRD ONE, and naming it is the point.** That document's §4
ties 8-bit gains to heavy-tailed codes: Student-t(3)/(4) pass its 0.88 footprint
check and Gaussian fails. bf16's gain is not about tails at all — it is **low
CARDINALITY in a fixed-width field**. A trained weight matrix uses 26 of 256
exponent values (measured on `blk.0.ffn_gate.weight`, range 98..125), so a byte
reserved for the exponent carries about 4.7 bits of entropy globally and fewer
inside any one 64-row panel. The format overspends; LLQ reclaims the difference.
Nothing about the weights' distribution has to be heavy-tailed for that to work.

**Two of that document's conclusions are independently confirmed here, at a
different group size.** It reports 4-bit **group-64** as no gain — "a scale per 64
weights spreads each group across its full range, so no code falls outside
B = 4, B = S, there is no residual" — and our Q8_0 route is **group-32**, one fp16
scale per 32 codes, and lands in exactly that state: base 8 on every panel, **zero
outliers**, and an image 0.07% LARGER than dense once headers are counted. Same
mechanism, different group size, measured independently.

**And the group-vs-per-row question does not even arise for the bf16 plane**,
which is worth stating so nobody looks for it: `LlqBf16Matrix::fromBits` codes the
exponent plane with unit scales — its own comment is *"the exponent plane carries
no scale"* — so there is no scale granularity to spread codes across. That is why
a format whose 8-bit companion route is the document's own negligible case still
compresses by a quarter at 16 bits.

### Three arms at 16 bits: fused is 7.5x dense AND byte-identical — and most of that is a KERNEL, not LLQ

Measured 2026-09-30, `scripts/measure_llq_paired_probe.sh`, 3 rounds alternating,
3 prompts x 12 tokens, 8 threads, `SENSEN_QKV_FUSION=0` on every arm, on the
genuine BF16 GGUF (`llq_bits_per_weight` 11.8234 reported by both LLQ arms):

| round | dense | `llq` | `llq-fused` |
| --- | --- | --- | --- |
| 1 | 5.64 | 3.91 | **42.77** |
| 2 | 7.60 | 4.38 | **42.19** |
| 3 | 5.41 | 3.43 | **34.42** |
| median | 5.64 | 3.91 (0.693x) | **42.19 (7.480x)** |
| prefill | 9.0 | 3.2 | **143.8** |

Both gates passed before any of that is quotable: **slice counts EQUAL at 128,968
across all three arms**, paths provably disjoint (0/128,968 dense against
128,968/0 source on both LLQ arms), and **one token sha, `36ff21bd6fc6158f`, on
all three arms across all three rounds** — so the fused arm generated the same
tokens with the same number of kernel calls, faster. **BYTE IDENTITY HOLDS AT THE
FUSED TIER**, as sensen `30666a13` claims and as the bit-join argument predicts.

**DO NOT QUOTE 7.5x AS AN LLQ SPEEDUP. It is mostly a bad baseline.** sensen's
16-bit dense path has no vector kernel: `matvecQuantizedTiledSliceDense` falls to
its generic tail with `quantBlockValues == 1`, so it calls `dot(a, block, 1)`
through a FUNCTION POINTER once per element. That is what 5.64 tok/s is. The fused
arm runs `rowBf16FusedAvx512Vbmi2`, a real SIMD row kernel. So the honest split is:

- **vs the comparable dense bf16 arm: 7.48x**, and most of it is replacing
  per-element dispatch with a vector kernel. LLQ is the vehicle, not the cause.
- **vs Q8_0 dense (48-62 tok/s, measured above): about 0.7-0.9x.** A bf16 model
  served from an LLQ-fused image gets CLOSE to the 8-bit model's speed while
  carrying 16-bit weights at 11.82 bits/weight. That is the comparison a product
  decision rests on, and it is the one worth quoting.
- `llq` at 0.693x is the materialise cost, as at 8 bits, and is not a serving tier.

**Limits of this table, stated rather than implied.** The box was shared and
loaded (load average 8.03 to 13.85 across the run, recorded per arm boundary), and
the spreads are wide — dense 5.41..7.60, fused 34.42..42.77. The EFFECT is an
order of magnitude larger than the spread, so the direction is safe and the third
decimal is not. The identity sample is also **weaker than the Q8_0 tier's**: 3
prompts x 12 tokens x 3 rounds against Q8_0's 12 prompts x 96 tokens, because at
5.6 tok/s a larger sweep does not finish. It is the same KIND of evidence, less of
it.

### The 16-bit GGUF had to be made, and an upcast would not have done

There was **no 16-bit GGUF of the deployed model**, and the one lying around
(`~/llq-scratch/v20-f16.gguf`) is an **upcast of Q8_0** -- 8-bit values in 16-bit
containers. An upcast cannot support either claim wanted here: its mantissas take
only the few values Q8_0's 8-bit codes can reach, so its LLQ image would compress
far better than a real bf16 model's and the bits/weight figure would be fiction.

**That it is an upcast is MEASURED, not taken on trust, and the discriminator is
one number.** On `blk.0.ffn_gate.weight`, against the deployed Q8_0 file's own
dequantization:

| | exactly equal to Q8_0 dequant | max abs diff |
| --- | --- | --- |
| `~/llq-scratch/v20-f16.gguf` (F16) | **573,836 of 3,145,728 = 18.2%** | **1.20e-4** |
| the new `v20-bf16.gguf` (BF16) | 9,200 of 3,145,728 = 0.29% | 1.50e-3 |

An order of magnitude apart, in both columns. The F16 file's residual 1.2e-4 is
just F16's own rounding of numbers that were already Q8_0 products -- ten mantissa
bits cannot hold every one of them -- whereas the bf16 file's 1.5e-3 **is Q8_0's
quantization error**, which is what a genuine original must differ by. Note that
the F16 file is *closer* to Q8_0, which is the opposite of what "more bits is more
accurate" would suggest and is exactly the tell: it has more bits and no more
information.

The genuine source is `/home/muyiwa/Development/model-archive/v20merged-bf16-2026-09-16/model.safetensors`
-- **310 tensors, every one `BF16`**, `saved_by: merged_16bit`, LoRA rank 64,
which is v20's own provenance. Converted with **llama.cpp's
`convert_hf_to_gguf.py --outtype bf16`, and that is declared rather than
preferred**: this repo's rule is that sensen is the standard for conversion, and
`convert_safetensors_to_gguf` accepted `f16|q8_0|q6_k|q4_k|q5_k` and **no bf16** --
on the sensen pinned at the time *and on the `origin/master` of that day*,
measured. **THAT IS NO LONGER TRUE, as of the bump to `6aca1b9265e5` on
2026-10-01: sensen's own converter now takes `bf16`** (`model_converter.cppm:185`
and `:952`), and its docstring states the sharper point -- *"bf16 IS THE LOSSLESS
CHOICE FOR A bf16 CHECKPOINT and f16 is not"*, which is this file's own F16-is-not-
a-widening-of-bf16 finding arrived at independently upstream. So the declared
deviation below is CLOSED: a future bf16 GGUF should be written with sensen, and
llama.cpp drops back to being only the independent cross-check. The existing
`v20-bf16.gguf` was not reconverted, so every 16-bit figure in this file still
describes the llama.cpp-produced file that was verified against the deployed
Q8_0. llama.cpp is used here in
its one legitimate role, as an independent converter, and the output is verified
against the deployed Q8_0 rather than trusted.

It needed two local patches to run at all, neither on the Qwen3 path: three
`gguf.MODEL_ARCH` members the script names do not exist in the installed
`gguf` 0.18.0 (`GEMMA4`, `MISTRAL4`, `DEEPSEEK2OCR`, all aliased to siblings), and
`Qwen2Model.set_vocab` catching only `FileNotFoundError` around
`_set_vocab_sentencepiece` while the real throw is `ModuleNotFoundError` -- there
is no `tokenizer.model` in the directory, so the BPE fallback was the intended
path and simply was not reached.

**Proven genuine, not assumed**, against the deployed Q8_0 file on the same
tensor:

| check | result |
| --- | --- |
| tensor types | **197 BF16 + 113 F32** -- the Q8_0 checkpoint's own 197/113 split |
| distinct mantissas | **128 of 128** -- full entropy; an upcast could not be |
| distinct exponents | 26 of 256, range 98..125 |
| max \|Q8_0 dequant - bf16\| | 0.00149536 on a 0.390625 absmax = **0.38%**, i.e. Q8_0's own error |
| elements exactly equal | **9,200 of 3,145,728** -- so it is not a round trip of Q8_0 |

**The bandwidth win the LLQ kernels were benchmarked for cannot show at 8 bits**
on this model -- 0 outliers means the image is the same size, so a bandwidth-bound
decode reads the same bytes. **At 16 bits the image is 26% smaller and the win
still does not appear**, for a reason that is about sensen's 16-bit weight path
rather than about LLQ: see the throughput section below.

### The first 16-bit throughput run was INVALID, and the count is what caught it

The dense arm ran with **QKV fusion ON** and the LLQ arm with it **OFF**, so the
two columns were not the same experiment. `prepare_process_environment` sets
`SENSEN_QKV_FUSION=0` when an LLQ mode is requested and **returns early for
Dense**, so the dense arm simply kept the default. This file already states that
the only comparable dense arm is dense-with-fusion-off; the harness did not
enforce it, and `scripts/measure_llq_paired_probe.sh` now exports the variable for
both arms and **asserts `qkv_fusion` is false on each** from the probe's own
report.

**The tell was a COUNT, not a rate, and that is the part worth keeping.** The two
arms produced **byte-identical tokens** -- same aggregate sha256 -- while the
front-door slice counters read **170,072 (dense) against 198,744 (LLQ)**, a 16.9%
gap. Identical output with a different number of kernel calls cannot be a numeric
difference; it is a different amount of work, and fusion is exactly that (Q, K and
V computed in one matvec instead of three). A rate comparison alone would have
shown the LLQ arm "1.8x slower" and been believed, because a slower LLQ arm is
what everyone already expected. **When two arms agree on output and disagree on
call count, the harness is misconfigured -- check that before reading the rates.**
The invalid run is kept under `docs/evidence/bit-width-llq-16-invalid-fusion/`
rather than deleted, because the counter pair is the evidence.

### What was NOT done

- **Q4_0, Q5_0 and the K-quants are still not wired.** They go through different
  kernels and were not touched, so there is **no 4-bit tok/s figure** and this work
  does not produce one. The owner's 4 / 8 / 16 table has its 8-bit and 16-bit rows.
- **`llq` must not be quoted as an LLQ throughput figure, at either width.** It
  materialises the image back into the dense layout and runs the ordinary kernel,
  so it reads the same bytes AND pays a decode -- strictly more work, and the
  0.91x and 0.56x ratios measured for it are measuring that, not LLQ. It exists to
  be the identity reference. Only `llq-fused` reads the packed image.
- **F16 is refused, not served** -- see the tier section above for why that is the
  honest outcome and what a real F16 tier would need.
- **The pin was not bumped AT THE TIME, and the measurement behind that is still
  the reason the 16-bit seam had to be written here rather than inherited. IT IS
  BUMPED NOW -- `6aca1b9265e5`, 2026-10-01 -- which changes none of what follows:**
  master's `gemm_kernels.cppm` seam is **byte-for-byte the one
  on the lane branch -- Q8_0 only**, and `LlqBf16Matrix`/`runBf16` are consumed
  there by nothing but `lossless_quant*` itself and `autograd_cuda.cppm`. Master's
  wired LLQ decode path lives in `qwen38_cpu_serving_model.cppm`, which
  `sensen_slim` **excludes** and which is not the model class serving these
  assistants (`llama_model` / `MultiHeadAttention` / `transformer_block`). So
  **master contains no 16-bit serving seam either**; the bump would have supplied
  neither the seam nor a bf16 GGUF writer, and the 16-bit work had to be written
  regardless. What master does add to the codec over the pin is
  `fromInt8Requantised` and `decideBf16Base` (a timing-based base chooser) --
  neither of which this seam uses.
- **Single-copy residency is a measurement, not a feature.** `--release-dense` proves
  the tokens come from the image; the services do not free the dense copies, so a
  served LLQ model holds **both** (RSS 1.90 GB against 1.38 GB dense).
- **The pre-change engine was not compared token for token.** "Byte-identical when
  not opted in" rests on the dense front door forwarding to the unchanged renamed
  body, and on the dense arm equalling the LLQ arm; no pre-patch binary was kept.
- **Not run on the GPU or on Railway.** This is CPU, on a shared 16-core Ryzen 9
  9955HX.


### The fused bf16 tier was NOT bit-identical, and two vacuous gates hid it (2026-11-14)

`llq-fused` at 16 bits promises that serving from the compressed image changes
no bit. It did not keep that promise, and the gate that should have said so was
unfalsifiable, so the defect sat behind a green suite.

**The gate first.** `test_llq_weight_store`'s two seam arms built their weight
from a generator that injects non-finite words ON PURPOSE -- `awkward[]` holds
`0x7F80` (+inf), `0xFF80` (-inf), `0x7FC1` and `0xFFFF` (NaN), used every 37th
word. That is correct for the materialise round-trip it was written for: a codec
that canonicalises a NaN payload or flushes a subnormal must be caught, and a
test made only of normal numbers would pass anyway. Reused unchanged for an
ARITHMETIC IDENTITY check it is fatal. 664 non-finite words put several in every
256-column row, so every dense output was NaN -- 192 of 192 at m = 1, 960 of 960
at m = 5 -- and `bit_equal` over NaN decides nothing. The non-fused arm "passed"
by comparing NaN against NaN, which agree only because the operation order was
identical. **One dataset, two tests, opposite requirements.**

The repair is a finite twin for the seam arms only (the same words with the top
exponent bit cleared where the exponent is all ones, keeping zeros, signed zeros
and subnormals), the original inf/NaN weight kept for the materialise checks,
and an assertion in each loop that the dense reference is entirely finite so the
fixture cannot degenerate again unnoticed. The identity assertion itself is
unchanged and is NOT NaN-tolerant.

**Then the real defect.** With finite data the fused arm failed because
`LlqBf16Source::gemvSlice` called `llq::LlqGemv::runBf16Slice`, the codec's
CANONICAL kernel: 64 accumulator slots folded by a tree reduce, using `fmadd`,
one rounding per term. The dense 16-bit kernel runs a sequential chain per
output with a separate multiply and add, two roundings per term. Different
ORDER and different ROUNDING, so they cannot agree -- while the comment above
`gemvSlice` asserted "BIT-IDENTICAL, and not by luck".

Measured on a 192x256 bf16 weight against the dense reference:

| compared | differing |
|---|---|
| image materialise round trip | 0 of 49152 words |
| materialise path (`Mode::Llq`) vs dense | 0 of 192 and 0 of 960 |
| canonical fused vs dense | 179 of 192 and 869 of 960 |
| plain sequential chain vs dense | **0** -- 192 of 192 MATCH |
| canonical fused vs that chain | 179 of 192 (13 coincide) |

So the image and the decode were never in question; only the summation order
was. The AVX-512 fused kernels were ruled out independently by forcing
`kFusedBf16 = false` and confirming the translation unit recompiled: the failure
survived, so it was never the SIMD.

`gemvSlice` now decodes each row with `bf16Join` and sums it with
`dense_order::chains` -- four independent sequential chains, the multiply and
the add separate STATEMENTS with `#pragma clang fp contract(off)`, so no
compiler flag can fuse them into an FMA and quietly reintroduce the divergence.
The codec's canonical kernel is still right for a caller that wants its speed
and does not need identity; it is wrong for this source, whose whole contract is
identity.

**THIS WAS NOT TEST-ONLY.** The canonical kernel is what the engine serves under
`STRATEGY_WEIGHT_STORE=llq-fused`, so it was a latent serving-correctness bug for
the strategy assistant here and for the mortgage assistant in nest-egg-loan,
which serves from the same tier. It stayed latent only because the default is
dense and the variable is set in no start script, Dockerfile or deploy script.

**And it was already fixed upstream, in the other copy.** sensen's own
`llq_weight_store.cppm` grew a `Bf16FusedOrder` with a DenseOrder path and
records in its gate that "the LIBRARY's fused kernel ... canonical order ... is
NOT bit-identical to the dense kernel". This repository has its OWN
`backend/src/modules/llq_weight_store.cppm` -- same design, same filename,
different module (`llq_weight_store` against `sensen.llq_weight_store`) and
different API spelling (`from_bf16_row_major` against fromBf16RowMajor) -- and
it never received that fix. A duplicated implementation does not merely double
the maintenance: one copy can be repaired while the other stays broken with the
repair visible in the next directory. Hours of this investigation went into
auditing sensen's AVX-512 kernels before noticing the failing code was here.

Gated: `test_llq_weight_store` 118 checks 0 failures (114/2 before the fixture
repair, 118/2 after it and before the kernel fix), and the full suite 212 of 212
with 9 skipped.

## Memory, and what the Railway bill is actually buying

**94% of the bill is RAM, and Railway's receipt states it in MB-MINUTES.** The
Jul 21 - Aug 21 2026 invoice read `Memory (per MB / min) Qty 331,691,526` and
$76.78 of an $81.37 total. That quantity is an integral, not storage:
`331,691,526 / 60 / 1024 = 5,399 GB-hours`, over 744 hours = **7.26 GB of RAM
held continuously**, at an effective **$10.58 per GB-month**. `Disk (per GB /
min)` and `vCPU (per vCPU / min)` are the same shape. Object storage — the line
that looks like the culprit — was **one cent**. Reading the big number as
gigabytes sends you at the volumes, which hold 4.3 GB between them and cost 87
cents.

Get the per-service split from the API, not the dashboard:
`usage(workspaceId, startDate, endDate, groupBy:[SERVICE_ID,PROJECT_ID],
measurements:[MEMORY_USAGE_GB,...])` at `backboard.railway.com/graphql/v2` with
the `accessToken` from `~/.railway/config.json`. **Its `MEMORY_USAGE_GB` is
GB-MINUTES summed across replicas; the `metrics(...)` query's identically-named
field is a FRACTION OF `MEMORY_LIMIT_GB` PER INSTANCE** — multiply by the limit
(32) to get GB. One field name, two meanings; reconcile against the invoice
total before trusting either.

### Every runtime knob is inert. All of them. Measured.

Boot RSS with both models loaded, before any request reaches the engine:

| arm | boot RSS | 16-way burst |
| --- | --- | --- |
| default (concurrency 4, context 4096) | 5,413.4 MB | 8.4 s |
| `MAX_CONCURRENT` = 2 | 5,413.3 MB | 10.1 s |
| `MAX_CONCURRENT` = 1 | 5,409.4 MB | 14.0 s |
| `CONTEXT_TOKENS` = 1024 | 5,419.9 MB | 8.4 s |
| `INFERENCE_THREADS` = 4 / 2 | 5,419.0 / 5,420.1 MB | 9.5 / 10.5 s |
| `QUEUE_DEPTH` = 2 | 5,420.4 MB | 3.1 s, **10 errors** |
| all three at minimum | 5,409.3 MB | 14.1 s |
| jemalloc tuned (`narenas:2,dirty_decay_ms:0`) | 5,270.5 MB | — |

Halving concurrency saves **0.1 MB** and costs 20% latency; taking it to 1 costs
66%. Shrinking the context window to a quarter *raises* RSS by 6 MB. **The paged
KV cache genuinely commits 16-token blocks on demand**, so the arithmetic that
makes it look enormous — 4096 tokens x 4 slots x 2 assistants — describes a
ceiling nothing reaches. Real sequences are ~400 tokens. Tuning jemalloc
recovers 2.6%.

**Do not reach for any of these to save memory.** This is the trap this file
warns about elsewhere in a different costume: a correct diagnosis of a real
mechanism that is not the cause of the symptom.

### The memory is the models, and they were held at 4x their own quantization

An engine with **no models loaded is 21.8 MB**. Everything else is the two
Qwen3-0.6B assistants, and the checkpoint's own tensor table says what they
should cost:

| tensor group | type | count | params | on disk |
| --- | --- | --- | --- | --- |
| `token_embd.weight` | Q8_0 | 1 | 155,582,464 | 157.6 MB |
| `ffn_gate` / `ffn_down` / `ffn_up` | Q8_0 | 84 | 264,241,152 | 267.6 MB |
| `attn_q` / `attn_k` / `attn_v` / `attn_output` | Q8_0 | 112 | 176,160,768 | 178.6 MB |
| norm gains | F32 | 113 | 65,536 | 0.2 MB |
| **whole checkpoint** | | **310** | **596,049,920** | **604.1 MB** |

**There is no `output.weight` tensor — `lm_head` is TIED.** Which made the boot
line `[QUANT-LMHEAD] output.weight kept quantized ... 165306368 bytes` a report
of work that should not have been happening:
`LlamaModel::try_load_quantized_lm_head` falls back to `token_embd.weight` when
`output.weight` is absent and then `memcpy`d it into a second buffer. So
`token_embd` was materialised **twice per model** — once dequantized to FP32 for
the embedding lookup, once copied as Q8_0 for the output projection:

| per model | was | is |
| --- | --- | --- |
| token_embd as FP32 embedding | 593.5 MB | 157.6 MB |
| token_embd as Q8_0 lm_head copy | 165.3 MB | 0 — shares the buffer |
| attention + FFN, Q8_0 | 446.2 MB | 446.2 MB |
| **live weights** | **1,205 MB** | **604 MB** |

Fixed in sensen `604d1d1c`, **on master since `7aa1d94e` (2026-08-25)** — it
shipped from the branch `perf/quantized-resident-embedding` for four days, which
is why older notes name a branch; that branch is merged and deleted:
`TokenEmbedding` gained a quantized-resident mode holding
the GGUF tensor's own bytes and dequantizing a row on first lookup, and the tied
`lm_head` points at those same bytes. **Boot RSS 5,420.1 -> 4,235.7 MB
(-1,184 MB, against -1,202 MB predicted from the table above).**

**The gate was byte-identity, not a score.** Dequantizing a Q8_0 row at lookup
is the same arithmetic through the same `dequantize_dispatch` the load-time
expansion called, so every logit — and therefore every emitted token — must
match exactly. 20 utterances across both assistants through the real RPC,
aggregate SHA `2cccb62e6a410ed9` before and after, **0 of 20 rows differing**.
A score that merely "held" would have hidden a real numerical change. ctest
100/100.

Two consequences worth keeping:

- **Measure after an idle soak, never at boot.** jemalloc hands back freed
  transient buffers on its own decay: the pre-fix engine drifted 2,730.9 ->
  2,238.2 MB per model over fourteen minutes, and two settled models came to
  ~4,476 MB — which is where production's measured 4.42 GB came from. A boot
  reading and a settled reading are different numbers.
- **`numReplicas` is 2** (from 3, 2026-08-21). Two still survives a single
  container loss and still clears the `restartPolicyMaxRetries: 3` trap that
  makes one replica dangerous; the recorded case for three was headroom, not
  correctness. Every quota number in the tier table below multiplies by 2 now,
  not 3.

**Do not requantize the checkpoint to save memory.** It is already 604 MB of
pure Q8_0 with nothing left to squeeze; the fat was entirely in how the weights
were loaded.

### The rest of it was 612 MB of duplicated RoPE tables, found by profiling

After the weights were accounted for, anonymous memory was still ~1,473 MB per
model against 604 MB of live weights. Seven hypotheses were measured and
essentially all of them died: `MAX_CONCURRENT`, `CONTEXT_TOKENS`,
`INFERENCE_THREADS`, `QUEUE_DEPTH`, jemalloc tuning (143 MB), the GGUF parser's
dequantization cache (**empty**), and the transient FP32 weight buffers the
MHA/FFN constructors zero-fill (~105 MB — the allocator was already recycling
those pages for the quantized buffers allocated moments later).

**The answer came from an allocation profile, not from another hypothesis.**
valgrind massif on a one-model boot put **612.5 MiB in `RotaryEmbedding`'s
cos/sin caches — 41% of the heap**, matching the arithmetic to the byte:

`RotaryEmbedding` holds `cos_cached_`/`sin_cached_` as
`std::vector<std::vector<float>>` of shape `[max_seq_len][dim/2]`, and
**`max_seq_len` is the GGUF's `context_length` — the model's TRAINED ceiling,
not the serving budget.** For Qwen3-0.6B that is 40,960, so one table pair is
40,960 × 64 × 4 B × 2 = 20.97 MB. `MultiHeadAttention` built **one
`RotaryEmbedding` per LAYER**, so 28 identical copies:

```
inner rows     40,960 x 64 x 4 B x 2 tables x 28 layers = 587,202,560 B
outer headers  40,960 x 24 B x 56 vectors               =  55,050,240 B
                                                          -----------
                                                          612.5 MiB
```

**This is also why `ASSISTANT_CONTEXT_TOKENS` measured inert** — that knob sizes
the paged KV cache, which commits on demand; it has nothing to do with this
table, which is sized from the checkpoint.

Fixed in sensen `65adac57`: `RotaryEmbedding::shared()` returns one immutable
instance per distinct `(dim, max_seq_len, base, scaling, yarn)` tuple. Sharing
is safe **by construction rather than by convention** — the pointer is `const`,
the tables are written once by `precompute_freqs_cis()` in the constructor, and
the class has no mutable state and no non-const member outside the constructor,
so concurrent readers on different layers' owner threads cannot race. Held by
`weak_ptr`, so the table dies with the last layer using it. Both assistants are
the same architecture, so the process holds **one** table set, not one per model.

Measured, both models loaded: RSS **4,184.1 → 2,942.1 MB**, anonymous
**2,945.9 → 1,703.7 MB (−42%)**. Byte-identical output (SHA
`2cccb62e6a410ed9`, 0/20 rows), ctest 100/100.

**Do not "fix" this by clamping `max_seq_len` instead.** It saves a similar
amount but is a behaviour change for long requests: `cfg.max_seq_len` also feeds
the sequence-length refusal checks and, on a CUDA build, the paged-attention
partition choice. Sharing has no such coupling.

**`SENSEN_QKV_FUSION=0` recovered nothing, and it is now FIXED.** This section
read "Known and NOT fixed" until 2026-08-25; the fix is sensen `dc51084b`.
`build_qkv_decode_plan()` interleaves Q+K+V into `qkv_fused_storage_` — a full
second copy, 124,780,544 B (119 MiB) per model, with `q_wq_`/`q_wk_`/`q_wv_`
retained. `qkv_fusion_enabled()` was consulted only where the plan is USED
(`multi_head_attention.cppm:2537`, `:3005`), never where it is BUILT, so setting
the flag to 0 removed the benefit and left the entire cost — byte-identical
resident memory with the flag set and unset. The fix is one early return at the
build site (`:3480`). **The default is still ON**, so nothing changes unless an
operator asks for it.

Measured, both models loaded, three runs each:

| | boot RSS | 20 requests |
| --- | --- | --- |
| fusion ON (default) | 2,942 MB | 19.8 / 19.9 / 19.9 s |
| fusion OFF | **2,703 MB** | 19.8 / 19.9 / 19.9 s |

−239 MB, and **the decode cost this was supposed to trade away did not appear.**
State the limit rather than the win: that is a SEQUENTIAL harness, and the
fusion exists to cut per-decode-step dispatch count, whose benefit would show
under CONCURRENT decode. The expected trade-off did not reproduce; do not read
the table as proof fusion is worthless.

**The remaining per-model anonymous memory is ~660 MB and is the actual Q8_0
weights.** It is irreducible without changing quantization.

### Pin the submodule to a BRANCH and master stops describing production

All four memory fixes above shipped to production on 2026-08-21 from
`perf/quantized-resident-embedding`, and `backend/sensen`'s pointer named that
branch tip rather than a commit on master. Nothing was broken by it — a
submodule pin is a commit id and works the same either way — but the
consequence is that **sensen's master did not describe what runs**, and a branch
carrying live code is indistinguishable at a glance from an abandoned
experiment.

Merged to master as `7aa1d94e` on 2026-08-25 and the branch deleted on both
remotes. Two things about that merge are worth keeping:

- **It merged with zero conflicts and that proved nothing.** Master had moved
  six commits, two of them in the same files — `1069a49f`'s paged-int8 KV pool
  fix and `e2056a3c`'s device-greedy repetition window, both in attention, where
  `65adac57` and `dc51084b` also live. Git merged them because they touched
  different LINES. The gate was the parent engine's build plus **100/100 ctest**
  against the merged tree, not the absence of conflict markers.
- **`ninja build_tests` does not build `calculator_engine`.** Its dependency
  sweep matches `^test_` only (`backend/CMakeLists.txt:2176`), which is correct —
  it exists to build what ctest runs. But it means a green `build_tests && ctest`
  can sit next to a **deploy binary that predates the change**: measured here,
  the sensen objects relinked at 07:35 while `calculator_engine` still dated from
  the previous evening. Run plain `ninja -C backend/build` as well before
  deploying, and check the binary's mtime rather than trusting "no work to do".

  **CORRECTION, 2026-10-07: that is no longer true.** `build_tests` now also
  builds `calculator_engine`, `sgee_queue_node` and `causality_bench`
  (`backend/CMakeLists.txt`, the loop after the `dbg_derivation` dependency),
  because `EncoderQueueClusterTest` and the two `CausalityBench` gates run those
  binaries and a ctest reading a binary that nothing rebuilt passes while proving
  nothing. The paragraph above is kept because its mechanism is still the reason
  the loop exists; the check that REMAINS worth making before a deploy is the
  binary's mtime against the change, not whether `build_tests` was run.

A C++20 module symbol also carries its module in the mangled name —
`sensen::RotaryEmbedding@sensen.rotary_embedding::shared(...)` — so
`nm | grep 'Class::method'` reports MISSING for every module-owned entity in
this tree. Grep the bare method name, or the count is a lie in the direction
that looks like a failed link.

**The lesson, since this file has now paid for it twice:** a plausible mechanism
with the right order of magnitude is not a finding. Seven of them were wrong
here. Profile the allocator before changing anything sized in gigabytes.


## P&L matrix price bounds, and the grid that must NOT be shared

`StrategyRequest.matrix_price_min` / `matrix_price_max` let a user pin the
price axis of the P&L matrix — "show me 480 to 620" rather than the engine's
default ±25% around spot. Each side is independent, and zero means unset, so a
caller may pin one end and leave the other on the default.

**The matrix gets its OWN grid, and that is the entire design.** `price_grid`
is swept four times in `calculator_service.cpp`: the expiry curve (`:696`),
which is where `max_profit`, `max_loss` and `break_even` come from; the
breakeven interpolation (`:722`); the matrix (`:772`); and the lognormal
probability distribution (`:913`). Applying a user's window to that shared grid
would have reported the best outcome **inside the window** as the position's
maximum profit — correct arithmetic, answering a question nobody asked, with a
smaller number that looks entirely plausible. So `matrix_price_grid` is built
separately and only the matrix reads it.

**That invariant is the gate, not the feature.** Section 7 of
`test_calculator_service` (12 checks) asserts `max_profit`, `max_loss`,
`break_even` and the whole expiry curve are **identical** — equality, not a
tolerance — between a bounded and an unbounded request. Mutation-checked by
assigning the bounded grid back to `price_grid`: the bounds still apply, the
cell count is still right, the window is still exactly 480..620, and **only the
invariant fails**. Every surface check passes on the broken build, which is why
the invariant had to be written down.

When neither bound is set the matrix grid is assigned from `price_grid` rather
than recomputed, so an unbounded request is byte-for-byte what it was before
the field existed.

**Refused, never repaired.** An inverted pair, a negative bound and a non-finite
bound are all `INVALID_ARGUMENT`. Swapping an inverted pair has two plausible
repairs and picking either silently answers a different question; a NaN bound
left unchecked renders as a grid of blanks, which reads as "no data" rather
than as "you sent NaN". The refusal names both numbers, because the one-sided
inversion is the case that is hard to see: `min = 600` is an ordinary lower
bound and only inverts because the *unset* upper fell back to 510.

Three things on the client side:

- **The inputs are DRAFTS, committed on blur or Enter.** Per-keystroke commits
  would fire a priced round trip at `4`, `48` and `480` — three requests for
  one number, two of them about prices nobody asked about. The staleness token
  would discard the losers correctly, so this is not a correctness fix.
- **The draft is re-seeded by adjusting state during render**, against the last
  store value seen — not from an effect. React flags the effect version
  (`react-hooks/set-state-in-effect`) and it renders twice, once with the stale
  draft.
- **`setMatrixBounds` takes a PATCH, not a pair.** `{ min: null }` unpins the
  floor and leaves the ceiling where the user put it; `{}` changes nothing.
  `undefined` and `null` mean different things here — "leave it" against "clear
  it" — a distinction two positional arguments could not express. A
  non-positive or non-finite value collapses to unset rather than travelling,
  since zero is the wire's own sentinel and the engine would refuse the rest.

Gated by `matrix-bounds.test.ts` (10 checks) on the client and section 7 on the
engine.

## Option chain cache

`market_data.cppm` caches chains and quotes in a `TtlCache`. The chain TTL is
**900 s (15 min)** and the quote TTL **60 s**, both overridable by
`OPTION_CHAIN_TTL_SECONDS` / `OPTION_QUOTE_TTL_SECONDS`. On an upstream failure
a stale chain is served up to `OPTION_CHAIN_MAX_STALE_SECONDS` (default 3600),
after which the request is refused rather than answered with something older.

**The cache is PER REPLICA, and `numReplicas: 3`.** `TtlCache` is an in-process
`std::unordered_map`, exactly like `quota.cpp`'s `callers_` — so there are three
independent caches, up to three upstream fetches per TTL window instead of one,
and which `fetched_at` a caller sees depends on which replica they land on.
Measured on production 2026-08-12: two page loads 17 s apart returned the same
print (warm replica), a third 52 s later returned a NEW print while no TTL had
expired and no override was set (cold replica), and a fourth reused that second
print. The win is still real — roughly a 60x cut in Alpaca calls against the
old 15 s TTL — it is just 3x smaller than the naive reading.

**Every chain carries `fetched_at` (RFC3339, `ChainResponse` field 8), and the
UI's LIVE badge is derived from it, not from status.** Under a 15-minute TTL a
status-driven badge would pulse LIVE over quarter-hour-old quotes, which is
fabrication by labeling. `frontend/src/lib/chainFreshness.ts` owns the rule:
LIVE under 60 s, DELAYED with an as-of time otherwise. Two failure modes it
handles deliberately, because both render stale data as fresh:

- **Age is computed against the VIEWER's clock**, so a browser running behind
  the server yields a negative age that a naive `age < 60` reads as very fresh.
  Beyond a 5 s skew tolerance the age is treated as unknowable and the chip
  falls back to DELAYED, keeping the server's timestamp but dropping the claim.
- **Age computed once at render freezes at render**, so the component ticks a
  clock every 15 s; otherwise a chain fetched fresh would still say LIVE fifteen
  minutes later with nothing else on the page changing.

A missing `fetched_at` renders DELAYED, never LIVE — which is what the site did
between the frontend and backend deploys, and is the correct direction to fail.

## Advertising and the publisher-content policy

AdSense flagged this site on **2026-08-16** under *"Google-served ads on screens
without publisher-content"* — the policy covering screens with no content or low
value content. The diagnosis was a measurement, not a reading of the policy:

```
/calculator/long-call    → 753 words
/calculator/iron-condor  → 753 words   ← identical
```

All 26 `/calculator/<slug>` pages rendered the same `StrategyWorkspace` and
differed **only by the strategy name** in the `<h1>` and `<title>`. Neither they
nor the home page contained one sentence of prose — `grep '<p>'` across
`src/app/` returned nothing, and the ~750 "words" were ticker symbols, button
labels and panel headings. Auto Ads was additionally live site-wide, so Google
was placing units on `/privacy` and `/terms` as well.

**A calculator is not content.** That is the load-bearing sentence. A tool whose
screens carry only its own controls is a screen without publisher content no
matter how good the tool is, and no amount of engine work changes that. The fix
had to be writing.

What was done, and the constraints on changing any of it:

- `frontend/src/content/strategy-guides.ts` carries a distinct guide per slug —
  construction, closed-form max profit / max loss / breakeven, Greeks, when to
  use, failure modes, a worked example and FAQs. Every payoff identity is stated
  at expiry, **per share**, ×100 for one equity contract; the worked examples are
  arithmetic on the identity printed directly above them.
- **A template with a substituted name would reproduce the violation in longer
  form.** `strategy-guides.test.ts` asserts uniqueness on the prose fields
  (`lede`, `greeks`, `whenToUse`) individually — not on the whole record, because
  `netCost` and `outlook` are short enumerations that *should* collide.
- The home page had **no `<h1>` at all** and linked to none of the 26 pages: they
  were reachable only from `sitemap.xml`, because the in-app strategy picker
  changes client state rather than navigating. `SiteGuide` supplies both.
- `page.tsx` became a **server** component. This is a static export, so anything
  a crawler or a reviewer reads must be in the HTML the CDN serves rather than
  assembled after hydration.

### The two intents are two screens, and the ads follow the writing

The first fix put the article **below** the calculator on the same URL. Later the
same day the site was restructured onto tabs (`SiteNav`: Calculator | Guides),
which is the shape mortgagefvcalculator.com uses:

| route | carries | Google ads |
| --- | --- | --- |
| `/`, `/calculator/<slug>`, `/widget` | the tool | **none** |
| `/guides`, `/guides/<slug>` | the writing | yes |
| `/privacy`, `/terms` | policy documents | none |

**Moving the prose off the calculator screens while leaving the ads on them
would have recreated the violation**, so `/` and `/calculator/*` joined
`NO_AD_ROUTES`. What settled that direction was measuring the reference rather
than reasoning about it: at the time, **mortgagefvcalculator.com served zero
AdSense** — no `adsbygoogle` anywhere on it — which is precisely why its own
calculator screen can be 730 words of pure interface. Ad-free is what makes a
text-light tool screen legitimate.

**THAT SENTENCE IS NOW STALE ABOUT THE SIBLING AND STILL TRUE ABOUT THE RULE,
and the distinction is the point.** Measured 2026-09-15: mortgagefvcalculator.com
carries `AdSlot`, `BottomAnchorAd` and `AdSenseLoader`, and it serves Google
units — on `/guides/<state>`, `/scenarios/<slug>`, `/tools/rent-vs-buy/<state>`,
`/tools/npv-calculator/<state>`, `/mortgage-calculator/<state>/<city>`,
`/mortgage-glossary` and `/methodology`. So "the sibling is ad-free" is no
longer an available argument for anything.

What it did instead is the stronger version of the same rule, and it is worth
copying rather than re-deriving: `src/lib/ad-policy.ts` is an ALLOWLIST that
fails closed, its calculator routes are all deliberately absent — *a calculator
is not content* — and those screens keep earning through the site's OWN
affiliate markup, which the policy does not reach. Its `/rates/<scenario>`
family is excluded on a MEASUREMENT (49 URLs, 242 words, the count identical
between `/rates/7-percent-on-400k` and `/rates/5-percent-on-200k`) rather than
on taste. That is the same conclusion this file reached, arrived at
independently, so the conclusion survives its supporting fact expiring.

**Do not cite the sibling's ad posture again without re-measuring it.** This
claim was true when written, was never re-checked, and was still being quoted
as evidence a month after it stopped being true.

`/calculator/long-call` and `/calculator/iron-condor` are therefore **byte
identical again at 763 words**, which was the original violation and is now
correct: they are the tool and they carry no ads. `check-export.mjs` fails the
build if that stops being true.

The guides run **767 (protective-put) to 954 (long-call) words**, 26 of 26
distinct — *more* real content per ad-serving page than the 1251–1512 the
combined pages measured, because that figure was ~750 words of UI vocabulary
plus the article.

Each strategy has two URLs on purpose: "iron condor calculator" wants the tool
and "what is an iron condor" wants the article. Both are in `sitemap.xml` and
each links to the other — `guideHref` renders "How this strategy works →" in the
workspace header, and every guide links back with "Price a … on live market
data →". `check-export.mjs` asserts both directions, because a split that buries
one half is worse than no split.

### The denylist was the wrong shape, and the 404 proved it

**On 2026-08-17 the site was still serving the violation, a day after the fix
above was deployed and believed complete.** Measured, not inferred:

```
GET /this-page-does-not-exist  →  404
                                  adsbygoogle loader        ✓
                                  enable_page_level_ads     ✓
                                  multiplex <ins>           ✓
                                  content: 13 words
```

Every dead URL on the site — and a crawler probing for `/wp-admin`,
`/index.php`, a renamed slug or a stale backlink generates many — served
page-level Auto Ads and a manual unit on "404: This page could not be found".
That is the notice's first and third conditions at once: a screen without
content, used for alerts.

**The mechanism was a denylist, and a denylist can only protect routes somebody
enumerated.** The root layout loaded `adsbygoogle.js` on every page and an
inline guard decided at runtime whether it could fill:

```js
if (["/","/calculator","/widget","/privacy","/terms"].some(r =>
      location.pathname === r || location.pathname.indexOf(r+'/') === 0))
  { ...pauseAdRequests = 1 }
```

**A 404's `location.pathname` is whatever the visitor typed**, so it matches no
entry. The guard was not broken — it was correct, it was tested, and it ran. It
simply had nothing to match. The error page is the one route nobody writes down,
and it is the route a crawler of dead links hits most.

**The fix is structural, not another guard.** The AdSense loader and the
page-level push now ship from `frontend/src/app/guides/[strategy]/layout.tsx`
and nowhere else — Next's documented way to load a third-party script on a
subset of routes (`node_modules/next/dist/docs/01-app/02-guides/scripts.md`,
"Layout Scripts"). A page outside that subtree carries **no Google ad code at
all**: nothing to suppress, and no runtime behaviour that has to be right.

Four consequences worth holding on to:

- **The segment is `guides/[strategy]`, not `guides`.** One level up would also
  cover the `/guides` index, which is a directory of 26 links — navigation, the
  policy's third condition. That one level is load-bearing.
- **`ad-routes.ts` is now an ALLOWLIST** (`AD_ROUTE_PREFIX = '/guides/'`,
  `adsOnRoute`). It fails the other way: an unanticipated route gets no ads
  until somebody decides it should, which costs impressions and cannot cost a
  policy strike. `AdSlot` uses it as defence in depth, not as the mechanism.
- **Site verification is unaffected**, which is why removing the loader from the
  shared layout was safe. `<meta name="google-adsense-account">` stays in the
  root layout on all 59 pages; it asserts ownership, the loader requests ads,
  and they are separate tags.
- **`src/app/not-found.tsx` now exists.** There was none, so the export shipped
  Next's default one-sentence page. It renders real orientation — both tabs and
  five popular strategies, each linked to its guide and its calculator — and is
  `robots: { index: false }`. It carries no ads regardless, by construction.

**The tests passed throughout, and that is the lesson worth carrying past this
site.** `ad-routes.test.ts` asserted all five denylisted routes, all 26
calculator pages, and the near-miss cases. Every assertion was true. They were
written from the same list as the code, so they could only ask whether the
enumeration was *implemented* — never whether it was *complete*. The rewritten
file asks the complementary question first: what does an **unanticipated** route
get? Six 404 paths are asserted by name, mutation-checked against the old
predicate.

`check-export.mjs` changed the same way. It used to verify the guard was present
and named all five routes — which it was, and did, on the 404 as well. It now
sweeps **every `.html` in `out/`** rather than a hand-written page list, and
asserts that ad code (loader, page-level push, `data-ad-slot`) appears on the 26
articles and on nothing else, plus that it has not *vanished* from the articles.
A restored `pauseAdRequests` string fails the build by name, because its return
would mean the denylist came back.

Verified live after deploy: `/`, `/calculator/*`, `/guides`, `/widget`,
`/privacy` and three separate 404 paths all carry `loader=0 push=0`;
`/guides/<slug>` carries `loader=1 push=1`.

### The client-module trap that created `check-export.mjs`

**`NO_AD_ROUTES` must live in a plain module — `frontend/src/config/ad-routes.ts`
— and never in a `'use client'` one.** It sat in `AdSlot.tsx` for one build and
shipped this:

```js
if(undefined.some(function(r){ ... })){ ...pauseAdRequests=1 }
```

A server component importing a value out of a client module receives a
**client-reference proxy**, so `JSON.stringify` returned the literal `undefined`.
The guard then threw a TypeError while `<head>` was still parsing,
`pauseAdRequests` was never set, and Auto Ads would have served on every
protected route — three at the time, five now — **strictly worse than before,
because `/widget` had been correctly excluded.** Nothing in the source looked
wrong and no unit test could see it: a test importing the module directly always
gets the real array.

That is why `frontend/scripts/check-export.mjs` exists and why `npm run build`
runs it. It asserts the **emitted bytes**: the guard is present, well-formed,
free of `undefined` and names all five routes; **no tool or policy page carries
an ad unit**; every ad-serving page clears a word floor; no two guides render
identical text; the two intents are cross-linked in both directions; and every
JSON-LD block parses. Both directions are mutation-checked — duplicating a page
and re-introducing the `undefined` guard each fire it by name.

**That floor is 600, down from 1000, and the number moved because what it
measures changed — not to make a failing check pass.** The 1000 was set when an
ad-serving page was the calculator *with* the article below it, so roughly 750 of
those words were interface and it only ever demanded ~250 words of prose. The
guides are now the article alone, 767–954 words of which every one is publisher
content, against a flagged baseline of 753 words that contained almost none. The
floor sits below the thinnest real guide and far above any stub. Both figures are
recorded in the script's own comment, because a moved threshold with no stated
reason is indistinguishable from a moved goalpost.

**That two-suppression-point design is gone, and do not reintroduce it.** It
was `AdSlot` for manual units plus an inline `pauseAdRequests` script for Auto
Ads, both reading the same denylist — two runtime guards that both had to be
right, on every page, for a page to be safe. Now the ad code is only emitted
where ads belong, so there is one rule and no suppression at all. `/privacy` and
`/terms` remain ad-free for their own reason: they are policy documents rather
than publisher content, and they are the first pages a reviewer opens to check
whether the site discloses its advertising.

**Edge propagation is not a failed deploy.** Immediately after `wrangler deploy`
three of the 26 pages still measured 753 words while the other 23 measured
1251–1512. A cache-busting query returned the *new* content from the same URLs,
and a re-sweep a minute later showed all 26 updated. `wrangler.toml` already
records this behaviour for asset 404s; it applies to stale HTML too. Re-measure
before concluding an upload was missed.

`SponsoredBrokers` is unaffected throughout: it is this site's own affiliate
markup, not Google-served, so the policy does not reach it.

## Money is formatted in ONE place, and `type="number"` cannot group

Asked on 2026-09-23 to make every amount comma-separated on both sites, then to
do it across locales, then to fix the mortgagefv INPUT fields, which "will
likely lead to data entry errors".

**There was no money module on this site.** `money()` existed TWICE — copied
between `StrategyMetrics` and `ProbabilityCurve`, each hardcoding a `$` and the
browser's default locale with DIFFERENT decimal rules. Both grouped, which is
why nothing looked broken. What did not group:

| place | rendered | should be |
| --- | --- | --- |
| ticket debit/credit | `$7250.00` | `$7,250.00` |
| P&L matrix cell | `12775` | `12,775` |
| option chain strike | `5900.00` | `5,900.00` |
| term structure forward/basis | ungrouped | grouped |

The ticket figure is premium × contracts × 100, so it is the one most likely to
reach five figures and it was the one with no separator at all.

**`type="number"` CANNOT GROUP, and that is the whole reason the input work was
not a formatting tweak.** The HTML spec restricts a number input's value to a
"valid floating-point number", which has no separator in it, so every browser
refuses or strips one. `475,000` is not representable there. The element has to
change: `type="text"` with `inputMode="decimal"`, which keeps the numeric
keypad on a phone — the thing `type="number"` was really buying. On
mortgagefvcalculator that meant FOUR implementations of one input (`NumberField`
plus three copies of `Field`) collapsing onto a single `MoneyInput`, and 80
hardcoded `prefix="$"` disappearing, because a literal dollar sign ignored the
currency picker in its own header.

**Grouping matters more on input than on output.** `475000` and `4750000` are
one keystroke apart and look alike; `475,000` and `4,750,000` do not. The
separator is the error check.

**PARSING IS THE DANGEROUS HALF.** In de-DE `475.000` is four hundred
seventy-five thousand; parsed with en-US rules it is 475 — a silent factor of a
thousand, accepted without complaint. Separators are therefore DISCOVERED from
`Intl.formatToParts` rather than assumed. Three more traps, each measured:

- **fr-FR groups with U+202F** (narrow no-break space) and older ICU used
  U+00A0. Neither is on a keyboard, so both are treated as grouping.
- **ar-EG, hi-IN and fa-IR format with their own DIGITS** — `١٬٢٣٤٬٥٦٧`. A
  parser keeping only `[0-9]` deletes every digit and reports NaN for a valid
  amount. The locale's digit set is discovered by formatting a known number, so
  it stays right for numbering systems nobody here has considered.
- **An empty field is not zero.** NaN travels instead; fabricating a 0 prices a
  position nobody described.

**en-IN is the case that proves grouping is not "insert a comma every three
digits":** 1234567 is `12,34,567`, not `1,234,567`. No hand-rolled thousands
regex gets that right, and a test asserts it.

**The currency picker is FORMATTING ONLY and says so.** These amounts come from
a live US chain and are denominated in dollars; nothing converts them. The
tooltip states it, because a symbol swap with no FX is a display choice and
labelling a USD price with a euro sign is the same class of defect as the LIVE
badge derived from request status — fabrication by labelling.

**ITS OPTION LIST IS CLIENT-ONLY, for a CONTENT-POLICY reason rather than a
performance one.** Rendering all 38 currencies server-side put the same 38
lines into the static HTML of all 59 exported pages, and `check-export.mjs`
failed the build: pairwise 6-gram Jaccard across calculator pages rose to
**0.5172** against its 0.5 ceiling, and bear-call-spread/bull-put-spread to
**0.5535** against 0.54. Those pages sit near the ceiling by design — they are
the same tool with a different strategy name — so identical chrome is exactly
what they cannot afford. **The fix was to emit less duplicated text, not to
raise the ceiling**: a moved threshold with no reason behind it is
indistinguishable from a moved goalpost, and this file already records that
lesson once.

### Three layers of gate, because each is blind to the others

| gate | what it can see | what it CANNOT |
| --- | --- | --- |
| `money-format.test.ts` (44 / MFV 50) | the formatter and parser, across locales | a component that never calls them |
| `money-source-sweep.test.ts` (8 / MFV 8) | a component formatting money itself | whether the result reaches the screen |
| `money.spec.ts` (6) / `money-input.e2e.test.ts` (5) | the rendered DOM in a browser | — |

**The formatter was never the defect.** On mortgagefv `formatMoney` was correct
the whole time and ~350 call sites never called it, so a unit test passed
cleanly while the screen was full of `475000`. That is why the sweep exists,
and why it strips comments first: this file and `MoneyInput.tsx` both document
the shapes they replace by QUOTING them, and a sweep that reads comments
reports the documentation as the defect.

**TWO DEFECTS WERE FOUND ONLY BY THE BROWSER LAYER**, and both are the kind a
unit test cannot reach:

1. **The currency choice did not survive a reload.** `detectCurrency()` was
   ported with the module and never called — a toggle, not a preference. Every
   function involved was correct in isolation and nothing invoked them.
2. **The sweep regex was a digit too loose.** It was `\d{5,}`, and the string
   the ticket rendered was `$7250.00` — **four** digits. The gate would have
   passed the defect it was written to catch. It is `\d{4,}` now, with an
   explicit case asserting it fires on `$7250.00` and stays quiet on
   `$7,250.00`.

Mutation-checked in both repositories: reverting `MoneyInput` to
`type="number"` fails the sweep; deleting the `<MoneyInput>` element while
keeping its import fails it too (the first version of that check looked for the
identifier anywhere and passed); rendering the raw ungrouped value fails
exactly three of the five browser checks, which are exactly the three that
depend on grouping.

## Theme tokens and the workspace layout

Both were changed on 2026-08-16 and neither is derivable from reading the code
that consumes them.

**The green is mortgagefvcalculator's `#008154`, on both themes.** The accent
tokens already matched MFC exactly before this; the divergence a viewer actually
saw was elsewhere, and finding it took measuring which token paints what:

- **`--color-profit` paints 265 elements to `--color-accent`'s 23.** "The green
  is too light" is therefore a statement about the *profit* token — changing the
  accent alone would have altered almost nothing on screen. Both moved, plus
  `--color-call-tint` and `--color-atm-tint`, which had the old mint baked into
  their `rgba()` literals.
- **`#008154` is 3.83:1 on the dark ground — below AA's 4.5:1 for body copy.**
  Accepted knowingly, for chips and badges only, which is why `--color-profit`
  exists as a separate token from the text colours rather than being reused for
  prose.
- **A consequence, unresolved and flagged to the owner:** on the dark theme gains
  now read darker than losses, because `--color-loss` stayed bright. Rebalancing
  is a one-line change nobody has asked for yet.

**lightningcss drops a custom property that nothing USES, and the rule is use —
not value.** `--rgb-profit` and `--rgb-loss` were declared in `:root` and read by
nothing after the body wash moved to `--rgb-accent`; both vanished from the built
CSS, in both blocks. The tempting explanation — "the values were identical across
the two themes so it deduplicated" — is disproved by `--color-profit-dim`, which
is `#00764c` dark and `#00603e` light and was dropped just the same. The practical
consequence: **the body wash must interpolate `var(--rgb-accent)` and never a
literal**, or the gradient stops tracking the theme while every token still looks
right in the source.

**`--nav-h` is declared once (`2.25rem`) and consumed twice** — `SiteNav` sets its
own height from it, `StrategyWorkspace` is `calc(100vh - var(--nav-h))`.
Hardcoding either gives a workspace exactly one tab-bar too tall on a shell that
hides its own vertical overflow, so the bottom panel of every column is clipped
silently.

**A panel in a scrolling column needs `flexShrink: 0`.** Column 2 sets
`overflowY: auto` but its panels were the flex default `0 1 auto`, so the browser
compressed them to fit instead of letting the column scroll — measured at
1440×900 the ticket was squeezed to 308px against 327px of content and Position
was handed a 91px body. Nothing overflowed and nothing scrolled; the content was
simply cut. Every leg added made it worse, because the compression is
proportional.

**The 300×250 `AdSlot` in the chain column was never an ad.**
`NEXT_PUBLIC_ADSENSE_SLOT_RECTANGLE` is unset, so `AdSlot` fell to its
unconfigured branch — no `<ins>`, no slot id, a dashed placeholder — while
holding 250px in a column where the chain's own scrollable body had 204px and
showed 7 of 126 strikes. Removing it cost no revenue and roughly doubled the
chain. Measured after: chain body 204 → **462px**, probability distribution
180 → **274px**, Position 131 → **260px**.

## Features & Capabilities

1. **Futures & Options Strategy Modeler:**
   - Options Strategies: Bull Call Spread, Bear Put Spread, Straddle, Strangle, Iron Condor, Call Butterfly, Covered Call.
   - Futures Strategies: Futures Outright Long/Short, Futures Calendar Spread, Inter-Commodity / Crack Spread, Covered Futures Call (FOP), Cash & Carry / Basis Trade.

2. **Interactive Symbol Selector:**
   - Live ticker search across Equities (`SPY`, `QQQ`, `NVDA`, `AAPL`, `TSLA`), Futures (`ES`, `NQ`, `CL`, `GC`, `ZB`), and Crypto (`BTC`, `ETH`).
   - Automated asset class classification (`EQUITY`, `FUTURES`, `CRYPTO`).
   - Fast-select preset pills and custom spot price simulation.

3. **Full Complement Market Chains:**
   - **Options Chain:** Dynamic ITM/ATM/OTM strikes (15+ strikes), Bids, Asks, Deltas, Volumes, Open Interests, IVs, and Weekly/Monthly/Quarterly expiration date filters.
   - **Futures Term Structure Chain:** Contract codes (`ESU26`, `ESZ26`, `ESH27`), delivery months, days to expiry, forward prices, basis vs spot, cost of carry yield (% p.a.), volume, and open interest.

## Deployment Details

- **Frontend Deployment:** `cd frontend && npm run build && npx wrangler deploy` — a
  **Workers static-assets** deployment (`frontend/wrangler.toml`, `[assets] directory = "./out"`).

  **`wrangler pages deploy` does not deploy this site.** The Pages project
  `optionsandfuturescalculator` still exists and still accepts deployments, so the
  command succeeds and prints a URL — but the live domains are **Workers custom
  domains** bound to the `optionsandfuturescalculator` Worker, so a Pages deploy
  changes nothing a user can see. This cost five "completed" frontend deploys: each
  updated Pages while the apex kept serving a months-old bundle whose Supabase URL
  was still `http://localhost:8000` with a placeholder anon key, so sign-in — and
  therefore the JWT route to Pro — was dead in production the whole time.

  The tell, if it happens again: the apex returns `cf-cache-status: HIT` with **none**
  of the Pages response headers (`access-control-allow-origin`, `referrer-policy`,
  `x-content-type-options`) that `pages.dev` returns, and a cache purge does not change
  it. The apex/`www` DNS records are `AAAA 100::` (the discard prefix Cloudflare writes
  for a Workers custom domain), not a CNAME. Confirm with
  `GET /accounts/{acct}/workers/domains` — if the hostname is listed there, Pages is
  not serving it and never was.

  Do not "fix" this by attaching the domains to the Pages project: while the Workers
  custom domain owns the hostname, the Pages attachment sits at `status=pending`
  forever and does nothing.
- **Backend Deployment:** `scripts/railway_deploy.sh` — project `fearless-amazement`,
  service `options-calculator-backend`. It uploads with `curl` rather than
  `railway up`, because `railway up` enforces a ~30 s client deadline that
  Railway's own `/up` endpoint has been exceeding for any real payload; the
  script's header carries the three disproved hypotheses.

  **THE UPLOAD IS ONE IMPLEMENTATION, AND IT IS NOT IN THIS FILE.**
  `scripts/railway_deploy.sh` is a thin caller of
  `backend/sensen/tools/railway_upload.sh` (sensen, gated by
  `policy_railway_upload_selftest`), which every repository that deploys a
  service by upload shares -- mortgage-nest-egg's `mfv-assistant` is the second.
  Railway's GitHub builder does not fetch submodules, so any service whose image
  needs sensen has to ship this way. The tool owns the curl upload, the
  destination guard, the tracked-files-kept rule, the required-path check and the
  RAILPACK wait; this file keeps only what is the engine's: the parameters, the
  configure PREFLIGHT, and the cutover advice. Proven equivalent: `--dry-run`
  produces the identical archive (3635 members, same modes and contents) as the
  script it replaced. The destination-check paragraph just below describes the
  tool's behaviour, now in one place.

  **It checks the DESTINATION, and you should understand why before reaching
  for `railway up` instead.** The service comes from `~/.railway/config.json` —
  whatever `railway link` last pointed at — which is ambient state with no
  relationship to what is being deployed. This project has four services in one
  environment: the engine and three queue nodes. On 2026-08-12 the CLI was
  linked to **`sgee-queue-3`**, so a bare `railway up` from the repo root would
  have deployed the engine's `railway.json` (`backend/Dockerfile`,
  `numReplicas: 3`) onto a queue node — and Railway forbids volumes on a service
  with replicas, so it would not even have failed cleanly. The script now
  resolves the linked service id to its NAME and refuses anything but the
  engine's; `--service-name` overrides it deliberately. Both directions are
  exercised: it refuses `sgee-queue-3` and admits a matching name.

  **`railway logs --build` WITHOUT a deployment id shows the PREVIOUS
  deployment's log.** While a new build runs it prints the one you are
  replacing — `[3/3] Healthcheck succeeded!`, which reads exactly like success
  and cost 25 minutes of believing a deploy had landed. Pass the id the script
  prints. Then confirm the **cutover**, which no build log can tell you: a fresh
  boot sequence with one `model is LOADED` line per replica for the strategy assistant
  (the mortgage assistant that used to add a second line has left this engine; N replicas ⇒ N
  lines), timestamped after the upload. A green
  healthcheck is not evidence the new image is serving.

  **`railway logs --service` has the SAME defect, and it is worse.** With
  nothing running it replays the LAST session's output — it does not say so and
  does not return empty — so any readiness check that greps its text passes
  against a dead container's scrollback. On 2026-08-12 the queue deploy script
  gated on a log line and reported *"all three nodes rolled, each proven up
  before the next"* while every deployment was still BUILDING and the two before
  them had FAILED their healthcheck. Nothing was proven.

  **`scripts/railway_deploy.sh` was itself recommending the broken command**
  until 2026-08-25 — its closing instructions said
  `railway logs --service <svc> | grep -c 'model is LOADED'` for the cutover
  check, which is exactly the replay described above. It now names the
  deployment it just created. A script that prints the wrong verification step
  is worse than one that prints none, because the reader has no reason to doubt
  it. The same block also hardcoded "numReplicas 3 => 3 mortgage + 3 strategy"
  for four days after `numReplicas` dropped to 2, so the honest gate of 4 lines
  read as a shortfall against a stated 6; the count was then derived from
  `railway.json`. Since 2026-11-24 that file is gone and `scripts/railway_replicas.sh`
  reads the count from the service itself, exiting non-zero rather than guessing.

  **Gate on `railway deployment list --service <svc>`** — the first data row is
  the newest deployment and its status (BUILDING / DEPLOYING / SUCCESS / FAILED /
  CRASHED) is Railway's own answer about *this* rollout. Read logs only with an
  explicit `railway logs --deployment <id>`. And note the corollary: **a marker
  chosen because "no previous binary could emit it" has a shelf life of exactly
  one deploy**, because that binary becomes the deployed one. It cannot be a
  gate.

  A build stuck at `scheduling build on Metal builder` with no further output is
  a Railway-side scheduling stall, not a slow compile — it can sit there for
  over an hour. Re-running the deploy gets it scheduled.

  **The stall's sharper tell is a deployment stuck at `INITIALIZING` with NO
  BUILD AT ALL**, which `railway logs --build <id>` reports as *"Deployment does
  not have an associated build"*. That one sentence separates "the compile is
  slow" from "nothing was ever scheduled", and only the second is fixed by
  re-uploading. It hit two of three queue nodes in one session on 2026-08-13,
  so treat it as common rather than exotic: if a deployment has sat at
  INITIALIZING for more than ~10 minutes, ask for its build log before waiting
  any longer.

  **A `railway up` timeout is a statement about the CLIENT.** The deadline is on
  this end of the transfer, so Railway can accept the upload and create a
  deployment while the CLI reports failure — and `deploy/queue-node/deploy.sh`
  used to call that FATAL, which STOPPED A ROLLING DEPLOY HALFWAY and left the
  cluster on mixed binaries with nobody told. It now checks whether a new
  deployment id appeared before retrying or giving up. Same lesson as the
  `imageDigest` discriminator: ask Railway about Railway.
- **Database Schema:** Applied `backend/migrations/01_init.sql` to Railway Postgres via `psql`.

### DNS (Cloudflare zone `optionsandfuturescalculator.com`)

Recorded here because none of it is otherwise represented in the repository.

| Record | Target | Proxied |
| --- | --- | --- |
| `optionsandfuturescalculator.com` AAAA | `100::` (Workers custom domain) | yes |
| `www` AAAA | `100::` (Workers custom domain) | yes |
| `api` CNAME | `3nw3v5qd.up.railway.app` | **no** |
| `_railway-verify.api` TXT | `railway-verify=8f82c9d1...` | n/a |

Three constraints on the `api` records, each of which broke the endpoint once:

1. The CNAME must target the **per-domain** endpoint Railway mints when the
   custom domain is attached (`3nw3v5qd.up.railway.app`), *not* the service
   domain `options-calculator-backend-production.up.railway.app`. Railway's
   router rejects the hostname otherwise and answers with
   `x-railway-fallback: true` and a 404.
2. It must stay **un-proxied**. Behind Cloudflare's proxy Railway resolves the
   record to anycast addresses, sees no CNAME, and can neither verify ownership
   nor complete the ACME challenge.
3. The `_railway-verify.api` TXT record must persist. It is what moves the
   certificate out of `VALIDATING_OWNERSHIP`, and removing it breaks renewal.

Attaching a custom domain needs an account-scoped Railway credential. If
`railway domain <name>` returns `Unauthorized` while read commands succeed,
`~/.railway/config.json` holds only a read-scoped `accessToken`; run
`railway login` or use the dashboard.

## `import std;` and the one std.pcm

Every module interface unit in this tree — this project's `src/modules/*.cppm`,
sensen's 263, and SGEE's — says `import std;`. This is what
`docs/PRD_OPTIONS_AND_FUTURES_CALCULATOR.md` §2 has always specified and what
C++23 standard modules means here. `SENSEN_NO_IMPORT_STD` and
`SGEE_NO_IMPORT_STD` were both FORCEd ON until 2026-08-12; they are now OFF, and
turning either back on is a decision, not a tidy-up.

**There is exactly ONE `std.pcm`, and that is the whole design.** sensen's
`std_module_precompile` builds it from `${CMAKE_CXX_FLAGS}` — which at that point
is `CANONICAL_FLAGS`, set before every `add_subdirectory` and therefore the
**union** of what every subproject compiles with. SGEE imports that same file via
`SGEE_EXTERNAL_STD_PCM` instead of building its own. A BMI mismatch needs two std
modules built from two flag sets; there is one, so it cannot arise. The old
justification for the shim — avoiding that mismatch — was answering the right
question with the wrong answer: build one from the union rather than none at all.

Clang enforces this strictly and the diagnostic is clear when you hit it —
`stack protector mode differs`, `compiled with the target feature '+avx2' but the
current translation unit is not`. Those name the flag. The failures below do not.

**Placement of `-fmodule-file=std=` in `backend/CMakeLists.txt` is load-bearing.**
`add_compile_options` applies only to targets created *after* it, so the block
sits between `add_subdirectory(sensen)` (which declares `std_module_precompile`)
and `add_library(sensen_slim)` (the first target here to compile a sensen
module), and still below `FetchContent_MakeAvailable(grpc)` so it never reaches
gRPC's ~3000 translation units. It was once ~500 lines lower and `sensen_slim`
missed it: seven TUs died on `fatal error: module 'std' not found` while
everything else built clean.

The flag says where the BMI is; it does not tell ninja to build it first.
`std_module_precompile` is `ALL`, which puts it in the default build but
establishes **no edge**, so under `-j` a module compile can be scheduled before
the BMI is written. Every target in the directory, and SGEE through its
`sgee_std_module` stub, depends on it explicitly.

**Four things a module does not give you, each of which cost a build cycle:**

1. **A module exports no MACROS.** `<cerrno>` (`errno`, `EINTR`) and `<cstdio>`
   (`stderr`, `stdout`, `stdin`) must stay textual. `import std;` supplies
   `std::fprintf` but not the stream you hand it.
2. **`import std;` declares `std::int32_t`, never `::int32_t`.** Unqualified C
   type names fail with `missing '#include <bits/stdint-intn.h>'`, which names a
   glibc internal header that is not the answer.
3. **`<new>` is an ODR ANCHOR and must be UNCONDITIONAL.** A `<new>` reached
   *transitively* — TBB headers are the live case — lands in the **global**
   module and is never merged with the std-module copy. Every allocation in a
   consumer then fails with `call to 'operator new' is ambiguous`, reported
   inside libc++, naming neither TBB nor the module that leaked it. Including
   `<new>` textually anchors the canonical declaration so the two merge.
   `sensen/src/tokenizer.cppm` carried a comment saying this above the include
   that proved it, and moving that include inside the guard removed the anchor
   from the one configuration that needs it.
   **Importing a module that anchors it does NOT inherit the anchor** — the line
   is repeated per translation unit (`options.cppm`, `pricing_engine.cppm`,
   `testing_framework.cppm`) rather than fixed once.
4. **A standard header in a global module fragment leaks into the BMI.** That is
   why sensen's guard exists and why 148 of its files had to be corrected: an
   include left *outside* `#if defined(SENSEN_NO_IMPORT_STD)` is textual on both
   paths, which is how (3) happens in the first place.

A header-std BMI and an `import std;` consumer **do interoperate** — `std::string`
from a textual header and from the std module are the same entity — so conversion
was incremental and a mixed tree is not broken. That is also why SGEE's
`replicated_queue_formal_verification_tests`, which sets `SENSEN_NO_IMPORT_STD`
on itself deliberately, still builds and passes.

Known residue, re-measured 2026-09-18 and MILDER than this line used to claim:
the vendored cpp23-logger still DECLARES a rule precompiling its own `std.pcm`
and `std.compat.pcm` from a smaller flag set (`-std=c++23 -stdlib=libc++ -fPIC
-O3`). **Nothing consumes them** — every compile binds `-fmodule-file=std=` to
the shared BMI, which takes precedence over `-fprebuilt-module-path`. This line
said "wasted build time"; it is not even that. The rule feeds only the phony
`build_logger_std_modules`, nothing depends on that target, and the BMI is
**never produced** — `find backend/build -name 'std*.pcm'` returns exactly one
file, `backend/build/std_modules/std.pcm`. A rule in the graph that nothing
pulls costs nothing.

**The logger can now be told to reuse the superproject's BMI, and this tree does
not tell it.** cpp23-logger `c60d3c9` added an `elseif(EXTERNAL_STD_PCM OR
BIGBROTHER_STD_PCM)` branch that re-exports an externally supplied `std.pcm`
under the `LOGGER_STD_*` names and declares no second `--precompile` rule —
exactly what `SGEE_EXTERNAL_STD_PCM` already does for SGEE. `backend/CMakeLists.txt`
sets no `EXTERNAL_STD_PCM`, so the logger still takes the old branch;
`LOGGER_STD_PCM_FLAGS` in `CMakeCache.txt` is the small flag set, which is how
to tell which branch ran. Wiring it is a one-line `set(... CACHE FILEPATH ...
FORCE)` before `add_subdirectory(sensen)` and it buys nothing measurable today,
because the rule already never runs — recorded so the next reader does not
rediscover the branch and assume it is in use.

The 2026-07-30 investigation abandoned this because sensen's working tree had no
`std_module_precompile` target. It has one now, and libc++ is the standard
library here, so all three terms of its gate hold. See
`docs/session_logs/2026-07-30_libcxx_std_module_investigation.md`.

## sensen builds without CUDA, and the slim list is hand-maintained

As of 2026-08-25 sensen configures, compiles, links and tests on a host with no
NVIDIA GPU and no CUDA toolkit — `ninja -k 0` exits 0 with 368/368 targets on
`oluwasanmi-fedora-server`. It did not before: four separate stages failed
(CMake generate, dependency scan, compile, link), each from CUDA-only code
reachable from code that is not, and the fifteen CUDA-only tests and examples
are now guarded so ctest reports **Skipped (77)** rather than the target being
absent.

**This project never saw any of it, and that is the trap.** `backend/` builds
`sensen_slim`, whose module list is written out by hand in
`backend/CMakeLists.txt`. **IT NO LONGER EXCLUDES EVERY qwen38 MODULE, and this
sentence said it did until 2026-10-02** — a 90-commit upstream merge pulled the
qwen38 serving modules into the closure transitively, so `qwen38.cppm`,
`qwen38_gdn_state.cppm`, `qwen38_kv_attn.cppm`, `qwen38_mtp.cppm`,
`qwen38_serving_model.cppm` and `qwen38_prefix_cache.cppm` are all listed and
compiled. `backend/CMakeLists.txt` recorded the correction beside the entries while
this file kept the old claim, which is the same two-copies-disagreeing defect this
document records against the four label-space tables. A defect can therefore make sensen unbuildable
standalone while this repository stays green for weeks.

**The hand-maintained list cuts the other way too.** `kv_cache.cppm` began
importing `sensen.kv_lowbit` with the sub-8-bit KV work, and `sensen_slim` failed
with `module 'sensen.kv_lowbit' not found` the moment the submodule pointer moved
— its two dependencies were already listed, only the new module was missing.
Every new module that a listed module imports has to be added alongside it;
nothing derives this.

**It has now happened THREE times, so stop waiting for the compiler to say it.**
The 2026-09-14 bump from `d12cb0e2` to `3bd65c84` (925 commits) died on
`module 'sensen.lowbit_flash_attention' not found`, imported by
`training_cross_attention.cppm`, `quantized_kv_cache.cppm` and
`diffusion_attention_cpu.cppm`. `scripts/sensen_module_closure.py --check` names
the missing entry in one command — run it immediately after moving the pointer.

**That checker is NOT exact, and its two standing complaints are both false.**
It reports `logger.cppm` MISSING when only `src/utils/logger.cppm` exists and is
listed (twice), and `numa_bind.cpp` EXTRA when that file is deliberately extra
with the reason written beside it. It matches on BASENAME. Use it to find the
module the compiler is about to complain about; do not treat a clean `--check`
as the gate, and do not "fix" either of those two.

**Gated after the bump, and all of it passed:** `calculator_engine` links,
`ninja build_tests` 263/263, **ctest 103/103**, and the full
`smoke_client … finance` identity suite against a local engine.

**The 2026-09-22 bump `12fe563d` -> `9c760d4f` (37 commits) touched NOTHING the
engine links, and measuring that is what made the bump cheap.** Every changed
source is speech/TTS/OCR/vision/CUDA or `agent/` — `speech_dispatch.cppm` alone
is +8,049 lines — and the intersection of the 57 changed `src/` files with the
`sensen_slim` module list is EMPTY. `financial.cppm`, `bigdecimal.cppm`,
`options.cppm` and `portfolio.cppm` are byte-identical across the range, so the
finance surface both websites call could not have moved. The closure check
reported only its documented false positives, which is the signal the list
did not go stale. **THERE ARE THREE OF THEM, NOT TWO, as of 2026-10-02** --
`logger.cppm` MISSING (matched on basename; `src/utils/logger.cppm` is listed),
`numa_bind.cpp` EXTRA, and `gguf_exporter.cppm` EXTRA, whose reason is written
beside it in `backend/CMakeLists.txt` (it is imported by `model_converter.cppm` and
`encoder_dispatch.cppm`, and the entry is load-bearing before its importer lands).
Counting them matters: the fourth complaint was a REAL omission, and a reader who
knew the count as "two" would have had one unexplained entry to dismiss it as.

**THE SET IS FOUR AS OF 2026-10-04, AND ITS COMPOSITION MOVED RATHER THAN JUST
ITS SIZE** -- which is why the count alone is not the thing to memorise. Measured
on the bump to `25747a5c`:

```
MISSING from sensen_slim : ['logger.cppm', 'text_encoder_cuda.cpp', 'text_encoder_triton.cpp']
EXTRA in sensen_slim     : ['numa_bind.cpp']
```

So `gguf_exporter.cppm` is no longer EXTRA -- its importer landed, exactly as the
paragraph above predicted -- and **two NEW complaints appeared that are NOT from
this bump**: both files exist at the previous pin `b06e25f8` and arrived in
`444a5275`, which predates it. They are the CUDA and Triton backends of
`text_encoder.cppm`, so a CPU-only `sensen_slim` omits them correctly and the
engine links and serves the encoder without them.

**That was established by asking WHEN each file appeared, not by reading the
list.** `git cat-file -e <old-pin>:<path>` answers "was this already here?" in one
command, and it is the difference between a bump that has to be investigated and
one that inherited a standing complaint. A new entry in this checker's output is a
HYPOTHESIS that the bump broke something -- the same rule this file states for a
moved score.

**Both repositories vendor sensen and only ONE of them deploys it.**
`mortgage-nest-egg` pins `backend/sensen` as a SOURCE REFERENCE — its own
`backend/README.md` says "Nothing in this repository's build compiles them", and
`mfv-web` builds with `vite` and never enters `backend/`. So bumping its pointer
changes no deployment; it was moved from `762c4301` to the same `9c760d4f` only
so the two trees do not describe different libraries. The engine that serves
BOTH products is built from THIS repository.

**Gated after this bump:** `scripts/sensen_module_closure.py --check` clean of
new entries, `ninja` 178 steps with `calculator_engine` relinked, `ninja
build_tests` 164 steps, **ctest 117/117**, and `smoke_client` on both suites --
`finance` at rc=0 and the full options suite at rc=0 with `PRO_GATE_MODE=off` so
the multi-leg path was actually exercised rather than refused.

**The 2026-09-25 bump `20c20a44` -> `fb01a47a` (107 commits) is the same shape, and
the same measurement is what made it cheap.** Only **6 files under `src/`** changed
(`CMakeLists.txt`, `autograd_cuda.cppm`, `llm_interfaces.cppm`, `llm_pipeline.cppm`,
`qwen38.cppm`, `tokenizer.cppm`); the other 120 are `tests/`, `agent/`, `docs/` and
`server/`. **`financial.cppm`, `bigdecimal.cppm`, `options.cppm` and `portfolio.cppm`
are byte-identical across the range**, so the finance surface both websites call
could not have moved -- assert that rather than re-deriving it from the diff size.

Gated: closure check clean of NEW entries (its THREE documented false positives,
`logger.cppm` MISSING by basename and `numa_bind.cpp` EXTRA, are unchanged -- do
not "fix" them), `ninja` rc=0 with `calculator_engine` relinked, `ninja build_tests`
rc=0, **ctest 117/117**, `smoke_client ... finance` rc=0 and the full options suite
rc=0.

**`PRO_GATE_MODE=off` must be passed through the LOADER, not the shell.** Setting it
as an ordinary environment variable and starting the engine under
`scripts/run_with_env.py` does nothing: the loader applies `config/.env` AFTER the
inherited environment, and that file sets `PRO_GATE_MODE=enforce`, so the calendar
spread came back `7 Multi-leg strategies are a Pro feature` -- a healthy engine
refusing correctly, and the multi-leg compute path left untested. Starting the
engine WITHOUT the loader is the opposite trap: the gate is off but `ALPACA_API_KEY`
is gone, so `GetMarketQuote` fails and the suite stops before it reaches the
arithmetic. The form that exercises the path is
`scripts/run_with_env.py --set PRO_GATE_MODE=off -- ./backend/build/calculator_engine`,
which the loader's own docstring gives as its example.

**A Pro-gated smoke run exits 1 on a HEALTHY engine, and that is not a
regression.** `config/.env` carries no `SMOKE_PRO_LICENCE` / `SMOKE_PRO_BEARER`,
so `smoke_client` is anonymous and the calendar spread comes back
`7 Multi-leg strategies are a Pro feature` — the gate doing its job. Read the
status code before reading the exit code. The consequence is that the default
suite leaves the MULTI-LEG COMPUTE PATH untested, which is precisely the path a
sensen change could move; re-run with `PRO_GATE_MODE=off` to separate "the gate
refused" from "the arithmetic is wrong".

**A long-lived local engine keeps serving a binary that no longer exists.** The
engine on `:50051` had been up since 2026-09-18 and `/proc/<pid>/exe` read
`... /calculator_engine (deleted)` after the rebuild — `ps` looks perfectly
healthy, same path and same argv. Smoke-testing it would have measured the
pre-bump engine. This is the `ninja && ctest` stale-binary trap at RUNTIME:
check `/proc/<pid>/exe` for `(deleted)`, and restart before trusting a number.

**A CUDA-only test must SKIP, not vanish and not crash.** Guarding the source
with `#ifdef SENSEN_HAS_CUDA` and giving it `int main() { return 77; }` keeps the
target present and reports Skipped, which is the convention
`tests/CMakeLists.txt` already documents for "missing model / no CUDA device". A
test that disappears from the list is indistinguishable from one that was never
written. Four tests from the same upstream work still ABORT or SEGFAULT rather
than skipping (`test_lowbit_flash_{cutile,cublas,graph}`,
`test_linear_attention_distributed`) — they build, so that is a runtime guard
still to be added.

**A plain `cmake -B build -S .` now does the right thing on a CPU-only host.**
Until sensen `ea8222fb` (2026-08-26) the auto-detector was dead code: the file
opened with `option(ENABLE_CUDA ... ON)`, which writes a cache entry, so the
detector 470 lines later asking `if(NOT DEFINED ENABLE_CUDA)` was always
answered "defined" and took the `else()` branch. `ENABLE_CUDA` was hardcoded ON
everywhere, and a toolkit-less host died with `No CMAKE_CUDA_COMPILER could be
found` — the exact failure the dead code existed to prevent. The probe also now
asks for a **compiler** rather than a GPU: `project(... LANGUAGES CUDA)` needs
nvcc, not a device, so `nvidia-smi -L` was the wrong question. Verified here:

```
-- ENABLE_CUDA default: OFF (no CUDA compiler found)
--   ENABLE_CUDA:     OFF
```

The five tests that ABORTED rather than skipping on a CPU host
(`test_lowbit_flash_{gpu,cutile,cublas,graph}`, `test_qwen3_14b_flash_attn_smoke`)
are guarded at the source and carry `SKIP_RETURN_CODE 77` in the same commit.
Their old comment claimed a CPU-only build "falls back to CPU and the comparison
is trivially exact"; it does not — each names its backend explicitly and
`LowBitFlashAttention` throws on a GPU request without CUDA.

## The toolchain is clang 23, and what moving to it found

`ARG LLVM_VERSION=23` in `backend/Dockerfile` and `backend/Dockerfile.queue-node`
as of 2026-08-29, up from 22. `config/cpp_details.txt` rules 50/60 say
`clang++-23` now.

**Gated on the container, not on the local build**, because the container build
is what deploys. `podman build --build-arg LLVM_VERSION=23` succeeds, uses
llvm-23 in 378 places and llvm-22 in **zero**, and the resulting image passes the
whole `smoke_client … finance` suite in-image — every independent identity, with
`pmt(300k, 6%, 30y) = -1798.651575` matching the closed form exactly. Locally:
**ctest 103/103 on clang 23**, identical to clang 22, with **zero** compile
errors in this tree, sensen, SGEE, gRPC or protobuf.

**The reason to move is clang-tidy, and it is a big one.**
`backend/CMakeLists.txt` forces `SKIP_CLANG_TIDY ON` "due to c++23 module
scanning bugs". Measured A/B on one module, each compiler with its OWN
`std.pcm` (a mismatched BMI makes this comparison meaningless — the first
attempt scored clang-tidy 22 against clang 23's `std.pcm` and got four bogus
"module file uses a newer format" errors):

| | diagnostics on the same file |
| --- | --- |
| clang-tidy 22 | **11,176** — it walks into libc++'s own `std.cppm` internals |
| clang-tidy 23 | **5** (4 more correctly suppressed as non-user code) |

It also analyses a real 2,400-line module of ours (`mortgage_verification.cppm`)
producing 23 actionable diagnostics, no crash, no flood. **That does not
re-enable `CXX_CLANG_TIDY` on its own**: measured, **0 of our `.cppm` files
appear in `compile_commands.json`** in either build, because CMake does not emit
database entries for `FILE_SET CXX_MODULES` sources. That is a generator
limitation, not a clang-tidy one, and clang 23 does not change it — a wrapper
passing flags directly is what works today.

**llama.cpp did NOT build against libc++ 23, and is now PATCHED rather than
bumped.** 221 errors at pin `b6963` reduced to **thirteen sites in seven files**,
all missing transitive includes (`getenv`, `atoi`, `strtol`, `std::max`) that
libc++ 23 stopped providing implicitly. Ordinary missing-include bugs that
libstdc++ and older libc++ were hiding; nothing llama.cpp-specific.

`backend/patches/llamacpp-b6963-libcxx23-includes.patch` adds seven `#include`
lines and is applied by `FetchContent_Declare`'s `PATCH_COMMAND`. **A patch, not
a `GIT_TAG` bump, and that is the whole point:** the pin is what makes the parity
probes meaningful — llama.cpp is here to be an INDEPENDENT implementation, so
moving it is changing the reference. Seven `#include` lines change no behaviour
and no number, which a version bump cannot promise. Proven against a pristine
clone of the pin, and proven idempotent: `git apply` succeeds on a clean tree,
and the `--reverse --check` fallback succeeds when it is already applied, so a
re-configure over a populated source is not an error.

**It also now compiles at C++23** (`LLAMACPP_CXX_STANDARD`, default 23, up from
17). The cost the old C++17 pin existed to avoid is real and was counted rather
than dismissed: C++23 turns CMake's Ninja module scan on for these sources, and
`build.ninja`'s llama/ggml scan steps go **1 → 486**, the tree's total **3,639 →
4,124 (+13%)**, for ~200 translation units containing no `import` and no
`export module`. Accepted knowingly — it buys one standard across everything
this repo compiles, the cost lands on configure/scan rather than the deploy
image, and `-DLLAMACPP_CXX_STANDARD=17` reverts it in one flag.

**What was NOT done, deliberately: llama.cpp's sources are not restyled to this
repo's house rules** — trailing return types, `[[nodiscard]]`, `std::expected`,
`import std`, no raw pointers. Those govern code we own. Restyling ~200k lines of
upstream would erode the independence that justifies vendoring it at all, and
would have to be redone on every bump. Compiling it at our standard is the part
of "C++23 compliance" that is both meaningful and free of that cost.

Four arms gated, all **103/103**: clang 23 with llama.cpp off, on at C++17, and
on at C++23; plus clang 22 with the patch and C++23, from while the local
toolchain was still 22. The whole block sits inside
`if(ENABLE_LLAMACPP_BACKEND)` — OFF in both images — so none of it reaches the
deployed binary. Method and rationale: `docs/technical/LLAMACPP_LIBCXX23.md`.

**The LOCAL toolchain is clang 23 too, as of 2026-08-29** — `/usr/local` was
overlaid with the LLVM 23.1.0 release, so `clang++`, `clang-tidy`, `clangd`,
`lld` and libc++ (including `share/libc++/v1/std.cppm`) are all 23 and local
builds no longer differ from the image. It is an OVERLAY, not a wipe: the
tarball writes only its own files, so cmake, ninja, ctest, TBB and Z3 in
`/usr/local` are untouched. The clang 22 tree it replaced is at
`~/usr-local-llvm22-backup.tar.zst` (5.1 GB, `tar -C /usr/local --zstd -xf` to
roll back) — a from-source LLVM is hours to rebuild, so the rollback had to be a
file rather than a procedure.

**An OVERLAY install of a compiler is not a clean one, and the difference reads
as a broken release.** The first rebuild after the move produced **700+ errors,
every one INSIDE libc++ itself** — `"If libc++ starts defining <ctype.h>, the
__has_include check should move to libc++'s <ctype.h>"`. libc++ 22 shipped four
C-compatibility headers (`ctype.h`, `inttypes.h`, `float.h`, `fenv.h`) that
libc++ 23 REMOVED; an overlay adds and overwrites but never deletes, so those
four sat shadowing the C library's and libc++ 23's own `<cctype>` tripped its
guard. Counted: **1,701 files locally against 1,688 upstream** — thirteen
strays, four fatal. Fixed by replacing `include/c++/v1` wholesale rather than
merging into it; `share/libc++` and `lib/x86_64-unknown-linux-gnu` were diffed
the same way and were clean. **Diff the file lists after any overlay.**

**`rm -rf backend/build` is not free.** It also removes `_deps/grpc-src`, which
the other build directories reference via `FETCHCONTENT_SOURCE_DIR_*` — one
build tree is load-bearing for the others, and deleting it forces a full gRPC
re-clone and rebuild.

**Pass the REAL compiler path, never the ccache shim.** `which clang++` resolves
to `/usr/lib64/ccache/clang++`, and CMake recording that as
`CMAKE_CXX_COMPILER` sends sensen's
`dirname(dirname(compiler))/share/libc++/v1/std.cppm` walk to
`/usr/lib64/share/...`, which does not exist — the same failure the Dockerfile
comment describes for `/usr/bin/clang++`. Configure with
`-DCMAKE_CXX_COMPILER=/usr/local/bin/clang++` and
`-DCMAKE_CXX_COMPILER_LAUNCHER=ccache`, which keeps the cache without breaking
the walk.

### Two latent bugs the second toolchain exposed, both ours

**Neither is a clang 23 defect.** A second compiler is a differential test, and
these are what it found.

**1. libc++ was located by guessing absolute paths.** SGEE and sensen each
walked a fixed list of directories and fell through to a hardcoded
`/usr/local/lib/x86_64-unknown-linux-gnu` — a DIFFERENT compiler's runtime. A
relocatable LLVM release installs its runtimes at `<root>/lib/<target-triple>/`,
which no entry matched. Objects compiled against libc++ 23 headers then linked
against libc++ 22 and failed with

```
undefined reference to `vtable for std::__bad_variant_access_with_msg'
```

which names an internal new in that release and **reads as a corrupt standard
library rather than as two of them**. Configure printed a path and no warning,
and the ENGINE linked fine — only SGEE pins a path, so it surfaced only in
SGEE's own tests. Both now ask `-print-file-name=libc++.so`, so the libraries
cannot disagree with the headers that compiled the objects. This is what rule
114 already required.

**2. The neo4j driver's "auto-registration" was link-order luck.** A
namespace-scope object registers the driver in its constructor, and no consumer
names a symbol in that translation unit — **`import` makes declarations visible
and creates no link-time reference**. In a static archive the linker therefore
has no reason to extract the member, and an initializer in an unextracted member
never runs. It worked only while some OTHER symbol there happened to be needed.
Measured on identical source: `graph_tests` linked with clang 22 carries **15**
`Neo4jConnection` symbols and passes; with clang 23 it carries **ZERO** and
`has("neo4j")` is false. **Both compilers emit the initializer** — `.init_array`
is present in both object files — so this is archive-member selection, not
codegen. Fixed with an exported `register_neo4j()`, mirroring
`db_sql_ext`'s existing `register_postgresql`. `[[gnu::used]]` would NOT have
fixed it: it stops the compiler discarding the object, and the object was never
the problem.

**sensen's pointer is deliberately NOT bumped.** The same libc++ fix is upstream
(`a76d589b`), but sensen master has moved **40 commits** of unrelated GPU/RL work
since this tree's pin, and dragging those in alongside a toolchain change makes
any failure unattributable. It is also not load-bearing here — the clang 23
engine linked at `rc=0` before that fix.

### clang 23.1.2, and the compiler bug that was NOT an SGEE defect

**The LOCAL toolchain is clang 23.1.2 as of 2026-09-27**, up from 23.1.0, and the
23.1.0 tree is at `~/usr-local-llvm23.1.0-backup.tar.zst` (5.7 GB compressed,
24,124,528,640 bytes uncompressed, zstd-validated before the overlay). Installed
the way this file already requires: `include/c++/v1` and
`include/x86_64-unknown-linux-gnu/c++/v1` and `lib/clang` REPLACED wholesale,
everything else overlaid, then **every staged file compared byte-for-byte** —
final state 0 mismatches.

**THE INSTALL REPORTED SUCCESS WHILE ONE FILE STAYED STALE, and the file-list
diff is the only thing that caught it.** `cp` failed on `clangd` with
`Text file busy` — a running LSP held it — and the script printed "done" anyway,
leaving `clangd` at **23.1.0** beside a 23.1.2 everything-else. Two details make
it worth recording: the process's `comm` is **`clangd.main`**, so `pkill -x
clangd` matches nothing (the same 15-char/`comm` trap this file records for
`calculator_engine`), and its PARENT was `claude` — the agent's own LSP tool was
holding the binary it was replacing. **Diff the file lists after any overlay; the
exit code is not the gate.**

Two residue findings from the same sweep:

- **`clang++-23` DID NOT EXIST**, while `config/cpp_details.txt` rule 50 names
  `clang++-23` as *the* toolchain — a documented toolchain binary nobody could
  invoke. Created. `clang-tidy-22` and `run-clang-tidy-22` were symlinks
  resolving to 23.1.2, i.e. names lying about a version; removed.
- A stray flat `include/c++/v1/__config_site` from an older install differed from
  the per-triple one. It was **shadowed** (clang searches the triple path first)
  so it was never read, but it is the same class as the four headers libc++ 23
  removed. Gone with the wholesale replacement.

  **CORRECTION, 2026-09-28: "never read" was true of THIS repository and false
  of the toolchain, and removing it broke a different project.** Clang searches
  the triple path first only when clang is doing the searching. A build that
  passes **`-nostdinc++`** and then hand-adds one libc++ directory suppresses
  that search entirely, and the two directories are not interchangeable: the
  triple one holds `__config_site`, the flat one holds the `__config` that
  includes it. ThinButQuickWebFramework adds only the flat path, so it had been
  reading the stray file for months; deleting it killed all 828 of its targets
  with `'__config_site' file not found`, which reads as a broken libc++ release
  rather than as a half-specified include path. Fixed there by deriving the
  per-target directory from `clang++ -print-target-triple`. **The lesson is
  narrower than "diff the file lists": a file being shadowed is a statement
  about one consumer's search order, not a property of the file.**

**THE 12 SGEE FAILURES WERE A CLANG BUG, NOT SGEE CODE — 10 of 12 cleared on the
patch bump alone.** This file's SGEE re-bump had been blocked on 12/142 failing
in the EMBEDDED build while SGEE was clean standalone, and an agent reading the
code found nothing. Measured, one engine, `CCACHE_DISABLE=1`, all 339 BMIs
deleted:

| | 23.1.0 | 23.1.2 |
| --- | --- | --- |
| `ReplicatedBrokerTests`, `TaskQueueGrpcTests`, `GrpcClusterTests` | SEGFAULT every run | **pass, 8 runs of 8** |
| `QueueNode{Smoke,Auth,Tls,Durability,BlockingIo}Test` | fail | **pass** (consequential) |
| full suite | 12 failed / 142 | **2 failed** |

**The mechanism, and it is why there was no code to find.** `RaftNode::open()`
builds a local `RaftNode node`, moves it into `std::expected<RaftNode, RaftError>`
and destroys the local. `RaftNode`'s move ctor, move assign and dtor are all
`= default` — **re-synthesised in every consuming TU from the module's serialised
AST** — so two TUs disagreeing on the layout makes the moved-from local free
memory the `expected` owns. That accounts for every observation: the
`~RaftNode() -> map<uint64,uint64>::__tree_deleter` stack (`nextIndex_`/
`matchIndex_` are real members), valgrind attributing the freed block to
`InMemoryIndex(&&)` **in a different module**, and clean-standalone/dirty-embedded
— which was reporting **module-graph size**, not a code difference.

The competing explanation was ruled out rather than assumed: `raft_node.cppm` has
**zero preprocessor conditionals** in the class body and every SGEE define is
`PUBLIC` on one target, so macro-driven ODR was not available as a cause.

**A defaulted special member on a module-interface class is therefore more
sensitive to BMI fidelity than a hand-written one.** If this recurs and no
compiler fix is available, the compiler-independent fix is to define the move
ctor and dtor **out-of-line in a module implementation unit**, so they are
emitted once by one TU and only that TU's layout matters — the same
interface/impl split `strategy_store` already uses to keep libpq out of
`calculator_service`.

Verified before relying on the rebuild: clang **hard-errors** on a mismatched BMI,
naming both git revisions, so a rebuild cannot silently mix 23.1.0 and 23.1.2
module state.

**THE PATCH LEVEL IS AN UNPINNED, CORRECTNESS-RELEVANT INPUT, AND NOTHING
RECORDED IT.** `backend/Dockerfile`'s `ARG LLVM_VERSION=23` pins the MAJOR and
apt.llvm.org serves a moving patch level, so two images built from the identical
Dockerfile can carry different compilers. `main.cpp` now prints

```
Built by: clang 23.1.2, libc++ _LIBCPP_VERSION=..., C++23
```

at boot beside the SIMD tier, for exactly the reason that line exists: a fact
that decides behaviour must be attributable to a deployment rather than argued.
It uses preprocessor macros so it cannot drift from the compiler that actually
ran, and `<version>` is included **textually** — `import std;` exports no macros
(trap #1 above) and `grpcpp.h` only drags `<__config>` in by accident, which is
the arrival the `<new>` ODR-anchor lesson warns about.

### The two SGEE failures that were OURS, and neither was the compiler

**`TbbSanitizeMappingShape` / `TbbSanitizeReconfigure` — `${CMAKE_SOURCE_DIR}`
again, and `tests/CMakeLists.txt` DOCUMENTS the rule at line 9 and violated it at
922/927.** Embedded, `CMAKE_SOURCE_DIR` is the superproject, so the text check was
pointed at `backend/cmake/sanitizers.cmake` — **a file that does not exist** — and
the reconfigure was handed the superproject as the tree to reconfigure. This is
the identical defect fixed upstream in SGEE `6351d4df` for
`capi_lease_filter_tests`; these were the last two unswept instances. Nothing in
that file says `CMAKE_SOURCE_DIR` outside a comment now. The check script itself
was sound — it has an explicit `if(NOT EXISTS ...) FATAL_ERROR`, so it failed
loudly rather than passing vacuously on the missing file.

**`GrpcNetworkTests` Test 13 depended on the machine being SLOW.** It holds the
handler 1 ms and requires a 30 ms client deadline to expire, then asserts
`abandoned > 0` — so it could only pass if spawning and connecting 32 threads
itself took over 30 ms. On this host: 0 abandonments, 6 runs of 6, deterministically
red. **The check is right to exist and the failure was honest** — with no
abandonment the UAF window it describes is never opened, so the case measured
nothing. But "the window was not reached" is **UNMEASURED, not FAILED**. Every
8th burst now holds the handler past the deadline, so abandonment is guaranteed by
construction; holding LONGER makes the window more certain, so this strengthens
the case rather than relaxing it. 74/0 on 4 runs of 4.

**`LifecycleTransportTests` L1 had a bound EQUAL to the component's own
deadline.** `kJointBound` is 5000 ms and `GrpcConsensusTransport::stop()` passes
`kServerShutdownDeadline` (5 s) to `grpc::Server::Shutdown` — the same number by
coincidence, **zero margin** — so L1, the only case that deliberately keeps
traffic in flight across the stop, was racing the component's own permitted
deadline: 1 pass / 3 fail of 4. Measured directly, the binary takes 10.52 s twice
and 15.52 s once, and that 5 s spread IS one `stop()` pinning its deadline. The
constant is now `export`ed and the bound **derived** from it via a per-backend
`stop_bound()` (default `kJointBound`, so backends that were already correct gain
no obligation) — derived rather than restated, for the same reason
`pending_enqueues_in_log()` replaced a cached counter. A bound a correct component
cannot meet is not a bound, it is a flake generator.

**BOTH MUTATION-CHECKED, AND THE FIRST MUTATION ARM WAS INVALID.** Setting
`kAbandonEvery` to 100000 to disable the hold left `b % kAbandonEvery == 0` TRUE
at `b == 0` — one abandon burst survived, which is all `abandoned > 0` needs, so
the arm passed and would have "proved" the fix was unnecessary. The correct arm
(`force_abandon = false`) reproduces 73/1 on 3 runs of 3. The L1 arm reproduces
**1 pass / 3 fail of 4**, matching the original baseline exactly. A mutation that
does not actually remove the thing under test is not a mutation check.

**One more n=1 correction, recorded because this file keeps paying for it:** a
single 10.52 s timing was read as "stop() is not pinning its deadline", which was
wrong; the third sample was 15.52 s. Three samples, not one, even for a timing
used only as supporting evidence.

## The Railway host has AVX-512; the BASELINE deliberately does not

Asked and measured 2026-09-22, because "does the deploy support AVX-512" has
two different answers and only quoting both is honest.

**The host CPU supports it comprehensively.** Read from inside the running
container with `railway ssh -- grep ^flags /proc/cpuinfo`:

```
model name : AMD EPYC 9655 96-Core Processor     (Zen 5 / Turin), 48 vCPU visible
avx512f avx512bw avx512cd avx512dq avx512vl avx512ifma avx512vbmi avx512vbmi2
avx512vnni avx512_bitalg avx512_vpopcntdq avx512_vp2intersect avx512_bf16
avx avx2 avx_vnni bmi1 bmi2 f16c sse4_1 sse4_2 sse4a
```

Zen 5 also has a full 512-bit datapath rather than Zen 4's double-pumped one,
so these are not merely present.

**The binary's minimum-CPU requirement is `x86-64-v3`, which is the AVX2 level,
and that is a decision rather than an oversight.** `CANONICAL_FLAGS` sets
`-march=x86-64-v3 -mtune=generic` and deliberately does NOT pass `-mavx512f`
(`config/cpp_details.txt`), for **cross-host FP parity and durable-replay
determinism** — the same input must give the same bits on this dev box and on
whichever Railway host the container lands on. This is the same reasoning that
strips sensen's own `-march=native`, which would otherwise tune the whole
library to whatever CPU ran the *builder*.

**AVX-512 is nevertheless COMPILED IN AND REACHED AT RUNTIME**, which is the
half that a reading of `-march` alone gets wrong. sensen carries a per-function
`[[gnu::target("avx512f,...")]]` tier selected by CPUID at run time;
`SENSEN_HAS_AVX512F` (set from sensen's cached `HAVE_AVX512F`
`check_cxx_source_compiles`) decides whether those bodies are compiled at all,
and `gguf_parser.cppm`, `autograd.cppm`, `mxfp4.cppm` and `k_quant_dequant.cppm`
all gate real code on it. Verified on the built binary rather than argued:

```
objdump -d calculator_engine | grep -c '%zmm'     -> 11,198
nm -C  calculator_engine | grep -ci avx512        ->    143
vpdpbusd (AVX512-VNNI int8 dot product)           ->     52
vmovdqu64 (AVX-512 only)                          ->     66
```

`vpdpbusd` is the quantized-inference kernel, and the EPYC 9655 has
`avx512vnni`, so that tier is live in production — the `-march` baseline sets
the FLOOR, not the ceiling.

**THAT LIMIT IS CLOSED as of 2026-09-23.** The paragraph here used to read:
*"the engine logs no SIMD tier at boot, so which waterfall rung it selected in
the container has NOT been observed directly ... three facts joined, not one
measurement."* `main.cpp` now names the rung it will dispatch to, from
`sensen::detectCpuFeatures()`:

```
SIMD: runtime tier avx512 (avx512f=1 avx512vnni=1 avx512bf16=1 avx2=1 fma3=1), compiled floor x86-64-v3
```

It reports the CPU's CAPABILITY and this binary's FLOOR separately, because
they are different questions and conflating them is what made the original
claim ambiguous: `-march=x86-64-v3` sets the MINIMUM while the per-function
`[[gnu::target]]` tiers reach higher at run time. Cross-checked against
`/proc/cpuinfo` on the dev host — all five flags agree — so the line reports
real CPUID rather than a hardcoded string.

**The dev host has AVX-512 too**, which is worth writing down because this file
elsewhere distinguishes it from the GPU server only by CUDA: `avx512f`,
`avx512_vnni` and `avx512_bf16` are all present on `oluwasanmi-fedora-server`.
So a local boot exercises the same rung production does, and the remaining
question is only whether the Railway container agrees — which the line now
answers by being read, not by being argued.

## Build Commands
- **Frontend Production Build:** `cd frontend && npm run build`
- **Frontend Dev Server:** `cd frontend && npm run dev`
- **Frontend Tests:** `cd frontend && npm test` (Vitest, `npm run test:watch` to iterate).
  Needs Node `^20.19.0 || >=22.12.0` — a floor introduced by vite 8, which
  vitest 4 pulls in. The build itself does not require it; the test suite does.
- **Backend Docker Build:** `docker build -t options-backend backend/`

  **STALE MODULE BMIs ARE NOW INVALIDATED BY THE BUILD SYSTEM, in every repository
  in this ecosystem.** `backend/cmake/ToolchainBMIGuard.cmake` records the toolchain
  identity in `toolchain_bmi_guard.stamp` and sweeps every `.pcm`/`.modmap` under the
  build directory when it changes. The identity includes the compiler's SIZE and
  MTIME as well as its version string, because an in-place rebuild at the same
  version is still a different compiler and this project installs LLVM by overlay.
  It runs **once per configure from whichever copy gets there first** -- a CMake
  GLOBAL property, since `add_subdirectory` gives each project its own variable
  scope -- and its glob is recursive over the TOP-LEVEL binary directory, so
  embedding sensen/SGEE/the logger/fastjson protects the whole tree even when the
  enclosing project carries no guard. Measured here: ONE configure that embeds four
  of them emitted exactly two guard lines and swept 1,215 artefacts.
  **NO STAMP PLUS EXISTING BMIs SWEEPS TOO**, because provenance that is unknown is
  as dangerous as provenance that is known-stale; an earlier version merely recorded
  in that case and would have blessed 1,481 stale files.
  `scripts/check_bmi_guard_identity.sh` gates that every copy is byte-identical to
  `backend/cmake/`'s -- identity against the source of truth rather than a recorded
  checksum, for the reason `check_vendored_protos.sh` gives, with a positive control
  (comparing zero copies is a FAILURE).
  **mortgage-nest-egg deliberately has no copy**: it has zero CMakeLists.txt of its
  own, and the guard reaches it through its `backend/sensen` and
  `backend/external/SGEE` pins instead, so there is nothing there to drift.

  **`GIT_SHALLOW TRUE` MAKES A RAW-SHA `GIT_TAG` A COINCIDENCE, NOT A PIN, and the
  failure is a hard configure error in every CONSUMING tree.** SGEE's
  `FetchContent_Declare(cpp23_logger)` carried both, with a comment saying it was
  pinned "not the floating `master`" -- which the shallow flag silently contradicted,
  because `--depth 1` of a branch can only reach the SHA while it IS the tip.
  Measured 2026-10-05: two commits landed on the logger's master and ctest went
  213/7/**0 failed** to **2 failed** -- `RabbitMqHeaderProbe` and
  `EmbedSubdirectoryParentProbe`, ONE CAUSE WEARING TWO NAMES, both dying on
  `fatal: unable to read tree (c60d3c95...)`. Shown rather than inferred: a
  `--depth 1 --branch master` clone lands on the new tip with the pinned SHA ABSENT.
  Fixed by bumping the pin AND removing `GIT_SHALLOW` (SGEE `a27f908f`); the second
  half is what makes it not recur. **Note the asymmetry that hides it: SGEE's own
  configure passes, because there the pin and the tip agree until they do not.**

  **sensen master DOES NOT CONFIGURE ON A WARM BUILD DIRECTORY, and the gate that
  stops it is its own.** `backend/sensen/CMakeLists.txt:3159` runs clang-tidy at
  CONFIGURE time and `message(FATAL_ERROR "clang-tidy validation failed!")` on any
  finding. The reason it is not a permanent outage upstream is the guard above it:
  it runs only when `compile_commands.json` EXISTS **and** `*.modmap` module BMIs
  are already built, so a FRESH clone skips it and the configuration that catches
  it is the one nobody upstream runs. Measured 2026-10-05 against sensen master
  `a8366f76`: **346 files flagged across 59 "warnings treated as errors" groups**
  (`optimizer_dispatch.cppm` 1681, `rope_dispatch.cppm` 961, `quant_dispatch.cppm`
  730), every one an excessive-padding or signed-bitwise lint in sensen's OWN
  sources. Set `SKIP_CLANG_TIDY=1` -- the env form, which is what
  `CMakeLists.txt:3115` reads via `DEFINED ENV{...}`, so `-DSKIP_CLANG_TIDY=ON`
  also works. **It is NOT this project's debt and must not be absorbed as one:** 0
  of those 346 files intersect the 16 that the gateway merge changed, checked with
  SORTED `comm` plus a positive control, after a first attempt on unsorted input
  reported 0 vacuously.

  **A grep lesson from the same session, because it fired in the opposite
  direction.** The authorship gate reported two policy VIOLATIONS that were both
  the string `CLAUDE.md` in a commit body. `grep -i claude` cannot separate an
  attribution from a citation; match the attribution SHAPES instead
  (`^\s*(Co-Authored-By|Signed-off-by|Claude-Session):`, `@author`, `generated
  with`) and carry a positive control proving the pattern still fires on a planted
  trailer. Same defect family as the `[WARN ]` padding that made a zero look clean.
- **Documentation citation gate:** `python3 tools/check_docs_claims.py` before every
  commit that changes a `*.md`, and `bash tools/test_check_docs_claims.sh` (53 checks, a
  throwaway fixture repository, no build and no network) to prove the copy here works. It
  takes every backticked span in the lines a branch ADDED that names code and looks it up in
  this repository's tracked files outside `docs/` and `*.md`. `MISSING` is fatal (exit 1);
  `DESIGN`, `FRAGMENT` and `REVISION` are reported and never fatal. Leave `MISSING` at zero or
  list every remaining line with its justification in the commit message -- another
  repository's code names are that class, and this file cites sensen's constantly. **The
  lookup is TEXTUAL: a pass proves a cited name EXISTS, never that the sentence around it is
  true.** The copy of record is sensen's `tools/check_docs_claims.py` and all six
  repositories carry it byte-identically; change sensen's and copy it out, never edit a copy
  in place. Nothing here can compare the two -- `backend/sensen` is pinned at a commit that
  predates the script -- so that is kept by hand. Rule 61 of `config/cpp_details.txt`.

- **Backend Tests:** `ninja -C backend/build build_tests && ctest --test-dir backend/build`
  (ctest is **211 TESTS, 0 FAILED as of 2026-10-10**, measured TWICE in one session either side of the
  sensen bump `8d39843dd -> fcaaa3760`: 211/0 in 899.51 s at the old pin and 211/0 in 911.92 s at the new
  one, with the SKIP SET compared by NAME rather than by count -- the same seven both times
  (`AmqpTransportTests`, `CausalHookMissingFailsByName`, `KafkaTransportTests`, `NcclCollectiveGate`,
  `SanitizerOverlayCoversEveryObject`, `TransportConformanceAmqpTests`, `TransportConformanceKafkaTests`:
  absent brokers, no GPU, the sanitizer overlay). A count cannot tell an absent broker from a test that
  quietly stopped being built, which is why the names are written down. The 2026-10-08 reading of this
  line said "201 PASSED, 8 SKIPPED, 2 NOT RUN"; ctest counts a skip as passed in its own summary, so
  quote the FAILED figure and the skip names, not the passed figure. Earlier readings follow, measured on the
  deletion of the mortgage assistant against a same-build-directory baseline of 218 (207 passed, 1 failed, 8
  skipped, 2 not run). By name, eight tests left with the service -- `MortgageAssistantServiceTest`,
  `MortgageVerificationTest`, `MortgageDerivationTest`, `MortgageGrammarTest`, `LabelSpaceDriftTest`,
  `CorpusInvariantsTest`, `DerivationCorpusSweepTest`, `GroundingCorpusSweepTest` -- one was added
  (`EnvoyTranscoderServicesTest`), and no remaining test changed result. The one baseline failure was
  `MortgageGrammarTest`, which needs the untracked `agent/dataset/data_mortgage/val.jsonl` and fails in
  any fresh checkout; the two NOT RUN are `CausalityBenchGate` and `CausalityBenchGateCanFail`, identical in
  the baseline. The 213/206/7 line that follows was the 2026-10-05 reading, re-measured on the sensen bump to
  `37da7409` with the 213/7 figure below taken as the PRE-BUMP baseline in the
  same session -- so +0 gained and +0 lost is attributable rather than merely
  green. Skips: `SanitizerOverlayCoversEveryObject`, `AmqpTransportTests`, `KafkaTransportTests`, `TransportConformanceKafkaTests`, `TransportConformanceAmqpTests`, `NcclCollectiveGate`, `CausalHookMissingFailsByName` -- absent brokers, no GPU, and the sanitizer overlay. Note `TbbInstrumentationMatchesSanitizer` is NOT among them any more: it PASSES, so the skip set has the same SIZE as the 2026-10-05 baseline and a different COMPOSITION, which a count alone cannot see. This line said
  **150/150 with 2 skipped** until then -- stale by 63 tests and by five skips.
  The count moved because the SGEE submodule brought its own suites, which is
  the same reason it went stale for eleven days at 117: *most of the new tests
  are SGEE's, and no gate here counts them*. The five further skips are
  `AmqpTransportTests`, `KafkaTransportTests`, `TransportConformanceKafkaTests`,
  `TransportConformanceAmqpTests`, `NcclCollectiveGate` and
  `CausalHookMissingFailsByName` -- brokers and a GPU collective that are absent
  on this host, so they are honest skips rather than tests that stopped running.
  Note the skip LIST is what makes that judgement possible; the skip COUNT alone
  cannot tell an absent broker from a test that quietly stopped being built.

  **RUN EXACTLY ONE ctest PER BUILD DIRECTORY, AND START IT AFTER THE REBUILD.**
  Two overlapping background runs on 2026-10-05 produced
  `QueueNodeConcurrentRunsTest` **Failed**, which then **passed in 10.76 s alone**
  -- pure contention over the real ports these suites bind. The first of the two
  had also been started BEFORE a rebuild and ran straight through two
  mutation-check arms, so it was executing mutated binaries for part of its
  sweep and its result described neither the mutation nor the fix. And
  `ctest ... | tail -N` BUFFERS, so the `% tests passed` line is lost when the
  tail is truncated: redirect ctest's stdout to a file instead. An isolated
  re-run also overwrites `Testing/Temporary/LastTest.log`, destroying the
  summary of the run you were trying to confirm.

  The older figures, kept because the ratchet is the point: it was
  **150/150 with 2 skipped** as of 2026-10-03, when
  `EncoderOperationDecodeTest` landed; **149/149 with 2 skipped** against sensen
  master `6aca1b9265e5` with a 149/2 BASELINE taken on the previous pin first, so
  the bump is attributable rather than merely green -- `LlqWeightStoreTest`
  is the one new test; before it the suite was **148/148 with 2 skipped** as of
  the SGEE bump to `b241317e` on 2026-09-29. It was 116 after `GroundingCorpusSweepTest`, 117 once SGEE
  `6ec13bfc` brought `CapiLeaseFilterTests` on 2026-09-18, and **117 was stale
  for eleven days while this line kept quoting it** — most of the 31 new tests
  are SGEE's. The two skips are `SanitizerOverlayCoversEveryObject` and
  `TbbInstrumentationMatchesSanitizer`; they were the same two before the bump,
  which is what makes "148 passed" comparable to the 145 baseline rather than
  just larger.

  **Quote the count WITH its date, and take a baseline before a bump.** The
  145 -> 148 comparison is the only reason +3-gained/0-lost is attributable; a
  bare green afterwards cannot say whether anything ever passed, which is the
  lesson the 18->38 scale cutover paid for against `mortgage-nest-egg`'s
  contract suite. The two-skip figure is part of the count: a test that stops
  running is indistinguishable from one that passes if only the pass total is
  compared.)

  **A submodule bump must be built in the EMBEDDED configuration, because that
  is the one nobody upstream compiles.** SGEE `6ec13bfc` is green standalone and
  did not configure here at all: its new test named `${CMAKE_SOURCE_DIR}` for
  its own include path, which is this repository only when SGEE is the top-level
  project, so the dependency scan died with `'sgee_capi.h' file not found`
  pointing at `backend/bindings/capi` — a path under THIS project. Fixed
  upstream in SGEE `6351d4df` with `SGEE_SOURCE_DIR`, which names that
  repository wherever it sits. The same file's
  `include_directories(${CMAKE_SOURCE_DIR}/src)` was the identical defect
  **already silently active**: it had been adding this project's `backend/src`
  to every SGEE test's include path. That is the worse half — it does not stop
  the build, it finds the wrong file, which is the stale-BMI trap the SGEE
  logger-BMI path comment in `backend/CMakeLists.txt` already records.

  **`ninja && ctest` is WRONG here and fails silently in the dangerous
  direction.** SGEE is embedded with `add_subdirectory(... EXCLUDE_FROM_ALL)`,
  which is correct — nobody wants 90 test binaries relinked on every engine
  build — but `ninja` therefore builds none of them while `ctest` happily RUNS
  whatever copy is on disk. An edit to a module under `backend/external/SGEE/src`
  leaves ctest executing yesterday's binary and reporting a pass.

  Measured on 2026-08-12: after touching one `.cppm`, plain `ninja` scheduled
  **0** SGEE test steps and `build_tests` scheduled **235**. It cost two full
  runs of chasing a failure whose source had already been fixed — `ninja` said
  "no work to do" while the binaries were older than the sources they came from.
  The reverse, a stale PASS over a real break, is the same mechanism with the
  outcome that does not announce itself.

  `build_tests` collects its dependencies from `BUILDSYSTEM_TARGETS` rather than
  a written list, because a list edited alongside every new `add_executable` is
  one that will silently omit the newest test — the one most likely to be
  failing.

  **`CCACHE_DISABLE=1` IS REQUIRED FOR A MUTATION CHECK THAT EDITS A MODULE
  INTERFACE, and without it the check passes while proving nothing.**
  `CMAKE_CXX_COMPILER_LAUNCHER=ccache` is set in this build tree. ccache hashes
  a translation unit's own SOURCE TEXT and flags; it does **not** hash the BMIs
  that unit imports. A function defined in a `.cppm` is visible to consumers and
  gets inlined into their objects — so editing `financial.cppm` and rebuilding
  gives a consumer whose text never changed a **cache HIT**, and it keeps the
  OLD inlined body. `touch` does not help: touching changes mtime, which ninja
  reads, and ccache ignores.

  **IT IS NOT ONLY A MUTATION-CHECK HAZARD. IT SILENTLY PRODUCED A BROKEN DEPLOY
  BINARY FROM CORRECT SOURCE, on 2026-09-30, and the symptom read exactly like a
  code regression on the production default path.** Adding two members to
  `Report` in `llq_weight_store.cppm` changed that type's LAYOUT.
  `mortgage_assistant_service.cpp`'s own text did not change, so ccache returned a
  HIT for it -- and its object kept the OLD layout and the OLD inlined `finish()`.
  The built engine then did this with `MORTGAGE_WEIGHT_STORE` unset, i.e. the
  configuration production runs:

  ```
  [INFO ] quantised 196 tensors: 196 Q8_0        <- the model loaded fine
  [ERROR] mortgage assistant weight store:       <- an EMPTY message
  [INFO ] Mortgage assistant model is UNAVAILABLE
  ```

  **Same source, `CCACHE_DISABLE=1`: `Mortgage assistant model is LOADED`.** That
  one-variable A/B is the whole proof, and it was reached only after a `git stash`
  bisect had already shown the pre-change module working -- which looked like
  confirmation of a source regression and was not.

  Three things to carry from it:

  - **"My diff does not touch that code" is a statement about SOURCE and says
    nothing about the OBJECT.** Here the Dense path was textually untouched,
    `open_scope_from_env` and `finish()` were byte-identical, and a unit test
    driving them directly passed 97/97 -- while the engine built from that same
    source refused. Every static argument was correct and irrelevant.
  - **The empty message was not a missing message.** Both error strings on that
    path are non-empty literals; the emptiness was a `std::string` read at the
    wrong offset. So there is nothing to fix in the logging, and adding a
    "(no reason given)" fallback would be defending against undefined behaviour
    rather than naming a refusal -- the opposite of the `QueueError` lesson, which
    is about errors that were never written down.
  - **ninja is not at fault and did schedule the recompile.** CMake's module
    scanning saw the BMI change and queued the consumer; ccache then answered that
    compile from its cache. So the hazard is `CMAKE_CXX_COMPILER_LAUNCHER=ccache`
    plus C++23 modules, not a stale dependency graph. **Build with
    `CCACHE_DISABLE=1` whenever a module interface changed and the binary is going
    to be measured or deployed**, not only when mutating one.

  Measured on 2026-09-03 while gating the `xnpv` span guard. The guard was
  deleted from `financial.cppm`, `financial.cppm.o` recompiled, the BMI was
  rebuilt, `finance_service.cpp.o` relinked — and the test still reported the
  refusal, message and all, because the refusal was executing out of a stale
  cached object. Three separate mutation runs "passed". With `CCACHE_DISABLE=1`
  the same edit immediately produced `code=0, value=999.973034` — the
  production symptom.

  **This is the `ninja && ctest` stale-binary trap in its worst costume**, and
  the difference is what makes it worth its own paragraph: there, ninja
  truthfully said "no work to do" and the mtimes gave it away. Here ninja
  schedules the work, the compiler runs, the mtimes all advance, and the object
  is still stale. Nothing in the build output is false — it just is not
  evidence. A mutation check that cannot fail is not a check, so run the
  DELETION arm with ccache off and confirm it FAILS before trusting the arm
  that passes.

### Frontend test suite

The frontend had **no test tooling at all** until 2026-08-10, and that is how a
defect on the primary user path reached production: picking a strike and
pressing Add, without touching the Expiry dropdown, committed a leg carrying a
fabricated `expiration_days: 0`, so payoff, P&L matrix, P&L surface,
probability distribution and Outcome all refused with "No expiration on any
leg" while that dropdown visibly showed a date. Nothing threw and nothing was
null — only a browser session could see it.

The suite is Vitest on the `node` environment, because the stores hold the
rules that decide whether a position can be priced and those rules are plain
functions over plain state. `src/test/grpc-harness.ts` is the entire seam: the
stores talk to `OptionsCalculatorClient` and nothing else reaches the network.

Two invariants there are worth knowing before editing a test:

- **Responses are hand-built objects, not generated message instances.** A
  generated `StrategyResponse` supplies a zero for every field nobody set, so a
  getter the store starts calling would silently read a plausible number. The
  hand-built builders fail by name instead. A default that looks like an answer
  is the exact failure this suite exists to catch.
- **The Pro gate is asserted on gRPC status code 7, never on message text**, and
  `entitlement.test.ts` deliberately varies the wording across three messages to
  pin that. The gate's copy was reworded twice in a single day; a store matching
  on text would fall through to the red "Unavailable" branch the moment someone
  improved a sentence.

`vi.mock` is hoisted, so each test file declares its own mock block at top
level — there is deliberately no shared `mockAmbient()` helper, because
wrapping the calls in a function would apply them to the harness rather than to
the caller.

### Overlapping `calculateStrategy` is the ordinary case, not an edge one

`PositionLegs` calls `calculateStrategy()` from its own change handler right
after `updateLeg`, and `StrategyWorkspace` fires it again from a `useEffect` on
`legs`. **One quantity keystroke therefore starts two requests and a
three-digit quantity starts six**, and nothing ordered the responses — the last
to resolve won. That put numbers computed for a position the user had already
edited on screen as the answer for the one in front of them, and it is the same
defect class as everything else in this file: a reading that looks like the
answer, taken from a layer that does not own it.

`useCalculatorStore` now carries the staleness token `useTreePricerStore`
already used (`calculationSeq`): every call bumps it at entry and commits
nothing if it has moved on. Four things about it are load-bearing:

1. **A precondition refusal bumps the token too.** Deciding there is nothing to
   compute must supersede what is in flight, or an older request lands a result
   for a position the user has since emptied.
2. **Because of that, every precondition return must also clear `isLoading`.**
   The superseded request used to be the only writer of `isLoading: false`; once
   it commits nothing, a refusal that overtakes it would spin forever.
3. **The catch is guarded as tightly as the success path.** A superseded failure
   does not merely show a stale message — it blanks `result`, and
   `StrategyMetrics` checks `gateDenied` and `modelLimit` *before* it renders
   `result`, so an overtaken `PERMISSION_DENIED` raised an upgrade prompt over a
   position that had just been priced successfully.
4. **The rate branch needs its own check.** It sits after the Treasury `await`,
   which is a window the post-RPC guard cannot cover.

`src/store/calculator-race.test.ts` drives resolution ORDER by hand — the
harness's `calculateStrategy` handler may return a promise precisely so a test
can make the older request answer second. Each guard is mutation-pinned to a
distinct named test. The `gateDenied` / `modelLimit` clear on the success path
is the one exception and says so in its comment: with the token in place no test
can fail without it, and it is written anyway so that `set` is complete on its
own terms.

`saveStrategy` and `loadStrategies` were deleted with it. They had no callers,
`loadStrategies` `console.log`ed its rows and discarded them — and both set the
same `isLoading` that five analytics panels read as "calculating", so saving a
strategy would have blanked all five behind a spinner while a Postgres insert
ran. `isLoading` now has exactly one writer, which is what those panels have
always assumed.

Leg ids were `Math.random().toString(36).substring(7)`, which keeps only what
follows `"0."` plus five characters — so a short mantissa gives a very short id
and an exactly-representable one gives the **empty string** (`(0.5).toString(36)`
is `"0.i"`). Roughly one id in five thousand came out under four characters.
`updateLeg` uses `map` and `removeLeg` uses `filter`, both on `l.id === id`, so
two legs sharing an id is one edit applied to both and one delete removing both,
silently. Now a counter — unique by construction for the life of the tab, which
is the only scope a leg id has.

## The assistants are doing EXTRACTION while served by an architecture that GENERATES

Asked on 2026-10-02 whether `all-MiniLM-L6-v2` (~22M) or ModernBERT could
replace the two fine-tuned Qwen3-0.6B assistants to cut the latency users are
complaining about, later widened to `flan-t5-small`, SmolLM2-135M/360M and
"the smallest barebones model that can do the job".

**The answer is yes, and the reason is not model size.** Both corpora are
EXTRACTIVE: a gold parameter value is almost never a free-form number, it is
recoverable from a numeric literal in the utterance under a transformation
`mortgage_verification.cppm` ALREADY enumerates (M1 identity, M2 percent/100,
M3 annual→per-period, M5 years→months, M9 the binary a−b / a×(1−p), M10
complement, …), or it is a small-cardinality constant.

Measured by `agent/analysis/extractability.py` and routed by
`agent/train/encoder_corpus.py`:

```
train  rows 21503/21520 = 99.92%   fields 211177/211194 = 99.99%
val    rows  1144/1144  = 100.00%  fields  11131/11131  = 100.00%

point:exact 62.92%  class 28.94%  class(cat) 3.58%  point:approx 1.50%
array:group 1.39%   array:anchor 1.17%  point:exact-binary 0.51%
```

28 operations + NONE, 114 (slot, map) pairs, 5 small class heads, and **40
fields carrying a single constant, which need no head at all.** On the strategy
corpus the entire residue is ONE field — `expiration_days`, cardinality 6
(`{7,14,30,60,90,365}`); "next week" → 7 is a six-way classifier, not generation.

**ARCHITECTURE CLASS DOMINATES MODEL SIZE, and that is the whole finding.**
Mortgage input is mean 40 tokens and output mean **128**, so a decoder does ~128
sequential forward passes where an encoder does one. Decode here is
bandwidth-bound (~60 tok/s over 604 MB of Q8_0), so answering one mortgage
question reads about `128 × 604 MB`. A 135M decoder still pays the 128×; only an
encoder pays 1×. So SmolLM2-135M buys ~4.5x, flan-t5-small ~8x, an encoder two
to three orders of magnitude on weight bytes read.

**The honest ceiling must be quoted alongside it:** ~71 ms per call is network,
TLS, Envoy and gRPC framing, and `ParseOperation` measures 2.18 s live. The
realistic win is **2.18 s → ~80 ms, about 27x**, after which the request is
network-bound and no further model work helps. A larger figure is quoting weight
bytes, not latency.

**IT IS ALSO MORE PRECISE THAN WHAT SHIPS, which is the counter-intuitive half.**
The corpus rounds per-period rates to 6 places: 7.21% → `0.0721/12 =
0.00600833…` is labelled `0.006008`, and that rounding is why 14.68% of values
matched only at label precision. A pointer + map lets the serving layer compute
in 256-bit `BigDecimal` at 38 places from the literal TEXT, so the rounding
currently baked into the training labels disappears. A decoder cannot do this —
it has to emit the digits, one per token, which is where the digit-loop and
fullwidth-zero defects came from.

And **the documented dangerous failure becomes impossible rather than refused**:
`present_value = 304000.00` against a 495,000 utterance cannot be named by a
model that emits (literal index, map id). The grounding gate stops being a
filter and becomes a type.

**WIRE-COMPATIBLE.** `ParseResponse` is a oneof of `FinanceParams` /
`Clarification` / `Refusal`, and `FinanceParams` is `string operation` +
`map<string,string> params`. The serving layer still renders decimal strings, so
no proto changes, and `nest-egg-loan` and both front ends need no change at all.
The proto's own comment already said its label space IS "one of 26 RPCs plus
that RPC's own fields" — the contract was always shaped like a classifier plus
per-field extraction.

**THE MODEL IS TRAINED FROM SCRATCH AND THERE IS NO PRETRAINED BASE.** Not
`all-MiniLM-L6-v2`, not ModernBERT, not `flan-t5-small`, not `SmolLM2-135M/360M`
— those four were surveyed and all four rejected, and nothing was fine-tuned
from any of them. **From scratch is forced rather than preferred:** sensen's
serving attention applies RoPE unconditionally with no off switch, and
`text_encoder.cppm` reuses `TransformerBlock`, whose GGUF loader refuses any FFN
but SwiGLU and any norm but RMSNorm — so every BERT-family candidate's learned
absolute positions would mean either changing the engine or shipping weights the
engine cannot load. They also each carry a 30k–151k pretrained vocabulary for a
task whose own corpus needs **698** (strategy) and **1,349** (mortgage)
WordPiece types. What trains it is `agent/train/encoder_model.py` driven by
`train_encoder.py --servable`, which is the one flag that matters: it sets
`norm=rmsnorm, ffn=swiglu, bias=False, pos=rope` and drops every input and head
the engine would have to grow. The exact spec, the corpus sha256s and the seed
are in `backend/sensen/docs/HANDOFF_2026-10-02.md` §9.

**The models of record**, read from each run's own `metrics.json`, where
`row_acc` is computed through the same `reconstruct` + `params_match` pair as
`eval_encoder_params.py` and so IS the params-exact-match quantity:

| corpus | run | parameters | row_acc |
| --- | --- | --- | --- |
| strategy | `strat_f5`, 12 epochs | **692,175** | **1.0** |
| mortgage | `mort_f5s`, 6 epochs | **1,062,551** | **1.0** |

**THE MORTGAGE MODEL OF RECORD IS NOW `v2s1`, the 3-seed-stability retrain**, and it is the
one the parity gates below are measured against and the one that would be deployed:

| | value |
| --- | --- |
| parameters | **958,103** |
| vocabulary | **2,694** (`tok.weight (2694, 128)`; the config agrees, so there is no added-token skew) |
| `row_acc` / `op_acc` on 600 rows | **1.0 / 1.0**, with 40 `<NONE>` rows all correct |
| pair `exact_set_acc` over 3,335 literals | **0.9994** (f1 0.9994, `map_acc_given_slot` 1.0) |
| contamination | 14 of 600 val rows byte-identical to train; **`row_acc_on_disjoint_rows` 1.0** |
| holdout | `val_sha256 1aa3ce94c344217e12f7...` -- the sha this file requires be quoted |
| flags | `--servable`: `lit_features=False`, `segments=False`, `pooler=False`, `lit_mlp=False` |

The contamination row is the one that makes `row_acc 1.0` quotable at all: this file records
that **304 of 600** rows in an older holdout were train members of the model being compared
against, which SUBSIDISED the older model. 14 of 600 with the figure holding on the disjoint
remainder is a different situation, and it is checked rather than assumed.

against this file's recorded **95.0%** (strategy) and **73.9% raw / 77.0%
served** (mortgage v20). The parameter count is a RESULT, not a setting — the
vocabulary and every head width are derived from the corpus.

**THE IN-DISTRIBUTION CAVEAT IS THE LOAD-BEARING LINE.** Val comes from the same
synthetic generator as train, and the decoder figures come from different
holdouts and were never re-run, so this is **not** a like-for-like claim that the
encoder is a better assistant. What it establishes is narrower: the architecture
is not the limiting factor, because a 0.7–1.1M-parameter encoder saturates the
label space these corpora define. Three further limits: the model **cannot
abstain** and fails confidently (6 of 14 wrong defect-holdout rows carry
operation confidence ≥ 0.999, and the class heads have no "missing" class); a
magnitude shortcut has become a proxy for the slot on rates, which the
fresh-digits probe cannot detect because it preserves digit count; and the
mortgage corpus was REGENERATED, so it is not the `1aa3ce94…` holdout the
414/560 figure used.

**`train_encoder_min.py` is the CONTROL ARM and its numbers are not the
model's.** It reaches ROW 0.9940 on strategy and **0.1233** on mortgage, where
its literal head plateaus at 0.5444 with *more* parameters (1,265,591) than the
model that scores 1.0 — so the cause is neither capacity nor the optimiser. The
session log attributes it to the per-literal tag/magnitude features that
`encoder_model.py` feeds its pair head, **and that attribution has an open
contradiction**: `--servable` sets `lit_features=False`, so `mort_f5s` should not
have had them either. Do not repeat it as established until the flag set of that
run is recovered and the ablation is run on one trainer. The earlier recorded
**0.50M / 497,231-parameter, ROW 0.9753** figure belongs to the pre-`1981705`
LayerNorm+GELU arm, which the loader cannot serve, and is comparable to neither.

**bf16: A CONCLUSION OF MINE THAT WAS WRONG, kept because the mechanism is the
useful part.** Reported first as "bf16 is 10.6x slower, use fp32". That was
measuring `torch.autocast`, which keeps fp32 master weights, casts per op, and
hits a CPU `scaled_dot_product_attention` with no bf16 kernel at these shapes.
Casting the WEIGHTS and dropping autocast: fp32 48 s, **pure bf16 36 s**,
autocast 164 s. **The fast arms still cannot be ranked from that data** — the
same `sdpa`+fp32 config measured 19 s idle and 41 s while the box carried six
agents at load average 88.7, and a 22 s swing on one config exceeds the 12 s
spread between arms. Only the autocast result survives, at ~4x.

### Four sensen defects found while building it, and two nobody asked about

**`ops::crossEntropyLoss`'s backward was `softmax - t`, which is wrong whenever
`sum(t) != 1`.** The true gradient is `softmax*sum(t) - t`. On the exact `[3,5]`
shape `tests/test_distill.cpp` uses, tape/finite-difference came to
**2.999999** — a live consumer has been training against a 3x wrong gradient. It
also took ONE softmax over the whole flat buffer, so
`[[0,1,2],[1000,1001,1002]]` returned 18.83 where the true per-row loss is
0.815, and a `+1e-8` floor capped `[[0,40]]` at 18.42 instead of 40. Repaired in
place; the flat semantics are public so turning them per-row is an owner call.
New `ops::crossEntropyLossIndexed` adds the per-row masked op the tree lacked,
with `Mean` over NON-IGNORED rows. Verified against PyTorch 2.14.1 in float64
over **5,506 configurations**: max difference 2.8e-14 on the loss, 2.2e-15 on
the gradient.

**`tokenizer.cppm` assigned `num_tokens` AFTER padding, so padded positions
carried `attention_mask = 1` and never 0.** Harmless for one causal sequence; it
silently corrupts every padded ENCODER batch, because attention would attend to
`[PAD]`. Found while surveying for offsets, not looked for. Also truncation ran
after appending EOS and could cut the `[SEP]` it had just added, and `fromParser`
with an unrecognised `tokenizer.ggml.model` fell back silently to a raw-byte trie
whose unk id is 0 — `[PAD]` in a BERT vocab, the worst failure available because
it yields plausible ids. Gated by 340,160 byte-identical encodings, 26 of 27
mutation arms killed, and the BasicTokenizer compared against HuggingFace's over
**all 1,112,064 codepoints** with 0 unexplained mismatches.

**THE `ExportTensor::shape` COMMENT WAS THE WRONG ONE.** It said "row-major,
outermost first"; `TensorPlan::shape`'s "GGUF order, inner-most first" was right
— `write()` emits dims verbatim and every production caller reverses first. So
the K-quant guard, which checked the TOTAL element count rather than the ROW
length ggml requires, let a `[384, 768]` tensor (MiniLM's width) export a file
ggml refuses to load. Fixing it turned five existing tests red because their
fixtures followed the wrong comment; all five are fixed.
`test_qwen3_ckpt_export` needed a geometry change too, because a row length of 8
cannot hold one 32-element Q8_0 block in EITHER order — and its own comment said
"multiples of 32 so every 2-D tensor's FLAT ELEMENT COUNT divides evenly", a
verbatim statement of the bug it was asserting. Emitted bytes unchanged: 343
files, 886,048 bytes, 0 differing, same aggregate sha256.

Also a generic `extra_kv` hook, because an encoder's `pooling_type`,
`attention.causal`, `layer_norm_epsilon` and cls/sep/mask ids were unwritable.
Note the asymmetry that made this easy to miss: `gguf_parser.cppm` ALREADY parses
`<arch>.attention.causal` into `ModelConfig::is_causal` and nothing wrote it, and
it reads eps only from `layer_norm_rms_epsilon`, defaulting to 1e-6 where
HuggingFace BERT uses **1e-12** — so `layer_norm_eps` is MIRRORED onto that key.

### Two library-wide findings that reach past the encoder

**`GEMM::PrecisionScope` and `SENSEN_PRECISION_MODE=FP32` DO NOT GIVE FP32.** On
an AMX host, slices of 16 or more rows go to a tile kernel that ignores the
arithmetic mode: fp32 below 64 rows, bf16-level error (2.3e-3) at 64 and above.

**`GEMM::matmul` IS NOT BIT-REPRODUCIBLE UNDER CONCURRENCY** under the default
reduction, because a call's bits depend on whether it got the worker pool —
`parallel.cpp:187` runs a second concurrent caller inline. Four threads, 26
tokens, 120 calls, against a lone caller: FP32/AUTO 78 calls differed, the
library default TF32/AUTO 84, BF16/AUTO 63, and pinned `{FP32,TREE}` /
`{BF16,TREE}` **0**. The encoder route cells are pinned to
`GemmReduction::TREE`. This matters to this repository specifically because so
many of its gates are byte-identity across repeated runs. Not checked against
the production EPYC fleet, and it matters only on AMX hosts.

**`ctest` HAS NOT RUN for any of this.** sensen's `external/` submodules are not
populated in the container this was done in, so the project cannot be
configured. Every C++ result above came from hand-driven clang 23.1.2 builds of
module closures, or from self-contained g++ harnesses compiled from text
extracted verbatim from the modules; the five fixture results were measured on
scratch copies. Treat that as the standing gap until a real `ctest` run
confirms it.

### The MORTGAGE ceiling was sensen's HEAD DESIGN, and strategy's 100% was not a control

Asked on 2026-10-02: *"what do you mean by 75.18 ceiling? I am confused. Fix the
design issue with the mortgage -- if the strategy is at 100% this points to an
error."* The inference is right, and the figure I had quoted was wrong twice.

The trainer learns ONE **multi-label** head over (slot, map) PAIRS -- a sigmoid per
pair, so a literal may select none, one or several. sensen's loader offered only TWO
**single-label** softmax heads it argmaxed independently, so a literal filling several
parameters -- a stated price that is both `loan_amount` AND `original_home_value` --
had **no representation at all**. Measured by
`agent/train/measure_single_label_ceiling.py` on the corpora the trainer builds:

| corpus | pairs | slots x maps | literals filling >1 pair | single-label ceiling |
| --- | --- | --- | --- | --- |
| strategy | 2 | 2 x 1 = 2 | **0** of 1,060 | **1500/1500 = 100.00%** |
| mortgage | 109 | 97 x 11 = 1067 | **158** of 3,381, on 139 rows | **461/600 = 76.83%** |

**STRATEGY REACHING 100% THROUGH THOSE HEADS WAS NOT EVIDENCE THE DESIGN WORKED, and
treating it as one is what kept the hole open.** Its label space is ACCIDENTALLY
single-label -- one map, and no literal that fills two slots -- so the defect was
unreachable from it *in principle*, not merely unobserved. Both corpora share the same
trainer, exporter and loader; the only difference was which could exhibit the hole. **A
corpus that cannot exhibit a failure is not a control for it** -- the same shape as the
`DerivationCorpusSweepTest` limit and the AMX control that measured nothing.

**Two of my own figures were wrong, and the second is the instructive one.**
`docs/technical/SMALL_ENCODER_ASSISTANTS.md` first said "5 of 97 slots take several
maps", correctly flagged that as counting the VOCABULARY, and replaced it with "13
literals = 0.40%, bounding rows at ~2.2%". That correction modelled a slot head times a
map head reconstructing the pair SET from marginals -- **which is not what the loader
does**: it argmaxes each head ONCE. A careful correction of an overstatement can install
a different wrong number; re-read the consumer before quoting a cost derived from it.
The 75.18% I then quoted had the right model and the wrong denominator (560 params-gold
rows instead of 600).

**FIXED, not documented as a limit.** `HeadKind::LiteralPair` plus
`encoder.pair.weight {d, n_pairs}` / `.bias`, metadata `pair_count` (required, like its
two siblings) and `pair_threshold` (required IFF `pair_count > 0`, **refused when it is
0** as a field nothing reads). Decode is an independent sigmoid per pair against that
threshold, and **an empty selection is a prediction, not a failure** -- 165 of those
3,381 mortgage literals are labelled with no pair. The two per-literal label spaces are
**mutually exclusive**: a file declaring both is refused, because two incompatible
descriptions of one space would leave which serves to read order.

**The cost was small, and the note that said otherwise was describing the wrong
configuration.** `text_encoder.cppm`'s header had called the pair head unservable,
needing "a literal tag and magnitude on EncoderInput and a GGUF naming scheme for the
MLP". That describes the trainer's RESEARCH default; under `--servable` the pair head is
a single `nn.Linear(d, n_pairs)` over the mean literal state -- the same shape as the
slot and map heads, differing only in width and in sigmoid-vs-softmax. One HeadKind, one
tensor pair, two metadata keys and a sigmoid. **A stale note recording why something is
impossible is worse than no note**, and this is the third time this file records that.

Gated: `test_text_encoder` **288/0** (new section 15), `test_encoder_dispatch` **107/0**
over 7,056 cells. Mutation-checked with `CCACHE_DISABLE=1` -- restoring the single-label
argmax fails **5** checks including "AT LEAST ONE literal selects TWO OR MORE pairs",
and dropping `pair_logits` from the finiteness check fails exactly the NaN check (a NaN
never clears a threshold, so without it a pair goes quietly missing from a confident
answer). PyTorch vs sensen through the real GGUF, 24-utterance sweep, 56 literals:
**selected set identical 56/56 on both corpora**, pair logits 3.8e-05 (mortgage) and
2.7e-05 (strategy) RELATIVE -- relative deliberately, because an absolute 1e-3 on a
logit of magnitude 32 is a 4e-5 bound in disguise that tightens as the model grows
confident. `--heads slot_map` keeps the old lossy rewrite for a loader predating the
tensor, and still refuses mortgage by name.

**THE TOKENIZER-AGREEMENT STEP IS NOW WRITTEN AND PASSES, and this paragraph said it was
not.** It read *"NOT proven: a 600-row end-to-end sensen run -- that needs the C++
WordPiece tokenizer driven from the trainer's corpus, which is not written."* The first
half is still true and is now the only thing outstanding; the second half is not -- see
"Three parity gates stand between the encoder and a served answer" below. What remains
unproven is the RPC run itself, not the tokenizer.

### FOUR parity gates stand between the encoder and a served answer

Written 2026-10-02. The encoder's serving path is
`lex -> tokenize -> encode -> mask -> reconstruct`, and **every step of it is a place two
implementations can disagree while both look healthy.** All four are now gated; what is left
is the RPC run itself.

**1. `reconstruct()` in C++ -- 600/600 rows.** `backend/src/modules/encoder_reconstruct.cppm`
(1,438 lines) ports the serving-side arithmetic -- the whole reason the architecture is safe
is that the model never emits a digit, so this one function IS the numeric surface of both
assistants. Gate: `test_encoder_reconstruct_parity` prints one canonical line per row and
`scripts/check_encoder_reconstruct_parity.py` compares it to Python's.

**5,352 decimal values compared: 5,280 EXACT and 72 equal only within one unit in
BigDecimal's last place.** All 72 are ONE field and ONE cause -- `rate`, from a
non-terminating annual/12. Python's `reconstruct()` runs at `getcontext().prec = 60`;
BigDecimal is `Int256`/10^38 and **TRUNCATES**, so the two differ in the tail and nowhere
else. Max difference **6.67e-39**, below the 38th place, against corpus labels that carry
**six**. 34 of the 72 differ from the correctly-ROUNDED 38-place form, which is the
signature of truncation rather than round-to-nearest and is a property of BigDecimal's
division, not of this module.

**The bound is DERIVED, not fitted:** 10^-38 is the smallest value BigDecimal can represent
at all. **Ten ulps still FAILS**, asserted -- the smallest defect that could matter here is a
wrong map, a factor of 12.

**Comparing the decimal TEXT was rejected deliberately**, and the reason is this file's own
rule: `docs/FINANCE_API.md` tells callers to parse money as decimal strings of UNSPECIFIED
length and "do not pin the count", and a consumer test that pinned 18 places is what the
18->38 cutover broke. So the comparison is the same rows, the same KEY SET per row, and per
key the same VALUE -- numerically for decimals, exactly for operation names and convention
booleans, elementwise for arrays.

**COVERAGE IS MEASURED, not assumed:** the 600 rows exercise **28 of 28 operations, 109 of
109 (slot, map) pairs, 116 fields** and all three field kinds (num 4,576 / cat 205 / arr 78),
plus 40 rows whose op is `<NONE>` and whose null params agree on both sides. No map in the
schema is silently unexercised.

**The oracle is CONTROLLED before anything is compared.**
`agent/train/make_reconstruct_parity_fixture.py` asserts Python's `reconstruct()` on the GOLD
pairs reproduces the GOLD params on all 600 rows and REFUSES otherwise -- a fixture that
cannot reproduce its own gold would make a correct C++ look broken, or a broken one look
correct. It also refuses a 0-row run by name, because this session produced a corpus gate
reporting "0 changed" having lexed **0 segments** (the JSONL key is `conversations`, not
`messages`).

Mutation-checked with `CCACHE_DISABLE=1`: dividing by 10 instead of 12 in the M3
annual->per-period map gives **112** differing rows, all `rate`, residuals ~1e-3 -- 35 orders
above the ulp bound. With /10 the division TERMINATES, so that arm reports 5,240 EXACT and
**0** within-ulp, independently confirming the 72 are the /12 tail rather than slack in the
gate. Comparator self-test **13/0**.

**2. The WordPiece tokenizer -- 754/754 utterances, ids AND spans.**
`test_encoder_tokenizer_parity` against `scripts/check_encoder_tokenizer_parity.py`, on the
754 user turns of the 600-row holdout (28,303 tokens).

**THE TOKENIZER NOW TRAVELS INSIDE THE GGUF, and `Tokenizer::fromParser` REFUSED to load one
until this change.** Its own refusal said a WordPiece vocabulary "is loaded from its
vocab.txt with Tokenizer::fromVocabTxt" -- which was the only route. A `vocab.txt` beside a
GGUF is a second artefact with its own path, its own checksum and nothing binding it to the
weights, and **in a BERT vocabulary the token id IS the line number**, so one inserted line
renumbers every token after it and the engine embeds the wrong rows with nothing erroring.
Same reasoning as carrying `schema_json` in-file. `fromVocabTxt`'s body was factored into
`Tokenizer::buildWordPiece` so the two SOURCES share one implementation and every refusal in
it holds on both paths.

**THE NORMALISER IS THE HALF A `vocab.txt` CANNOT CARRY, and two of sensen's defaults
disagree with this trainer:**

| | sensen default | the trainer |
| --- | --- | --- |
| `tokenize_chinese_chars` | **true** | **false** |
| `max_input_chars_per_word` | **100** | **64** |

Neither can bite on an all-ASCII corpus of short words, **which is exactly why it would have
stayed invisible.** A `vocab.txt` expresses a vocabulary and cannot express a normaliser, so
an engine that defaults these is a DIFFERENT tokenizer that loads cleanly and answers with
plausible ids.

**BOTH ROUTES ARE RUN, and that is the point rather than belt-and-braces.** vocab.txt (with
the four values stated in the probe) and the GGUF's own `tokenizer.ggml.*` each score
754/754, and their outputs are **BYTE-IDENTICAL to each other** -- which is what proves the
GGUF carried the normaliser rather than falling back. One route alone would have been
evidence of nothing.

**Mutation arm, and it is the one that proves the new code is live:** a GGUF written from a
checkpoint whose `normalizer.lowercase` is false makes the two routes DIFFER (so the key is
read, not ignored) and the gate report **576 of 754 rows differing**, with the C++ ids
starting `[1, ...]` -- `[UNK]` -- because "Show" with a capital S is absent from an
all-lowercase vocabulary. **178 rows still MATCH** (the already-lowercase utterances) and
offsets still match 754/754, so a normaliser defect breaks 76% of rows and leaves spans
intact: precisely how it would be misread as a model problem.

**CHARACTER OFFSETS AGAINST BYTE OFFSETS, and the gate converts rather than relying on luck.**
HuggingFace reports per-token UNICODE CHARACTER offsets; sensen's `TokenizeResult::offsets`
index a `std::string_view`, i.e. UTF-8 BYTES. Probed concretely on `café 100`: HF puts
`100` at chars 5:8 where the bytes are 6:9. This holdout is **100% ASCII**, so the two
coincide on it -- a measurement about the corpus, not an identity, and a naive comparator
would PASS while comparing two coordinate systems. The comparator converts through the
utterance's own UTF-8 encoding, and its self-test carries a multi-byte row that FAILS without
the conversion. Note the naming hazard: `text_encoder.cppm` spells the type `CharSpan` while
the tokenizer produces bytes.

**The no-text sentinel is asymmetric, deliberately.** HuggingFace spells "no text" as
`(0, 0)`; sensen spells it `TokenSpan::kNone` *specifically because* `(0, 0)` is a zero-width
span AT character 0 that passes a containment test whenever a literal starts there --
`tokenizer.cppm` argues exactly this above the struct. So Python saying `(0, 0)` on a special
is fine and a **C++ `(0, 0)` is a DISAGREEMENT**, and the self-test pins both directions.
Comparator self-test **10/0**.

**A disagreement here is at least LOUD, which is worth knowing before trusting it.**
`tokensInSpan` requires every token overlapping a literal to lie WHOLLY inside it and returns
`TokenStraddlesLiteral` otherwise -- verified in `text_encoder.cppm` rather than taken from a
comment. So an offset-unit mismatch surfaces as a refusal. A wrong token ID does not.

**3. The per-operation pair mask -- `encoder_reconstruct::maskPairsToOperation`.** The schema
admits a **median of 5 pairs of 109** per operation (min 2, max 16), so the mask removes about
95% of the label space once the operation is known. The figure this file records for it --
**600/600 with the mask and 524/600 without, 12.67%** -- was measured in PYTHON against real
model predictions, and is kept separate from the C++ gate below, which is a synthetic
injection. Do not add them together or quote one as the other.

**THE FIRST VERSION OF THE C++ GATE MEASURED NOTHING, and reading its zero as "the mask is
redundant" would have been the wrong conclusion from a correct number.** It planted the
lowest GLOBALLY inadmissible pair id in every literal and changed **not one byte of 600
rows** -- because `reconstruct` already discards a pair whose SLOT is not a field of the named
operation, so a globally-inadmissible pair is harmless by construction.

What `op_pairs` actually restricts, measured on the schema rather than assumed: it is a strict
SUBSET of "every pair whose slot the operation has" in **19 of 28** operations -- the same
field with a MAP never observed for that operation. `ComputeRate` admits 3 of the 7 pairs on
its own fields; `ComputePeriods` 3 of 8. **That** is the distractor `reconstruct` acts on,
because the slot survives the field filter and only the map is wrong.

| | no `--mask` | `--mask` |
| --- | --- | --- |
| plain fixture | 0 differing | **0 differing** |
| same-slot wrong-map distractor | **123 differing** | **0 differing** |

**The top-right cell is the positive control**, and without it "the mask fixed the injected
rows" is equally consistent with a mask that drops everything. The arm reports its own reach
rather than letting a smaller number read as a pass: the distractor is plantable in **370**
rows and **230** admit no such pair at all (their `op_pairs` already equals every pair on
their own fields). Of the 370, 123 changed -- on the rest `reconstruct`'s arbitration still
resolved to the correct pair.

**IT IS NOT IN sensen, by design.** `text_encoder.cppm` decodes the pair head mask-free,
matching the trainer -- `encoder_model.py` applies no mask and says masks are the CALLER's.

**AN INTERSECTION IS EXACTLY MASK-THEN-THRESHOLD, which is why no second `sigmoid` appears.**
The pair head is MULTI-LABEL: an independent sigmoid per pair with no softmax coupling them,
so masking a logit to -inf cannot change any other pair's probability and a masked pair can
never clear the threshold. Intersecting the set sensen already selected with the admissible
set is therefore bit-for-bit what masking first would give, and nothing has to keep a copy of
`sigmoid` in step with text_encoder's.

An operation the schema does not describe is **REFUSED**, not passed through unmasked:
admitting all 109 would silently reinstate the 12.67% the function exists to remove.

**THE LITERAL TAG IS UNUSED AT SERVING TIME, measured rather than read, and it retires a gap I
was about to record as a blocker.** The deployed `LiteralTag` has six values
(`Untagged, Money, Percent, Years, Months, Days`) against the trainer's eight (`weeks` and
`quarters` absent), which looks like a model-input mismatch -- `n_tags: 8`. It is not one:
`--servable` sets `lit_features=False`, so the tag and magnitude embeddings do not exist in
the shipping model, and `reconstruct()` applies a map **by NAME**
(`UNARY_FN[name](lit["value"])`) -- the tag predicate in `MAPS` gates CANDIDATE GENERATION
during training only. Rewriting all **3,381** literal tags in the fixture to `bare` leaves
both sides byte-identical: Python tagged against Python tag-stripped is BYTE-IDENTICAL, and
C++ on the tag-stripped fixture still matches Python 600/600. So what the engine's lexer must
reproduce is a literal's **SPAN**, its **VALUE** and its **ORDER** -- not the taxonomy.

**4. The LEXER -- 754/754 utterances, 3,381 literals, and the DEPLOYED one already agrees.**
`test_encoder_lexer_parity` against `scripts/check_encoder_lexer_parity.py`. The pair head is
indexed **BY LITERAL POSITION**, so the engine's literal list must agree with the trainer's
index for index or the model's prediction is applied to a different number. Zero mismatches on
order, count, span and value.

**This was the gap expected to be the largest and it was already closed**, which is worth
stating because the reasoning that predicted otherwise looked sound: `LiteralTag` has SIX
values (`Untagged, Money, Percent, Years, Months, Days`) against the trainer's EIGHT, and
`NumericLiteral` keeps a k/m suffix in a separate `scale` where the trainer bakes it into the
value. Both turn out to be CONVERSIONS rather than disagreements -- the comparison multiplies
by `scale`, and the tag is provably unused at serving time.

**THE ZERO TAG DIVERGENCES ARE A PROPERTY OF THE CORPUS, NOT OF THE TWO LEXERS, and the
evidence file says so rather than letting the number imply otherwise.** The holdout's tag
histogram is money 1,708 / percent 939 / years 499 / bare 120 / months 58 / days 57 and
**weeks 0, quarters 0** -- exactly the two the deployed enum lacks, so the corpus cannot
exhibit the divergence. On a constructed `"6 weeks ... 3 quarters at 5.5%"` the deployed lexer
answers `Untagged` where the trainer answers `weeks`/`quarters`, while the spans and values
still agree. Same lesson this file records against strategy's 100%: **a corpus that cannot
exhibit a failure is not a control for it.** It is harmless today only because the tag is
unused; the comparator therefore COUNTS a tag divergence and does not fail on one, and its
self-test asserts that, so a later reader cannot "tighten" it into a refusal.

Comparator self-test **9/0**, including that a dropped `scale` is caught (250 against
250,000) -- without which the suffix conversion would be an assumption rather than a check.

### The CPU path is COMPLETE: 600/600 served through the real C++ chain, 837 utterances/s

`backend/src/modules/encoder_assistant.cppm` chains the four gated pieces --
`lex -> tokenize -> encode -> mask -> reconstruct` -- and `test_encoder_assistant_probe` runs
the whole thing over the 600-row holdout from the model's OWN predictions rather than a
fixture. Scored by the same comparator that gated `reconstruct` against Python, so the scoring
rule is not a new one:

```
rows: 600   rows differing: 0
decimal values compared: 5352  (5280 EXACT, 72 within one BigDecimal ulp of 1e-38)
600 utterances, 0 errored, 40 answered <NONE> -- matching the gold's 40 null-params rows
```

**Throughput, CPU: 730 / 717 / 716 ms for 600 utterances across three runs = 821.9 / 836.8 /
838.0 per second, median 836.8, about 1.2 ms each.** Three runs because this file has already
paid for an n=1 performance claim, and the binary's mtime was checked against its source
because it has also paid for a stale one. **It is NOT comparable to the deployed Qwen3's
2.18 s `ParseOperation`:** that figure includes network, TLS, Envoy and gRPC framing, ~71 ms of
which no model change touches, and this probe has none of them.

**THE CONVENTION HEAD WAS MISSING ENTIRELY and is the reason this needed a sensen change.** The
five convention classifiers were exported nowhere and `text_encoder.cppm` had no place for
them. Measured cost of their absence: **49 of 600 rows (8.17%)** -- and NOT the 123 rows that
carry a convention value, because the schema's `const_default` already supplies the
conventional one for 74 of them. Quoting 123 would have overstated it 2.5x.

They are **ONE tensor**, `encoder.convention.{weight,bias}` of width 13, because all five read
the SAME pooled vector the operation head reads -- five heads of widths 2/2/3/2/4 and one of
width 13 are the same arithmetic. The per-field slice boundaries are `conv_vocab` in the
SCHEMA and deliberately not in sensen: the encoder emits the logits FLAT and the caller
slices, the same split that leaves the pair mask to the caller. The exporter asserts the head's
widths against `conv_vocab`, because a disagreement reads one field's logits as another's and
produces a plausible convention value.

**TWO DEFECTS THE RUN FOUND THAT ALL FOUR FIXTURE GATES MISSED.** Both were mine.

1. **A reference bound to a temporary, segfaulting two rows in.**
   `FieldValue::as_array()` returns `std::optional<std::span<const BigDecimal>>` BY VALUE, so
   `const auto& v = *fval.as_array()` referenced into an optional that died at the end of the
   statement. It crashed inside `BigDecimal::to_string()` on the first array-valued row. The
   reconstruct fixture probe took the span BY VALUE and so could never hit it.

2. **sensen's WordPiece does not pre-match special tokens in TEXT, and HuggingFace does.** The
   trainer joins multi-turn rows with the literal string `" [SEP] "`, and HuggingFace matches
   added tokens with a trie BEFORE WordPiece, giving the single id 3. sensen splits it into
   `"["`, `"sep"`, `"]"` = ids 28, 130, 29. **Of the 600 RENDERED holdout utterances, 154
   contain a literal `[SEP]` and ALL 154 tokenized differently.**

   **IT WAS INVISIBLE TO THE TOKENIZER GATE, and that is the part to keep.** That gate scored
   754/754 on ids AND spans -- over the USER TURNS, which contain no `[SEP]` at all. **A
   corpus that cannot exhibit a failure is not a control for it**, and this is the THIRD
   instance of that shape in one day: strategy's 100% could not show the single-label ceiling,
   and the holdout has no `weeks`/`quarters` literal to show the six-against-eight tag gap.

   **IT COST EXACTLY ONE ROW OF 600 BEFORE THE FIX, WHICH IS NOT REASSURANCE.** Only row 227
   changed answer, losing `annual_rate` on *"Amortize $1,131,700 at 5.88% over 30-year. [SEP]
   [SEP] what if the rate is 6.38% instead?"*. The literal SPANS survive the mangling, so the
   extra tokens are usually noise the model shrugs off. A 599/600 resting on a tokenizer that
   disagrees on a quarter of its inputs is luck, and was not quoted as a result.

   **Fixed in the CALLER, not in sensen.** `tokenize_with_specials` splits on the marker,
   tokenizes each segment unframed, shifts every offset into the whole utterance's coordinates,
   and emits the sep id with the span of the five characters it was written as -- verified
   against the trainer, which gives (43,48) and (50,55) on row 227 while `[CLS]` and the final
   `[SEP]` carry (0,0). The real service receives its turns in SEPARATE `ParseRequest` fields,
   so segment boundaries are something it KNOWS rather than recovers from text, and a
   general-purpose tokenizer stays free of one corpus's rendering convention.

   **STILL OPEN:** `test_encoder_tokenizer_parity` exercises sensen's RAW `encode` and so still
   reports 154 differing rows on the rendered text. That is correct -- it measures sensen,
   which makes no claim to HuggingFace's prematching. Teaching sensen to prematch would make
   both agree and would remove the trap for the next caller; it is not done.

### IT IS SERVED THROUGH `ParseOperation`: 560/560, backend=sensen device=cpu

`MORTGAGE_ASSISTANT_BACKEND = qwen3 (default) | encoder`, with the encoder reading its own
`MORTGAGE_ENCODER_PATH`, which deliberately does NOT fall back to `MORTGAGE_MODEL_PATH` --
that names the DECODER's weights. An unrecognised value STOPS THE PROCESS rather than reading
as the default, and the parsed value is LOGGED: the `MORTGAGE_WEIGHT_STORE` rule, and the
`MORTGAGE_RESTRICTED_PROJECTION` one, where a case-sensitive compare read `False` and `OFF`
as ON. Asked for the encoder and unable to load it, the assistant is UNAVAILABLE and is NOT
served by Qwen3 instead -- the `ASSISTANT_BACKEND=llamacpp` rule.

**THE ENCODER REPLACES THE MODEL, NOT THE SERVING LAYER.** `action_generate` writes the chain's
answer into `ctx->model_text` in the same `<params>...</params>` shape the decoder emits and
returns, so `interpret_model_output` and everything below it is LITERALLY THE SAME CODE on both
backends: the raw-output log line, the unknown-key rejection, the per-operation field drops,
the verifier's five gates, `refine_unstated`'s clarifying questions, the derivation layer.
`<NONE>` is rendered as NO params block, because that is what the decoder produces when it will
not name a calculation.

Boot, with one engine asserted on `:50051` and 0 `[ERROR]`:

```
Mortgage assistant backend: MORTGAGE_ASSISTANT_BACKEND=encoder
Mortgage ENCODER assistant ready: backend=sensen device=cpu, 29 operations,
  109 (slot,map) pairs, 5 convention fields, vocab 2694
Mortgage assistant model is LOADED
```

```
rows with gold params : 560     served and equal to gold : 524 (93.57%)
                                served and differing     : 36
                                refused or clarified     : 0
rows whose gold is prose: 40 -> 34 clarifications, 6 refusals
600 rows in 1.0 s through the RPC = about 2 ms per row
```

**ALL 36 DISAGREEMENTS ARE THE SERVICE'S OWN DOCUMENTED TRANSFORMATIONS**, so 560/560 are
served as this service intends -- 13 `ComputeDepreciation` inert-field drops and 23 TVM payment
sign flips (11 `ComputeRate`, 12 `ComputePeriods`). Verified on one row of each rather than
assumed: row 13 is `STRAIGHT_LINE` and the dropped fields are `factor, period,
recovery_period, year`, which is EXACTLY `kVariantInertFields`' four entries for
`STRAIGHT_LINE`; row 11 served `payment = -7899.07` against gold `7899.07` with every other
field identical, which is `tvm_payment_needs_sign_flip` applied to the outgoing params and is
what makes the call answerable at all, since the engine refuses a same-signed pair.
`gold_as_served()` models some service transformations and not these two.

**THREE MEASUREMENT DEFECTS ON THE WAY TO THAT NUMBER, and each one looked like the model.**

1. **Every row refused "not available right now" while the banner said LOADED.** `available()`
   and `local_model_loaded()` answer DIFFERENT questions -- this file says so, and only the
   second had been taught about the encoder. A health signal from the wrong layer, the class
   this file records against `last_applied`, the LIVE badge and Railway's SUCCESS.

2. **Then 13 of 560, and the 13 were the tell.** `periods: expected a whole number`:
   `Kind::Int` wants a JSON NUMBER and `Kind::Decimal` a JSON STRING, and the first renderer
   emitted everything as a string. The only operations that passed were the three whose fields
   are all arrays and decimals. **A uniform rendering looked right and was wrong for every
   shape that needed otherwise.** The JSON type of a field is a fact about `finance.proto`, so
   the renderer belongs in the service, which owns that table. Trailing zeros are trimmed
   there too: `BigDecimal::to_string()` emits 38 places and `mv::Decimal::kPlaces` is **15**,
   so a 38-place string is wider than the thing that has to parse it. The non-terminating
   annual/12 rates truncate to 15 -- still more than double the SIX the corpus rounds them to.

3. **0/78 on `ComputeAmortization` from `eval_grpc_mortgage.py` while a hand-made RPC call on a
   `ComputeAmortization` utterance returned perfect params.** That harness compares with dict
   EQUALITY against the corpus's own text, so gold `"740700.00"` against a computed `"740700"`
   is the same number and a failed string compare. Correct for a DECODER that echoes the
   corpus; wrong for a model that COMPUTES -- and `docs/FINANCE_API.md` tells callers not to
   pin the digit count. **This is the FOURTH time this file records a low score that described
   the harness** (the `llama-cli` phantom, the bf16-vs-Q8_0 gap, `phrase_money`'s impossible
   labels, and now string equality against a computed value). Rescored on VALUES with the
   trainer's own `at_label_precision`, because the corpus rounds a per-period rate to six
   places and the encoder computes fifteen, so an exact compare reports the MORE PRECISE
   answer as the failure -- a gap this file predicted before any of it was built.

**NOT MEASURED: the multi-turn ASKING flow.** `asked-when-ambiguous` reads 0/86 and that figure
means nothing here: the scoring script sends the trainer's RENDERED text, which already contains
every turn, so there is nothing left to ask about. Testing ask -> answer -> parse needs the
harness's two-call protocol with `prior_question` echoed back. The encoder cannot ask a question
itself -- `refine_unstated` in the serving layer is what asks, and whether it still does on this
path is UNTESTED.

### The deployed encoders did NOT use `INFERENCE_QUEUE=sgee` until 2026-10-07

Everything in the next section is true of the encoders as deployed, and one thing the boot banner
implied was not: `INFERENCE_QUEUE=sgee` was set and the encoders ran in-process regardless. They go
through the queue now, with a bound, at a measured cost -- see "The ENCODERS now go THROUGH the queue"
under "SGEE queue cluster", including the table that says what that costs at the deployed heartbeat.

### BOTH ENCODERS ARE DEPLOYED AND THE DECODERS ARE GONE, and the strategy one was refusing 1 row in 3

**MEASURED 2026-10-10: ONLY THE STRATEGY ENCODER IS ON THIS ENGINE, and the
`railway ssh` line below no longer answers what it claims.** The mortgage
surface left this engine (see the MOVED note under "gRPC Surface"), so run
against `options-calculator-backend` today it reports
`/app/model/mortgage-encoder.gguf: No such file or directory` and
`/app/model` holds exactly one file:

```
railway ssh --service options-calculator-backend -- ls -la /app/model
-rw-r--r-- 1 root root 2796448 Oct 10 21:50 strategy-encoder.gguf
abd40b21e4971c2d27700cf1fd468c4c4934c2b2fdc32edf7b8b5685f74c2f84   <- unchanged
```

**`40b4e420...` IS HISTORY AND IS NOT THE MORTGAGE ENCODER ANYWHERE TODAY.** The
surface runs as `mfv-assistant`, and measured there the same day it serves the
**v5e** encoder:

```
railway ssh --service mfv-assistant -- sha256sum /app/model/mortgage-encoder.gguf
b03dcdeff5da7c18d0e0871457d54ef1a9e41b674fe9e3af496f2bb2af3434db
```

`nest-egg-loan` owns that record and already states the ambiguity in as many
words -- `RAILWAY_DEPLOY.md` tells its reader to take `MORTGAGE_ENCODER_SHA256`
from the live service rather than a local file *because* its own records name
two encoders, v5e `b03dcdef...` and this section's `40b4e420...`. Three session
logs there name `b03dcdef` as the deployed one. Do not quote `40b4e420` to
verify anything.

**AND THIS TREE STILL HOLDS A `mortgage-encoder.gguf` THAT MATCHES NEITHER.**
`backend/models/mortgage-encoder.gguf` is `2d5beb8c197c9b37...`, dated
2026-10-04 -- not this section's `40b4e420`, not production's `b03dcdef`. It is
gitignored, so nothing in the build or the upload reaches it (`.railwayignore`
excludes every `.gguf`) and it is inert where it sits. It is **deliberately not
deleted**, for the reason the four decoder GGUFs above are not: a quantised file
on this host may be its only copy. Treat the NAME as a trap rather than an
identifier -- a third artefact under the filename of a model two other places
record differently, which is the stale-recorded-sha defect this file has now
paid for twice.


Deployed 2026-10-03, deployment `f41229ab`. `/app/model/` now holds EXACTLY the two
encoders and neither 639 MB decoder:

```
railway ssh -- sh -c 'for f in /app/model/*.gguf; do sha256sum $f; done'
40b4e4202761b10628f8bf92ebeed30551d433390a80471eab2a1268dc21f8ae  mortgage-encoder.gguf
abd40b21e4971c2d27700cf1fd468c4c4934c2b2fdc32edf7b8b5685f74c2f84  strategy-encoder.gguf
```

Both shas are the files measured at 560/560 and 1427/1427. `MORTGAGE_ASSISTANT_BACKEND`
and `ASSISTANT_MODEL` are both `encoder`; `MODEL_URL`, `MODEL_SHA256`,
`MORTGAGE_MODEL_URL` and `MORTGAGE_MODEL_SHA256` are DELETED. Cutover: 4
`ENCODER assistant ready` (2 replicas x 2 assistants), 4 `model is LOADED`, 2
`SIMD: runtime tier`, 0 `[ERROR`, 0 `[WARN ]` against a 36-line positive control on
that pattern family.

**THE RAM SAVING COMES FROM THE BACKEND FLAGS, NOT FROM DELETING THE FILES, and
that distinction is the whole cost story.** 94% of the Railway bill is RAM. Each
worker constructor RETURNS before touching the decoder when its backend is
`encoder` (`mortgage_assistant_service.cpp:1419-1442`, `assistant_service.cpp:1546-1569`),
so the 2 x 639 MB were never resident once the flags were set -- clearing the URLs
removes them from the IMAGE and from disk, not from memory. An engine serving both
encoders measures **60.4 MB RSS** against ~2,942 MB with the two decoders loaded.
State which one a change buys; they are billed differently.

**`model is LOADED` STILL COUNTS CORRECTLY FOR AN ENCODER, and a first reading of
this said otherwise.** That banner is keyed on `local_model_loaded()` -- "are the
weights in THIS process" -- which was deliberately taught about the encoder, so it
fires 4 times here and the documented cutover check never broke. What it cannot do
is say WHICH model answered, so `scripts/railway_deploy.sh` now prints a second
check (`grep 'assistant ready'`) beside it. Do not "fix" the count check.

**`.dockerignore`'s `!backend/models/*.gguf` IS NARROWED TO `*-encoder*.gguf`, and
its scope is a LOCAL `docker build` only.** Four 639 MB mortgage decoders had
accumulated in `backend/models/` (v2, v18, v19, v20) = 2.4 GB. A first reading of
this said every deploy shipped them; it did not. `.railwayignore` carries its own
`**/*.gguf` at line 115, so the uploaded tar contains NO `.gguf` at all -- measured
on BOTH of `railway_deploy.sh`'s tar arms, where the only member under
`backend/models/` is `.gitkeep`. The staged branches in `backend/Dockerfile` have
therefore never fired on Railway; both encoders arrive from `*_ENCODER_URL`. The
four files are NOT deleted -- they are the only copies of those GGUFs on this host,
since `model-archive/` holds the bf16 safetensors rather than the quantised files.

**THE CONVENTION HEADS WERE DECODED UNMASKED, and it cost 45 of 300 served rows.**
The per-literal pair head got its per-operation mask on 2026-10-02; the per-field
CONVENTION heads did not, because they are decoded in a different file.
`encoder_assistant.cpp` referenced `conv_op_mask` **ZERO times** while the schema
had carried it the whole time, so every convention field was a raw argmax over its
full class list. Measured through the real `ParseStrategy` RPC:

| | params | refusals | encode errors | clarifications |
| --- | --- | --- | --- | --- |
| before, 300 rows | 201 | **45** | **33** | 21 |
| after, 300 rows | 276 | 0 | 0 | 24 |
| after, full 1500-row val | **1427, all four fields correct 1427/1427** | 0 | 0 | 73 |

All 45 read `"futures_short" is a futures-only strategy, but asset_class is
"EQUITY"`. strategy's `asset_class` admits exactly {FUTURES} for the eight
futures-only operations; the unmasked argmax preferred EQUITY, so GP-ARA correctly
refused a self-contradictory parse **the model had never made**.

**THE MODEL WAS NEVER THE PROBLEM, and the figure that proves it is the trainer's
own.** `final.conv_acc.asset_class` is `[1.0, 1496]` on a val sha byte-identical to
the one on disk, because `train_encoder.py`'s `evaluate` masks conv logits by the
operation before the argmax and the serving layer did not. PyTorch and C++ agree
row for row on the failing utterances -- `nq` -> QQQ/EQUITY in both -- so a
PyTorch/C++ comparison alone would have cleared the serving layer wrongly. The
aggregate 99.88% probe figure was also read, early and wrongly, as proving a
serving divergence for this class; it is measured on a different 852-row probe set.

**THE REPAIR IS ONE OBJECT, NOT ONE INSTANCE.** `encoder_reconstruct::OperationDecode`
is a fluent decode bound to one (schema, operation):

```cpp
const auto decode = OperationDecode::of(schema_).forOperation(op);
decode.conventionClasses(out->convention_logits);   // masked argmax per field
decode.admissiblePairs(selected);                   // set intersection
```

Both heads go through it, so a third head cannot be added while forgetting the mask
-- there is nowhere else to add it. That is "sweep the class, not the instance" at
register level.

**MASKING IS EXACT FOR BOTH HEADS FOR TWO DIFFERENT REASONS**, and neither needs a
second copy of an activation that could drift from `text_encoder.cppm`'s: the pair
head is MULTI-LABEL, so mask-then-threshold IS a set intersection; a convention head
is SINGLE-LABEL and **argmax is invariant to softmax's normalisation**, so an argmax
over the admissible SUBSET is bit-for-bit the argmax of -inf-masked logits.
Admissible ids are visited ASCENDING so a tie takes the lowest, which is what
`torch.argmax`, `std::ranges::max_element` and sensen's `argmaxIndex` all do.

**A FIELD WITH NO MASK ENTRY IS OMITTED, NOT GUESSED**, and that is measured: the
mortgage schema has 135 (field, operation) pairs with no entry and for **ZERO** of
them does `op_fields` name the field, so the operation does not take it and
`reconstruct()` would discard any value decoded for it. Omitting is provably
identical to the previous behaviour there. An operation the schema does not describe
is REFUSED, never decoded unmasked.

**WHY MORTGAGE'S 560/560 WAS NOT A CONTROL FOR THIS -- the fifth instance in one day
of a corpus that cannot exhibit a failure being read as one.** Measured on both
schemas: strategy's `asset_class` admits 1 class for 8 operations and 2 of 3 for the
other 39, so the mask ALWAYS constrains; `symbol` admits 2 of 20 for those same 8.
Every mask the MORTGAGE schema carries is FULL for the single operation that has an
entry, so applying it or not is provably identical there. Mortgage served 560/560
through this code with the defect present, and still does after the fix.

Gated by `test_encoder_operation_decode` (20 checks, registered as
`EncoderOperationDecodeTest`) -- no model, no fixture, no engine, because the rules
are properties of the schema. Mutation-checked with `CCACHE_DISABLE=1`: restoring
the unmasked argmax fails 3 checks including the exact production symptom.
**ctest 149 -> 150 with 2 skipped.**

**A TOKENIZER COARSER THAN THE LEXER IS NOT A BOUNDARY DISAGREEMENT -- the other 33
rows.** sensen's `tokensInSpan` required a token to lie WHOLLY INSIDE the literal,
so it refused the case where ONE token contains the whole literal: a subword
vocabulary that learned `3d`, `10x` and `180d` as units against a lexer that
correctly marks only the digits. 33 of 300 rows died on
`token_straddles_literal: literal 0 [41, 42)` for `... russell etf 3d?`.

It is a TRAIN/SERVE DIVERGENCE, which settles which side moves: the trainer's
`span_to_tokens` selects on pure OVERLAP, so the model was FITTED with that token
pooled in. Classifying every (literal, token) overlap across train+val:

| corpus | token inside literal | **literal inside token** | genuine crossing |
| --- | --- | --- | --- |
| strategy | 18,070 | **3,872** | **0** |
| mortgage | 205,167 | 0 | **0** |

**Zero crossings in either corpus**, so admitting containment is equivalent to the
trainer's rule on every row either model was fitted on while staying strictly
narrower than it. The crossing refusal is retained and is now unreachable from these
corpora -- kept for the reason the `guess` grounding exemption is kept. And mortgage
again could not have caught it: zero containment cases anywhere in its corpus.
`test_text_encoder` 288 -> **295 passed / 0 failed / 3 N/A**; two existing
encode-level checks asserted the rule that changed and were UPDATED rather than
deleted, with a real crossing added beside them. Mutation-checked: restoring
`wholly_inside` fails exactly the four containment checks while both crossing checks
still pass.

**PRODUCTION, measured rather than probed.** Strategy **141/141 = 100.00%** over 150
holdout rows through the JSON transcoder, paced at 8 req/s because Envoy's local
limit is 100 tokens refilling 10/s per replica. The decisive single row:

```
POST /calculator.assistant.StrategyAssistant/ParseStrategy
  {"utterance":"show me a sell futures on nq, 60 days"}
-> {"symbol":"NQ","assetClass":"FUTURES","strategy":"futures_short",
    "expirationDays":60,"quantity":1}
```

which is the exact utterance that returned `asset_class is "EQUITY"` before the
mask fix.

**A THROWAWAY SCORER REPORTED MORTGAGE AT 83.13% AND WAS WRONG, which is worth
recording because the shape recurs.** Its "mismatches" were `payment: -7899.07`
against gold `7899.07` -- the deliberate TVM sign flip -- and `values` arriving as
the string `"[-14500,1400,...]"`, the `map<string,string>` wire flattening. Both are
documented service behaviour that `scripts/score_encoder_served_rpc.py` models and a
quick script does not. **Use the scorer; a second comparison written from memory
measures the harness.** That script now takes `ENCODER_RPC_TARGET` /
`ENCODER_RPC_TLS` / `ENCODER_RPC_KEY` so the SAME scorer can be pointed at
production, and it WAITS OUT a `RESOURCE_EXHAUSTED` using the engine's own
"retry in Ns" hint rather than scoring a quota refusal as a wrong row.

**THE STORED RAILWAY `accessToken` IS A ONE-HOUR TOKEN, and its expiry presents as a
scope problem.** `~/.railway/config.json` carries `user.tokenExpiresAt`; past it,
every GraphQL call -- including `query{ me { email } }` -- answers `Not Authorized`,
which is indistinguishable from the read-scoped-credential story this file already
warns about. Running ANY `railway` CLI command refreshes it on disk; re-read the file
afterwards. This cost a confused detour mid-deploy, with the same query succeeding at
13:5x and failing at 14:01.

### CORRECTION 2026-10-02: BF16 `llq-fused` is NOT bit-identical to the DENSE kernel

The LLQ section above says of the 16-bit tier that its "`llq-fused` arm is ALSO
bit-identical, which the Q8_0 fused arm can never be", on the grounds that
rebuilding a bf16 word from an exponent plane and a raw sign|mantissa plane is
"a BIT JOIN, not arithmetic, so there is no accumulation to reorder and the
fused kernel sums the same floats in the same canonical order as the dense one."

**The first half is right and the second half is wrong, and the difference is
the accumulation ORDER rather than the words.** Measured while making the
encoder's quantisation axis generic: `LlqGemv::runBf16Slice` differs from the
DENSE kernel in **3,395 of 3,968 floats**, largest difference 1.2e-6. It is
bit-identical only to its OWN reference, `runBf16Dense`. The bit join does
reconstruct every bf16 word exactly -- that part was never in doubt -- but
`runBf16`'s canonical summation order is not sensen's dense tile order, and a
reordered sum of identical floats is a different float.

So the claim was true of the VALUES and false of the REDUCTION, which is the
same distinction this file already draws for the Q8_0 fused tier ("the dense
tile keeps an 8-lane FMA accumulator and reduces once at the end, and a
per-block integer total has already thrown the lanes away"). The 16-bit tier was
assumed exempt from that reasoning because its words are exact. Exact words do
not buy an identical sum.

**The gate was NOT relaxed, which is the part that matters.** The encoder serves
BF16 `llq-fused` with a dense-ORDER fused kernel that reads the packed planes
directly, so byte-identity against dense still holds and the assertion stays as
written. `Bf16FusedOrder::Canonical` remains reachable and unused. The cost is
SIMD speed and it is UNMEASURED. The alternative -- keep the canonical kernel
and relax the gate to a tolerance -- was rejected because a tolerance there
cannot tell a reordered sum from a wrong one.

Mutation-checked in the direction that matters: making the BF16 fused tier use
the library's canonical order makes **5,325 of 6,020** floats differ through a
whole encoder forward, and the identity check catches it.

**A SECOND FINDING, and it means the Q8_0 fused tier was never fused for an
encoder.** `llq-fused` at Q8_0 served every `m > 1` call by MATERIALISING, so for
a model that processes all tokens at once it was `llq` under another name --
reading the same bytes as dense plus a decode, which is exactly what this file
says `llq` is and `llq-fused` is not. `GEMM::Q8WeightSource::gemmSlice` closes
it. Q8 fused now differs from dense by at most 3.6e-7, bounded by an elementwise
absolute sum; a first version of that bound used block totals and was violated
by 1.36x, so the bound is derived rather than fitted.

Gated by `test_encoder_quant_matrix` (250 checks) and `test_encoder_dispatch`
(107), both passing under a real `ctest`. The surface is 3 pooling x **4** head x
**14** precision x 3 weight-store x **7** backend x 2 mode = **7,056 cells**, 100
served and 6,956 gaps each carrying the fact that decides it. **It was 3 head /
5,292 / 80 until 2026-10-02**, when `HeadKind::LiteralPair` landed (see the
single-label section below); the axis grew with no rule edit, because `lookup`
tests `head == Classification` rather than enumerating the per-literal kinds. The precision and
backend axes are DERIVED from `QuantPrecision`, `NnBackend`, `QuantCalibBackend`
and `GgufEncodeBackend` by enumerator probing -- clang 23.1.2 has no
`std::meta`, so it reads `__PRETTY_FUNCTION__`. Proven by appending a real
twelfth `QuantPrecision` enumerator to a scratch copy and changing nothing else:
the axis grew 14 -> 15, the surface to 5,670 cells, an independent oracle agreed
on all of them, and the test failed EXACTLY the three checks naming stale
hand-written copies (`kAllQuantCalibPrecisions` 11 against 12, `nn::precisionBits`
11 against 12, and the new member's width). That is the four-tables drift being
caught by construction rather than by memory.

**K-quants cannot be route keys** because they are not `QuantPrecision` members.
The block-alignment refusal is general and is exercised with a forged 256-block
route against a width of 384 -- MiniLM's width, which is the case that would
have exported a corrupt file.

### A NaN narrowed to bf16 or tf32 became Inf or ZERO, in 43 places

Found 2026-10-02 while sweeping the AVX-512 bf16 NaN fix across its siblings --
which is the whole point of the sweep, because the defect was never in one
kernel. **The same six-line round-to-nearest-even narrowing had been copied into
FOURTEEN vector kernels across seven modules**, on top of `float_types.cppm`'s
own, plus a handful of scalars and four CUDA device twins, and **not one had a
correct NaN rule.**

They failed in the two ways one mistake can, and the counts are what identify
which copy you are reading:

| shape | mechanism | NaN patterns lost (of 16,777,214) |
| --- | --- | --- |
| no NaN branch at all (11 vector copies) | the mantissa's rounding carry walks into the exponent | **131,072** each (65,536 -> Inf, 65,536 -> +-0) |
| truncate the non-finite lane instead (`model_converter`'s 3, and TF32 everywhere) | dodges the carry; a NaN whose payload lies wholly in the dropped bits truncates to Inf | **131,070** at bf16, **16,382** at tf32 |

TF32 loses fewer because it drops 13 bits where bf16 drops 16 — the figure is a
property of the width, not of the kernel.

**THE TREE ASSERTED THE CONTRACT IN THREE COMMENTS AND NO IMPLEMENTATION HELD
IT.** `fp32_to_tf32`'s own "Preserve NaN/Inf", `simd.cppm`'s "NaN/Inf are
preserved bit-for-bit and never rounded into a different class", and
`test_float_types`' "TF32: NaN preserved (not -> Inf)". The rule is now what
those sentences always claimed: **a NaN stays a NaN** — sign and top payload
kept, quiet bit forced, the rule `fp32_to_bf16` already applied — and **Inf is
exact**.

**Why it is worse than it looks, and it is the LIVE-badge defect again.** A GEMM
operand that was NaN and became Inf is not an error anyone sees: `Inf * 1` is a
definite Inf, where `NaN * 1` would have poisoned the output visibly. The
narrowing turns a value that announces "no answer" into one that announces a
definite wrong answer. Zero is worse still.

**Why every existing test passed.** `test_float_types` feeds the scalar only the
canonical qNaN `0x7FC00000`, whose quiet bit is ALREADY SET, and its
batch-kernel sweep draws finite exponents only. `test_cpu_bf16_grad_sr` fed the
same single value. **A NaN test that uses one NaN tests one bit pattern of
16,777,214.**

**ONE implementation, and the inventory is the mechanism.** Fixing fourteen
copies separately buys fourteen chances to fix them differently, and the next
copy gets written from whichever one its author happens to open — the
`ALLOWED_OPERATIONS` lesson at register level. So `float_types.cppm` holds the
only arithmetic, every other site calls it, `tools/bf16_narrow_copies.txt` names
each place it is still spelled out with the reason it is allowed to be, and
`tools/check_bf16_narrow_copies.sh` (ctest `policy_bf16_narrow_copies`) fails the
build when a new spelling appears. The three CUDA twins and the Triton port
cannot import the module, so each restates the rule and each is gated separately.

**THE GATES WERE WRITTEN AND NOTHING RAN THEM**, which is
`GroundingCorpusSweepTest` exactly: all four artefacts were left with a hand-off
snippet saying "NOT merged into tests/CMakeLists.txt". They are registered now
(`test_bf16_narrow_sites` x6 arms, `policy_bf16_narrow_copies` + self-test,
`test_bf16_narrow_python`, four CUDA targets). **A gate nothing invokes is not a
gate**, and the snippet was deleted rather than committed, because its own first
sentence had become false.

**What is verified, and what is NOT — this container could not run ctest.**
Verified: the TF32 rule independently re-derived and swept over the whole NaN
band (16,382 -> **0**, Inf exact on both signs, `0x7F800001` -> `0x7FC00000`);
`test_bf16_narrow_python` 9 checks / 0 failures with a positive control (131,070)
and a negative control (the pre-fix arithmetic losing 131,072), skipping parts
2-3 without torch rather than passing vacuously; the policy gate and its
self-test; `float_types.cppm` compiling under clang 23.1.2.
**NOT verified: no ctest run at all.** There is no configured build tree here and
the AVX-512/AMX symbol sets come from a `check_cxx_source_compiles` config header
that needs a full configure, so a hand-built closure cannot reach `sensen.gemm`
with consistent macro state — `test_bf16_narrow_sites.cpp` (43 sites) has never
been compiled or run, nor has the engine's embedded build, which carries **6 of
the 11 modified modules** in `sensen_slim`. The CUDA twins compile only. Treat
that as the standing gap.

**`bench_llq_bf16_order` is registered and has never been run**, so the
`DenseOrder`-vs-`Canonical` cost the LLQ section calls UNMEASURED is still
unmeasured. It refuses `--repeats` under 5, citing this file's own n=1 scar.

## The compile cache earns its place; the DI port split does not, here

Three things were asked for together -- the latest sensen, "warm builds", and DI dynamic
plugin libraries -- to make builds shorter so features land faster. They are one story, and
measurement separated the part that pays from the parts that do not.

**Where the time actually goes.** From this tree's own `.ninja_log`, last entry per output,
7504 s of edge CPU over 9039 outputs: sensen 40.1 %, gRPC/protobuf/abseil 31.3 %, this
engine 14.9 %, SGEE 11.6 %, llama.cpp and ggml 2.1 %. Split by kind instead: `.o` 67.4 %,
`.pcm` 22.9 %, the module-scan and modmap steps under 3 % together. So **71 % is
third-party and sensen code that does not change between builds**, which is what a cache
can hit, and the `.pcm` share is the part ccache cannot touch at all -- the
`CCACHE_DISABLE=1` rule exists because ccache does not hash imported module interfaces.

llama.cpp was expected to be a large cost and is not: 159 s of 7504 s. The "scan steps go
1 -> 486" figure in `backend/CMakeLists.txt` is about SCAN steps, which are cheap. It is
still off in the deployed image (`backend/Dockerfile` passes `-DENABLE_LLAMACPP_BACKEND=OFF`),
so a local build with it on compiles a backend the shipped binary does not contain -- worth
turning off locally for that reason, not for the 2 %.

**What the cache is measured to do.** `-DSENSEN_COMPILE_CACHE=ON`, target `sensen_slim`, two
FRESH build directories on the same source: 73 s wall and 1397 s edge CPU cold, **5 s wall
and 56 s edge CPU warm**, 784 outputs both times. Two directories rather than one rebuild on
purpose -- a second `ninja` in the same directory has nothing to do and would prove nothing;
the claim is that a different ROOT reuses the work. Both `libsensen_slim.a` are byte-identical
(sha256 `6c6267af...`, 33 944 800 bytes), which is `-fdebug-prefix-map` doing its job.

**The doubled launcher, predicted then measured.** `SensenCompileCache.cmake` prepends to
`CMAKE_CXX_COMPILER_LAUNCHER` with no "already in the chain" guard, and sensen's own
CMakeLists includes it again inside `add_subdirectory`. Census of `build.ninja`: 1909 of 4611
compile edges carried the launcher twice, each with its own cache directory, so those TUs were
preprocessed twice and the outer cache keyed on a command line naming the inner tool. Fixed
from this side -- a normal variable hides the cache entry for that scope and below, so sensen's
include short-circuits on its own OFF guard while its targets inherit the single launcher.
After: 4611 of 4611 cached edges carry exactly one. The 82 with none are non-clang C edges,
uncached by design.

**Does it serve a stale module interface?** That is the ccache defect, so it is the thing to
test, and two test designs gave confident wrong answers first. The first discarded ninja's
output, so "object unchanged" could not be told apart from "ninja never re-ran the edge" --
opposite conclusions -- and it demanded that unrelated objects in the same target directory
change; it reported 30 stale objects, all of them the test being wrong. The second mutated
`count()`, which is `constexpr` and which **nothing calls**: a change invisible in object code
says nothing about a cache of object code, and it correctly reported INCONCLUSIVE. The third
mutates a description string inside `kCatalogue` and makes the BMI the positive control,
because the defect is precisely a hit that restores an object WITHOUT writing the BMI. Result:
both `strategy_catalogue.pcm` copies changed, the 3 objects that consume the catalogue were
rebuilt with different bytes, 24 unrelated objects did not move, and reverting restored all 45
artifacts byte-identical. The interface unit's own `.o` does not change, which is correct --
the edited data is `constexpr` consumed by importers, not emitted there -- and that is what
misled the second version.

**Its own event log, 34 129 events: 45.4 % hit, 46.1 % miss-stored, 8.4 % bypass.** The bypass
share is the number to watch: sensen once ran a whole day at 95 % bypass because a flag was
missing from the allowlist, and a speedup measured beside that would have meant nothing. 2846
of the 2871 bypasses here are `unkeyed-bmi`, the conservative path -- a BMI whose sidecar does
not match makes its importer uncacheable rather than assumed equal. They sit in the inner cache
of the doubled chain, so the share should fall now that there is one; that has not been
re-measured, and the 73-to-5 s result was obtained WITH the doubling, so the fix can only help.

**Why the DI port split does not pay in this engine.** sensen's pattern is one thin module per
service interface behind an ABI'd `.so`, refused at configure time by
sensen_feature_check_libs if a feature links the core, and its stated purpose is build time:
"a feature that links the core is a part of it, so an edit to the feature rebuilds the core."
That is a cure for hub modules. sensen has about 1262 module interfaces and named hubs
(`agent_cli.cppm`, `agent_config.cppm`). **This engine has 23 module interfaces under
`backend/src` and a maximum fan-out of 5** (`pg` and `api_key` at 5, `inference_queue` and
`market_data` at 4, everything else 3 or fewer). There is no hub to split, so the pattern
removes no rebuild here. Its real benefit for this engine would be RUNTIME -- swapping an
assistant backend without relinking or redeploying -- which is a different thing from the one
that was asked for, and should be decided on its own merits rather than smuggled in as a
build-time change.

**The sensen pin, and why it moved 19 commits and not 278.** `tools/sensen_slim_closure.py
--check` fails on 259 of the 278 first-parent commits between the old pin and master, run
against sensen itself with no consumer passed; the count grows 4, 7, 13 along the way. The
cause is one shape: the submodule's src/paged_kv_dispatch_pool.cpp imports `sensen.cuda_backend` and
`sensen.cuda_paged_kv` outside any conditional while its whole body is inside
`#ifdef SENSEN_HAS_CUDA`, and an import compiles the module, so a CPU-only consumer cannot
satisfy it. Three more modules fail the same way. The newest green commit is 2b842edd6, and
the 19 commits gained are Metal PLE kernels, the qwen4exp SFT walk and training checkpoint
gates -- none of which this engine uses. **The compile cache exists at the OLD pin too, so the
build-time work never depended on the bump.** The search used a geometric backward probe plus a
binary search inside the bracket rather than `git bisect`, because bisect assumes the property
breaks once and a gate can break and be fixed repeatedly; each commit was judged by its own
checker, since judging an old commit with today's checker measures the checker.

## Brotli CVE-2026-111497: three surfaces, and only one of them apt can fix

An out-of-bounds write in the Brotli DECODER (Ubuntu priority high, USN-8956-1/-2 and USN-8958-1),
fixed upstream in brotli 1.0.10/1.1.1/1.2.1. An earlier pass through this repository turned the
decoder off in cpp-httplib and declined to add an Envoy decompressor filter. On 2026-11-26 the
whole surface was re-derived by measurement, and two of the claims written down the first time
turned out to be wrong.

**The distro fix now exists, and the base pocket still serves the broken version.** Ubuntu noble
carries the fix as `1.1.0-2ubuntu0.1` in noble-updates and noble-security; `noble` itself still
serves the affected `1.1.0-2build2`. Measured in a container: apt-cache policy libbrotli1 lists
both, and a plain apt-get install libbrotli1 today lands `1.1.0-2ubuntu0.1`. So the fix arrives
only while those two pockets are enabled -- a mirror, an archive snapshot or a redirected
sources.list silently downgrades it with no error. Every image that installs a brotli package now
asserts the version instead of assuming it: backend/Dockerfile (both stages),
backend/Dockerfile.queue-node (both stages) and deploy/gateway/Dockerfile. The gate is a FLOOR, so
the next Ubuntu security update needs no edit here, and it counts the packages it compared, because
a gate that found nothing to compare would pass vacuously.

The gate's three controls, built with podman against the real archive:

| Dockerfile | installed | result |
| --- | --- | --- |
| patched | libbrotli1 1.1.0-2ubuntu0.1 | build succeeds |
| nothing brotli | -- | FATAL: "would pass vacuously" |
| `libbrotli1=1.1.0-2build2` pinned on purpose | the affected version | FATAL naming the CVE and both versions |

**The engine has no brotli decoder at all, which is a stronger claim than a patched library.**
`ldd` on the built `calculator_engine` and on `smoke_client` names no libbrotli in either NEEDED
closure (two build directories, measured). `HTTPLIB_USE_BROTLI_IF_AVAILABLE` stays OFF for that
reason and not merely as a stopgap while waiting for a distro patch.

**Envoy carries its own brotli, statically, and no apt update can reach it.** This corrects
backend/envoy.yaml, which said the Envoy binary links libbrotlidec and that libbrotli1 "must stay
in the Dockerfile" because "Envoy needs it to load". Both are false: `ldd` on the binary inside
envoyproxy/envoy:v1.33-latest names no libbrotli, and that image has no libbrotli package installed
at all ("dpkg-query: no packages found matching libbrotli*" -- re-checked on v1.40-latest when the
pin moved, so this is a property of the image family, not of one tag), yet `envoy --mode validate`
ACCEPTS a config whose decompressor_library is
`envoy.extensions.compression.brotli.decompressor.v3.Brotli`. That acceptance is a registry fact
rather than a parse artefact, because the same validation REJECTS a real-but-unregistered type with
"Didn't find a registered implementation" -- the control that makes the OK mean something. So the
decoder is inside the binary. libbrotli1 in the runtime image is therefore vestigial, not
load-bearing; it is kept (and gated) rather than removed, because removing a package is only worth
doing against a built image that is then proven to start.

What keeps that decoder unreachable is the filter list in backend/envoy.yaml: Envoy decompresses a
body solely when the decompressor filter is configured, and none of the six configured filters is
one. Upstream fixed the CVE in Envoy 1.36.12, 1.37.8, 1.38.6, 1.39.3 and 1.40.0; the image was
pinned to 1.33, a branch with no fixed release, so only moving that pin removed the decoder.

### Moving the Envoy pin, and a gate for the brotli apt cannot see

The pin moved from `v1.33-latest` (1.33.14) to `v1.40-latest` (1.40.2) on 2026-11-26. Four things
were measured first, because the pin was not chosen for a feature and the only acceptable outcome
was "nothing else changes".

**The binary still loads on the 24.04 runtime.** This is the property `backend/Dockerfile`'s long comment
exists for: Envoy is copied into an Ubuntu 24.04 runtime, so an Envoy wanting a newer glibc would
not load at all. All four candidates need at most `GLIBC_2.30` and name the same five libraries
(libm, librt, libdl, libpthread, libc) -- so the compatibility argument is untouched by the bump.
The Envoy image is still built on Ubuntu 22.04 at 1.40, the same as at 1.33, so that part of the
comment needed only a version number.

**The configuration that actually runs validates, not just the file in the repo.** `backend/start.sh` copies
`backend/envoy.yaml` and appends a native-gRPC listener at container start, so validating the checked-in file
alone proves less than it appears to. The listener text was sliced out of `backend/start.sh` by line range
rather than retyped, and both arms were built: plaintext, and TLS with a throwaway certificate
(Envoy opens the files a DownstreamTlsContext names while validating, so placeholder paths cannot
check that arm). 12 of 12 arms report `OK` -- three configs across v1.33, v1.36, v1.39 and v1.40.

**Two defects in the harness itself, both of the kind that produces a confident wrong answer:**

  1. The verdict grep was `configuration OK`, and Envoy prints `configuration '<path>' OK`. The
     path sits in the middle, so the predicate never matched and all 12 arms read as REJECTED while
     their last line said OK. The positive control "passed" for the same reason, which is worse:
     anything that fails to match reads as a rejection, so the control could not discriminate.
  2. The control plant was anchored on a 14-space filter entry when the filters are indented 16.
     A substring search matches that anyway, so the plant landed mid-line and Envoy rejected it for
     broken YAML -- the gate proved it could reject malformed indentation, not an unresolvable
     extension type. Re-anchored with a leading newline and the exact indent, it is rejected with
     "could not find @type '...brotli.decompressor.v3.NotAThing'", which is the type-resolution
     path the surrounding claim actually rests on.

**The pin is now asserted at build time, with a per-branch floor table.** A single floor cannot
express this CVE: 1.39.6 is fixed and 1.40.0 is fixed, but 1.39.6 < 1.40.0, so one number would
reject a patched image. The gate therefore maps 1.36 to 1.36.12, 1.37 to 1.37.8, 1.38 to 1.38.6,
1.39 to 1.39.3, anything 1.40 or newer to 1.40.0, and fails outright on any branch below 1.36,
which has no fixed release to compare against. An unparseable version fails too, since a gate that
cannot read a version would otherwise pass on an empty string.

It was exercised against 14 version strings inside the same ubuntu:24.04 the gate runs in -- the
first run was against this Fedora box, which has no `dpkg`, so every arm reported the missing tool
instead of a verdict. 1.36.13, 1.37.8, 1.38.6, 1.39.6, 1.40.0, 1.40.2 and 1.41.0 pass; 1.33.14,
1.35.9, 1.36.11, 1.37.7, 1.39.2, `""` and `"nonsense"` fail. Then the block was built for real:
"brotli gate [envoy]: 1.40.2 (floor 1.40.0)" with the new pin, and with the tag reverted to
`v1.33-latest` the build FAILS with "1.33.14 is on a branch with NO CVE-2026-111497 fix". The gate
is load-bearing, not decorative.

### The cutover, and how the live binary was identified without a version string

Deployment `b2c4e7de-e230-4e3a-822e-b025b4d3a78a`, SUCCESS, booted 17:44:10Z on 2026-11-26.

**Envoy does not log its version at info**, so the deployment log cannot be grepped for 1.40.2 and
the build log the CLI returns is truncated to the last six stage-2 steps, which excludes the gate.
The live binary was identified from its extension registry instead: `envoy.clusters.mcp_multicluster`,
`envoy.clusters.reverse_connection`, `envoy.clusters.dynamic_modules` and
`envoy.tls.upstream_certificate_mappers` each appear in the 1.40 binary's strings, in NONE of the
1.33 binary's, and twice in the production log -- once per replica. The 1.33 image printed its
registry from "source/server/server.cc:434"; this one prints from "server.cc:463", ":465" and ":467".

Cutover, each zero carrying a control that matched:

| check | result |
| --- | --- |
| `Starting Container` | 2 (numReplicas 2, no crash loop) |
| `model is LOADED` | 2, at 17:44:10.588 and 17:44:11.633 |
| which model answered | 2x "Strategy ENCODER assistant ready: backend=sensen device=cpu, 48 operations ... vocab 689" |
| engine family `[ERROR` | 0, control `[INFO` = 30 |
| engine family `[WARN ]` | 0 |
| Envoy family "][error][" / "][critical][" | 0 and 0, controls "][warning][" = 24 and "][info][" = 256 |

Then the runtime behaviour static validation cannot reach, all three services on the one port:

| surface | result |
| --- | --- |
| gRPC-Web `CalculateStrategy` (`scripts/probe_live_engine.py` with `--skip-pro`) | LIVE (REDUCED), exit 0; dividend yield moves delta 54.72 -> 51.45 |
| JSON transcoder, same method | 200, 23,529 bytes, 18 top-level fields |
| the numbers, derived independently | `breakEven` 727.95 = strike 717 + premium 10.95; `maxLoss` -1095 = 10.95 x 100; `curveDaysToExpiration` 30 present |
| `sensen.finance.Finance/ComputePayment` | 200, `-2997.75262576376197295730621842237957518615` against a closed-form 2997.7526257637846 -- agreeing to 12 significant figures, the 38-place decimal being the more precise of the two |
| `StrategyAssistant/ParseStrategy`, anonymous | 403 code 7 with the engine's own Pro-gate text, so `convert_grpc_status` still turns a gRPC refusal into JSON |
| CORS preflight | 200 with all five access-control headers, so the deprecated `VirtualHost.cors` still FUNCTIONS on 1.40 |
| `/healthz` and `GET /` | 200 and 404, both by construction |
| native gRPC listener via the TCP proxy | TLS 1.3, ALPN negotiates `h2`, CN grpc-native.optionsandfuturescalculator.com -- the TLS arm validated statically, now confirmed at runtime |

**A correction to the paragraph this replaced**, which said "two deprecation warnings". There are
five: `Admin.access_log_path`, `Cluster.http2_protocol_options`, `VirtualHost.cors`,
`FileAccessLog.format` and `RegexMatcher.google_re2`. The set is byte-identical on v1.33-latest, on
v1.40-latest and in the production log, so the substantive claim holds in a stronger form than it
was stated: the bump introduces NONE of them. The migration they will eventually force is a
separate change.

This box needs nothing: Fedora 43 ships brotli 1.2.1, which is fixed. The frontend has no brotli
dependency (zero matches in package.json and package-lock.json).

## §179 and bonus depreciation: a discovered DI plugin, and why a figure is a LIST of authorities

The engine answers `ComputeSection179Election` without containing a single statutory constant. The
rules arrive at run time from a shared object under `lib/sensen/depreciation`, discovered by its
manifest; `backend/src/modules/depreciation_rule_port.cppm` is the only thing
`calculator_engine` links, and `backend/src/depreciation_plugins/section179_us_federal` is the only
thing that knows what the figures are. Adding a tax year is a manifest edit and a restart.

The shape is deliberately `SensenLogicPlugin.cmake`'s: the same `lib/sensen/<family>` layout, the
same ABI/build-id/register handshake, the same manifest beside the library, the same glob so a new
jurisdiction edits no existing build file. One plugin mechanism in a process means one set of ways
to fail.

### Feature discovery is a mechanism, not a label

`availableFeatures()` answers "what can this build compute" without computing anything, and
`GetDepreciationCapabilities` puts that on the wire so a front end can hide a control instead of
offering one that errors. The loader **refuses a plugin whose manifest and code disagree** about
its features: a manifest that over-claims is worse than no manifest, because a feature advertised
and unimplemented stops the caller asking.

`ruleSetFor` takes the tax year AND the features the caller needs, which is what makes the §179(b)(5)
cap safe to add. A heavy SUV request names `suv_section_179_cap`, so a rule set that models the GVWR
exemption and not the cap cannot answer it — and the difference between those two rule sets on a
$90,000 vehicle is $58,700 of §179 that is not allowable.

### A FIGURE IS A LIST OF DATED AUTHORITIES, because tax figures are superseded and not corrected

This is the part that was nearly got wrong, and the near-miss is the argument.

Rev. Proc. 2024-40 § 4.25 is the obvious source for the 2025 §179 ceiling, and it says
**$1,250,000**. The One Big Beautiful Bill Act then overrode it to **$2,500,000** for that same tax
year, four months into it. A table of bare numbers, sourced from the document a careful person
would reach for first, would have shipped a figure wrong by $1,250,000 **with a correct citation
attached** — the worst available failure, because the citation defeats the review that would
otherwise catch it.

So each figure in the manifest is an array of citations and **supersession is explicit**: a citation
carrying `superseded_by` is out of the running, and of those remaining there must be **exactly
one**. Zero means a supersession was recorded without its replacement; more than one means two live
authorities disagree and nothing in the data says which governs. Both refuse the year whole.

Resolution never compares dates. A revenue procedure's own publication date is not reliably printed
in it, so an ordering rule on a field that cannot always be filled would fail quietly — which is the
failure mode this whole arrangement exists to remove. The superseded citation **stays in the file**
rather than being deleted, because deleting it loses the reason the live figure disagrees with the
revenue procedure the next reader will find first.

### The bonus percentage turns on the ACQUISITION date, not the tax year

OBBBA § 70301(c)(1) applies the permanent 100% allowance to property *acquired after January 19,
2025*; property acquired on or before that date stays under former § 168(k)(6), which was 40% for
2025. § 70301(c)(4) fixes the acquisition date at any earlier written binding contract. So two
identical trucks placed in service the same week carry different percentages, and a single
bonus percentage per year cannot express it.

Each year therefore holds a *schedule*, and `ElectionInput::acquired_on` is `std::optional`. When a
year offers more than one branch and no date was supplied, the plugin **refuses**. The difference
between 100% and 40% of a $60,000 basis is $36,000, and that is not a choice a default should make
silently. Where a year has one branch there is nothing to choose between, and an undated request is
served — the positive control that keeps the refusal from being "undated requests always fail".

One deliberate over-refusal, recorded because it is a trade-off and not an oversight: the branch is
resolved BEFORE any arithmetic, so electing bonus against an unverified branch refuses even when
§179 would have absorbed the whole basis and the percentage could not have changed the answer. The
lazier rule — refuse only when basis actually remains — is more permissive and strictly harder to
reason about, because whether the request is answerable then depends on the other numbers: a §179
phase-out reduces the ceiling, basis remains after all, and the rate matters again. "Electing bonus
requires a verified rate" is a sentence that stays true; "requires one unless §179 happens to cover
everything" is a sentence that needs the whole calculation to evaluate.

`verified` gates at two levels for the same reason. The 2026 legacy branch is 20% by arithmetic from
Notice 2026-11's "phased down by 20 percentage points annually", but no document read for this work
*prints* 20% for 2026 — so that one branch is `verified: false` and refuses by name, while the same
year answers the universal case. A year-level gate could not express that.

### Three vehicle lines, not two

§280F reaches a passenger automobile. Over 6,000 lb GVWR escapes it. **§179(b)(5) then caps §179 on
whatever escaped**, because § 179(b)(5)(B)(i)(II) defines a sport utility vehicle as one *not
subject to §280F* and rated at not more than 14,000 lb — the vehicles the GVWR exemption rescues are
exactly the ones the cap binds. A vehicle outside the SUV definition as well (a cargo bed of at
least six feet, seating for more than nine behind the driver, a fully enclosed driver compartment,
or a rating above the ceiling) escapes both.

`PropertyKind` originally had one `HeavyVehicle`, which collapsed the middle two and let a $90,000
SUV expense in full. It is now `PassengerVehicle`, `HeavySuv`, `ExemptWorkVehicle`,
`OtherEquipment`. The capped balance is **not lost** — it flows to §168(k) and then MACRS — so in a
100%-bonus year the first-year *total* is unchanged while the composition is completely different.
A calculator without the branch reports the right total for the wrong reason, and the wrong total
the moment bonus is below 100%.

That change plus `acquired_on` altered `ElectionInput`'s layout and `PropertyKind`'s meaning, so
`kDepreciationRulePortAbi` moved to **2**. A plugin built against ABI 1 would read a field that no
longer means what it did; the handshake refuses it, and a test arm proves it refuses.

### The gates

- `ctest` **DepreciationRulePortTest** — 111 checks. The arithmetic and the ordering against
  synthetic figures; every refusal arm in its own process, because the registry is load-once and a
  second fixture in one process would be answered from the first one's cache.
- One of those arms, `--default-search`, is the only thing that exercises what production does.
  Every other fixture sets `OFC_DEPRECIATION_PLUGINS_DIR`, and an override **replaces** the layout
  rather than extending it, so the install-layout arithmetic in `searchPath()` was covered by
  nothing — while the container sets no such variable. It is also the arm that would have caught
  the port library being built somewhere the image does not ship, which is the defect recorded
  below.
- `ctest` **FinanceServiceValidationTest** § 32 — 25 checks over a real loopback channel. The proto
  carrying the enum to the right branch, the ISO 8601 refusals, and non-finite doubles not slipping
  past the positivity guards.
- `ctest` **DepreciationAuthorityGate** — `tools/check_depreciation_authorities.py`, structure only:
  exactly one live citation per figure, every authority carrying a URL, every bonus branch a real
  calendar date, every unverified branch explaining itself.
- `ctest` **DepreciationAuthorityGateControl** — `tools/test_check_depreciation_authorities.py`, 14
  checks. It mutates the real manifest thirteen ways and requires the gate to fail each one, and
  requires the unmutated manifest to pass. "Exactly one live citation" is precisely the invariant a
  refactor can relax without anyone noticing, because relaxing it makes every existing manifest
  pass.
- `python3 tools/check_depreciation_authorities.py --online` — **not** a ctest, on purpose. It
  re-fetches every cited IRS document and requires each live figure, and each fragment of its
  recorded quote, to still appear in it. A test that fails when irs.gov is slow teaches people to
  ignore it. Run it when touching the table; it was last run clean on 2026-11-30, 16 figures
  against 10 authorities.
- `python3 tools/check_depreciation_authorities.py --discover` walks the `rp-YY-NN` series forward
  from the newest cited procedure and reports anything mentioning passenger automobiles or
  § 179(b). A hit is a prompt to add a citation and a supersession, never a failure.

It paid for itself on its first run, 2026-11-30, which is the argument for having it rather than a
reminder to go and look. It surfaced **Rev. Proc. 2026-35**, whose § 4.26 carries the 2027 § 179
figures: a $2,640,000 ceiling, a $4,230,000 phase-out threshold and a $33,100 sport utility cap.
Two things about that find are the whole point of the arrangement:

1. It does **not** supersede anything. It opens a new year, which is a different edit from a
   supersession and needs a different response. A mechanism that only knew how to say "your figure
   changed" would have mis-described it.
2. 2027 cannot be *completed*. Its § 280F first-year pair arrives in a separate revenue procedure
   each spring — Rev. Proc. 2026-15 did that job for 2026 — and no `rp-27-NN` exists yet. So 2027
   is in the manifest with its three sourced § 179 figures and `verified: false`, which means the
   plugin serves nobody for 2027 while the work already done is recorded rather than lost. The
   copy of Rev. Proc. 2026-35 read that day also carries an **unfilled release date** (its own text
   says "as in effect on [Release Date, 2026]"), recorded as a `caveat` on the authority: an
   advance copy is a reason to hold a row inert, not to skip reading it.

A row that is inert therefore has to say WHAT IT IS WAITING FOR. `unverified_reason` is surfaced
verbatim in the plugin's refusal, so asking for 2027 answers with the § 280F pair being unpublished
rather than with "not verified" — which would send a reader looking for a row that is sitting right
there. The gate requires the reason, and the control proves the gate requires it. The `--online`
arm checks inert rows too: a figure recorded for a year nobody serves yet is the one most likely to
be promoted later by someone assuming it was checked when it was written down.

### The deploy would have failed at exec, and reading the Dockerfile is what found it

`backend/Dockerfile`'s runtime stage copies exactly three things out of the build tree:
`calculator_engine`, `smoke_client`, and the whole of its `build/lib` directory. `libdepreciation_rule_port.so` was being
built into the build **root**, and the engine carries it as a `DT_NEEDED` — so the container would
have died with `cannot open shared object file` before binding port 8080 and before emitting any log
line that mentions depreciation. Railway's healthcheck would have timed out at 300 s and the deploy
failed with the previous deployment still serving: not an outage, but a five-minute wait and a
diagnosis pointing nowhere near the cause.

The fix needs no Dockerfile change. The port builds into `build/lib` beside `libfastjson.so` and
`libsgee_capi.so`, which already ride that `COPY`, and `CMAKE_BUILD_RPATH_USE_ORIGIN` already puts
`$ORIGIN/lib` on the engine's rpath (cpp_details.txt rule 54). It also *improves* discovery:
`searchPath()` resolves `<module_dir>/../lib/sensen/<family>` from the directory of the port
library, so from `/app/lib` that is `/app/lib/sensen/depreciation` — exactly where the same `COPY`
puts the plugin, and in the build tree it is `<build>/lib/sensen/depreciation`, where the plugin
already was.

THE GENERAL RULE: **a new shared library is a new deploy artifact, and the image ships
directories rather than targets.** A link edge added in CMake is invisible to a Dockerfile that
names paths, and the failure surfaces as a container that will not start rather than as a missing
feature. The `--default-search` arm above is the cheap standing check, because it fails whenever the
port stops being one directory above `lib/sensen/<family>`.

### Electing §179 can COST a passenger car $8,000 of first-year deduction, and only the comparison shows it

Measured against the deployed engine on 2026-12-05, one $65,000 passenger automobile, 2026, 100%
business use, acquired 2026-03-01, three requests differing only in the election flags:

| `elect_section_179` | `elect_bonus` | `firstYearTotal` | `bonus` | `luxuryCap` |
|---|---|---|---|---|
| absent | absent | 12300 | 0 | 12300 |
| absent | true | **20300** | 65000 | 20300 |
| true | true | 12300 | 0 | 12300 |

The flattering checkbox is the expensive one. §179 is applied to the basis before §168(k) can reach
it, so electing it leaves nothing for bonus to take — `bonus` comes back 0 and
`bonusPercentApplied` 0 — and §280F's first-year ceiling for the year is then the
`luxury_first_year_without_bonus` figure rather than the `luxury_first_year_with_bonus` one. Two
rules compose in an order no single request reveals: each of the three answers is individually
correct and individually unremarkable, and the defect a caller walks into is only visible as the
difference between them.

THIS IS WHY THE CLIENT COMPARES RATHER THAN COMPUTES. A page offering two checkboxes and one answer
cannot show this, and its most aggressive-looking setting is the one that loses $8,000. The web
client therefore issues all three elections for the same asset and marks the largest first year;
they share the server-side memo, so the comparison costs one round trip. The comparison is over
engine answers only — three values returned, the largest marked — and the remaining basis travels
beside each one, because a smaller first year is deferral rather than loss and a page implying
otherwise would be wrong in the opposite direction.

THE MECHANICAL RPC AND THE ELECTION RPC DISAGREE ON PURPOSE, and a caller must be told which
governs. `ComputeDepreciation` is documented as mechanical and applies no §280F ceiling, so MACRS
year one on this vehicle is 13000 while `macrsFirstYear` inside the same vehicle's election answer
is also 13000 and `firstYearTotal` is 12300. The schedule is not wrong; it is answering a different
question, and the capped figure is the allowable one. Any surface drawing both must say so, because
a chart whose first bar exceeds the deduction beside it reads as a contradiction rather than as two
questions.

### The depreciation family shipped with `require_finite` and without its sibling

`finance_service.cpp` carries two validators, and the comment on the second says why one is not
enough: past roughly 1.7e20 the scaled value no longer fits in `__int128`, so the cast is undefined
behaviour per `[conv.fpint]`, and a finite double as small as 1e30 already crosses that line. Both
depreciation handlers called `require_finite`. Neither called `check_double_magnitude`.

A GUARD THAT EXISTS BUT IS NOT ADOPTED IS WORSE THAN NO GUARD, because its presence implies
coverage to the next reader, and a reviewer who sees a validation call stops looking. Nothing in the
build can see a convention.

THE CONTROL IS WHAT TURNED A SUSPICION INTO A DEFECT. Measured against production 2026-12-05:
`ComputeDepreciation` with `cost` 1e308 answered OK with a value of 2e+307, and
`ComputeSection179Election` the same way; in the same minute `ComputeCumulative` with
`present_value` 1e16 refused with `INVALID_ARGUMENT` and "too large in magnitude", because that RPC
does call the guard. One surface, two answers to the same question. Without the sibling's answer the
1e308 result reads as an unbounded-by-design calculator; with it, it is plainly an omission.

So the audit question is not "does this handler validate" but "which guards do its siblings call
that it does not". `cost`, `salvage` and `factor` are now bounded. `business_use_fraction` is
deliberately not — the plugin already confines it to (0, 1] — and neither are `life` and `period`,
which divide and index rather than scale. The regression in
`backend/tests/test_finance_service_validation.cpp` carries a $950,000,000 positive control, so it
fails if the bound is ever tightened into refusing a real vehicle fleet.

### `dlerror` puts the path back in the message you just stripped it from

`report.refusals` is returned verbatim by `GetDepreciationCapabilities`, and the Finance surface is
ungated by design, so a refusal is published to any caller. Eight of the ten refusal sites in
`depreciation_rule_port.cpp` already printed `filename()`; two printed the absolute
`manifest_file`. Fixing those two was not enough.

`SharedLibrary::open` documents its error as the loader's own message, and glibc's `dlerror` BEGINS
WITH THE PATH `dlopen` was handed. So the plugin directory arrived *inside* the interpolated reason
rather than in front of it, and the published refusal read:

```
absent_library.so: /tmp/ofc_dep_port_refusal/missing-library/absent_library.so: cannot open shared object file
```

A path leak is normally reviewed at the format string — "do we print the path here?" — and a loader,
compiler or linker error is a VALUE rather than a literal, so it passes that review untouched. The
reason text is the half worth keeping and someone else's code attached the path to the front of it.
`withoutDirectory` now strips the directory from the message as well as from the name, and also a
leading repeat of the basename, which is what the first version of the fix produced.

THE ASSERTION IS UNIVERSAL AND HAS A POSITIVE CONTROL. It is written over every refusal string the
report publishes — "no published refusal carries the plugin directory" — so it covers the eight
sites that already existed and not only the one being added, and it plants a string that does
contain the directory first, so it cannot pass by producing no refusals at all. A new
`--missing-library` fixture in `backend/tests/test_depreciation_rule_port.cpp` makes the loader
actually fail, since five of the six existing refusal modes never reach `dlopen`. Proved by
mutation: with the sanitiser disabled the check FAILS, the binary exits 1 and `ctest` exits 8.

### What is NOT modelled, stated because a number shaped like a tax calculation invites being used as one

The §179 business-income limitation and its carry-forward; state conformity, which for §168(k) is a
patchwork and for §179 has lower ceilings in several states; the mid-quarter convention; §280F
recapture when business use later falls below half; the § 168(k)(10) election to take 40% (60% for
longer-production property) instead of 100% in the first taxable year ending after January 19, 2025;
and the half-year convention on the MACRS remainder, reported at the 20% five-year rate rather than
re-derived.
