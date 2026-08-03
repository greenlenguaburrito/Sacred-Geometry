# Procedural 3D Render Pool Network — Master Build Plan

## 0. Project Summary

A centralized coordination server for a distributed rendering pool that generates
sacred-geometry artwork from GLSL (Signed Distance Function) shaders. Two classes
of contributors:

- **CPU "Architects"** — generate/mutate GLSL SDF shader scripts locally, slice
  scenes into frame/tile jobs, package + upload job folders.
- **GPU "Muscle"** — pull queued tiles/frames from the server, render them headlessly
  (Vulkan/OpenGL), submit pixel data back for verification.

Payment is a **Split Pay-Per-Share (PPS)** model denominated entirely in this
network's own native token, **Fruit** (subunit: **Seed** — satoshi-style
subdivision, see §2 Track B/B1), with no bridges, no cross-chain, no swaps.
CPU architects earn a royalty on completed job folders; GPU workers earn
shares proportional to verified rendering work. All accounting, verification,
and payout logic lives server-side.

**Non-goals:** no 3D polygon assets, no textures, no cross-chain functionality, no
game-engine dependency — pure procedural math rendering only.

---

## 1. Tech Stack

| Layer | Choice |
|---|---|
| API Gateway / Ingress | **Rust** (Tokio), WebSocket-capable |
| Active job queue | Redis |
| Durable storage (scripts, ledgers) | PostgreSQL (relational integrity for payouts) |
| Object storage (finished art) | Cloudflare R2 or Backblaze B2 (zero egress) |
| CDN | Cloudflare or equivalent in front of object storage |
| Stitching pipeline | FFmpeg (video/frame sequences) + ImageMagick (tiled stills) |
| CPU client | **C++**: genetic/evolutionary GLSL generator + slicer + uploader |
| GPU client | **C++**: headless Vulkan/OpenGL renderer, polls server via REST/WebSocket |
| Shader sandboxing | Regex/AST static analysis pass before any distribution |
| Appliance firmware (B2) | **C/C++**, driven by vendor SDK constraints (ST33/S3FV9RR/SE050 toolchains) |

---

## 2. Build Order (Two Dependency-Ordered Tracks)

This is genuinely two build tracks, not one linear sequence — forcing them
into a single numbered list would misrepresent what actually blocks what.
**Track A** (the render network itself) and **Track B** (token settlement +
hardware wallet appliance) can be built in parallel by different people/time,
with two explicit points where Track A needs something from Track B. Each
track is strictly dependency-ordered internally.

**Cross-track dependencies (the only places the tracks touch):**
- **A1 needs B1's wallet/address *format*** (not the full token
  implementation) to build real signature-based auth — A1 can start against
  a placeholder format and swap it once B1 defines the real one, so this
  doesn't block A1 from starting.
- **A5 needs B1's settlement interface** to pay out real tokens — A5 can be
  built and tested against a stub ledger before B1 is fully live (per §7.1).
- **Going to real users/production needs B2** (actual hardware-generated
  wallets) — not needed for development/testing, where placeholder wallets
  are fine throughout Track A's build.

Everything else below is a design detail that gets embedded into a specific
phase, not a phase of its own: client versioning (§7.6) is a requirement
baked into A1's server and A2/A4's clients from the start, not a separate
step; rate limiting (§7.7) is part of A3's ingestion endpoint; data lifecycle
policy (§7.8) is applied to A1's schema and implemented once A3 exists;
governance constants (§7.9) are fixed config from A1 onward; observability
(§7.10) is built incrementally starting at A3, not a standalone phase.

---

### Track A — Render Network Core

