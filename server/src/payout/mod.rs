//! A5 — PPS payout ledger (+ junk-folder penalty).
//!
//! `V_total = resolution_area * shader_complexity_multiplier`, split into
//! architect royalty and GPU pool at upload time (`create_payout_ledger`,
//! called from routes/upload.rs). Deliberately NOT multiplied by tile
//! count: for a single image, tile count is a work-distribution artifact
//! (how many pieces it's cut into for parallel rendering), not additional
//! real content — multiplying by it would let an uploader mint more Fruit
//! for the same image just by slicing it finer, with zero additional
//! rendering work actually done. GPU shares
//! accumulate per verified tile (`record_share_and_settle_if_complete`,
//! called from routes/worker.rs on every new SUCCESS) using each tile's
//! already-recorded `step_count` as `Shares_Credit` — Pixel_Count *
//! Average_Raymarching_Steps_Cleared collapses to exactly that, since
//! average-steps-per-pixel * pixel-count = total steps.
//!
//! Both workers get credited on a Match (both genuinely did the verified
//! work); only the winner gets credited on a decisive §7.4 reputation
//! tiebreak (the loser was wrong, shouldn't be paid) — a real design
//! choice the plan doesn't fully resolve, made explicit here rather than
//! left implicit.
//!
//! Folder completion is checked by **tile bounds**, not `tile_group_id`:
//! a failure-retry (`handle_task_failure`) spawns a *fresh* tile_group for
//! the same tile rather than adding a third replica to the original group
//! (keeping A4's two-replica consensus logic simple), so "this folder is
//! done" has to mean "every distinct tile has at least one SUCCESS
//! somewhere across however many tile_groups it took," not "every
//! tile_group has one."

use axum::http::StatusCode;
use bigdecimal::BigDecimal;
use sqlx::PgPool;
use std::str::FromStr;
use uuid::Uuid;

use crate::{chain, AppState};

fn internal_err<E: std::fmt::Display>(e: E) -> (StatusCode, String) {
    tracing::error!("internal error: {}", e);
    (StatusCode::INTERNAL_SERVER_ERROR, "internal error".into())
}

/// Fruit-to-Seed ratio (10^6 Seed per Fruit — see 0006_seed_precision.sql);
/// matches the schema's NUMERIC(36,6) columns.
pub(crate) const SEED_DECIMALS: usize = 6;

fn to_bigdecimal(v: f64) -> Result<BigDecimal, (StatusCode, String)> {
    BigDecimal::from_str(&format!("{:.*}", SEED_DECIMALS, v)).map_err(internal_err)
}

/// Called once per job-folder, right after A3's upload handler inserts the
/// shader/render_task rows. Computes V_total and splits it into the fixed
/// architect royalty and GPU pool value for this folder.
pub async fn create_payout_ledger(
    db: &PgPool,
    folder_id: Uuid,
    cpu_creator_address: &str,
    resolution_width: i32,
    resolution_height: i32,
    shader_complexity_estimate: f64,
    royalty_share: f64,
) -> Result<(), (StatusCode, String)> {
    let resolution_area = (resolution_width as f64) * (resolution_height as f64);
    let v_total = resolution_area * shader_complexity_estimate;
    let cpu_royalty_amount = to_bigdecimal(v_total * royalty_share)?;
    let gpu_pool_value = to_bigdecimal(v_total * (1.0 - royalty_share))?;

    sqlx::query(
        "INSERT INTO pps_payout_ledger
            (folder_id, cpu_creator_address, cpu_royalty_amount, gpu_pool_value, folder_status)
         VALUES ($1, $2, $3, $4, 'OPEN')",
    )
    .bind(folder_id)
    .bind(cpu_creator_address)
    .bind(cpu_royalty_amount)
    .bind(gpu_pool_value)
    .execute(db)
    .await
    .map_err(internal_err)?;

    Ok(())
}

