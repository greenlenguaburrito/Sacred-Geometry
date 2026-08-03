//! §7.2 stake/unstake HTTP endpoints. The actual staking/slashing logic
//! lives in server::stake — these handlers are just auth + parsing.

use axum::{extract::State, http::StatusCode, Json};
use bigdecimal::BigDecimal;
use std::str::FromStr;

use crate::models::{StakeRequest, UnstakeRequest};
use crate::{auth, stake, AppState};

pub async fn stake_handler(
    State(state): State<AppState>,
    Json(req): Json<StakeRequest>,
) -> Result<StatusCode, (StatusCode, String)> {
    auth::check_min_version(&req.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    auth::verify_signed_request(
        &req.wallet_address,
        &req.public_key_hex,
        &req.signature,
        format!("stake:{}", req.amount).as_bytes(),
    )
    .map_err(|e| (StatusCode::UNAUTHORIZED, e.to_string()))?;

    let amount = BigDecimal::from_str(&req.amount)
        .map_err(|_| (StatusCode::BAD_REQUEST, "amount is not a valid decimal string".into()))?;
    if amount <= BigDecimal::from(0) {
        return Err((StatusCode::BAD_REQUEST, "amount must be positive".into()));
    }

    stake::stake(&state, &req.wallet_address, &amount).await?;
    Ok(StatusCode::OK)
}

pub async fn unstake_handler(
    State(state): State<AppState>,
    Json(req): Json<UnstakeRequest>,
) -> Result<StatusCode, (StatusCode, String)> {
    auth::check_min_version(&req.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    auth::verify_signed_request(
        &req.wallet_address,
        &req.public_key_hex,
        &req.signature,
        b"unstake",
    )
    .map_err(|e| (StatusCode::UNAUTHORIZED, e.to_string()))?;

    stake::request_unstake(&state, &req.wallet_address).await?;
    Ok(StatusCode::OK)
}
