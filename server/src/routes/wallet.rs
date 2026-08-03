//! B1 — read-only wallet balance lookup. No auth required: a balance is
//! public ledger state (anyone can already derive it by summing
//! token_transactions), not something only the wallet owner should see.

use axum::extract::{Path, State};
use axum::http::StatusCode;
use axum::Json;
use bigdecimal::BigDecimal;
use serde_json::json;

use crate::AppState;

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