/// Records a verified tile's share credit for `worker_wallet`, then checks
/// whether the whole folder is now complete and settles it if so. Call
/// this for every task that just became SUCCESS (both tasks on a Match,
/// only the winner on a decisive tiebreak).
pub async fn record_share_and_settle_if_complete(
    state: &AppState,
    task_id: Uuid,
    worker_wallet: &str,
    step_count: i64,
) -> Result<(), (StatusCode, String)> {
    let row: Option<(Uuid, Uuid)> = sqlx::query_as(
        "SELECT jf.folder_id, pl.payout_id
         FROM render_tasks rt
         JOIN shaders_pool sp ON sp.shader_id = rt.shader_id
         JOIN job_folders jf ON jf.folder_id = sp.folder_id
         JOIN pps_payout_ledger pl ON pl.folder_id = jf.folder_id
         WHERE rt.task_id = $1",
    )
    .bind(task_id)
    .fetch_optional(&state.db)
    .await
    .map_err(internal_err)?;

    let Some((folder_id, payout_id)) = row else {
        return Err((
            StatusCode::INTERNAL_SERVER_ERROR,
            "task has no payout ledger row for its folder (data integrity)".into(),
        ));
    };

    sqlx::query(
        "INSERT INTO gpu_share_ledger (payout_id, gpu_worker_address, valid_shares_contributed)
         VALUES ($1, $2, $3)",
    )
    .bind(payout_id)
    .bind(worker_wallet)
    .bind(step_count)
    .execute(&state.db)
    .await
    .map_err(internal_err)?;

    sqlx::query("UPDATE pps_payout_ledger SET total_gpu_shares_pool = total_gpu_shares_pool + $1 WHERE payout_id = $2")
        .bind(step_count)
        .bind(payout_id)
        .execute(&state.db)
        .await
        .map_err(internal_err)?;

    maybe_settle_folder(state, folder_id, payout_id).await
}

async fn maybe_settle_folder(state: &AppState, folder_id: Uuid, payout_id: Uuid) -> Result<(), (StatusCode, String)> {
    // "Complete" = every distinct tile (by bounds) has at least one SUCCESS
    // row somewhere, regardless of how many tile_group_id retries it took.
    let (has_incomplete_tile,): (bool,) = sqlx::query_as(
        "SELECT EXISTS (
             SELECT 1 FROM render_tasks rt
             JOIN shaders_pool sp ON sp.shader_id = rt.shader_id
             WHERE sp.folder_id = $1
             GROUP BY rt.tile_x1, rt.tile_y1, rt.tile_x2, rt.tile_y2
             HAVING COUNT(*) FILTER (WHERE rt.status = 'SUCCESS') = 0
         )",
    )
    .bind(folder_id)
    .fetch_one(&state.db)
    .await
    .map_err(internal_err)?;

    if has_incomplete_tile {
        return Ok(());
    }

    // Atomic claim: only whichever concurrent submission gets here first
    // (status flips OPEN -> PROCESSING) actually pays out. Everyone else's
    // UPDATE matches zero rows and returns None. This is what the plan
    // means by "an atomic transition, not a polling loop, to avoid
    // double-release races."
    let claimed: Option<(String, BigDecimal, BigDecimal)> = sqlx::query_as(
        "UPDATE pps_payout_ledger SET folder_status = 'PROCESSING'
         WHERE payout_id = $1 AND folder_status = 'OPEN'
         RETURNING cpu_creator_address, cpu_royalty_amount, gpu_pool_value",
    )
    .bind(payout_id)
    .fetch_optional(&state.db)
    .await
    .map_err(internal_err)?;

    let Some((cpu_creator_address, cpu_royalty_amount, gpu_pool_value)) = claimed else {
        return Ok(()); // already settled/settling/disputed elsewhere
    };

    chain::settle(&state.db, &cpu_creator_address, &cpu_royalty_amount, "architect_royalty")
        .await
        .map_err(internal_err)?;

    // §7.2: a slice of the pool is held back for uptime rewards before the
    // remainder is split by render share — "held-back percentage of the
    // GPU pool" per the plan, rather than a wholly separate emission.
    // uptime_reward_share is a fixed governance literal, so a one-time
    // string-formatted conversion is fine; everything derived from it below
    // stays in BigDecimal rather than round-tripping actual payout amounts
    // through f64, which can't represent these values exactly at scale.
    let uptime_share_bd = to_bigdecimal(state.config.uptime_reward_share)?;
    let uptime_pool_value = &gpu_pool_value * &uptime_share_bd;
    let render_pool_value = &gpu_pool_value - &uptime_pool_value;

    let shares: Vec<(String, i64)> = sqlx::query_as(
        "SELECT gpu_worker_address, SUM(valid_shares_contributed)::bigint
         FROM gpu_share_ledger WHERE payout_id = $1 GROUP BY gpu_worker_address",
    )
    .bind(payout_id)
    .fetch_all(&state.db)
    .await
    .map_err(internal_err)?;

    let total_shares: i64 = shares.iter().map(|(_, s)| *s).sum();
    if total_shares > 0 {
        let total_shares_bd = BigDecimal::from(total_shares);
        for (worker, worker_shares) in shares {
            let fraction = BigDecimal::from(worker_shares) / &total_shares_bd;
            let amount = &render_pool_value * &fraction;
            chain::settle(&state.db, &worker, &amount, "gpu_render_reward")
                .await
                .map_err(internal_err)?;
        }
    }

    // Uptime rewards go to whichever staked workers are currently active —
    // a simple presence proxy (recent last_seen_at), not a real
    // heartbeat/uptime-tracking system; the plan doesn't fully resolve how
    // "uptime" should be measured either. If nobody currently qualifies,
    // this round's uptime_pool_value is simply never minted (not carried
    // over to the next folder) — a known simplification.
    if uptime_pool_value > BigDecimal::from(0) {
        let eligible: Vec<(String,)> = sqlx::query_as(
            "SELECT ws.wallet_address
             FROM worker_stakes ws
             JOIN workers w ON w.wallet_address = ws.wallet_address
             WHERE ws.status IN ('ACTIVE', 'UNSTAKING')
               AND ws.staked_amount >= $1
               AND w.last_seen_at > now() - interval '5 minutes'",
        )
        .bind(to_bigdecimal(state.config.min_stake_amount)?)
        .fetch_all(&state.db)
        .await
        .map_err(internal_err)?;

        if !eligible.is_empty() {
            let per_worker = &uptime_pool_value / BigDecimal::from(eligible.len() as i64);
            for (worker,) in eligible {
                chain::settle(&state.db, &worker, &per_worker, "uptime_reward")
                    .await
                    .map_err(internal_err)?;
            }
        }
    }

    sqlx::query("UPDATE gpu_share_ledger SET payout_status = 'PAID' WHERE payout_id = $1")
        .bind(payout_id)
        .execute(&state.db)
        .await
        .map_err(internal_err)?;

    sqlx::query("UPDATE pps_payout_ledger SET folder_status = 'SETTLED' WHERE payout_id = $1")
        .bind(payout_id)
        .execute(&state.db)
        .await
        .map_err(internal_err)?;

    Ok(())
}

