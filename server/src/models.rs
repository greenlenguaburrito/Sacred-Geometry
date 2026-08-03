use chrono::{DateTime, Utc};
use serde::{Deserialize, Serialize};
use uuid::Uuid;

#[derive(Debug, Clone, Copy, PartialEq, Eq, sqlx::Type, Serialize, Deserialize)]
#[sqlx(type_name = "shader_status", rename_all = "SCREAMING_SNAKE_CASE")]
pub enum ShaderStatus {
    PendingRender,
    Processing,
    Completed,
    Failed,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, sqlx::Type, Serialize, Deserialize)]
#[sqlx(type_name = "render_task_status", rename_all = "SCREAMING_SNAKE_CASE")]
pub enum RenderTaskStatus {
    Queued,
    Assigned,
    Verifying,
    Success,
    Failed,
    Disputed,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, sqlx::Type, Serialize, Deserialize)]
#[sqlx(type_name = "folder_status", rename_all = "SCREAMING_SNAKE_CASE")]
pub enum FolderStatus {
    Open,
    Processing,
    Settled,
    Disputed,
}

/// Tile/frame boundary, mirroring the spec's `vec4 (x1,y1,x2,y2)`.
#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
pub struct TileBounds {
    pub x1: i32,
    pub y1: i32,
    pub x2: i32,
    pub y2: i32,
}

/// The job-folder manifest a CPU architect client (A2) uploads alongside
/// the raw GLSL source (§2 A2, `manifest.json`).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct UploadManifest {
    pub wallet_address: String,
    /// Ed25519 public key (hex) the placeholder address is derived from —
    /// see server::auth. Swap for B1's real wallet/address format once
    /// Track B settles it; this whole scheme is a stand-in.
    pub public_key_hex: String,
    /// Signature over `glsl_source` proving `wallet_address` control.
    pub signature: String,
    pub client_version: String,
    pub resolution_width: i32,
    pub resolution_height: i32,
    pub tiles: Vec<TileBounds>,
    pub shader_complexity_estimate: f64,
    pub glsl_source: String,
}

#[derive(Debug, Serialize)]
pub struct UploadResponse {
    pub folder_id: Uuid,
    pub shader_id: Uuid,
    pub task_ids: Vec<Uuid>,
}

#[derive(Debug, Serialize)]
pub struct TaskAssignment {
    pub task_id: Uuid,
    pub shader_id: Uuid,
    pub glsl_source: String,
    pub tile: TileBounds,
    pub timeout_at: DateTime<Utc>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct WorkerRegistration {
    pub wallet_address: String,
    pub public_key_hex: String,
    pub signature: String,
    pub client_version: String,
    /// Result of the worker's local capability-probe benchmark (§7.5);
    /// higher = more capable. Bucketed into `capability_tier` server-side.
    pub benchmark_score: f64,
}

#[derive(Debug, Deserialize)]
pub struct TaskPollRequest {
    pub wallet_address: String,
    pub client_version: String,
}

#[derive(Debug, Deserialize)]
pub struct TaskSubmission {
    pub task_id: Uuid,
    pub worker_wallet: String,
    pub public_key_hex: String,
    pub signature: String,
    pub client_version: String,
    /// RGB pixels for the assigned tile, row-major, base64-encoded.
    pub pixels_base64: String,
    /// Raymarch step-count metadata, compared exactly during consensus
    /// (collision point is deterministic per the spec's verification rule).
    pub step_count: i64,
}

/// A worker reporting that its assigned task failed to render (compile
/// error / hardware crash) — feeds A5's junk-folder penalty (§4/§7). The
/// server doesn't blindly trust a single report; `payout::handle_task_failure`
/// only acts once a folder-wide failure fraction crosses the configured
/// threshold, per the plan's "server-side watcher, not client-reported."
#[derive(Debug, Deserialize)]
pub struct TaskFailureReport {
    pub task_id: Uuid,
    pub worker_wallet: String,
    pub public_key_hex: String,
    pub signature: String,
    pub client_version: String,
    pub error_message: String,
}

/// §7.2 stake request. `amount` is a decimal string (not f64) so a
/// meaningful Seed amount doesn't lose precision in transit.
#[derive(Debug, Deserialize)]
pub struct StakeRequest {
    pub wallet_address: String,
    pub public_key_hex: String,
    pub signature: String,
    pub client_version: String,
    pub amount: String,
}

#[derive(Debug, Deserialize)]
pub struct UnstakeRequest {
    pub wallet_address: String,
    pub public_key_hex: String,
    pub signature: String,
    pub client_version: String,
}

/// Wallet-to-wallet transfer within this network's own ledger (not a
/// bridge/external chain -- see chain/README.md). `amount` is a decimal
/// string, same reasoning as StakeRequest.
#[derive(Debug, Deserialize)]
pub struct TransferRequest {
    pub wallet_address: String,
    pub public_key_hex: String,
    pub signature: String,
    pub client_version: String,
    pub to_address: String,
    pub amount: String,
}