#### A1 — Core Server Skeleton
*Depends on: nothing (only cross-track need: a placeholder wallet/address
format if B1 isn't ready yet).*
- Stand up API Gateway (Rust, Tokio) with REST + WebSocket support.
- Provision PostgreSQL and Redis; write migrations for the four core tables
  (see §3 below).
- Basic wallet-address auth (signature-based) for CPU and GPU clients — no
  funds movement yet, just identity.
- **Version-check on connect/task-poll** (§7.6) — build this in from the
  start; retrofitting a minimum-client-version gate later means every
  already-deployed client is retroactively "too old" the day you add it.
- Health check + logging + metrics scaffolding — this is also where §7.10's
  observability groundwork starts (structured logging you can build a
  dashboard against later, even before the dashboard exists).

#### A2 — CPU Architect Client
*Depends on: A1 (needs a server to upload to; generation/slicing logic
itself has no server dependency and can be prototyped standalone earlier if
useful).*
- Local evolutionary/genetic algorithm that mutates SDF primitives (spatial
  folding, modulo repetition, boolean ops) into new GLSL fragment shader
  strings.
- Client-side slicer: splits a script into either (a) sequential animation
  frames or (b) a fixed spatial tile grid (e.g. 4x4 = 16 tiles) for a still.
- Job folder packager: writes `manifest.json` (wallet signature, resolution,
  tile/frame boundaries, shader complexity estimate) alongside the raw GLSL.
- Async uploader: streams packaged folders to the server API without
  blocking further local generation (CPU should never idle waiting on
  upload ACKs).
- Client versioning (§7.6): report client version on every upload; server
  (A1) rejects submissions below minimum version.

#### A3 — Server-Side Ingestion & Queue
*Depends on: A1 (server) + A2 (needs the manifest format to parse).*
- Endpoint to accept job folder uploads; parse `manifest.json`.
- **Per-wallet upload rate limiting** (§7.7) — independent of the
  junk-folder crash penalty (A5), this catches flood-uploading of
  trivially-valid-but-worthless shaders.
- Sandbox pass (see §4) runs before a shader is ever queued.
- On pass: insert one row per shader into `shaders_pool`, and one row per
  frame/tile into `render_tasks` with exact `(x1,y1,x2,y2)` coordinates and
  status `QUEUED`.
- Push queued task IDs into Redis for fast worker polling; Postgres remains
  system of record.
- **Data lifecycle policy** (§7.8) starts applying here — decide retention
  for rows that never reach `SUCCESS`.
- **Observability** (§7.10): this is the natural point to start an actual
  pool-health view (queue depth, ingestion rate) rather than just logging.

#### A4 — GPU Worker Client + Verification
*Depends on: A3 (needs queued tasks to pull).*
- Worker registration includes a **capability probe** (§7.5) — benchmark
  render to bucket the worker into a task-size tier, so timeouts aren't
  constantly tripped by underpowered nodes.
- Worker polls Redis-backed queue endpoint, receives a task sized to its
  tier, plus GLSL source.
- Compiles/runs the shader headlessly (Vulkan or OpenGL), computes
  per-pixel RGB plus raymarch step-count metadata for its assigned
  tile/frame.
- Submits pixel array + step-count metadata back to the server.
- Server implements the **redundant consensus check**: same tile routed to
  two independent random workers; compare RGB within epsilon = 0.005 (0.5%)
  *and* compare step-count metadata (must match exactly, since collision
  point is deterministic). Match → `SUCCESS`.
- **Reputation-based tiebreak** (§7.4): when two nodes disagree without
  either crashing, resolve using worker reputation score rather than blind
  3rd-node routing. This is also where the reputation tracking that feeds
  A5's stake/slash system originates — build the scoring mechanism once,
  here, rather than twice.
- Client versioning (§7.6): same version-check requirement as A2.
- Timeout/failover daemon: any `ASSIGNED` task whose `timeout_clock`
  expires reverts to `QUEUED` and jumps to the front of the buffer.

#### A5 — PPS Payout Ledger (+ Sybil Resistance)
*Depends on: A4 (verification must be solid before paying — the ledger
must only ever pay for consensus-approved work) and, for real (non-stub)
payouts, B1's settlement interface.*
- Implement `V_total = Total_Tiles_or_Frames * Resolution_Area * Shader_Complexity_Multiplier`
  at job-folder creation time; split into architect royalty (10–20%) and
  GPU pool (80–90%) per current config.
- Architect royalty sits in `pps_payout_ledger` as `OPEN`, only releases to
  the CPU wallet when 100% of that folder's tasks reach `SUCCESS` — write
  this as an atomic transition, not a polling loop, to avoid double-release
  races.
- GPU shares: `Shares_Credit = Pixel_Count * Average_Raymarching_Steps_Cleared`,
  recorded per verified tile in `gpu_share_ledger`. Payout per worker =
  `(their shares / total shares for folder) * GPU_Pool_Value_Allocation`,
  settled once folder is fully `SUCCESS`.
- **Junk folder penalty**: if ≥50% of a folder's assigned GPU nodes hit a
  hardware crash/compile error, mark folder `DISPUTED` → discard, burn the
  pending architect royalty, blacklist the creator wallet. Implement as a
  server-side watcher, not client-reported.
- **Sybil resistance — stake + slash** (§7.2): GPU workers stake tokens to
  participate; earn a separate uptime reward (funding source TBD — a
  smaller emission stream or held-back percentage of the GPU pool, decide
  before building); stake is slashed on confirmed misbehavior, tied into
  A4's reputation scoring. Needs: stake amount modeling, slash-trigger
  policy (single failure vs. strikes), and an unstake cooldown so a worker
  can't misbehave and exit before a slash lands.

#### A6 — Storage, Stitching & Curation
*Depends on: A4 (needs verified tiles to stitch).*
- Background worker(s) subscribe to folder-completion events.
- Stitch verified tiles/frames into a master image (ImageMagick) or video
  (FFmpeg) as appropriate.
- **Curation review queue** (§7.3): every finished, stitched image enters a
  review queue. A curator gives two independent inputs — a 0-10 quality
  score (rates against the curator's own expectations, feeds back to the
  creator for self-adjustment) and a separate good/bad decision (determines
  save vs. trash). Needs a `curation_reviews` table and a per-creator
  feedback view. Curation outcome never touches the A5 ledger — payment
  already happened at settlement regardless of curation result.
- Good → push finished asset to R2/B2; record public CDN URL. Bad → discard,
  never enters object storage.
- Update `shaders_pool.status` → `COMPLETED`.

#### A7 — Gallery / Archive Frontend
*Depends on: A6 (only curated/saved output should be visible here).*
- Read-only curated gallery pulling from object storage + Postgres
  metadata.
- Filter/search by shader complexity, creator wallet, completion date,
  curation score.
- The A6 review queue UI likely lives alongside this rather than being a
  fully separate build.

---

### Track B — Token & Hardware Wallet Infrastructure

#### B1 — Token/Chain Foundation
*Depends on: nothing internally. A1 and A5 depend on outputs from this
phase, per the cross-track notes above.*
- **Naming: token is Fruit (as in Fruit of Life), subunit is Seed (as in
  Seed of Life)** — satoshi-style subdivision, not whole-token-only. This
  isn't purely a naming choice: PPS payouts (A5's
  `Shares_Credit`-proportional split) are essentially guaranteed to produce
  fractional amounts given many small GPU contributors per folder, so
  subdivision is close to a technical requirement, not a preference — the
  schema's existing `NUMERIC(36,18)` precision on `cpu_royalty_amount`
  already assumes this. **Decide the Fruit-to-Seed ratio now** — 10^18
  Seeds per Fruit matches the existing schema precision and the common
  18-decimal convention, and avoids a later migration if you pick something
  else and have to change it.
