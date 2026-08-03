//! B1 — read-only wallet balance lookup, and wallet-to-wallet transfer.
//! Balance needs no auth: it's public ledger state (anyone can already
//! derive it by summing token_transactions), not something only the
//! wallet owner should see. Transfer, obviously, needs the sender's real
//! signature -- it's the one operation here that moves someone's Fruit.

use axum::extract::{Path, State};
use axum::http::StatusCode;
use axum::Json;
use bigdecimal::BigDecimal;
use serde_json::json;
use std::str::FromStr;

use crate::models::TransferRequest;
use crate::{auth, chain, AppState};

fn internal_err<E: std::fmt::Display>(e: E) -> (StatusCode, String) {
    tracing::error!("internal error: {}", e);
    (StatusCode::INTERNAL_SERVER_ERROR, "internal error".into())
}

pub async fn balance(
    State(state): State<AppState>,
    Path(wallet_address): Path<String>,
) -> Result<Json<serde_json::Value>, (StatusCode, String)> {
    let row: Option<(BigDecimal,)> = sqlx::query_as("SELECT balance FROM token_balances WHERE wallet_address = $1")
        .bind(&wallet_address)
        .fetch_optional(&state.db)
        .await
        .map_err(internal_err)?;

    let balance = row.map(|(b,)| b).unwrap_or_else(|| BigDecimal::from(0));

    Ok(Json(json!({
        "wallet_address": wallet_address,
        "balance": balance.to_string(),
    })))
}

pub async fn transfer(
    State(state): State<AppState>,
    Json(req): Json<TransferRequest>,
) -> Result<StatusCode, (StatusCode, String)> {
    auth::check_min_version(&req.client_version, state.config.min_client_version)
        .map_err(|e| (StatusCode::UPGRADE_REQUIRED, e.to_string()))?;

    auth::verify_signed_request(
        &req.wallet_address,
        &req.public_key_hex,
        &req.signature,
        format!("transfer:{}:{}", req.to_address, req.amount).as_bytes(),
    )
    .map_err(|e| (StatusCode::UNAUTHORIZED, e.to_string()))?;

    if req.to_address.eq_ignore_ascii_case(&req.wallet_address) {
        return Err((StatusCode::BAD_REQUEST, "cannot transfer to yourself".into()));
    }

    let amount = BigDecimal::from_str(&req.amount)
        .map_err(|_| (StatusCode::BAD_REQUEST, "amount is not a valid decimal string".into()))?;
    if amount <= BigDecimal::from(0) {
        return Err((StatusCode::BAD_REQUEST, "amount must be positive".into()));
    }

    let ok = chain::transfer(&state.db, &req.wallet_address, &req.to_address, &amount)
        .await
        .map_err(internal_err)?;

    if !ok {
        return Err((StatusCode::BAD_REQUEST, "insufficient balance".into()));
    }

    Ok(StatusCode::OK)
}
