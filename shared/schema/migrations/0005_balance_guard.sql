-- Defense-in-depth alongside chain::settle()'s new negative-amount guard:
-- no code path should ever be able to drive a wallet's balance below zero,
-- even if a future caller passes a bad amount.
ALTER TABLE token_balances ADD CONSTRAINT token_balances_balance_non_negative CHECK (balance >= 0);
