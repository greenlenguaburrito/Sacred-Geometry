# Procedural 3D Render Pool Network — Track A scaffold

Implements the starting point `master_plan_1.md` §2/§6 recommends: A1 (core
server) plus a vertical slice of A2/A3/A4 to validate the queue → render →
verify loop end-to-end before the economic layer (A5+) or Track B
(token/hardware) are built. A4 now runs real two-worker redundant consensus
(see below) rather than trusting a lone worker's submission.

## What's here

| Plan ref | Status |
|---|---|
| A1 — core server skeleton | Built: axum REST API, Postgres + Redis wiring, health check, version-check, governance config (§7.9) |
| A2 — CPU architect client | **Built and verified end-to-end**: a real mutation-based SDF generator (`cpu-client/src/sdf_genome.h`) produces varied shaders — sphere/box/torus primitives, axis folds, modulo repetition, boolean union/subtract/intersect — self-validates each one by actually compiling it (`glslangValidator`, same as gpu-client) before upload, and runs generation and upload on separate threads so a slow POST never stalls the next mutation. In one test run: 6 mutated variants (7 distinct shapes total this session), all compiled clean, all uploaded, all rendered correctly by real Vulkan workers |
| A3 — ingestion & queue | Built: manifest parsing, §4 sandbox pass (loop cap, forbidden primitives), §7.7 rate limit, §4 wallet blacklist. Queues **two** replica render_tasks per tile (`tile_group_id`), one per worker, per the spec's "routed to two independent random workers" |
| A4 — GPU worker + verify | Built, with real consensus wired in: register/poll/submit, timeout/failover reaper, `server/src/verify`'s epsilon/step-count comparison runs on the second replica's submission, §7.4 reputation-based tiebreak on disagreement (true ties re-queue a fresh pair rather than picking a side arbitrarily). **Real GPU execution, verified end-to-end**: `gpu-client --engine vulkan` (default) compiles whatever GLSL the server assigns to SPIR-V and runs it as a genuine headless Vulkan compute shader on real GPU hardware (AMD Radeon RX 570). Pipeline is cached per shader with device-local output buffers (see below) — making rendering fast enough to expose, and fix, a real row-locking race in the consensus submit path |
| A5 — payout ledger | **Built and verified against real render runs**: `V_total = tiles * resolution_area * shader_complexity` split into architect royalty and GPU pool at upload time (`payout::create_payout_ledger`); GPU shares accumulate per verified tile using its `step_count`; folder settlement is an atomic OPEN->PROCESSING claim (no polling loop) once every tile has a SUCCESS; junk-folder penalty (>=50% of a folder's render_tasks FAILED -> `DISPUTED` + blacklist) fed by a real `/worker/report-failure` endpoint, not just timeout guessing. Runs against `server/src/chain.rs`, a minimal internal B1 stub (mint-on-settle, no pre-mine, per §7.1) — real Track B settlement is still not built |
| §7.2 — stake + slash | **Built and verified end-to-end**: opt-in staking (`server/src/stake.rs`), strikes-based slashing tied to §7.4's reputation tiebreak (3 lost tiebreaks -> 20% of stake burned, config-driven), an unstake cooldown before withdrawal finalizes, and an uptime reward held back from each folder's GPU pool and split among currently-active staked workers. Closes the "same operator, two wallets colluding" gap flagged above — real value is now at risk for a wallet that repeatedly loses consensus disputes |
| A6 (stitch/curation), A7 (gallery) | Not built |
| Track B (token, hardware appliance) | Not built beyond A5's internal stub ledger (`server/src/chain.rs`) — B1's real wallet/address format and chain design are still placeholders (see below) |

### Multiple GPUs / multiple workers per operator

Nothing in this design assumes one worker per person or per machine — run
as many `gpu-client` processes as you have GPUs (or more), each is an
independent poller. Two things make that safe:

- **Distinct identities by default.** Each client generates a random
  per-process placeholder wallet address (`shared/wallet_id.h`) unless you
  pass `--wallet` explicitly. Two unflagged instances launched on the same
  machine will not collide on identity (or share a §7.7 rate-limit bucket,
  for cpu-client).
- **Self-collision guard.** `server/src/routes/worker.rs::poll` will never
  let one wallet_address hold both replicas of the same `tile_group_id` —
  that would make "redundant consensus" meaningless, since a worker would
  just be agreeing with itself. If a worker's poll would land on its own
  sibling tile, the task is put back at the front of the queue for a
  *different* worker instead (bounded retry, `MAX_POLL_ATTEMPTS`).

Worth flagging, not fully closed by stake + slash either: colluding two
wallets only gets *expensive* once both are meaningfully staked (per-strike
slashing needs 3 confirmed losses, and staking is opt-in) — it doesn't make
collusion impossible, just costly enough that it stops being an obviously
free attack. See the §7.2 section below for what's actually built.

### A2's evolutionary generator

`cpu-client/src/sdf_genome.h` maintains a running SDF tree and mutates it
once per generation — this is the "evolutionary" half of §2 A2; fitness
*selection* is deliberately not automated here, since the plan puts that in
human hands (§7.3 curation review: a curator scores and good/bads each
finished image, feeding back to the creator, who does their own manual
"breeding" decisions rather than the server driving evolution
algorithmically).

- **Primitives**: sphere, box, torus, capped cylinder.
- **Domain modifiers**: axis-aligned reflection folds (`foldX/Y/Z`) and
  modulo domain repetition (`repeatX/Y/Z/XZ`) — both preserve the
  true-distance property under composition, so the fixed raymarch loop
  stays correct without per-shader step-size tuning. Domain warps like
  twist/bend do *not* preserve that property in general and were left out
  on purpose rather than included with a known correctness caveat.
- **Combinators**: boolean union / subtract / intersect (exact `min`/`max`
  formulas), plus a `SmoothUnion` using the standard polynomial smooth-min
  technique for organic, blended joins between shapes — an exact distance
  field only in the limit as its blend factor `k` approaches 0; for `k > 0`
  it's the same reasonable approximation every raymarcher using this
  technique accepts, not a hidden correctness regression.
- **Mutation**: each generation, one of — jitter a primitive's numeric
  params, wrap a primitive in a new modifier, unwrap a modifier, change a
  modifier/boolean's type, or (rarely) replace a whole subtree with a fresh
  random one — bounded by a max depth/node count so shaders don't grow
  unbounded over many generations.
- **Self-validation before upload**: each generated shader is wrapped in
  the same compute-shader harness gpu-client uses
  (`shared/shader_harness.h`) and compiled to SPIR-V via `glslangValidator`
  (`shared/spirv_compile.h`) — a generation that fails this is logged and
  skipped, never uploaded. This doesn't need Vulkan itself (no GPU
  dispatch), just the compiler subprocess, so cpu-client links no Vulkan
  library.
