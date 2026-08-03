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

    /// §7.2 stake + slash. Staking is opt-in (see 0004_stake.sql's doc
    /// comment on why it can't gate cold-start participation).
    ///
    /// Minimum staked_amount to count as "staked" for uptime-reward
    /// eligibility. PLACEHOLDER — the plan explicitly says this needs
    /// modeling against expected per-task payout before picking a real
    /// number ("high enough that colluding costs more than it could steal,
    /// low enough not to gate out legitimate small operators"); not done
    /// here, this is a round number to make the mechanism testable.
    pub min_stake_amount: f64,
    /// Confirmed-misbehavior strikes (lost §7.4 reputation tiebreaks while
    /// staked) before a slash fires — pattern-based per §7.2's own
    /// reasoning, not a single-failure trigger.
    pub slash_strike_threshold: u32,
    /// Fraction of staked_amount burned per slash event.
    pub slash_fraction: f64,
    /// Cooldown between requesting an unstake and it finalizing —
    /// what stops a worker from misbehaving and exiting before a slash
    /// lands. Short here for dev testing; a real deployment needs this
    /// much longer.
    pub unstake_cooldown_secs: u64,
    /// Fraction of each folder's gpu_pool_value held back for uptime
    /// rewards (§7.2: "a smaller emission stream or held-back percentage
    /// of the GPU pool") rather than a wholly separate emission source.
    pub uptime_reward_share: f64,

    /// Upper bounds on manifest fields that multiply directly into
    /// V_total (§ A5) — without these, an uploader's self-reported
    /// shader_complexity_estimate/resolution controls how much gets
    /// minted at settlement with no server-side check.
    pub max_shader_complexity_estimate: f64,
    /// 16384 = Vulkan's guaranteed minimum `maxImageDimension2D` — the
    /// largest single-image dimension every conformant GPU in a
    /// heterogeneous worker pool is guaranteed to support. Going higher
    /// is only optionally supported per-device and would silently fail
    /// on some workers' hardware; this is the real ceiling, not padding.
    pub max_resolution_dimension: i32,
    /// Purely a distribution/DB-size bound — tile count is NOT part of
    /// V_total (see payout::create_payout_ledger), so raising this has no
    /// payout implication. Sized for 256px tiles across a full 16384²
    /// image (64 * 64 = 4096).
    pub max_tiles_per_folder: usize,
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
            min_stake_amount: 1000.0,
            slash_strike_threshold: 3,
            slash_fraction: 0.2,
            unstake_cooldown_secs: 3600,
            uptime_reward_share: 0.05,
            max_shader_complexity_estimate: 100.0,
            max_resolution_dimension: 16384,
            max_tiles_per_folder: 4096,
        }
    }
}