- Emission model: minted on verified render volume (no pre-mine) — decide
  whether it needs a dampening curve/cap or stays uncapped (deferred, not
  blocking).
- Tradability: internal-only now, external tradability is a later unlock —
  build the ledger so this is possible later without assuming it up front
  (the bridge-vs-own-chain-DEX question stays deliberately open — the
  original spec eliminates third-party bridges "to remove security
  vulnerabilities," so going tradable later means either a DEX on your own
  chain, or deliberately revisiting that guardrail — not a default choice).
- Define wallet/keypair format and a minimal settlement mechanism (signed-
  transaction ledger is enough to start).
- Expose a `settle(wallet, amount)` interface that A5 (and eventually A2/A4
  auth) can integrate against.
- **Governance** (§7.9): all tunable parameters (royalty split, epsilon,
  loop cap, junk-folder threshold, stake amounts) are fixed config, not a
  live-adjustable table — simpler to build, revisit only if it becomes a
  real limitation.

#### B2 — Keypair Generation & Distribution Appliance
*Depends on: B1's curve/wallet-format decision (the appliance's applet
crypto must match whatever B1 settled on) — hardware bring-up can start in
parallel before that's fully finalized, but applet development proper needs
it locked.*

See §7.11 for the full architecture (ST33 + S3FV9RR + Optiga Trust M) and
§7.11a for the export design; its internal build order (bring-up → on-chip
generation check → applet development → PIN integration → custody flow →
export paths → secure boot → provisioning tooling → enclosure) is already
sequenced there and isn't repeated here.

---

**Suggested starting point:** A1 + a minimal vertical slice of A2/A3/A4 (one
shader, one tile, one worker, no payout) to validate the queue → render →
verify loop end-to-end, run in parallel with B1's early design work (the
emission model and wallet format don't need Track A to exist first) — then
bring A5 online once both A4 is solid and B1 has at least a stub settlement
interface.

---

## 3. Database Schema (from spec — implement as Postgres migrations)

```sql
-- shaders_pool
shader_id         UUID PRIMARY KEY
creator_address   VARCHAR(42)      -- CPU miner wallet
glsl_source       TEXT
status            ENUM('PENDING_RENDER','PROCESSING','COMPLETED','FAILED')
created_at        TIMESTAMP

-- render_tasks
task_id           UUID PRIMARY KEY
shader_id         UUID REFERENCES shaders_pool(shader_id)
tile_coordinates  vec4  -- (x1, y1, x2, y2)
assigned_worker   VARCHAR(42)      -- GPU miner wallet
status            ENUM('QUEUED','ASSIGNED','VERIFYING','SUCCESS')
timeout_clock     TIMESTAMP

-- pps_payout_ledger
payout_id             UUID PRIMARY KEY
folder_id             UUID
cpu_creator_address   VARCHAR(42)
cpu_royalty_amount    NUMERIC(36,18)
total_gpu_shares_pool BIGINT
folder_status         ENUM('OPEN','PROCESSING','SETTLED','DISPUTED')

-- gpu_share_ledger
share_id            UUID PRIMARY KEY
payout_id           UUID REFERENCES pps_payout_ledger(payout_id)
gpu_worker_address  VARCHAR(42)
valid_shares_contributed INT
payout_status       ENUM('PENDING','PAID')

-- curation_reviews (added per §7.3 — was described but missing from schema)
review_id           UUID PRIMARY KEY
shader_id           UUID REFERENCES shaders_pool(shader_id)
curator_id          VARCHAR(42)      -- or an internal curator/staff ID, TBD per your auth model
quality_score        SMALLINT         -- 0-10, independent field
outcome             ENUM('GOOD','BAD')  -- independent field, determines save vs. trash
reviewed_at          TIMESTAMP
```

Note: add a `FAILED`/`DISPUTED` status path to `render_tasks.status` — the spec's
enum is missing an explicit failure terminal state distinct from re-queue.