- **Generation and upload run on separate threads** (`UploadQueue` in
  `cpu-client/src/main.cpp`), connected by a small thread-safe queue — per
  §2 A2, "CPU should never idle waiting on upload ACKs."

Verified in a real run: 6 mutated variants (`--count 6`), all compiled
clean, all uploaded, all rendered correctly by two independent
`--engine vulkan` workers — 288 render_tasks reached `SUCCESS` with zero
disputes across the session, 7 genuinely distinct shapes produced.

The cylinder + smooth-union addition was verified the same way, plus one
extra check worth naming: an initial spot-check for "did the new operators
actually get used" via a naive SQL `LIKE` pattern came back with **zero**
hits for the cylinder primitive across 55 generations — surprising enough
to be worth not just accepting. Cross-checking with an actual occurrence
count (`sdCylinder(` appears once in every shader's fixed prelude
regardless of usage; more than once means a real call site) showed the
first check's query was simply wrong — a `LIKE` pattern spanning
unrelated text elsewhere in the same shader source, not a code bug. Real
occurrence counts confirmed cylinders and smooth-unions both showing up
at roughly the expected ~25% rate. Rendered a batch of 75 generated
folders (1760 render_tasks total, including shaders using both new
operators together) with two real `--engine vulkan` workers: 1760/1760
`SUCCESS`, zero disputes — both new operators, and the race fix above,
holding up under real, varied load.

### A5's payout ledger

`server/src/payout/mod.rs` implements the actual PPS split described in §2
A5, running against `server/src/chain.rs` — a deliberately minimal internal
ledger (`token_balances`/`token_transactions`), not Track B's real
settlement layer. `settle()` mints rather than transfers, matching §7.1's
"minted on verified render volume (no pre-mine)": there's no pre-funded
pool to escrow from, so nothing needs debiting ahead of time.

