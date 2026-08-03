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
| A2 — CPU architect client | Scaffolded: fixed test shader only (no real evolutionary generator — see below on why that's genuinely blocked, not just undone), but the tile-grid slicer is real and packages + uploads one job folder with multiple tiles |
| A3 — ingestion & queue | Built: manifest parsing, §4 sandbox pass (loop cap, forbidden primitives), §7.7 rate limit, §4 wallet blacklist. Queues **two** replica render_tasks per tile (`tile_group_id`), one per worker, per the spec's "routed to two independent random workers" |
| A4 — GPU worker + verify | Built, with real consensus wired in: register/poll/submit, timeout/failover reaper, `server/src/verify`'s epsilon/step-count comparison runs on the second replica's submission, §7.4 reputation-based tiebreak on disagreement (true ties re-queue a fresh pair rather than picking a side arbitrarily) |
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

## Known simplifications (read before extending)

- **No real client-side signing.** `server/src/auth.rs` verifies ed25519
  signatures for real, but hand-writing ed25519 in C++ without a compiler
  available to test against was judged too risky (crypto bugs are a bad
  place to guess). The server has a `RENDER_POOL_AUTH_DEV_MODE=1` escape
  hatch that trusts the client-supplied wallet address outright — **dev/test
  only, never enable this in a real deployment.** Wiring a vetted C++ crypto
  library (libsodium, etc.) into cpu-client/gpu-client is the next step
  before this flag can go away.
- **No real GPU rendering, and this is why A2's real generator isn't built
  either.** gpu-client runs a software raymarcher in plain C++ that mirrors
  the one fixed test shader's math (`shared/fixed_test_shader.h`) instead of
  a real headless Vulkan/OpenGL pipeline — there's no GLSL interpreter here.
  That's fine for validating the queue/tile/consensus machinery, but it
  means A2's real evolutionary generator (different SDF combinations per
  shader) can't be usefully built yet either: gpu-client would keep
  rendering the same hardcoded sphere regardless of what shader it was
  actually handed, silently producing wrong images for anything but that
  one shader. Real shader diversity needs A4 to have genuine GLSL execution
  first — a materially bigger build than this scaffold pass, flagged here
  rather than started without sign-off.
- **The C++ clients are unverified.** This dev environment has no C++
  compiler, CMake, or Docker installed, so `cpu-client`/`gpu-client` have
  not been compiled or run — only the Rust server has (`cargo check`,
  `cargo test`, both pass). Build them on a machine with MSVC or a
  Windows SDK before trusting them.
- **Job folders are one JSON POST, not a real multipart archive upload** —
  reasonable for a single-shader manifest, revisit if a folder needs to
  carry multiple files.
- **`VARCHAR(42)` wallet addresses are a placeholder**, inherited from the
  original spec's Ethereum-style sizing assumption. Track B (B1) hasn't
  settled this network's real address format yet.

## Running it

Requires Docker (for Postgres/Redis) and Rust (`cargo`) at minimum; a C++
toolchain + CMake only if you also want to build the clients.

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
cd cpu-client && cmake -B build && cmake --build build && build/Debug/cpu-client.exe
cd gpu-client && cmake -B build && cmake --build build && build/Debug/gpu-client.exe
```

`cpu-client` uploads the one fixed shader sliced into a `kTileGridCols` x
`kTileGridRows` grid (16 tiles by default, `shared/fixed_test_shader.h`) —
queueing **two** render_task replicas per tile server-side (32 rows total)
— and exits. Run `gpu-client` **at least twice** (separate terminals, no
`--wallet` needed — each gets its own random identity) to see the real
consensus path on each tile: the first instance to submit a given tile
parks it in `VERIFYING`, the next instance's submission for that same tile
triggers the epsilon/step-count compare, and both replicas land on
`SUCCESS`. Run only one instance and half the replicas (the self-collision
guard won't let one worker take both copies of a tile) just sit `QUEUED`
forever waiting for a peer — that's expected, not a bug. Watch the server
logs (`tracing`) to see it all happen.

## Repo layout

Matches `master_plan_1.md` §5:

```
/server            Rust (Tokio/axum) API gateway, queue mgmt
/server/verify      consensus + epsilon comparison logic (built and wired into A4 submit)
/shared/schema      SQL migrations (sqlx-managed)
/shared             cross-client C++ headers (fixed test shader, JSON/base64/HTTP/wallet-id helpers)
/cpu-client         C++: shader packager + uploader (scaffold)
/gpu-client         C++: software raymarcher + task poller (scaffold)
/gallery, /chain, /appliance   placeholders — not started (A7, Track B)
```

## Next steps, roughly in order

1. Wire a real C++ crypto library into both clients; retire
   `RENDER_POOL_AUTH_DEV_MODE`.
2. Real GLSL execution in gpu-client (headless Vulkan/OpenGL, or at minimum
   a GLSL interpreter) — the actual blocker on A2's evolutionary generator,
   not a scaffolding gap. A bigger build than anything so far; worth a
   deliberate scope decision before starting, not a default next step.
3. A5 payout ledger, once B1 has at least a stub settlement interface —
   `gpu_share_ledger`'s `Shares_Credit` should read naturally off the
   `step_count` already recorded per SUCCESS task.
4. §7.2 stake + slash, to close the "same operator, two wallets" collusion
   gap noted above.