Note: `VARCHAR(42)` on every address column is carried over from the
original spec (it's Ethereum-style hex-address sizing: `0x` + 40 hex chars).
B1 hasn't actually defined this chain's real address format yet — confirm
it against whatever B1 settles on (ST33/SE050 + secp256k1 doesn't
automatically imply Ethereum-style addressing) before treating this column
size as final, since a mismatch here means a migration later.

---

## 4. Security / Sandboxing Requirements (non-negotiable, build early)

- Every incoming GLSL script passes static analysis (regex/AST) before being
  queued for distribution.
- Hard cap: **256 iterations max** in any `for` loop — reject/re-write scripts
  that exceed this to prevent infinite-loop DoS on GPU workers.
- No filesystem, network, or external-call primitives should ever be reachable
  from a GLSL context, but validate this is actually true for whatever headless
  runner you pick — don't assume compiler sandboxing is complete by default.
- Wallet blacklist check on every upload — blacklisted creator addresses reject
  at ingestion, not just at payout time.

---

## 5. Suggested Repo Layout

```
/server           # Rust (Tokio) API gateway, WS handling, queue mgmt
/server/verify     # consensus + epsilon comparison logic
/server/payout      # PPS ledger logic, folder settlement
/server/stitch      # FFmpeg/ImageMagick pipeline workers
/server/curation    # review queue API, per-creator feedback view (A6/§7.3)
/cpu-client         # C++: shader generator, slicer, packager, uploader
/gpu-client         # C++: headless renderer, task polling, submission
/shared/schema      # SQL migrations, shared types/manifest schema
/gallery            # frontend (A7) + review queue UI
/chain              # Track B, B1: token/settlement layer, wallet format, settle() interface
/appliance          # Track B, B2: C/C++ host MCU firmware, ST33/S3FV9RR/Optiga applets,
                     #   provisioning tooling — kept separate from /server since it's
                     #   embedded firmware, not a service
```

---

## 6. Suggested First Claude Code Session

Start narrow: A1 + a minimal vertical slice of A2/A3/A4 (one shader,
one tile, one worker, no payout) so you can validate the queue → render →
verify loop end-to-end before layering in the economic model. This overlaps
with the note at the end of §2 — the two are the same recommendation.

---

## 7. Open Design Gaps (not in the original spec — resolve before/while building)

The JSON gives you the mechanics; these are the things that mechanics alone
don't answer. Worth a decision (even a placeholder one) before Claude Code
starts writing the economic layer, since retrofitting them later touches the
ledger schema.

### 7.1 Token settlement layer — resolved: standalone, dedicated chain
This network has its own native token, independent of any other project.
That means A5's `pps_payout_ledger` / `gpu_share_ledger` tables need to sit
in front of an actual settlement layer, not just be an internal IOU system.
The full design — emission model, tradability roadmap, wallet/keypair
format, settlement interface — now lives in **§2, Track B, Phase B1**,
since that's also where it needs to be read alongside its build-order
dependencies. Rationale for the two open sub-decisions (emission
dampening curve, and the bridge-vs-own-chain-DEX tradability question) is
preserved there rather than duplicated here.

### 7.2 Sybil resistance for GPU workers — resolved: stake + slash
Node operators stake tokens to participate as GPU workers. Rewarded for
uptime (a smaller, steady payout independent of the PPS render-work payout —
needs its own funding source, since PPS payouts are tied to verified render
volume, not just being online); stake is slashed as punishment for
misbehavior. Concrete pieces to design before implementation:
- **Stake amount**: needs to be high enough that colluding/fabricating
  consensus results costs more than the payout it could steal, but low
  enough that it doesn't gate out legitimate small-hardware operators.
  Worth modeling against expected per-task payout before picking a number.
- **Slashing triggers**: failed consensus checks (§ verification mechanics)
  are the obvious one — decide whether a single failure slashes, or whether
  it's a strikes-based system (some tolerance for legitimate hardware
  flakiness vs. deliberate fabrication looks identical from the server's
  point of view without a pattern threshold).
- **Uptime reward funding**: since this is separate from PPS (which only
  pays for completed verified work), decide where uptime rewards are
  minted from — a separate, smaller emission stream, or held back as a
  percentage of the GPU pool allocation rather than a wholly new source.
- **Unstake/exit process**: cooldown period before a worker can withdraw
  their stake, so a worker can't misbehave and exit before a slash lands.

### 7.3 Curation feedback loop — resolved: human review queue, decoupled from payment
All CPU-generated work is treated and rewarded identically regardless of
curation outcome — curation never touches the PPS ledger. Instead:
- Every finished, verified, stitched image enters a **review queue**.
- A curator gives each image a **0-10 score and a good/bad rating**. Both go
  back to the originating CPU creator (by wallet address), building a
  per-creator rating history they can use to adjust their approach over
  time — this replaces automated fitness scoring with direct human feedback
  to the creator, who does their own manual "breeding" decisions rather than
  the server driving evolution algorithmically.
- **Good → saved** to the gallery/object storage tier. **Bad → trashed** —
  discarded, never enters the public gallery. Either way, PPS payment for
  the underlying render work already happened at settlement and is
  unaffected.

