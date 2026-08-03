//! A4 — GPU worker client server-side counterpart: registration with a
//! capability probe (§7.5), task poll, and submission.
//!
//! Vertical-slice simplification (§6, "one shader, one tile, one worker, no
//! payout"): submission marks the task SUCCESS directly instead of running
//! the full two-worker redundant-consensus check in server::verify. That
//! logic is implemented and unit-tested (server/src/verify/mod.rs) but not
//! wired in here yet — doing so is the next increment once a second worker
//! exists to route the duplicate tile to.

use axum::{extract::State, http::StatusCode, Json};
use base64::Engine;
use chrono::{Duration, Utc};
use uuid::Uuid;

use crate::models::{TaskAssignment, TaskPollRequest, TaskSubmission, TileBounds, WorkerRegistration};
use crate::{auth, redis_queue, AppState};

const TASK_TIMEOUT_SECS: i64 = 300;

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

pub async fn poll(
    State(state): State<AppState>,
    Json(req): Json<TaskPollRequest>,
) -> Result<Json<Option<TaskAssignment>>, (StatusCode, String)> {
    auth::check_min_version(&req.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    let mut redis_conn = state.redis.clone();
    let Some(task_id) = redis_queue::pop_task(&mut redis_conn)
        .await
        .map_err(internal_err)?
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

    // Task was already picked up / timed-out-and-requeued between the Redis
    // pop and this UPDATE landing — tell the worker to poll again rather
    // than erroring.
    let Some((shader_id, glsl_source, x1, y1, x2, y2)) = row else {
        return Ok(Json(None));
    };

    Ok(Json(Some(TaskAssignment {
        task_id,
        shader_id,
        glsl_source,
        tile: TileBounds { x1, y1, x2, y2 },
        timeout_at,
    })))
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

    base64::engine::general_purpose::STANDARD
        .decode(&sub.pixels_base64)
        .map_err(|_| (StatusCode::BAD_REQUEST, "pixels_base64 is not valid base64".into()))?;

    // Vertical-slice consensus stub: single worker, no redundant tile
    // routing yet, so a well-formed submission from the assigned worker
    // is accepted directly. See module doc comment.
    let updated = sqlx::query(
        "UPDATE render_tasks
         SET status = 'SUCCESS', step_count = $1
         WHERE task_id = $2 AND assigned_worker = $3 AND status = 'ASSIGNED'",
    )
    .bind(sub.step_count)
    .bind(sub.task_id)
    .bind(&sub.worker_wallet)
    .execute(&state.db)
    .await
    .map_err(internal_err)?;

    if updated.rows_affected() == 0 {
        return Err((
            StatusCode::CONFLICT,
            "task is not currently ASSIGNED to this worker (already timed out, submitted, or unknown task_id)".into(),
        ));
    }

    sqlx::query("UPDATE workers SET last_seen_at = now() WHERE wallet_address = $1")
        .bind(&sub.worker_wallet)
        .execute(&state.db)
        .await
        .map_err(internal_err)?;

    Ok(StatusCode::OK)
}

/// A4's timeout/failover daemon: any ASSIGNED task whose timeout_clock has
/// passed reverts to QUEUED and jumps to the front of the Redis buffer.
/// Run on an interval from main.rs.
pub async fn reap_timed_out_tasks(state: &AppState) -> anyhow::Result<()> {
    let expired: Vec<(Uuid,)> = sqlx::query_as(
        "UPDATE render_tasks
         SET status = 'QUEUED', assigned_worker = NULL, timeout_clock = NULL
         WHERE status = 'ASSIGNED' AND timeout_clock < now()
         RETURNING task_id",
    )
    .fetch_all(&state.db)
    .await?;

    if expired.is_empty() {
        return Ok(());
    }

    tracing::warn!(count = expired.len(), "requeuing timed-out render_tasks");
    let mut redis_conn = state.redis.clone();
    for (task_id,) in expired {
        redis_queue::requeue_at_front(&mut redis_conn, task_id).await?;
    }
    Ok(())
}

fn internal_err<E: std::fmt::Display>(e: E) -> (StatusCode, String) {
    tracing::error!("internal error: {}", e);
    (StatusCode::INTERNAL_SERVER_ERROR, "internal error".into())
}
