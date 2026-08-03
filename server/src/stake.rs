//! §7.2 — Sybil resistance: stake + slash.
//!
//! Staking is opt-in, not a gate on participation (see
//! `shared/schema/migrations/0004_stake.sql`'s doc comment for why —
//! tokens are minted on verified render volume, so a brand-new worker has
//! nothing to stake with). What staking buys a worker: eligibility for
//! uptime rewards (`payout::maybe_settle_folder`), and real value at risk
//! if they're confirmed to be misbehaving.

use axum::http::StatusCode;
use bigdecimal::BigDecimal;
use std::str::FromStr;

use crate::{payout::SEED_DECIMALS, AppState};

fn internal_err<E: std::fmt::Display>(e: E) -> (StatusCode, String) {
    tracing::error!("internal error: {}", e);
    (StatusCode::INTERNAL_SERVER_ERROR, "internal error".into())
}

/// Moves `amount` from the wallet's token_balances into worker_stakes.
/// Re-staking while UNSTAKING cancels the pending unstake (back to ACTIVE)
/// — simplest reasonable behavior, rather than a separate "re-activate"
/// step.
pub async fn stake(state: &AppState, wallet_address: &str, amount: &BigDecimal) -> Result<(), (StatusCode, String)> {
    let mut tx = state.db.begin().await.map_err(internal_err)?;

    let updated = sqlx::query(
        "UPDATE token_balances SET balance = balance - $1 WHERE wallet_address = $2 AND balance >= $1",
    )
    .bind(amount)
    .bind(wallet_address)
    .execute(&mut *tx)
    .await
    .map_err(internal_err)?;

    if updated.rows_affected() == 0 {
        return Err((StatusCode::BAD_REQUEST, "insufficient token balance to stake that amount".into()));
    }

    sqlx::query(
        "INSERT INTO worker_stakes (wallet_address, staked_amount, status)
         VALUES ($1, $2, 'ACTIVE')
         ON CONFLICT (wallet_address) DO UPDATE
           SET staked_amount = worker_stakes.staked_amount + EXCLUDED.staked_amount,
               status = 'ACTIVE',
               unstake_requested_at = NULL",
    )
    .bind(wallet_address)
    .bind(amount)
    .execute(&mut *tx)
    .await
    .map_err(internal_err)?;

    tx.commit().await.map_err(internal_err)
}

/// Starts the unstake cooldown. Withdrawal doesn't happen here — see
/// `finalize_matured_unstakes` — so the stake is still slashable for the
/// full cooldown window.
pub async fn request_unstake(state: &AppState, wallet_address: &str) -> Result<(), (StatusCode, String)> {
    let updated = sqlx::query(
        "UPDATE worker_stakes SET status = 'UNSTAKING', unstake_requested_at = now()
         WHERE wallet_address = $1 AND status = 'ACTIVE' AND staked_amount > 0",
    )
    .bind(wallet_address)
    .execute(&state.db)
    .await
    .map_err(internal_err)?;

    if updated.rows_affected() == 0 {
        return Err((StatusCode::BAD_REQUEST, "no active stake to unstake".into()));
    }
    Ok(())
}

/// Background reaper (run on an interval from main.rs, alongside the A4
/// timeout reaper): finalizes any unstake whose cooldown has elapsed,
/// crediting the remaining staked_amount back to token_balances.
pub async fn finalize_matured_unstakes(state: &AppState) -> anyhow::Result<()> {
    let matured: Vec<(String, BigDecimal)> = sqlx::query_as(
        "UPDATE worker_stakes
         SET status = 'WITHDRAWN'
         WHERE status = 'UNSTAKING'
           AND unstake_requested_at < now() - make_interval(secs => $1)
         RETURNING wallet_address, staked_amount",
    )
    .bind(state.config.unstake_cooldown_secs as f64)
    .fetch_all(&state.db)
    .await?;

    for (wallet, amount) in matured {
        crate::chain::settle(&state.db, &wallet, &amount, "unstake_withdrawal").await?;
        tracing::info!(wallet = %wallet, amount = %amount, "unstake cooldown elapsed, stake withdrawn");
    }
    Ok(())
}

/// Called whenever a staked worker loses a §7.4 reputation tiebreak.
/// No-ops silently for unstaked workers — staking is what exposes a worker
/// to this in the first place. Strikes accumulate rather than slashing on
/// the first loss: §7.2 flags "single failure vs. strikes" as the open
/// question, and argues a single lost tiebreak can't be distinguished from
/// legitimate hardware flakiness without a pattern.
pub async fn record_strike_and_maybe_slash(state: &AppState, wallet_address: &str) -> Result<(), (StatusCode, String)> {
    let row: Option<(BigDecimal, i32)> = sqlx::query_as(
        "UPDATE worker_stakes SET slash_strikes = slash_strikes + 1
         WHERE wallet_address = $1 AND status IN ('ACTIVE', 'UNSTAKING') AND staked_amount > 0
         RETURNING staked_amount, slash_strikes",
    )
    .bind(wallet_address)
    .fetch_optional(&state.db)
    .await
    .map_err(internal_err)?;

    let Some((staked_amount, strikes)) = row else {
        return Ok(()); // not staked — nothing to slash
    };

    if strikes < state.config.slash_strike_threshold as i32 {
        return Ok(());
    }

    // slash_fraction is a fixed governance literal, so a one-time
    // string-formatted conversion is fine; staked_amount itself (which can
    // be large/precise) stays in BigDecimal rather than round-tripping
    // through f64.
    let slash_fraction_bd =
        BigDecimal::from_str(&format!("{:.*}", SEED_DECIMALS, state.config.slash_fraction)).map_err(internal_err)?;
    let slash_amount = &staked_amount * &slash_fraction_bd;

    // Slashed value is burned, not redistributed — it just never comes
    // back out of worker_stakes. No settle() call: burning is the absence
    // of a mint/credit, not a transaction of its own.
    sqlx::query(
        "UPDATE worker_stakes
         SET staked_amount = GREATEST(staked_amount - $1, 0), slash_strikes = 0
         WHERE wallet_address = $2",
    )
    .bind(&slash_amount)
    .bind(wallet_address)
    .execute(&state.db)
    .await
    .map_err(internal_err)?;

    tracing::warn!(
        wallet = %wallet_address,
        slashed = %slash_amount,
        strikes,
        "stake slashed after confirmed misbehavior pattern"
    );

    Ok(())
}