**Resolved: two independent curator inputs, not one derived from the
other.** The 0-10 score rates image quality against the curator's own
expectations — this is the signal that goes back to the creator for
self-adjustment. Good/bad is a separate decision that determines save vs.
trash — a curator could plausibly rate something a 7 and still mark it bad
(or vice versa), so the schema needs both as independent fields, not a
threshold computed from the score.

**Concrete additions this requires beyond what's already in the plan:**
- A `curation_reviews` table: image/shader reference, curator, 0-10 score
  (independent field), good/bad outcome (independent field), timestamp.
- A per-creator feedback view (aggregate score history, good/bad ratio over
  time) — this is the "so they can adjust" mechanism, needs to actually be
  visible to the creator, not just logged server-side.
- The review queue UI itself — likely folds into the §7.10 observability
  dashboard work rather than being a separate build.

**Worth flagging, not blocking on:** a pure-human review queue is a
throughput ceiling — nothing reaches the gallery faster than a curator can
look at it. Fine as the starting point (matches the "start simple, add
automation later if volume outpaces review capacity" instinct), but worth
knowing this is the first place the pipeline will bottleneck if CPU/GPU
throughput scales up before curation capacity does.

### 7.4 Dispute resolution beyond 2-node consensus — resolved: reputation-based tiebreak
When two nodes disagree without either crashing, the tiebreak is decided by
worker reputation rather than blind majority/3rd-node routing. Needs:
- **A reputation score per worker**, built from historical consensus
  agreement rate (this ties directly into §7.2's stake/slash system —
  reputation and stake could reasonably share the same underlying tracking,
  or reputation could gate stake requirements, e.g. established
  high-reputation workers stake less).
- **The actual tiebreak rule**: does higher-reputation-wins settle the
  dispute outright, or does it just weight which node gets a 3rd
  confirmation routed to break the tie faster? Pure reputation-wins is
  simpler to build; weighted-routing is more resistant to a single
  high-reputation node going bad.
- **Reputation decay/recovery**: does a slash (§7.2) also reset or damage
  reputation, and if so does reputation recover over time with continued
  good behavior, or is a slash a permanent mark? Worth deciding since it
  affects whether a legitimately-fixed hardware issue can ever earn back
  trust.

### 7.5 GPU worker capability tiers — adopted
A phone-class GPU and a datacenter card shouldn't get the same task sizes.
Add a lightweight capability probe on worker registration (benchmark render)
and bucket task assignment accordingly, so timeouts aren't constantly tripped
by underpowered nodes and high-end nodes aren't starved with trivial tiles.

### 7.6 Client distribution & versioning — adopted
Both CPU and GPU clients need an update path — a stale client with an
outdated sandbox/verification rule is a security hole, not just a bug.
Minimum: version-check on task poll, server can refuse tasks to/reject
submissions from clients below a minimum version.

### 7.7 Rate limiting / spam at ingestion — adopted
Junk-folder penalty punishes *hardware-crashing* garbage, but doesn't stop an
architect from flood-uploading trivially-valid-but-worthless shaders to farm
queue position or grief the buffer. Add per-wallet upload rate limits
independent of the crash-penalty mechanism.

### 7.8 Data lifecycle — adopted
Failed/discarded shaders, disputed tasks, and blacklisted-wallet submissions
will accumulate. Decide a retention/pruning policy for `shaders_pool` and
`render_tasks` rows that never reach `SUCCESS` — keep for audit trail vs.
periodic archive-and-delete.

### 7.9 Governance of tunable parameters — resolved: fixed constants
Royalty split (10–20%), epsilon (0.5%), loop cap (256), junk-folder threshold
(50%), and the §7.2 staking parameters all live as fixed config values, not
a live-adjustable governance table. Simpler to build and reason about; a
config-file redeploy is the change mechanism if any of these ever need to
move, rather than an on-chain/admin-adjustable parameter with its own audit
trail.

### 7.10 Observability — adopted
None of the above is debuggable without a pool-health view: queue depth,
active workers, tasks/sec, dispute rate, average time-to-settlement per
folder. Worth a minimal internal dashboard from A3 onward, even before
the public gallery (A7) exists.

### 7.11 Keypair generation & distribution appliance — finalized secure element architecture
**Important reframe:** this is not an end-user hardware wallet that a person
carries and uses long-term — it's a generator appliance that produces
keypairs in bulk for distribution. That changes the threat model in one
crucial way: earlier framing treated "the private key must never leave the
chip" as an absolute rule. For *this* device, the key is supposed to leave —
that's the whole point — but the export step becomes the single most
security-critical operation in the design, not something to avoid. "Never
observable in plaintext outside a secure boundary" still applies at every
step *except* the final, deliberate, controlled export to whatever the key's
destination is.

Host MCU (e.g. STM32H7S7L8H6-class Cortex-M7) handles operator UI, batch
control, logging, and orchestration; secure elements do key
generation/storage/PIN-gated operator access, isolated behind I2C. Chip
roles:

- **ST33 — bulk keypair generation.** Its job is throughput: generate a
  keypair on-chip using its hardware RNG, batch after batch.
- **S3FV9RR — boot tracking, temporary key custody, and batch/asset
  bookkeeping.** Holds each freshly generated keypair between generation and
  export, and maintains the audit record (which keypairs were generated, in
  which batch, exported to where, when) — this is the appliance's own
  operational ledger, not a per-wallet asset store.
- **Optiga Trust M — hardware PIN, scoped to *operator* access control.**
  Gates who can operate the appliance at all (unlock it, trigger a
  generation batch, authorize an export) — not an end-user's wallet PIN,
  since there is no end user of this device, only operators.
- **ATECC608 — still dropped** unless a concrete need appears.

### 7.11a Export design — resolved: dual path (offline + encrypted digital)
Keypairs leave the appliance via two supported paths, not one — the
appliance needs to support both, and the operator/workflow presumably
chooses per-batch or per-recipient which path a given keypair takes.
Injection into separate end-user hardware wallets at manufacture is **not**
one of the paths — drop that design entirely.

- **Offline export (paper wallet, QR code, engraved backup).** The private
  key is deliberately brought into a human/printer-visible form at one
  controlled moment. The security-critical control here is physical, not
  cryptographic: who's in the room, what happens to the print buffer/display
  frame buffer immediately after, whether the printer itself can retain a
  copy (many thermal/laser printers cache the page in internal memory —
  confirm your printer model doesn't persist this), and a documented
  chain-of-custody from "key exits secure boundary" to "physical medium
  handed to recipient or sealed for storage." This path has effectively zero
  cryptographic protection once the key is rendered — the entire security
  model shifts to physical/procedural controls at that instant.
- **Encrypted digital delivery.** The appliance encrypts the private key
  under the recipient's public key (recipient must have their own
  keypair already, e.g. via their software wallet's own key generation)
  before the private key ever leaves the secure boundary, and never
  retains a decryptable copy after the encrypted payload is sent.
  **Undelivered/unclaimed policy: discard and regenerate.** If a digital
  delivery fails or is never claimed, the appliance does not retry or
  resend the same key material — it discards that keypair (marking it
  in the audit ledger as generated-but-never-exported, so it's still safe
  to discard per the shared rule below) and generates a fresh keypair for
  a new delivery attempt. This keeps "was this specific key ever exported"
  a clean yes/no with no in-between state to reason about. Note this still
  requires a recipient-public-key intake step *before* export — the
  encryption target has to exist first, per attempt.

**Shared requirement across both paths:** a single, auditable "export
event" — which keypair, which path, which recipient/operator, timestamp —
written to S3FV9RR's batch/audit ledger (§7.11) at the moment of export, not
before. This is what makes "regenerate on appliance failure" (§7.11 above)
safe: if a keypair was never marked as exported, it's safe to discard and
regenerate; if it was marked exported, the appliance must never attempt to
recreate or resend that specific key.

**Resolved: functional split, not threshold signing.** ST33 generates
keypairs; S3FV9RR owns device boot tracking, key storage, and digital wallet
asset storage. This actually lines up well with how these chips are
positioned — S3FV9RR is marketed by Samsung specifically around
hardware-based root-of-trust and secure boot, so using it for boot tracking
plus long-term key/asset custody is a natural fit rather than a mismatch.

**The critical engineering risk this split introduces: the key-transfer
handoff.** Since ST33 generates the keypair but S3FV9RR is the custody chip,
the private key has to move from one secure element to the other at
provisioning time — and that handoff, not the generation or the storage
individually, is the most sensitive moment in the whole pipeline. It must
never cross the ST33↔S3FV9RR link in the clear. Two sound approaches:
- **Wrapped key transport**: ST33 generates the keypair, then encrypts
  (wraps) the private key under a session key established via ECDH between
  the two chips before sending it over; S3FV9RR unwraps it internally and
  the plaintext key never exists outside a chip's own secure boundary at any
  point, including in transit.
- **Generate-on-target instead**: alternative worth considering — have
  S3FV9RR do its own on-chip key generation directly (skip the transfer
  entirely), and use ST33 for a different role (e.g. attestation of the
  S3FV9RR-generated key, or a signing/co-signing step) rather than as the
  keypair originator. This sidesteps the handoff risk entirely if S3FV9RR's
  SDK supports on-chip generation for your use case — worth checking before
  committing to the transfer-based design.
Either way, **plaintext key material must never be observable on the I2C
bus between the two chips** — confirm this is achievable with each vendor's
SDK during the bring-up phase (§ build order step 1) before writing any
provisioning tooling around it.

**This appliance does not sign transactions.** That happens later, on
whatever device the keypair ends up on. S3FV9RR's role here is custody
*until export*, not custody for the keypair's operational lifetime — worth
keeping that distinction explicit in the firmware design so "custody" logic
doesn't accidentally grow into "signing" logic that has no reason to exist
on this device.

**What replaces "seed-backup UX" for a generator appliance:** the equivalent
question isn't "what if a wallet is lost" — it's "what happens to a batch of
generated-but-not-yet-exported keypairs if the appliance is compromised,
loses power, or fails mid-batch." Needs an explicit answer: does S3FV9RR's
temporary custody survive a power loss (and if so, is that a liability — a
half-exported batch sitting in custody is exactly what an attacker wants),
or does an interrupted batch get discarded and regenerated from scratch.
Regeneration is the safer default unless there's a strong reason a specific
keypair must survive appliance failure.

**Curve decision still applies:** since both ST33 and S3FV9RR are
programmable, you can implement whatever curve the destination wallets need,
including secp256k1 if recipients need compatibility with existing wallet
tooling — but you still have to write and get that crypto library audited
on both chips.

**Provisioning / manufacturing line — note this now describes the
appliance's own build, not a wallet assembly line:**
- Personalization station provisions your custom applet/firmware onto both
  ST33 and S3FV9RR (genuine applet/firmware development and loading, not
  just register configuration), and separately configures Optiga Trust M's
  operator-PIN object and try-counter policy.
- Per-unit record for the appliance itself (which physical unit is running
  which firmware version, in which facility) — separate from the batch/audit
  ledger of keypairs it generates.
- Secure boot on the host MCU so compromised firmware can't be flashed
  post-manufacture to exfiltrate key material in transit or forge export
  authorization.

**Suggested build order for this track:**
1. Bring-up: host MCU dev board + ST33 and S3FV9RR official dev/eval kits —
   get I2C comms and independent key-generation/storage round-trips working
   on each chip.
2. Confirm S3FV9RR's SDK supports on-chip key generation (would let you
   skip the cross-chip transfer entirely) — if not, prototype the wrapped
   key-transport handoff between ST33 and S3FV9RR and verify no plaintext
   key material is ever observable on the inter-chip bus.
3. Applet/firmware development on both chips for the destination curve
   (depends on §7.11a).
4. Optiga Trust M PIN object integration — operator try-counter policy,
   lockout/reset UX.
5. Key generation + temporary custody flow; confirm private key material
   never traverses the MCU/I2C bus in plaintext, on any chip, at any stage
   except the deliberate final export.
6. Build both export paths — offline (print/display pipeline + physical
   chain-of-custody procedure) and encrypted digital delivery (recipient
   public-key intake + encryption-before-export) — plus the shared
   export-event audit write to S3FV9RR's ledger.
7. Secure boot + firmware signing on the host MCU.
8. Appliance provisioning tooling and batch/audit-ledger UI for operators.
9. Physical enclosure + operator UI (its own spec once the crypto core
   above is proven).

This track (B2) can run in parallel with Track A — they converge only once
real keypairs are needed to feed B1's settlement layer and A5's payouts,
per the cross-track dependency notes at the top of §2.

---

## 8. Bill of Materials — Keypair Generation & Distribution Appliance

Grouped by subsystem. Where a specific part number is genuinely open
(depends on decisions you haven't made yet), it's flagged rather than
guessed at — picking wrong here is expensive to unwind.

### 8.1 Compute / control
| Part | Role | Notes |
|---|---|---|
| STM32H7S7L8H6 (Cortex-M7, up to 600 MHz) | Host MCU — orchestration, operator UI, export pipeline | No internal flash — requires external OCTOSPI NOR flash (below). Confirm this is still your pick; nothing since has changed it. |
| External OCTOSPI NOR flash (e.g. MX25 or Micron authenticated-boot-capable part) | Firmware storage | Needs to support whatever secure/authenticated boot scheme you use with the H7S7's boot ROM — check part-specific compatibility, don't assume generic QSPI flash is sufficient. |
| Crystal/oscillator for MCU + PMIC (e.g. STPMIC1-family) | Clocking + power rails | Standard supporting components, low-risk selection. |

### 8.2 Secure elements
| Part | Role |
|---|---|
| ST33 (specific variant TBD — e.g. ST33K1M5/ST33J2M0 family) | Bulk keypair generation |
| S3FV9RR | Boot tracking, temporary key custody, batch/export audit ledger |
| Optiga Trust M (specific package TBD — SLS32AIA family) | Operator PIN / try-counter, hardware-enforced lockout |
| ~~ATECC608~~ | Not used — dropped per earlier decision |

**Open:** exact ST33 and Optiga Trust M package/variant, with a concrete
shortlist and verification method now in hand:

- **Candidates:** ST33G1M2 (EAL6+, Java Card 3.0.4, GlobalPlatform 2.2.1,
  proven in shipping products), ST33K1M5 (newer Cortex-M35P core, higher
  throughput, EAL6+/EUCC CC:2022 — worth prioritizing given this device's
  batch-generation workload), ST33J2M0 (SC300 core, well-documented
  I2C/SPI, solid fallback). All are the general-purpose Java Card +
  GlobalPlatform line — not the TPM-only SKU, which is correctly ruled out
  for secp256k1 per the earlier research thread.
- **Verification method, not guesswork:** the deciding question isn't "does
  the datasheet mention secp256k1" (it usually won't — it's not a
  vendor-named curve) but "does this chip's Java Card platform accept
  *custom* EC domain parameters" — that's what lets you supply secp256k1's
  parameters yourself. [ECTester](https://github.com/crocs-muni/ECTester)
  (Masaryk University) tests exactly this empirically against real eval-kit
  samples, including its default test suite's "setting of custom curve
  parameters" check. Order eval kits for the candidates above and run
  ECTester against each before committing to volume.
- **Additional candidate worth testing: NXP EdgeLock SE050/SE051.** Same
  category as ST33/ST31 (Java Card platform, generic custom-curve-creation
  API) — official NXP documentation doesn't list secp256k1 among its named
  curves, but developers on NXP's own community forum have confirmed
  working secp256k1 signing via `Se05x_API_CreateECCurve()` on the SE050-C2
  variant, while the same code fails with a conditions-of-use error on
  SE050-C1. **Variant matters here as much as the family name** — test the
  specific SKU (C1/C2/E/F) you're actually sourcing, don't assume support
  transfers across the SE050 product line.
- **Don't stop at pass/fail:** a chip can accept custom parameters but fall
  back to a slower, non-constant-time software path outside its natively
  accelerated named curves — which reintroduces the exact timing
  side-channel risk a secure element exists to prevent. Use ECTester's
  timing-analysis notebooks (the same methodology that found CVE-2019-14318
  in a production library) to confirm secp256k1 performs comparably to the
  chip's native curves, not just that it technically works.

### 8.3 Operator I/O
| Part | Role | Notes |
|---|---|---|
| Small display (LCD or OLED) | Operator status, batch progress, confirmation prompts | Size/resolution depends on how much info you want visible during export confirmation — worth mocking up the operator flow before picking. |
| Keypad or touch input | Operator PIN entry (gates Optiga Trust M) | Physical keypad is more tamper-resistant and simpler to secure-boot-validate than a touchscreen driver stack; touchscreen is friendlier UX. Your call, not purely technical. |
| Status LEDs (batch running / export in progress / fault) | At-a-glance state without needing the display | Cheap, worth including — an export-in-progress LED that's hard to miss reduces "operator walks away mid-export" risk. |

### 8.4 Export path hardware
| Part | Role | Notes |
|---|---|---|
| Thermal or label printer module, **no internal page cache/retention** | Offline export (paper/QR/engraved-backup path) | This is a genuine selection constraint, not a nice-to-have — many thermal printers buffer the rendered page in onboard RAM or flash. Get the specific model's datasheet confirmation (or test it yourself with a logic analyzer) before committing, not just the marketing sheet. |
| Wired Ethernet controller + PHY (e.g. WIZnet W5500, or an STM32 built-in Ethernet MAC + external PHY) | Encrypted digital export path | Recommend **wired over Wi-Fi** for this specific role — a Wi-Fi stack is a meaningfully larger attack surface to secure-boot-validate and audit than a wired Ethernet controller, and this device doesn't need mobility. |
| (If offline path needs a display-based QR rather than print) small secondary secure display or reuse 8.3's display | QR code rendering for offline export | Only needed if you're doing QR-based offline export rather than printed text/engraving. |

**Open:** exact printer model (pending the no-cache confirmation above) and
whether offline export is print-based, QR-based, or both.

### 8.5 Storage / audit
| Part | Role | Notes |
|---|---|---|
| Small secure microSD or eMMC (encrypted at rest) | Local buffer for the batch/export audit log before it syncs to a backend, if you want the appliance operable offline | Only the audit metadata (which keypair, which path, timestamp) lives here — never key material, per §7.11/§7.11a. |
| Backend sync path (reuses 8.4's Ethernet, or a separate management-only NIC/VLAN) | Periodic audit-ledger sync to wherever your operational records of issued keypairs live | Consider keeping this on a separate network segment from the recipient-delivery path in 8.4 for defense in depth. |

### 8.6 Physical security / enclosure
| Part | Role |
|---|---|
| Tamper-evident enclosure (screws with tamper tape, or a tamper-detect mesh wired to the MCU) | Physical intrusion detection |
| Tamper-detect switch/mesh input to host MCU | Trigger a defined response (wipe pending batch, halt, alert) on case-open |
| EMI shielding around the secure element cluster | Reduces side-channel leakage risk during key generation |

**Open:** how aggressive to go here (a simple tamper-tape seal vs. an active
mesh that wipes on intrusion) — this is a cost/risk tradeoff specific to how
this appliance will be physically deployed (locked room vs. more exposed
environment), not something to default on without knowing that context.

### 8.7 Development / debug (not shipped in production units)
| Part | Role | Notes |
|---|---|---|
| SWD/JTAG debug header | Firmware development and bring-up | **Must be fused off or physically removed on production units** — a live debug port on a shipped appliance defeats secure boot entirely. |
| USB-to-serial or ST-Link probe | Dev-time programming/logging | Bench equipment, not part of the appliance BOM proper. |
| ST33 and S3FV9RR official eval/dev kits | Bring-up (§ build order step 1) | One-time development cost, not a per-unit BOM line. |

---

**Summary of what's still open before this BOM is order-ready:** exact ST33
and Optiga Trust M SKUs, printer model (pending cache-retention
verification), display/keypad vs touchscreen choice, and how aggressive the
tamper-response design needs to be. Everything else in the list is settled
by decisions already made in §7.11/§7.11a.
