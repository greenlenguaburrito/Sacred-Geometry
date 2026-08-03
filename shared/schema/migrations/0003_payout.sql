-- A5 payout ledger + a minimal B1 stub settlement layer.
--
-- B1 (Track B) is a real design gap this scaffold doesn't fill — but §2's
-- own dependency note says "A5 can be built and tested against a stub
-- ledger before B1 is fully live." token_balances/token_transactions ARE
-- that stub: an internal-only ledger (§7.1 "tradability: internal-only
-- now"). Tokens are minted at settle() time, not moved from a pre-funded
-- pool — §7.1's emission model is "minted on verified render volume (no
-- pre-mine)" — so there's nothing to escrow ahead of time.
CREATE TABLE token_balances (
    wallet_address VARCHAR(42) PRIMARY KEY,
    balance        NUMERIC(36, 18) NOT NULL DEFAULT 0
);

CREATE TABLE token_transactions (
    transaction_id UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    wallet_address VARCHAR(42) NOT NULL,
    amount         NUMERIC(36, 18) NOT NULL,
    reason         TEXT NOT NULL,
    created_at     TIMESTAMPTZ NOT NULL DEFAULT now()
);
CREATE INDEX idx_token_transactions_wallet ON token_transactions(wallet_address);

-- A5: the fixed GPU-pool Seed value for a folder, set once at upload time
-- (V_total * (1 - royalty_share)) and split proportionally at settlement.
-- Distinct from the existing total_gpu_shares_pool column, which is now
-- actively maintained as a running sum of verified tiles' step_count
-- ("Shares_Credit") — previously present in the schema but unused.
ALTER TABLE pps_payout_ledger ADD COLUMN gpu_pool_value NUMERIC(36, 18) NOT NULL DEFAULT 0;
