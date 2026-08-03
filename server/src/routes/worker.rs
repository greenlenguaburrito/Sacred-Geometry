//! A4 — GPU worker client server-side counterpart: registration with a
//! capability probe (§7.5), task poll, and submission.
//!
//! Real two-worker redundant consensus (§2 A4) is wired in here: A3
//! (routes/upload.rs) now inserts two render_task replicas per tile sharing
//! a `tile_group_id`. The first worker to submit for a tile_group parks its
//! result in VERIFYING; the second worker's submission triggers the actual
//! epsilon/step-count comparison (server::verify), with disagreements
//! resolved by §7.4's reputation-based tiebreak.
//!
//! Multi-GPU / multiple-workers-per-operator note: nothing here assumes a
//! single worker per person or per machine — anyone can run any number of
//! gpu-client processes (one per GPU, or more), each registering its own
//! wallet_address and polling independently; `poll()`'s self-collision
//! guard below is what keeps that safe (see its doc comment).

use axum::{extract::State, http::StatusCode, Json};
use base64::Engine;
use chrono::{Duration, Utc};
use uuid::Uuid;

use crate::models::{
    TaskAssignment, TaskFailureReport, TaskPollRequest, TaskSubmission, TileBounds, WorkerRegistration,
};
use crate::{auth, payout, redis_queue, stake, verify, AppState};

const TASK_TIMEOUT_SECS: i64 = 300;
/// Bounded retry budget for poll()'s self-collision guard (see its doc
/// comment) — avoids a worker looping forever against a queue that happens
/// to be dominated by its own already-held sibling tiles.
const MAX_POLL_ATTEMPTS: u32 = 5;

/// Bucket a raw benchmark score into a capability tier (§7.5). Coarse
/// on purpose — refine the cutoffs once real benchmark data exists.
fn capability_tier_for(benchmark_score: f64) -> i16 {
    if benchmark_score >= 1000.0 {
        3
    } else if benchmark_score >= 100.0 {
        2
    } else {
        1
    }
}