/// A worker just reported that `task_id` failed to render (compile error /
/// crash). Marks the task FAILED, then checks whether this folder has hit
/// the §4/A5 junk-folder threshold (>= `junk_folder_crash_threshold` of its
/// render_tasks now FAILED). Below threshold: give the tile another shot
/// with a fresh replica pair. At/above threshold: discard the folder
/// (mark DISPUTED — its architect royalty simply never gets minted, which
/// is what "burn the pending royalty" means when nothing was pre-funded to
/// begin with) and blacklist the creator wallet.
pub async fn handle_task_failure(state: &AppState, task_id: Uuid) -> Result<(), (StatusCode, String)> {
    let row: Option<(Uuid, Uuid, i32, i32, i32, i32, i16)> = sqlx::query_as(
        "SELECT sp.folder_id, rt.shader_id, rt.tile_x1, rt.tile_y1, rt.tile_x2, rt.tile_y2, rt.difficulty_tier
         FROM render_tasks rt
         JOIN shaders_pool sp ON sp.shader_id = rt.shader_id
         WHERE rt.task_id = $1",
    )
    .bind(task_id)
    .fetch_optional(&state.db)
    .await
    .map_err(internal_err)?;

    let Some((folder_id, shader_id, x1, y1, x2, y2, difficulty_tier)) = row else {
        return Err((
            StatusCode::INTERNAL_SERVER_ERROR,
            "failed task has no folder (data integrity)".into(),
        ));
    };

    let (failed_count, total_count): (i64, i64) = sqlx::query_as(
        "SELECT count(*) FILTER (WHERE rt.status = 'FAILED')::bigint, count(*)::bigint
         FROM render_tasks rt
         JOIN shaders_pool sp ON sp.shader_id = rt.shader_id
         WHERE sp.folder_id = $1",
    )
    .bind(folder_id)
    .fetch_one(&state.db)
    .await
    .map_err(internal_err)?;

    let fraction = failed_count as f64 / (total_count.max(1) as f64);

    if fraction >= state.config.junk_folder_crash_threshold {
        let claimed: Option<(String,)> = sqlx::query_as(
            "UPDATE pps_payout_ledger SET folder_status = 'DISPUTED'
             WHERE folder_id = $1 AND folder_status = 'OPEN'
             RETURNING cpu_creator_address",
        )
        .bind(folder_id)
        .fetch_optional(&state.db)
        .await
        .map_err(internal_err)?;

        if let Some((creator,)) = claimed {
            sqlx::query(
                "INSERT INTO wallet_blacklist (wallet_address, reason) VALUES ($1, $2)
                 ON CONFLICT (wallet_address) DO NOTHING",
            )
            .bind(&creator)
            .bind("junk-folder: hardware-crash/compile-error rate hit the §4 threshold")
            .execute(&state.db)
            .await
            .map_err(internal_err)?;

            tracing::warn!(
                folder_id = %folder_id,
                creator = %creator,
                fraction,
                "folder marked DISPUTED (junk-folder penalty), creator wallet blacklisted"
            );
        }
    } else {
        crate::routes::worker::requeue_fresh_replica_pair(state, shader_id, (x1, y1, x2, y2), difficulty_tier).await?;
    }

    Ok(())
}
