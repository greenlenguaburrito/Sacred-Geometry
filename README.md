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
| A4 — GPU worker + verify | Built, with real consensus wired in: register/poll/submit, timeout/failover reaper, `server/src/verify`'s epsilon/step-count comparison runs on the second replica's submission, §7.4 reputation-based tiebreak on disagreement (true ties re-queue a fresh pair rather than picking a side arbitrarily). **Real GPU execution, verified end-to-end**: `gpu-client --engine vulkan` (default) compiles whatever GLSL the server assigns to SPIR-V and runs it as a genuine headless Vulkan compute shader on real GPU hardware (AMD Radeon RX 570) — two independent `gpu-client` processes rendered all 16 tiles of a 64x64 grid, agreed exactly on RGB + step count for every one, and all 32 render_tasks reached `SUCCESS` with zero disputes |
| A5 (payout), A6 (stitch/curation), A7 (gallery) | Not built |
| Track B (token, hardware appliance) | Not built — B1's wallet/address format is still a placeholder (see below) |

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

Worth flagging, not fixed here: nothing currently stops one **operator**
from running two processes under two *different* wallet addresses and
having them collude on a tile they both control — the self-collision guard
only catches a shared wallet, not shared ownership. Real Sybil resistance
for that is §7.2 (stake + slash), not built yet.

### A2's evolutionary generator

`cpu-client/src/sdf_genome.h` maintains a running SDF tree and mutates it
once per generation — this is the "evolutionary" half of §2 A2; fitness
*selection* is deliberately not automated here, since the plan puts that in
human hands (§7.3 curation review: a curator scores and good/bads each
finished image, feeding back to the creator, who does their own manual
"breeding" decisions rather than the server driving evolution
algorithmically).

- **Primitives**: sphere, box, torus.
- **Domain modifiers**: axis-aligned reflection folds (`foldX/Y/Z`) and
  modulo domain repetition (`repeatX/Y/Z/XZ`) — both preserve the
  true-distance property under composition, so the fixed raymarch loop
  stays correct without per-shader step-size tuning. Domain warps like
  twist/bend do *not* preserve that property in general and were left out
  on purpose rather than included with a known correctness caveat.
- **Combinators**: boolean union / subtract / intersect (exact `min`/`max`
  formulas).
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

## Known simplifications (read before extending)

- **No real client-side signing.** `server/src/auth.rs` verifies ed25519
  signatures for real, but hand-writing ed25519 in C++ without a compiler
  available to test against was judged too risky (crypto bugs are a bad
  place to guess). The server has a `RENDER_POOL_AUTH_DEV_MODE=1` escape
  hatch that trusts the client-supplied wallet address outright — **dev/test
  only, never enable this in a real deployment.** Wiring a vetted C++ crypto
  library (libsodium, etc.) into cpu-client/gpu-client is the next step
  before this flag can go away.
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
- **`VARCHAR(42)` wallet addresses are a placeholder**, inherited from the
  original spec's Ethereum-style sizing assumption. Track B (B1) hasn't
  settled this network's real address format yet.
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
default otherwise), `--count` (generations to produce, default 5),
`--seed` (RNG seed, for reproducing a specific mutation sequence). Each
generation is its own job folder, sliced into the same `kTileGridCols` x
`kTileGridRows` grid (16 tiles by default) as before — queueing **two**
render_task replicas per tile server-side (32 rows per generation).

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
/shared/schema      SQL migrations (sqlx-managed)
/shared             cross-client C++ headers: fixed test shader, JSON/base64/HTTP/wallet-id
                    helpers, and the shader-compile harness (shader_harness.h,
                    spirv_compile.*) shared between cpu-client's self-validation and
                    gpu-client's real rendering
/cpu-client         C++: sdf_genome.h (the real evolutionary generator) + slicer/uploader,
                    generation and upload on separate threads
/gpu-client         C++: task poller + two execution engines — real Vulkan compute
                    (vulkan_compute.*) and the original software-raymarcher fallback
/gallery, /chain, /appliance   placeholders — not started (A7, Track B)
```

## Next steps, roughly in order

1. Wire a real C++ crypto library into both clients; retire
   `RENDER_POOL_AUTH_DEV_MODE`.
2. A5 payout ledger, once B1 has at least a stub settlement interface —
   `gpu_share_ledger`'s `Shares_Credit` should read naturally off the
   `step_count` already recorded per SUCCESS task.
3. §7.2 stake + slash, to close the "same operator, two wallets" collusion
   gap noted above.
4. Performance follow-up now that correctness is proven: cache compiled
   pipelines per distinct `glsl_source` instead of recompiling/rebuilding
   on every single tile (`vulkan_compute.h`'s doc comment flags this), and
   move output buffers to device-local memory with an explicit copy — this
   matters more now that shaders actually vary and can't share one cached
   pipeline across an entire run.
5. Grow `sdf_genome.h`'s operator set (more primitives, smooth-min blending
   for organic joins) now that the mutation/codegen/self-validation
   scaffolding is proven out.
