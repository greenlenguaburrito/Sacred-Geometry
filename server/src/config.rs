//! Governance constants (§7.9): fixed config, not a live-adjustable table.
//! A config-file/redeploy is the change mechanism if any of these move.

pub struct GovernanceConfig {
    /// Architect royalty share of a folder's V_total, e.g. 0.15 = 15%.
    pub cpu_royalty_share: f64,
    /// RGB consensus tolerance between two independent workers' renders.
    pub consensus_epsilon: f64,
    /// Hard cap on GLSL `for` loop iterations (§4 sandbox rule).
    pub max_loop_iterations: u32,
    /// Fraction of a folder's assigned GPU nodes that must hard-crash/fail
    /// to compile before the folder is marked DISPUTED (§A5 junk-folder rule).
    pub junk_folder_crash_threshold: f64,
    /// Minimum accepted client version string (semver-comparable), enforced
    /// on connect and on every task-poll (§7.6).
    pub min_client_version: &'static str,
    /// Per-wallet upload rate limit (§7.7): max job-folder uploads per window.
    pub upload_rate_limit_per_window: u32,
    pub upload_rate_limit_window_secs: u64,
}

impl Default for GovernanceConfig {
    fn default() -> Self {
        Self {
            cpu_royalty_share: 0.15,
            consensus_epsilon: 0.005,
            max_loop_iterations: 256,
            junk_folder_crash_threshold: 0.5,
            min_client_version: "0.1.0",
            upload_rate_limit_per_window: 20,
            upload_rate_limit_window_secs: 3600,
        }
    }
}
