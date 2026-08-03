//! B1's real settlement/ledger layer (§2 Track B, §7.1). A single
//! authoritative Postgres ledger, not a stub A5 was built against pending
//! something more real later -- the plan's own bar for B1 is "a minimal
//! settlement mechanism (signed-transaction ledger is enough to start),"
//! which this is. External tradability (bridge vs. own-chain DEX, §7.1) is
//! the piece still deliberately open, not this.
//!
//! Two operations, functionally distinct:
//! - `settle()` is a **mint**, not a transfer: §7.1's emission model is
//!   "minted on verified render volume (no pre-mine)," so there's no
//!   pre-funded pool to debit from -- every settlement call brings new
//!   Fruit into existence for that wallet.
//! - `transfer()` is a real wallet-to-wallet move within this ledger --
//!   debits one balance and credits another atomically, mints nothing.
//!
//! `amount` throughout is denominated in Fruit, the NUMERIC(36,6)
//! whole-token unit -- Seed is the 10^6-per-Fruit atomic subunit per
//! 0006_seed_precision.sql; nothing here does integer Seed accounting yet.
//!
//! Lives inside the server crate for now rather than a separate `/chain`
//! service (see `/chain/README.md`) — extracting it into a real standalone
//! settlement layer is exactly the kind of thing that should happen once
//! this needs to scale beyond one Postgres instance, not before.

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

/// Moves `amount` Fruit from `from` to `to` atomically. Returns `Ok(false)`
/// (not an error) if `from` doesn't have enough balance -- an
/// insufficient-funds transfer is an expected outcome a caller checks for,
/// not a server fault. The debit is a single conditional UPDATE
/// (`WHERE balance >= amount`), not a read-then-write -- same
/// race-free-claim pattern as A5's settlement/ownership checks elsewhere
/// in this codebase, so two concurrent transfers from the same wallet
/// can't both read a stale balance and jointly overdraw it.
pub async fn transfer(db: &PgPool, from: &str, to: &str, amount: &BigDecimal) -> Result<bool, sqlx::Error> {
    if amount <= &BigDecimal::from(0) {
        return Err(sqlx::Error::Protocol(format!(
            "chain::transfer called with non-positive amount ({amount}) from {from} to {to}"
        )));
    }
    if from.eq_ignore_ascii_case(to) {
        return Err(sqlx::Error::Protocol(format!(
            "chain::transfer called with from == to ({from}) -- self-transfers aren't meaningful"
        )));
    }

    let mut tx = db.begin().await?;

    let debited = sqlx::query("UPDATE token_balances SET balance = balance - $1 WHERE wallet_address = $2 AND balance >= $1")
        .bind(amount)
        .bind(from)
        .execute(&mut *tx)
        .await?;

    if debited.rows_affected() == 0 {
        // Insufficient balance (or `from` has never earned anything, so no
        // row exists at all) -- roll back and report as a normal outcome.
        tx.rollback().await?;
        return Ok(false);
    }

    sqlx::query(
        "INSERT INTO token_balances (wallet_address, balance) VALUES ($1, $2)
         ON CONFLICT (wallet_address) DO UPDATE SET balance = token_balances.balance + EXCLUDED.balance",
    )
    .bind(to)
    .bind(amount)
    .execute(&mut *tx)
    .await?;

    sqlx::query("INSERT INTO token_transactions (wallet_address, amount, reason) VALUES ($1, $2, $3)")
        .bind(from)
        .bind(-amount.clone())
        .bind(format!("transfer:to:{to}"))
        .execute(&mut *tx)
        .await?;
    sqlx::query("INSERT INTO token_transactions (wallet_address, amount, reason) VALUES ($1, $2, $3)")
        .bind(to)
        .bind(amount)
        .bind(format!("transfer:from:{from}"))
        .execute(&mut *tx)
        .await?;

    tx.commit().await?;
    Ok(true)
}