pub async fn register(
    State(state): State<AppState>,
    Json(reg): Json<WorkerRegistration>,
) -> Result<StatusCode, (StatusCode, String)> {
    auth::check_min_version(&reg.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    auth::verify_signed_request(
        &reg.wallet_address,
        &reg.public_key_hex,
        &reg.signature,
        format!("register:{}", reg.client_version).as_bytes(),
    )
    .map_err(|e| (StatusCode::UNAUTHORIZED, e.to_string()))?;

    let tier = capability_tier_for(reg.benchmark_score);

    sqlx::query(
        "INSERT INTO workers (wallet_address, capability_tier, client_version, last_seen_at)
         VALUES ($1, $2, $3, now())
         ON CONFLICT (wallet_address) DO UPDATE
           SET capability_tier = EXCLUDED.capability_tier,
               client_version = EXCLUDED.client_version,
               last_seen_at = now()",
    )
    .bind(&reg.wallet_address)
    .bind(tier)
    .bind(&reg.client_version)
    .execute(&state.db)
    .await
    .map_err(internal_err)?;

    Ok(StatusCode::OK)
}

/// Poll for a task. Distinct GPUs/processes belonging to the same operator
/// are expected to register distinct `wallet_address`es (one per worker
/// identity) and poll independently/concurrently — that's the intended way
/// to use multiple GPUs, and nothing here serializes across workers.
///
/// The one thing that DOES need guarding: a worker (or an operator running
/// several workers under the same wallet) must never end up holding both
/// replicas of the same `tile_group_id` — that would make the "redundant"
/// consensus check meaningless (a worker trivially agreeing with itself).
/// The UPDATE below enforces that atomically; on a self-collision the task
/// is put back at the front of the queue for a *different* worker to take,
/// bounded by MAX_POLL_ATTEMPTS so a poll call can't spin forever.
pub async fn poll(
    State(state): State<AppState>,
    Json(req): Json<TaskPollRequest>,
) -> Result<Json<Option<TaskAssignment>>, (StatusCode, String)> {
    auth::check_min_version(&req.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    // §7.5 tiered routing: pulled from the worker's own registered row
    // (set by capability_tier_for at /worker/register), never trusted from
    // the poll request itself — an unregistered wallet defaults to tier 1
    // (the least it could possibly claim), not the benefit of the doubt.
    let worker_tier: Option<(i16,)> =
        sqlx::query_as("SELECT capability_tier FROM workers WHERE wallet_address = $1")
            .bind(&req.wallet_address)
            .fetch_optional(&state.db)
            .await
            .map_err(internal_err)?;
    let worker_tier = worker_tier.map(|(t,)| t).unwrap_or(1);

    let mut redis_conn = state.redis.clone();
    // Shrinks below `tier` on a confirmed self-collision (see below) so the
    // rest of this poll() call can't get stuck re-popping the exact same
    // stuck sibling forever — without this, a tier whose only queued item
    // is the caller's own other replica would hand it back on every
    // attempt, burning the whole MAX_POLL_ATTEMPTS budget on tier alone
    // and never actually reaching easier tiers with real available work.
    let mut ceiling = worker_tier;

    for _ in 0..MAX_POLL_ATTEMPTS {
        let Some((task_id, tier)) = redis_queue::pop_task(&mut redis_conn, ceiling).await.map_err(internal_err)?
        else {
            return Ok(Json(None));
        };

        let timeout_at = Utc::now() + Duration::seconds(TASK_TIMEOUT_SECS);

        let row: Option<(Uuid, String, i32, i32, i32, i32)> = sqlx::query_as(
            "UPDATE render_tasks
             SET status = 'ASSIGNED', assigned_worker = $1, timeout_clock = $2
             FROM shaders_pool
             WHERE render_tasks.task_id = $3
               AND render_tasks.shader_id = shaders_pool.shader_id
               AND render_tasks.status = 'QUEUED'
               AND NOT EXISTS (
                   SELECT 1 FROM render_tasks sib
                   WHERE sib.tile_group_id = render_tasks.tile_group_id
                     AND sib.task_id <> render_tasks.task_id
                     AND sib.assigned_worker = $1
               )
             RETURNING shaders_pool.shader_id, shaders_pool.glsl_source,
                       render_tasks.tile_x1, render_tasks.tile_y1,
                       render_tasks.tile_x2, render_tasks.tile_y2",
        )
        .bind(&req.wallet_address)
        .bind(timeout_at)
        .bind(task_id)
        .fetch_optional(&state.db)
        .await
        .map_err(internal_err)?;

        if let Some((shader_id, glsl_source, x1, y1, x2, y2)) = row {
            return Ok(Json(Some(TaskAssignment {
                task_id,
                shader_id,
                glsl_source,
                tile: TileBounds { x1, y1, x2, y2 },
                timeout_at,
            })));
        }

        // The UPDATE matched nothing — either someone else grabbed task_id
        // first, or it's this worker's own sibling tile. Only the latter is
        // worth putting back immediately; the former is just gone.
        let self_collision: Option<(bool,)> = sqlx::query_as(
            "SELECT
                 EXISTS (
                     SELECT 1 FROM render_tasks sib
                     WHERE sib.tile_group_id = t.tile_group_id AND sib.task_id <> t.task_id
                       AND sib.assigned_worker = $2
                 ) AND t.status = 'QUEUED'
             FROM render_tasks t
             WHERE t.task_id = $1",
        )
        .bind(task_id)
        .bind(&req.wallet_address)
        .fetch_optional(&state.db)
        .await
        .map_err(internal_err)?;

        if matches!(self_collision, Some((true,))) {
            redis_queue::requeue_at_front(&mut redis_conn, task_id, tier)
                .await
                .map_err(internal_err)?;
            // Confirmed structural (this worker's own sibling), not a
            // transient race — exclude this tier for the rest of this
            // poll() call so the next attempt is forced strictly easier.
            match tier.checked_sub(1) {
                Some(lower) if lower >= 1 => ceiling = lower,
                _ => return Ok(Json(None)),
            }
        } else {
            // Someone else already took it (plain race, not structural) —
            // a different item may still be waiting at the worker's own
            // tier, so don't narrow the search.
            ceiling = worker_tier;
        }
    }

    Ok(Json(None))
}

fn decode_pixels_f32(pixels_base64: &str) -> Result<Vec<f32>, (StatusCode, String)> {
    let bytes = base64::engine::general_purpose::STANDARD
        .decode(pixels_base64)
        .map_err(|_| (StatusCode::BAD_REQUEST, "pixels_base64 is not valid base64".into()))?;
    if bytes.len() % 4 != 0 {
        return Err((
            StatusCode::BAD_REQUEST,
            "pixel byte length is not a multiple of 4 (expected packed little-endian f32 RGB)".into(),
        ));
    }
    // Little-endian native f32 layout, matching how the C++ clients dump
    // their pixel buffer (shared/base64_min.h). Both ends are assumed to run
    // on little-endian hardware — fine for this scaffold, worth revisiting
    // if a big-endian worker ever shows up.
    Ok(bytes
        .chunks_exact(4)
        .map(|c| f32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect())
}

async fn get_reputation(db: &sqlx::PgPool, wallet: &str) -> Result<f64, sqlx::Error> {
    let row: Option<(f64,)> =
        sqlx::query_as("SELECT reputation_score::float8 FROM workers WHERE wallet_address = $1")
            .bind(wallet)
            .fetch_optional(db)
            .await?;
    Ok(row.map(|(r,)| r).unwrap_or(1.0))
}

/// §7.4: reputation is "built from historical consensus agreement rate" —
/// tracked as a plain agreements/total ratio (not an ad-hoc +/- nudge) so
/// the number means exactly what the plan says it means. Single atomic
/// UPDATE to avoid a read-then-write race between concurrent submissions.
async fn record_consensus_outcome(db: &sqlx::PgPool, wallet: &str, agreed: bool) -> Result<(), sqlx::Error> {
    sqlx::query(
        "UPDATE workers
         SET consensus_total = consensus_total + 1,
             consensus_agreements = consensus_agreements + CASE WHEN $2 THEN 1 ELSE 0 END,
             reputation_score = (consensus_agreements + CASE WHEN $2 THEN 1 ELSE 0 END)::numeric
                                 / (consensus_total + 1)::numeric
         WHERE wallet_address = $1",
    )
    .bind(wallet)
    .bind(agreed)
    .execute(db)
    .await?;
    Ok(())
}

/// True tie in the §7.4 reputation tiebreak (most commonly: both workers
/// still at the default 1.0 score) has no clear signal either way — rather
/// than pick a side arbitrarily, both submissions are discarded and a fresh
/// replica pair is queued for the same tile. The plan explicitly flags this
/// exact case as an open decision (§7.4); this is the documented choice.
pub(crate) async fn requeue_fresh_replica_pair(
    state: &AppState,
    shader_id: Uuid,
    tile: (i32, i32, i32, i32),
    difficulty_tier: i16,
) -> Result<(), (StatusCode, String)> {
    let tile_group_id = Uuid::new_v4();
    let mut redis_conn = state.redis.clone();
    for _ in 0..2 {
        let (task_id,): (Uuid,) = sqlx::query_as(
            "INSERT INTO render_tasks
                (shader_id, tile_x1, tile_y1, tile_x2, tile_y2, status, tile_group_id, difficulty_tier)
             VALUES ($1, $2, $3, $4, $5, 'QUEUED', $6, $7) RETURNING task_id",
        )
        .bind(shader_id)
        .bind(tile.0)
        .bind(tile.1)
        .bind(tile.2)
        .bind(tile.3)
        .bind(tile_group_id)
        .bind(difficulty_tier)
        .fetch_one(&state.db)
        .await
        .map_err(internal_err)?;
        redis_queue::push_task(&mut redis_conn, task_id, difficulty_tier)
            .await
            .map_err(internal_err)?;
    }
    Ok(())
}

pub async fn submit(
    State(state): State<AppState>,
    Json(sub): Json<TaskSubmission>,
) -> Result<StatusCode, (StatusCode, String)> {
    auth::check_min_version(&sub.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    auth::verify_signed_request(
        &sub.worker_wallet,
        &sub.public_key_hex,
        &sub.signature,
        format!("{}:{}", sub.task_id, sub.pixels_base64).as_bytes(),
    )
    .map_err(|e| (StatusCode::UNAUTHORIZED, e.to_string()))?;

    let my_pixels = decode_pixels_f32(&sub.pixels_base64)?;

    let group_lookup: Option<(Uuid, String, Option<String>)> = sqlx::query_as(
        "SELECT tile_group_id, status::text, assigned_worker FROM render_tasks WHERE task_id = $1",
    )
    .bind(sub.task_id)
    .fetch_optional(&state.db)
    .await
    .map_err(internal_err)?;
    let Some((tile_group_id, quick_status, quick_assigned_worker)) = group_lookup else {
        return Err((StatusCode::CONFLICT, "unknown task_id".into()));
    };

    // Fast-fail before ever taking a row lock on the tile_group: a signed
    // request only proves the caller controls some wallet, not that it's
    // actually holding this specific task_id, so an arbitrary caller citing
    // someone else's task shouldn't get to contend for that tile_group's
    // lock at all. The FOR UPDATE'd re-check below is still the
    // authoritative one (this is an unlocked read, so it's a hint, not a
    // guarantee) — this only short-circuits the common invalid-caller case
    // before it can delay the legitimate submitters.
    if quick_status != "ASSIGNED" || quick_assigned_worker.as_deref() != Some(sub.worker_wallet.as_str()) {
        return Err((
            StatusCode::CONFLICT,
            "task is not currently ASSIGNED to this worker (already timed out, submitted, or unknown task_id)".into(),
        ));
    }

    let mut tx = state.db.begin().await.map_err(internal_err)?;

    // Lock every row in this tile_group in ONE statement, in a fixed order
    // (ORDER BY task_id). A bare SELECT here let two concurrent submissions
    // for the same tile both read "sibling not VERIFYING yet" and both park
    // themselves in VERIFYING — permanently stuck, since neither ever sees
    // the other as the "second" submitter. Confirmed for real once the
    // Vulkan pipeline cache made submissions land close enough together to
    // hit the window. Locking the whole group in one ordered statement
    // (rather than "my row" then "the sibling" as two separate lock
    // acquisitions) is what avoids a deadlock between two transactions each
    // trying to lock the other's already-held row.
    let rows: Vec<(
        Uuid,
        String,
        Option<String>,
        Option<i64>,
        Option<String>,
        Uuid,
        i32,
        i32,
        i32,
        i32,
        i16,
    )> = sqlx::query_as(
        "SELECT task_id, status::text, assigned_worker, step_count, pixels_base64,
                shader_id, tile_x1, tile_y1, tile_x2, tile_y2, difficulty_tier
         FROM render_tasks
         WHERE tile_group_id = $1
         ORDER BY task_id
         FOR UPDATE",
    )
    .bind(tile_group_id)
    .fetch_all(&mut *tx)
    .await
    .map_err(internal_err)?;

    let Some(my_idx) = rows.iter().position(|r| r.0 == sub.task_id) else {
        return Err((StatusCode::CONFLICT, "unknown task_id".into()));
    };
    let (_, my_status, my_assigned_worker, _, _, shader_id, x1, y1, x2, y2, difficulty_tier) = rows[my_idx].clone();

    if my_status != "ASSIGNED" || my_assigned_worker.as_deref() != Some(sub.worker_wallet.as_str()) {
        return Err((
            StatusCode::CONFLICT,
            "task is not currently ASSIGNED to this worker (already timed out, submitted, or unknown task_id)".into(),
        ));
    }

    let Some(sibling_idx) = rows.iter().position(|r| r.0 != sub.task_id) else {
        return Err((
            StatusCode::INTERNAL_SERVER_ERROR,
            "sibling render_task row missing (data integrity)".into(),
        ));
    };
    let (sibling_task_id, sibling_status, sibling_worker, sibling_step_count, sibling_pixels_b64, ..) =
        rows[sibling_idx].clone();

    if sibling_status != "VERIFYING" {
        // First of the pair to submit — park it and wait for the sibling.
        // If the sibling worker never shows up, the existing timeout reaper
        // (its row stays ASSIGNED, not VERIFYING) requeues *that* row for a
        // different worker, which then compares against what's parked here.
        sqlx::query(
            "UPDATE render_tasks SET status = 'VERIFYING', step_count = $1, pixels_base64 = $2
             WHERE task_id = $3",
        )
        .bind(sub.step_count)
        .bind(&sub.pixels_base64)
        .bind(sub.task_id)
        .execute(&mut *tx)
        .await
        .map_err(internal_err)?;

        tx.commit().await.map_err(internal_err)?;

        touch_worker(&state, &sub.worker_wallet).await.map_err(internal_err)?;
        return Ok(StatusCode::ACCEPTED);
    }

    // Second of the pair — sibling already parked its submission. Run the
    // real epsilon/step-count comparison.
    let sibling_worker = sibling_worker
        .ok_or_else(|| internal_err("sibling row is VERIFYING but has no assigned_worker (data integrity)"))?;
    let sibling_step_count = sibling_step_count
        .ok_or_else(|| internal_err("sibling row is VERIFYING but has no step_count (data integrity)"))?;
    let sibling_pixels_b64 = sibling_pixels_b64
        .ok_or_else(|| internal_err("sibling row is VERIFYING but has no pixels_base64 (data integrity)"))?;
    let sibling_pixels = decode_pixels_f32(&sibling_pixels_b64)?;

    let outcome = verify::compare_submissions(
        &sibling_pixels,
        sibling_step_count,
        &my_pixels,
        sub.step_count,
        state.config.consensus_epsilon,
    );

    match outcome {
        verify::ConsensusResult::Match => {
            sqlx::query("UPDATE render_tasks SET status = 'SUCCESS', step_count = $1 WHERE task_id = $2")
                .bind(sub.step_count)
                .bind(sub.task_id)
                .execute(&mut *tx)
                .await
                .map_err(internal_err)?;
            sqlx::query("UPDATE render_tasks SET status = 'SUCCESS' WHERE task_id = $1")
                .bind(sibling_task_id)
                .execute(&mut *tx)
                .await
                .map_err(internal_err)?;
            tx.commit().await.map_err(internal_err)?;

            record_consensus_outcome(&state.db, &sub.worker_wallet, true)
                .await
                .map_err(internal_err)?;
            record_consensus_outcome(&state.db, &sibling_worker, true)
                .await
                .map_err(internal_err)?;

            // A5: both workers genuinely did the verified work on a Match,
            // so both get credited — see payout/mod.rs's doc comment for
            // why that differs from the decisive-tiebreak case below.
            // Both calls run regardless of whether the first errors — a
            // transient failure crediting sub.worker_wallet must not skip
            // sibling_worker's credit too. render_tasks status is already
            // committed above, so there's no second chance to backfill a
            // skipped share later.
            let first_credit =
                payout::record_share_and_settle_if_complete(&state, sub.task_id, &sub.worker_wallet, sub.step_count)
                    .await;
            let second_credit = payout::record_share_and_settle_if_complete(
                &state,
                sibling_task_id,
                &sibling_worker,
                sibling_step_count,
            )
            .await;
            first_credit?;
            second_credit?;
        }
        verify::ConsensusResult::RgbMismatch | verify::ConsensusResult::StepCountMismatch => {
            let my_rep = get_reputation(&state.db, &sub.worker_wallet).await.map_err(internal_err)?;
            let their_rep = get_reputation(&state.db, &sibling_worker).await.map_err(internal_err)?;

            if my_rep > their_rep {
                sqlx::query("UPDATE render_tasks SET status = 'SUCCESS', step_count = $1 WHERE task_id = $2")
                    .bind(sub.step_count)
                    .bind(sub.task_id)
                    .execute(&mut *tx)
                    .await
                    .map_err(internal_err)?;
                sqlx::query("UPDATE render_tasks SET status = 'DISPUTED' WHERE task_id = $1")
                    .bind(sibling_task_id)
                    .execute(&mut *tx)
                    .await
                    .map_err(internal_err)?;
                tx.commit().await.map_err(internal_err)?;
                record_consensus_outcome(&state.db, &sub.worker_wallet, true)
                    .await
                    .map_err(internal_err)?;
                record_consensus_outcome(&state.db, &sibling_worker, false)
                    .await
                    .map_err(internal_err)?;
                stake::record_strike_and_maybe_slash(&state, &sibling_worker).await?;
                payout::record_share_and_settle_if_complete(&state, sub.task_id, &sub.worker_wallet, sub.step_count)
                    .await?;
            } else if their_rep > my_rep {
                sqlx::query("UPDATE render_tasks SET status = 'SUCCESS' WHERE task_id = $1")
                    .bind(sibling_task_id)
                    .execute(&mut *tx)
                    .await
                    .map_err(internal_err)?;
                sqlx::query("UPDATE render_tasks SET status = 'DISPUTED' WHERE task_id = $1")
                    .bind(sub.task_id)
                    .execute(&mut *tx)
                    .await
                    .map_err(internal_err)?;
                tx.commit().await.map_err(internal_err)?;
                record_consensus_outcome(&state.db, &sibling_worker, true)
                    .await
                    .map_err(internal_err)?;
                record_consensus_outcome(&state.db, &sub.worker_wallet, false)
                    .await
                    .map_err(internal_err)?;
                stake::record_strike_and_maybe_slash(&state, &sub.worker_wallet).await?;
                payout::record_share_and_settle_if_complete(&state, sibling_task_id, &sibling_worker, sibling_step_count)
                    .await?;
            } else {
                sqlx::query("UPDATE render_tasks SET status = 'DISPUTED' WHERE task_id = $1 OR task_id = $2")
                    .bind(sub.task_id)
                    .bind(sibling_task_id)
                    .execute(&mut *tx)
                    .await
                    .map_err(internal_err)?;
                tx.commit().await.map_err(internal_err)?;
                requeue_fresh_replica_pair(&state, shader_id, (x1, y1, x2, y2), difficulty_tier).await?;
            }
        }
    }

    touch_worker(&state, &sub.worker_wallet).await.map_err(internal_err)?;
    Ok(StatusCode::OK)
}

/// A worker reports its assigned task failed to render (compile error /
/// hardware crash) instead of letting it silently time out — feeds A5's
/// junk-folder penalty (payout::handle_task_failure) with a real signal
/// instead of only ever inferring "something's wrong" from a timeout, which
/// can't distinguish a bad shader from a merely slow/offline worker.
pub async fn report_failure(
    State(state): State<AppState>,
    Json(report): Json<TaskFailureReport>,
) -> Result<StatusCode, (StatusCode, String)> {
    auth::check_min_version(&report.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    auth::verify_signed_request(
        &report.worker_wallet,
        &report.public_key_hex,
        &report.signature,
        format!("failure:{}", report.task_id).as_bytes(),
    )
    .map_err(|e| (StatusCode::UNAUTHORIZED, e.to_string()))?;

    let updated =
        sqlx::query("UPDATE render_tasks SET status = 'FAILED' WHERE task_id = $1 AND assigned_worker = $2 AND status = 'ASSIGNED'")
            .bind(report.task_id)
            .bind(&report.worker_wallet)
            .execute(&state.db)
            .await
            .map_err(internal_err)?;

    if updated.rows_affected() == 0 {
        return Err((
            StatusCode::CONFLICT,
            "task is not currently ASSIGNED to this worker (already timed out, submitted, or unknown task_id)".into(),
        ));
    }

    tracing::warn!(
        task_id = %report.task_id,
        worker = %report.worker_wallet,
        error = %report.error_message,
        "worker reported a render failure"
    );

    payout::handle_task_failure(&state, report.task_id).await?;
    touch_worker(&state, &report.worker_wallet).await.map_err(internal_err)?;

    Ok(StatusCode::OK)
}

async fn touch_worker(state: &AppState, wallet: &str) -> Result<(), sqlx::Error> {
    sqlx::query("UPDATE workers SET last_seen_at = now() WHERE wallet_address = $1")
        .bind(wallet)
        .execute(&state.db)
        .await?;
    Ok(())
}

/// A4's timeout/failover daemon: any ASSIGNED task whose timeout_clock has
/// passed reverts to QUEUED and jumps to the front of the Redis buffer.
/// Run on an interval from main.rs.
pub async fn reap_timed_out_tasks(state: &AppState) -> anyhow::Result<()> {
    let expired: Vec<(Uuid, i16)> = sqlx::query_as(
        "UPDATE render_tasks
         SET status = 'QUEUED', assigned_worker = NULL, timeout_clock = NULL
         WHERE status = 'ASSIGNED' AND timeout_clock < now()
         RETURNING task_id, difficulty_tier",
    )
    .fetch_all(&state.db)
    .await?;

    if expired.is_empty() {
        return Ok(());
    }

    tracing::warn!(count = expired.len(), "requeuing timed-out render_tasks");
    let mut redis_conn = state.redis.clone();
    for (task_id, difficulty_tier) in expired {
        redis_queue::requeue_at_front(&mut redis_conn, task_id, difficulty_tier).await?;
    }
    Ok(())
}

fn internal_err<E: std::fmt::Display>(e: E) -> (StatusCode, String) {
    tracing::error!("internal error: {}", e);
    (StatusCode::INTERNAL_SERVER_ERROR, "internal error".into())
}
