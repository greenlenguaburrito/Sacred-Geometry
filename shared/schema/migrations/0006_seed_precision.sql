-- Fruit-to-Seed ratio decided as 10^6 (not the 10^18/satoshi-style depth
-- floated in master_plan_1.md §2 Track B/B1) -- this network's real value
-- range doesn't need 18 fractional digits, and 12 fewer decimal places of
-- noise makes every displayed amount readable. Scale drops from 18 to 6;
-- precision stays at 36, so the whole-Fruit side gains headroom (30 digits
-- instead of 18) -- useful once resolution/tile governance caps go up.
ALTER TABLE pps_payout_ledger ALTER COLUMN cpu_royalty_amount TYPE NUMERIC(36, 6);
ALTER TABLE pps_payout_ledger ALTER COLUMN gpu_pool_value TYPE NUMERIC(36, 6);
ALTER TABLE token_balances ALTER COLUMN balance TYPE NUMERIC(36, 6);
ALTER TABLE token_transactions ALTER COLUMN amount TYPE NUMERIC(36, 6);
ALTER TABLE worker_stakes ALTER COLUMN staked_amount TYPE NUMERIC(36, 6);
