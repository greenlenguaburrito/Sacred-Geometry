# Procedural 3D Render Pool Network — Track A scaffold

Implements the starting point `master_plan_1.md` §2/§6 recommends: A1 (core
server) plus a minimal vertical slice of A2/A3/A4 — one shader, one tile,
one worker, no payout — to validate the queue → render → verify loop
end-to-end before the economic layer (A5+) or Track B (token/hardware) are
built.

## What's here

| Plan ref | Status |
|---|---|
| A1 — core server skeleton | Built: axum REST API, Postgres + Redis wiring, health check, version-check, governance config (§7.9) |
| A2 — CPU architect client | Scaffolded: fixed test shader only (no real evolutionary generator yet), packages + uploads one job folder |
| A3 — ingestion & queue | Built: manifest parsing, §4 sandbox pass (loop cap, forbidden primitives), §7.7 rate limit, §4 wallet blacklist, Redis queue push |
| A4 — GPU worker + verify | Built (single-worker slice): register/poll/submit, timeout/failover reaper. Two-worker epsilon/step-count consensus (`server/src/verify`) is implemented and unit-tested but **not wired in** — no second worker to route to yet |
| A5 (payout), A6 (stitch/curation), A7 (gallery) | Not built |
| Track B (token, hardware appliance) | Not built — B1's wallet/address format is still a placeholder (see below) |

## Known simplifications (read before extending)

- **No real client-side signing.** `server/src/auth.rs` verifies ed25519
  signatures for real, but hand-writing ed25519 in C++ without a compiler
  available to test against was judged too risky (crypto bugs are a bad
  place to guess). The server has a `RENDER_POOL_AUTH_DEV_MODE=1` escape
  hatch that trusts the client-supplied wallet address outright — **dev/test
  only, never enable this in a real deployment.** Wiring a vetted C++ crypto
  library (libsodium, etc.) into cpu-client/gpu-client is the next step
  before this flag can go away.
- **No real GPU rendering.** gpu-client runs a software raymarcher in plain
  C++ that mirrors the one fixed test shader's math
  (`shared/fixed_test_shader.h`) instead of a real headless Vulkan/OpenGL
  pipeline — there's no GLSL interpreter here. Fine for validating the loop
  end-to-end; not fine for real user-submitted shaders.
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

`cpu-client` uploads the one fixed shader as a single tile and exits.
`gpu-client` registers, then polls/renders/submits in a loop until 30
consecutive empty polls. Watch the server logs (`tracing`) to see the
task move `QUEUED → ASSIGNED → SUCCESS`.

## Repo layout

Matches `master_plan_1.md` §5:

```
/server            Rust (Tokio/axum) API gateway, queue mgmt
/server/verify      consensus + epsilon comparison logic (built, not yet wired in)
/shared/schema      SQL migrations (sqlx-managed)
/shared             cross-client C++ headers (fixed test shader, JSON/base64/HTTP helpers)
/cpu-client         C++: shader packager + uploader (scaffold)
/gpu-client         C++: software raymarcher + task poller (scaffold)
/gallery, /chain, /appliance   placeholders — not started (A7, Track B)
```

## Next steps, roughly in order

1. Wire a real C++ crypto library into both clients; retire
   `RENDER_POOL_AUTH_DEV_MODE`.
2. A2's real evolutionary GLSL generator + multi-tile slicer.
3. A second GPU worker + wire `server/src/verify` into the submit path for
   real redundant consensus.
4. A5 payout ledger, once B1 has at least a stub settlement interface.