- **At upload time**: `V_total = tiles * resolution_area *
  shader_complexity_estimate`, split into `cpu_royalty_amount` (governance
  config's `cpu_royalty_share`, default 15%) and a fixed `gpu_pool_value`
  for the rest.
- **Per verified tile**: the winning worker(s)' `step_count` is recorded in
  `gpu_share_ledger` as their share credit — both workers get credited on
  a consensus Match (both genuinely did the verified work); only the
  winner does on a decisive §7.4 reputation tiebreak. A real design choice
  the plan doesn't fully resolve, made explicit rather than left implicit.
- **Settlement is atomic, not polled**: "folder complete" means every
  distinct tile (by bounds, not `tile_group_id` — see below) has at least
  one SUCCESS row. The claim itself is a single `UPDATE ... WHERE
  folder_status = 'OPEN'` — only one concurrent caller ever wins it, which
  is what makes double-payout races impossible without a lock.
- **Junk-folder penalty, with a real signal feeding it**: gpu-client now
  calls a new `/worker/report-failure` endpoint when a Vulkan render
  actually fails, instead of just silently letting the task time out.
  `payout::handle_task_failure` marks that render_task `FAILED` and checks
  the folder's failed-fraction against `junk_folder_crash_threshold`
  (§7.9, default 50%): below it, a fresh replica pair is queued for that
  same tile (the original tile_group is left as-is, which is why folder
  completion has to be checked by tile bounds — a tile can end up spanning
  more than one `tile_group_id` after a retry); at/above it, the folder is
  marked `DISPUTED` (its royalty simply never gets minted — "burning" a
  mint that was never pre-funded just means not calling `settle()`) and
  the creator wallet is blacklisted.

**Verified for real, both branches**: uploaded a 1-tile job, reported one
of its two render_tasks FAILED (50% — at threshold) — folder went
`DISPUTED`, creator blacklisted, a subsequent upload from that wallet
correctly got rejected with 403. Separately uploaded a 4-tile (8-task) job
and reported one failure (12.5% — below threshold) — that render_task went
`FAILED` and a fresh replica pair was queued for its tile, folder stayed
`OPEN`. And on the happy path: two real render runs settled correctly —
royalty and GPU-reward amounts in `token_balances` matched the expected
`V_total` split exactly.

### §7.2 stake + slash

`server/src/stake.rs`, wired into `worker.rs`'s tiebreak branches and
`payout/mod.rs`'s settlement. Staking is opt-in rather than a participation
gate — a brand-new worker has zero balance (tokens are minted, not
pre-mined), so requiring stake up front would make cold start impossible.
Unstaked workers still participate normally under the existing §7.4
reputation tiebreak; staking additionally buys uptime-reward eligibility
and puts real value at risk.

- **`POST /worker/stake`** moves `amount` from `token_balances` into
  `worker_stakes` (re-staking while `UNSTAKING` cancels the pending
  unstake). **`POST /worker/unstake`** starts a cooldown
  (`unstake_cooldown_secs`, governance config) — the stake stays slashable
  the whole time, only exempt once the cooldown elapses and a background
  reaper (30s interval, same pattern as A4's timeout reaper) finalizes the
  withdrawal.
- **Slashing is strikes-based, not single-failure**: §7.2 itself argues a
  lone lost tiebreak can't be told apart from ordinary hardware flakiness.
  `slash_strikes` increments on every lost tiebreak while staked; at
  `slash_strike_threshold` (default 3), `slash_fraction` (default 20%) of
  the stake burns and strikes reset to 0. Burning = the amount simply never
  comes back out of `worker_stakes` — no transaction needed for an absence.
- **Uptime rewards** are `uptime_reward_share` (default 5%) held back from
  each folder's `gpu_pool_value` *before* the render-share split, then
  divided evenly among workers that are both staked (>= `min_stake_amount`)
  and recently active (`last_seen_at` within 5 minutes) at settlement time.
  This is a simple presence proxy, not a real heartbeat/uptime-tracking
  system — the plan doesn't fully resolve how uptime should be measured
  either. If nobody qualifies in a given round, that round's uptime pool is
  just never minted (not carried over).
- **Placeholder numbers, flagged as such in code**: `min_stake_amount`,
  `slash_fraction`, and the strike threshold are round numbers to make the
  mechanism testable — §7.2 explicitly says the real amount needs modeling
  against expected per-task payout, not done here.

**Verified for real, the whole cycle**: staked 2000 Fruit for a real
worker with earned balance; manufactured three decisive tiebreak losses
against a fixed higher-reputation opponent (by directly assigning known
sibling task pairs and submitting deliberately mismatched pixel data) —
strikes went 1, 2, then the 3rd correctly burned 400 (20% of 2000,
staked_amount 2000 -> 1600) and reset to 0. Requested an unstake, backdated
`unstake_requested_at` past the cooldown, and confirmed the background
reaper finalized it — `status` -> `WITHDRAWN`, exactly 1600 credited back
to `token_balances`, a matching `token_transactions` row.

### Performance: cached Vulkan pipelines, device-local buffers — and a real race condition this surfaced

`gpu-client/src/vulkan_compute.{h,cpp}` no longer recompiles the shader and
rebuilds the whole pipeline on every single tile — it caches the shader
module, descriptor set/layout, pipeline layout, pipeline, and command
buffer keyed by `glsl_source`, only recreating them when the shader
actually changes between calls. Output buffers are reused across calls
when a tile fits within already-allocated capacity, and now live in
device-local memory (the shader writes here) with an explicit
host-visible staging buffer + `vkCmdCopyBuffer` + pipeline barrier for
readback, rather than the shader writing directly into host-visible
memory.

**Making rendering faster surfaced a real, pre-existing race condition in
the consensus logic, confirmed and fixed.** `worker.rs::submit`'s
first-submission-parks-in-VERIFYING check was a plain `SELECT` followed by
a conditional `UPDATE` — two concurrent submissions for the same tile
could both read "sibling not VERIFYING yet" before either write landed,
and both park themselves in VERIFYING, permanently stuck (neither ever
sees the other as "the second submitter"). This was always possible in
principle; it took the faster cached pipeline actually landing two
workers' submissions close enough together to hit the window in testing —
16 tiles reproduced it 7 times in one run (14 of 32 render_tasks stuck).
Fixed by locking every row in a tile's `tile_group` in one `SELECT ...
ORDER BY task_id FOR UPDATE` statement (not "my row" then "the sibling" as
two separate lock acquisitions, which would deadlock two transactions each
holding what the other wants) inside a single transaction spanning the
whole decision. Re-ran the identical two-worker scenario twice after the
fix: 32/32 `SUCCESS`, zero stuck, both times.

### Token precision, real resolution ceiling, and a tile-slicing exploit closed

Three related economics changes, all verified against the live server:

- **Fruit/Seed ratio dropped from 10^18 to 10^6** (`0006_seed_precision.sql`)
  — all Fruit-denominated columns are now `NUMERIC(36,6)`, freeing up
  headroom on the whole-Fruit side (30 digits instead of 18) instead of
  spending it on fractional precision nobody needed.
- **`max_resolution_dimension` raised from 4096 to 16384** — not an
  arbitrary bump: 16384 is Vulkan's guaranteed minimum
  `maxImageDimension2D`, the largest single dimension every conformant GPU
  in a heterogeneous worker pool is guaranteed to support.
- **Closed a real tile-slicing exploit found while raising the tile cap to
  match**: `V_total` used to multiply by tile *count*, so uploading the
  same image sliced into more tiles minted more Fruit for identical real
  work. Fixed by dropping tile count from the formula entirely —
  `V_total = resolution_area * shader_complexity`, tile count is now
  purely a distribution/DB-size bound with zero payout effect. Verified
  live: an identical 16384×16384 upload produces the exact same
  `cpu_royalty_amount`/`gpu_pool_value` whether sliced into 2 tiles or 8.

`cpu-client` also stopped lying about two things it always could have
gotten right: it now takes real `--width`/`--height`/`--tile-size` flags
(a general ceiling-dividing tile slicer, not the old fixed 64×64/4×4 grid)
and derives `shader_complexity_estimate` from the generated tree's actual
node count instead of a flat `1.0`.

### §7.5 tiered task routing — and a bug the live test caught

`capability_tier` (1/2/3 from a worker's benchmark score) existed since A4
but `poll()` never used it — one flat FIFO queue for every worker
regardless of how demanding a tile was. Now there's one Redis queue per
tier, keyed by tile pixel area × shader complexity (deliberately
independent of the image's overall resolution — a 256×256 tile costs the
same GPU time whether it's cut from a 2048×2048 image or a 16384×16384
one). A worker only ever pulls its own tier or easier, never harder.

Verified live with a real tier-1 and tier-3 worker: the tier-1 worker
correctly got nothing from a tier-3-only job; the tier-3 worker claimed
it. That same test also **surfaced a real bug**: a worker's own stuck
sibling tile, sitting alone in its tier's queue, got popped, self-collided
(the existing same-worker-can't-hold-both-replicas guard), got requeued to
the *same* tier, and repeated — burning the entire bounded poll-retry
budget on one tier and never falling through to real, available easier
work. Fixed by shrinking the tier ceiling strictly downward after a
*confirmed* self-collision (not after a plain "someone else already took
it" race, which shouldn't narrow anything) — reverified against the exact
scenario that reproduced it.

### Wallet CLI + real B1 signing — DEV_MODE actually turned off and proven

`server/src/auth.rs`'s ed25519 wallet format (address = `0x` +
SHA-256(pubkey)[..20]) was never really a placeholder — it was fully
implemented from A1 onward, just permanently bypassed by
`RENDER_POOL_AUTH_DEV_MODE` because nothing signed real requests with it.
That gap is now closed:

- **`chain/wallet-cli`** — a real, standalone Rust binary
  (ed25519-dalek, same as the server) with `generate`/`address`/`sign`/
  `balance` subcommands. Stands in for B2's physical secure-element
  appliance with a software equivalent — same identity/signing role, no
  hardware to fabricate here. `sign` writes its message to a temp file
  rather than taking it as a `--message` argument once anything larger
  than a trivial string is involved (a submit's `task_id:pixels_base64`
  blows past a Windows command line's ~32K character limit for any real
  tile size — caught before it became a real bug, not after).
- **`GET /wallet/:address/balance`** — new read-only endpoint, no auth
  needed (a balance is already public ledger state).
- **`cpu-client`/`gpu-client` both take `--wallet-key <path>`** and shell
  out to `wallet-cli` (via a shared `subprocess.h`/`wallet_signer.h`,
  extracted out of `spirv_compile.cpp`'s existing glslangValidator-launching
  code rather than hand-rolling process launching twice) to sign every
  request that needs it, instead of hand-rolling ed25519 in C++.

**Verified for real, with `RENDER_POOL_AUTH_DEV_MODE` fully unset** (not
just compiled): a genuinely signed `/worker/register` call succeeds; a
tampered signature and a mismatched `wallet_address` both get rejected
with `401`; `cpu-client --wallet-key` uploads a real signed job; two
`gpu-client --wallet-key` instances register, poll, render, and submit
entirely with real signatures; the folder settles `SETTLED` with the
exact expected `V_total` split, and `gpu_share_ledger` shows both workers
credited identically per tile (a clean `Match` consensus, not a tiebreak).

### Wallet-to-wallet transfer (`chain::transfer`, `wallet-cli send`)

Everything above was earn-only: `chain::settle()` mints, nothing moved
Fruit between two wallets — no way to pay someone directly, or consolidate
multiple wallets you control. `chain::transfer(db, from, to, amount)`
closes that: an atomic debit+credit in one Postgres transaction (the debit
is a single conditional `UPDATE ... WHERE balance >= amount`, not a
read-then-write, so two concurrent sends from the same wallet can't both
read a stale balance and jointly overdraw it), exposed as
`POST /wallet/transfer` (signed, same as every other funds-adjacent
endpoint) and `wallet-cli send --key <path> --to <address> --amount
<fruit>`.

Deliberately **not** a distributed/gossiped ledger with proof-of-work
confirmation — that mechanism exists in systems like Bitcoin to resolve
disputes among untrusted parties competing to write conflicting history.
This network doesn't have that problem: Postgres is already the single
authoritative ledger (the same way it already is for payout settlement),
so a transfer is correct and final the instant the transaction commits.
A real multi-node distributed ledger is the "own chain vs. bridge"
question the master plan already leaves open as a separate, much larger
project — not something to fold into a basic send feature.

Verified live: insufficient balance and self-transfer are both rejected
with `400` and a clear message; a tampered signature is rejected `401`;
a real transfer moves the exact amount (sender/receiver balances checked
via `wallet-cli balance` before and after), and `token_transactions` shows
the paired `-amount`/`+amount` rows with `transfer:to:`/`transfer:from:`
reasons.

## Known simplifications (read before extending)

- **Real client-side signing now exists** (`chain/wallet-cli` + `--wallet-key`
  on both clients — see the write-up above), so `RENDER_POOL_AUTH_DEV_MODE=1`
  is no longer required. It's still there as a convenience escape hatch for
  quick local testing without generating a key — **still dev/test only,
  never enable in a real deployment** — but it's no longer the only path.
- **The Vulkan compute engine (`gpu-client --engine vulkan`, the default) is
  a genuine headless GPU implementation, verified working end-to-end** on
  real hardware (Windows + AMD Radeon RX 570 + Vulkan SDK 1.4.357.0):
  `gpu-client/src/vulkan_compute.{h,cpp}`'s headless-compute pipeline and
  `gpu-client/src/spirv_compile.cpp`'s `glslangValidator` subprocess both
  work as designed. `--engine software` (a hand-written C++ raymarcher that
  only ever renders the one fixed test shader, ignoring whatever GLSL the
  server actually sent) is kept around as a fallback for machines without a
  working Vulkan setup.
  **Two real bugs were caught and fixed by actually running this end to
  end** (both would have been invisible from code review alone):
  - `server/src/sandbox.rs`'s loop-cap check rejected the reference shader
    itself — `#define MAX_STEPS 64` + `for (...; i < MAX_STEPS; ...)` read
    as an unbounded loop, since the regex only recognized literal numeric
    bounds. Fixed by expanding simple numeric `#define`s before the check
    (`expand_simple_defines`), with regression tests.
  - `shared/json_min.h`'s `extract_string_field` never decoded JSON escape
    sequences, so `glsl_source` came back with literal `\n` (backslash+n)
    instead of real newlines — invalid GLSL, rejected by `glslangValidator`
    with "illegal use of escape character." Fixed by adding a proper
    `unescape()` pass.
  A third issue was environmental, not a code bug: both `cargo` and MSBuild
  silently skipped rebuilding after source edits at least once each during
  this session, due to clock skew between the shell and the Windows
  filesystem after a BIOS/driver change — `cargo clean` / `cmake --build
  --clean-first` forced a real rebuild each time. Worth knowing if a fix
  here ever "doesn't seem to take effect."
- **Job folders are one JSON POST, not a real multipart archive upload** —
  reasonable for a single-shader manifest, revisit if a folder needs to
  carry multiple files.
- **`VARCHAR(42)` wallet addresses fit the real format**, not a
  placeholder: B1 settled on ed25519 + `0x` + SHA-256(pubkey)[..20], which
  is exactly 42 characters (`server/src/auth.rs::derive_wallet_address`).
- **Floating-point determinism across different GPU vendors/drivers is a
  real, unresolved risk, not something this build fixes.** The spec's
  redundant-consensus design assumes two workers raymarching the same
  shader hit the same step count exactly ("collision point is
  deterministic"). That's true on identical hardware/drivers; it is not
  guaranteed across e.g. an NVIDIA vs. an AMD vs. an Intel integrated GPU,
  where floating-point non-associativity can legitimately produce a
  slightly different step count for two *honest* workers. Right now that
  would just look like a consensus mismatch resolved by the §7.4 reputation
  tiebreak — worth knowing this can happen without either worker
  misbehaving, before reading a real disagreement rate as a fraud signal.

## Running it

Requires Docker (for Postgres/Redis) and Rust (`cargo`) at minimum.
To build the clients: CMake + a C++17 compiler (MSVC via Visual Studio
Build Tools). To build/run `gpu-client` with `--engine vulkan` (the
default) specifically: the
[Vulkan SDK](https://vulkan.lunarg.com/sdk/home) installed, with
`glslangValidator.exe` on PATH (it ships with the SDK) — `find_package(Vulkan
REQUIRED)` in `gpu-client/CMakeLists.txt` will fail the CMake configure step
without it. `--engine software` needs none of that, only the C++ compiler.

```bash
docker compose up -d
```

```bash
cd server
set RENDER_POOL_AUTH_DEV_MODE=1
set DATABASE_URL=postgres://render_pool:render_pool@localhost:5432/render_pool
set REDIS_URL=redis://127.0.0.1:6379
cargo run
```

The server runs migrations on startup and listens on `0.0.0.0:8080`.
`GET /health` reports Postgres/Redis connectivity.

Build and run the clients (Windows, MSVC toolchain):

```bash
cd cpu-client && cmake -B build && cmake --build build && build/Debug/cpu-client.exe --count 6
cd gpu-client && cmake -B build && cmake --build build && build/Debug/gpu-client.exe --engine vulkan
```

`cpu-client` flags: `--host`, `--port`, `--wallet` (random per-process
default otherwise; ignored if `--wallet-key` is given), `--count`
(generations to produce, default 5), `--seed` (RNG seed, for reproducing a
specific mutation sequence), `--width`/`--height` (default 1024×1024;
`config.rs::max_resolution_dimension` caps this at 16384),  `--tile-size`
(default 256 — real distribution granularity, no payout effect), and
`--wallet-key <path>`/`--wallet-cli <path>` to sign uploads for real via
`chain/wallet-cli` instead of running unsigned against
`RENDER_POOL_AUTH_DEV_MODE=1`. Each generation is its own job folder,
sliced into a real `width`×`height`/`tile-size` grid — queueing **two**
render_task replicas per tile server-side. `gpu-client` takes the same
`--wallet-key`/`--wallet-cli` pair.

Pass `--engine software` to `gpu-client` instead if Vulkan init fails (it
prints why and suggests this) or you just want to exercise the
queue/consensus path without a GPU — note this always renders the one
fixed sphere shader regardless of what the server actually assigned, so it
won't reflect what cpu-client's generator is producing.

Run `gpu-client` **at least twice** (separate terminals, no `--wallet`
needed — each gets its own random identity) to see the real consensus path
on each tile: the first instance to submit a given tile parks it in
`VERIFYING`, the next instance's submission for that same tile triggers
the epsilon/step-count compare, and both replicas land on `SUCCESS`. Run
only one instance and half the replicas (the self-collision guard won't
let one worker take both copies of a tile) just sit `QUEUED` forever
waiting for a peer — that's expected, not a bug. Watch the server logs
(`tracing`) to see it all happen.

## Repo layout

Matches `master_plan_1.md` §5:

```
/server            Rust (Tokio/axum) API gateway, queue mgmt
/server/verify      consensus + epsilon comparison logic (built and wired into A4 submit)
/server/payout      A5 PPS payout ledger + junk-folder penalty (built)
/server/stake.rs    §7.2 stake + slash (built)
/server/chain.rs    B1 settlement ledger (mint-on-settle) — real wallet format, still an
                    internal-only ledger (no external tradability/bridge/DEX — §7.1 open question)
/server/routes/wallet.rs   GET /wallet/:address/balance (public, no auth)
/shared/schema      SQL migrations (sqlx-managed)
/shared             cross-client C++ headers: fixed test shader, JSON/base64/HTTP/wallet-id
                    helpers, the shader-compile harness (shader_harness.h, spirv_compile.*)
                    shared between cpu-client's self-validation and gpu-client's real
                    rendering, and subprocess.h/wallet_signer.h for shelling out to wallet-cli
/cpu-client         C++: sdf_genome.h (the real evolutionary generator) + slicer/uploader,
                    generation and upload on separate threads, real --wallet-key signing
/gpu-client         C++: task poller + two execution engines — real Vulkan compute
                    (vulkan_compute.*) and the original software-raymarcher fallback,
                    real --wallet-key signing
/chain/wallet-cli   Rust: real self-custodial ed25519 wallet CLI (B1) — generate/address/
                    sign/balance, standalone Cargo project (not a workspace member)
/gallery, /appliance   placeholders — not started (A7; B2 is physical hardware, out of
                    scope for this repo — chain/wallet-cli is its software stand-in)
```

## Next steps, roughly in order

1. Model real numbers for `min_stake_amount`/`slash_fraction` against
   expected per-task payout — §7.2's placeholders are testable, not
   calibrated.
2. Extend the real evolutionary generator's shaders beyond the current
   primitive/boolean set, or decide video/frame support (explicitly
   deferred this session — no frame dimension in the schema yet, and
   `max_resolution_dimension`/`max_tiles_per_folder` would need
   revisiting for a multi-frame job).
3. `chain/wallet-cli`'s key storage is a raw file, not a hardened keystore
   (no OS-keychain integration, no passphrase encryption at rest) —
   fine for this scaffold's dev/test purposes, a real gap before anyone
   relies on it for anything with real value behind it.
