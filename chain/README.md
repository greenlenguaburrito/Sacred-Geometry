# Track B, B1 — token/settlement layer

Wallet/keypair format, emission model, and settlement interface are real,
not stubs. See `master_plan_1.md` §2 Track B, §7.1.

- **Format**: ed25519 keypair; wallet address = `0x` + first 20 bytes of
  SHA-256(pubkey) (`server/src/auth.rs::derive_wallet_address`). Fixed —
  this is the real decision, not a placeholder pending a later swap.
- **Fruit/Seed**: 10^6 Seed per Fruit (`shared/schema/migrations/0006_seed_precision.sql`).
  All ledger columns are NUMERIC(36,6) Fruit amounts.
- **Emission**: mint-on-settle, no pre-mine (`server/src/chain.rs::settle`) —
  every payout is a fresh mint against verified render volume, not a debit
  from a pre-funded pool.
- **Settlement interface**: `chain::settle(db, wallet_address, amount, reason)`,
  called from `payout::` (A5's PPS ledger) and `stake::` (slash burns).
- **Signing**: `wallet-cli/` — a real self-custodial Rust CLI (ed25519-dalek)
  that generates/holds a keypair and signs requests. Stands in for B2's
  physical secure-element appliance (`appliance/README.md`) with a software
  equivalent — same identity/signing role, no hardware to fabricate here.
  cpu-client/gpu-client shell out to it via `--wallet-key <path>` instead of
  hand-rolling ed25519 in C++.
- **Balance lookup**: `GET /wallet/:address/balance` — public ledger state,
  no auth needed to read it.

Tradability/external-chain questions (§7.1: bridge vs. own-chain DEX) are
still open and out of scope here — this is an internal-only ledger.
