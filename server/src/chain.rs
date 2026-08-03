//! B1 stub settlement interface (§2 Track B, §7.1).
//!
//! This is NOT Track B's real token/chain layer — it's the minimal "stub
//! ledger" the plan explicitly says A5 can be built and tested against
//! before B1 is fully live. `settle()` is a mint operation, not a transfer:
//! §7.1's emission model is "minted on verified render volume (no
//! pre-mine)," so there's no pre-funded pool to debit from — every
//! settlement call brings new Fruit into existence for that wallet (`amount`
//! is denominated in Fruit, the NUMERIC(36,6) whole-token unit — Seed is
//! the 10^6-per-Fruit atomic subunit per 0006_seed_precision.sql; nothing
//! here does integer Seed accounting yet, that's still B1 work).
//!
//! Lives inside the server crate for now rather than a separate `/chain`
//! service (see `/chain/README.md`) — extracting it into a real standalone
//! settlement layer is exactly the kind of thing that should happen once
//! B1's wallet/keypair format and chain design are actually decided, not
//! before.

use bigdecimal::BigDecimal;
use sqlx::PgPool;

pub async fn settle(db: &PgPool, wallet_address: &str, amount: &BigDecimal, reason: &str) -> Result<(), sqlx::Error> {
    if amount < &BigDecimal::from(0) {
        return Err(sqlx::Error::Protocol(format!(
            "chain::settle called with negative amount ({amount}) for wallet {wallet_address}, reason {reason}"
        )));
    }

    let mut tx = db.begin().await?;

    sqlx::query(
        "INSERT INTO token_balances (wallet_address, balance) VALUES ($1, $2)
         ON CONFLICT (wallet_address) DO UPDATE SET balance = token_balances.balance + EXCLUDED.balance",
    )
    .bind(wallet_address)
    .bind(amount)
    .execute(&mut *tx)
    .await?;

    sqlx::query("INSERT INTO token_transactions (wallet_address, amount, reason) VALUES ($1, $2, $3)")
        .bind(wallet_address)
        .bind(amount)
        .bind(reason)
        .execute(&mut *tx)
        .await?;

    tx.commit().await
}
