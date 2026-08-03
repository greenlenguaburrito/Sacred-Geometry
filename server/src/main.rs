mod auth;
mod chain;
mod config;
mod db;
mod models;
mod payout;
mod redis_queue;
mod routes;
mod sandbox;
mod stake;
mod verify;

use axum::routing::{get, post};
use axum::Router;
use redis::aio::ConnectionManager;
use sqlx::PgPool;
use std::sync::Arc;
use std::time::Duration;
use tower_http::trace::TraceLayer;

use config::GovernanceConfig;

#[derive(Clone)]
pub struct AppState {
    pub db: PgPool,
    pub redis: ConnectionManager,
    pub config: Arc<GovernanceConfig>,
}

#[tokio::main]
async fn main() -> anyhow::Result<()> {
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env()
                .unwrap_or_else(|_| "render_pool_server=debug,tower_http=info".into()),
        )
        .init();

    let database_url = std::env::var("DATABASE_URL")
        .unwrap_or_else(|_| "postgres://render_pool:render_pool@localhost:5432/render_pool".into());
    let redis_url = std::env::var("REDIS_URL").unwrap_or_else(|_| "redis://127.0.0.1:6379".into());
    let bind_addr = std::env::var("BIND_ADDR").unwrap_or_else(|_| "0.0.0.0:8080".into());

    tracing::info!("connecting to postgres at {}", database_url);
    let pool = db::connect(&database_url).await?;
    db::run_migrations(&pool).await?;

    tracing::info!("connecting to redis at {}", redis_url);
    let redis_conn = redis_queue::connect(&redis_url).await?;

    let state = AppState {
        db: pool,
        redis: redis_conn,
        config: Arc::new(GovernanceConfig::default()),
    };

    spawn_timeout_reaper(state.clone());
    spawn_unstake_reaper(state.clone());

    let app = Router::new()
        .route("/health", get(routes::health::health))
        .route("/upload", post(routes::upload::upload))
        .route("/worker/register", post(routes::worker::register))
        .route("/worker/poll", post(routes::worker::poll))
        .route("/worker/submit", post(routes::worker::submit))
        .route("/worker/report-failure", post(routes::worker::report_failure))
        .route("/worker/stake", post(routes::stake::stake_handler))
        .route("/worker/unstake", post(routes::stake::unstake_handler))
        .route("/wallet/:address/balance", get(routes::wallet::balance))
        .route("/wallet/transfer", post(routes::wallet::transfer))
        .layer(TraceLayer::new_for_http())
        .with_state(state);

    tracing::info!("listening on {}", bind_addr);
    let listener = tokio::net::TcpListener::bind(&bind_addr).await?;
    axum::serve(listener, app).await?;

    Ok(())
}

/// A4's timeout/failover daemon (§2 A4), polled on an interval rather than
/// event-driven — simple and sufficient at this scale.
fn spawn_timeout_reaper(state: AppState) {
    tokio::spawn(async move {
        let mut interval = tokio::time::interval(Duration::from_secs(15));
        loop {
            interval.tick().await;
            if let Err(e) = routes::worker::reap_timed_out_tasks(&state).await {
                tracing::error!("timeout reaper failed: {}", e);
            }
        }
    });
}

/// §7.2's unstake cooldown daemon: finalizes withdrawals whose cooldown
/// has elapsed. Same polling pattern as the timeout reaper.
fn spawn_unstake_reaper(state: AppState) {
    tokio::spawn(async move {
        let mut interval = tokio::time::interval(Duration::from_secs(30));
        loop {
            interval.tick().await;
            if let Err(e) = stake::finalize_matured_unstakes(&state).await {
                tracing::error!("unstake reaper failed: {}", e);
            }
        }
    });
}
