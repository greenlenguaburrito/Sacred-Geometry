//! A3 — server-side ingestion & queue. Accepts a job-folder manifest,
//! verifies it, sandboxes the GLSL, and queues one render_task per tile.
//!
//! Simplification vs. the full spec: the "job folder" is collapsed into a
//! single JSON POST body carrying `glsl_source` inline, rather than a real
//! multipart archive upload — reasonable for the minimal vertical slice
//! (§6), revisit if job folders grow to carry multiple files.

use axum::{extract::State, http::StatusCode, Json};
use redis::AsyncCommands;
use uuid::Uuid;

use crate::models::{UploadManifest, UploadResponse};
use crate::{auth, payout, redis_queue, sandbox, AppState};

pub async fn upload(
    State(state): State<AppState>,
    Json(manifest): Json<UploadManifest>,
) -> Result<Json<UploadResponse>, (StatusCode, String)> {
    // §7.6 version-check on connect/task-poll — upload counts as a
    // connect-adjacent action for an architect client.
    auth::check_min_version(&manifest.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    auth::verify_signed_request(
        &manifest.wallet_address,
        &manifest.public_key_hex,
        &manifest.signature,
        manifest.glsl_source.as_bytes(),
    )
    .map_err(|e| (StatusCode::UNAUTHORIZED, e.to_string()))?;

    // §4 — wallet blacklist check on every upload, at ingestion not payout.
    let blacklisted: Option<(String,)> =
        sqlx::query_as("SELECT wallet_address FROM wallet_blacklist WHERE wallet_address = $1")
            .bind(&manifest.wallet_address)
            .fetch_optional(&state.db)
            .await
            .map_err(internal_err)?;
    if blacklisted.is_some() {
        return Err((StatusCode::FORBIDDEN, "wallet is blacklisted".into()));
    }

    // §7.7 — per-wallet upload rate limit, independent of the junk-folder
    // crash penalty (A5). Fixed-window counter in Redis.
    check_rate_limit(&state, &manifest.wallet_address).await?;

    if manifest.tiles.is_empty() {
        return Err((StatusCode::BAD_REQUEST, "manifest must include at least one tile".into()));
    }

    // A5: complexity and resolution multiply directly into V_total, which
    // drives what gets minted at settlement — reject anything out of a
    // sane range before it ever reaches the payout math, not after. Tile
    // count is NOT part of V_total (see payout::create_payout_ledger) —
    // this cap is purely a distribution/DB-size bound, not a value one.
    if !manifest.shader_complexity_estimate.is_finite()
        || manifest.shader_complexity_estimate <= 0.0
        || manifest.shader_complexity_estimate > state.config.max_shader_complexity_estimate
    {
        return Err((
            StatusCode::BAD_REQUEST,
            format!(
                "shader_complexity_estimate must be in (0, {}]",
                state.config.max_shader_complexity_estimate
            ),
        ));
    }
    if manifest.resolution_width <= 0
        || manifest.resolution_height <= 0
        || manifest.resolution_width > state.config.max_resolution_dimension
        || manifest.resolution_height > state.config.max_resolution_dimension
    {
        return Err((
            StatusCode::BAD_REQUEST,
            format!(
                "resolution_width/height must be in (0, {}]",
                state.config.max_resolution_dimension
            ),
        ));
    }
    if manifest.tiles.len() > state.config.max_tiles_per_folder {
        return Err((
            StatusCode::BAD_REQUEST,
            format!("too many tiles in one manifest (max {})", state.config.max_tiles_per_folder),
        ));
    }

    // §4 — static sandbox pass before a shader is ever queued.
    sandbox::check_glsl_source(&manifest.glsl_source, state.config.max_loop_iterations)
        .map_err(|e| (StatusCode::UNPROCESSABLE_ENTITY, e.to_string()))?;

    let mut tx = state.db.begin().await.map_err(internal_err)?;

    let (folder_id,): (Uuid,) = sqlx::query_as(
        "INSERT INTO job_folders (creator_address) VALUES ($1) RETURNING folder_id",
    )
    .bind(&manifest.wallet_address)
    .fetch_one(&mut *tx)
    .await
    .map_err(internal_err)?;

    let (shader_id,): (Uuid,) = sqlx::query_as(
        "INSERT INTO shaders_pool (folder_id, creator_address, glsl_source, status)
         VALUES ($1, $2, $3, 'PENDING_RENDER') RETURNING shader_id",
    )
    .bind(folder_id)
    .bind(&manifest.wallet_address)
    .bind(&manifest.glsl_source)
    .fetch_one(&mut *tx)
    .await
    .map_err(internal_err)?;

    // §2 A4: "same tile routed to two independent random workers" — insert
    // two replica rows per tile, sharing a tile_group_id, so A4's consensus
    // check has a sibling to compare against.
    let mut task_ids: Vec<(Uuid, i16)> = Vec::with_capacity(manifest.tiles.len() * 2);
    for tile in &manifest.tiles {
        let tile_group_id = Uuid::new_v4();
        // §7.5 tiered routing: tile pixel area * shader complexity, not
        // the image's overall resolution — a 256x256 tile costs the same
        // GPU time whether it's cut from a 2048x2048 image or a
        // 16384x16384 one, so that's what should decide which workers
        // can take it.
        let tile_area = ((tile.x2 - tile.x1) as f64) * ((tile.y2 - tile.y1) as f64);
        let difficulty_tier = difficulty_tier_for(tile_area * manifest.shader_complexity_estimate);
        for _ in 0..2 {
            let (task_id,): (Uuid,) = sqlx::query_as(
                "INSERT INTO render_tasks
                    (shader_id, tile_x1, tile_y1, tile_x2, tile_y2, status, tile_group_id, difficulty_tier)
                 VALUES ($1, $2, $3, $4, $5, 'QUEUED', $6, $7) RETURNING task_id",
            )
            .bind(shader_id)
            .bind(tile.x1)
            .bind(tile.y1)
            .bind(tile.x2)
            .bind(tile.y2)
            .bind(tile_group_id)
            .bind(difficulty_tier)
            .fetch_one(&mut *tx)
            .await
            .map_err(internal_err)?;
            task_ids.push((task_id, difficulty_tier));
        }
    }

    tx.commit().await.map_err(internal_err)?;

    // A5: V_total split into architect royalty + GPU pool, fixed at
    // creation time. Separate from the render_tasks transaction above —
    // if this fails, the folder still exists and is renderable, it just
    // won't have a payout row (caught loudly via internal_err's logging
    // rather than silently losing the payout).
    payout::create_payout_ledger(
        &state.db,
        folder_id,
        &manifest.wallet_address,
        manifest.resolution_width,
        manifest.resolution_height,
        manifest.shader_complexity_estimate,
        state.config.cpu_royalty_share,
    )
    .await?;

    // Postgres is system of record (already committed above); Redis is the
    // fast-poll queue layered on top.
    let mut redis_conn = state.redis.clone();
    for (task_id, difficulty_tier) in &task_ids {
        redis_queue::push_task(&mut redis_conn, *task_id, *difficulty_tier)
            .await
            .map_err(internal_err)?;
    }

    Ok(Json(UploadResponse {
        folder_id,
        shader_id,
        task_ids: task_ids.into_iter().map(|(id, _)| id).collect(),
    }))
}

/// Coarse difficulty bucket for a single tile (§7.5) — tile pixel area
/// times the shader's complexity estimate approximates real per-tile
/// raymarch cost, independent of the image's overall resolution. Uses its
/// own thresholds rather than reusing worker.rs's `capability_tier_for` —
/// that buckets an arbitrary benchmark_score scale, a different unit
/// entirely, and reusing its thresholds here would put virtually every
/// real upload in the top tier by accident. Calibrated so today's real
/// default (a 256px tile, complexity 1) lands solidly in tier 1.
fn difficulty_tier_for(tile_area_x_complexity: f64) -> i16 {
    if tile_area_x_complexity >= 5_000_000.0 {
        3
    } else if tile_area_x_complexity >= 100_000.0 {
        2
    } else {
        1
    }
}

async fn check_rate_limit(
    state: &AppState,
    wallet_address: &str,
) -> Result<(), (StatusCode, String)> {
    let key = format!("render_pool:upload_rate:{}", wallet_address);
    let mut conn = state.redis.clone();

    let count: i64 = conn.incr(&key, 1).await.map_err(internal_err)?;
    if count == 1 {
        let _: () = conn
            .expire(&key, state.config.upload_rate_limit_window_secs as i64)
            .await
            .map_err(internal_err)?;
    }

    if count > state.config.upload_rate_limit_per_window as i64 {
        return Err((
            StatusCode::TOO_MANY_REQUESTS,
            format!(
                "upload rate limit exceeded: {} uploads per {}s window",
                state.config.upload_rate_limit_per_window, state.config.upload_rate_limit_window_secs
            ),
        ));
    }
    Ok(())
}

fn internal_err<E: std::fmt::Display>(e: E) -> (StatusCode, String) {
    tracing::error!("internal error: {}", e);
    (StatusCode::INTERNAL_SERVER_ERROR, "internal error".into())
}
