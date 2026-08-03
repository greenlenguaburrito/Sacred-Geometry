//! /server/verify — consensus + epsilon comparison logic (§5 repo layout).
//! Same tile routed to two independent workers; RGB compared within epsilon,
//! step-count compared exactly (deterministic collision point per spec).
//!
//! The minimal vertical slice (§6) runs one worker with no redundancy, so
//! this module isn't wired into the A4 poll/submit path yet — it's built
//! now so A4's full two-worker consensus has somewhere real to live rather
//! than being retrofitted later, and is covered by unit tests in the
//! meantime.

#[derive(Debug, PartialEq, Eq)]
pub enum ConsensusResult {
    Match,
    RgbMismatch,
    StepCountMismatch,
}

/// Compare two workers' submissions for the same tile. RGB values are
/// 0.0..=1.0 per-channel; `epsilon` is the max allowed per-channel delta
/// (spec default 0.005 / 0.5%, see GovernanceConfig::consensus_epsilon).
pub fn compare_submissions(
    a_pixels: &[f32],
    a_step_count: i64,
    b_pixels: &[f32],
    b_step_count: i64,
    epsilon: f64,
) -> ConsensusResult {
    if a_step_count != b_step_count {
        return ConsensusResult::StepCountMismatch;
    }

    let rgb_matches = a_pixels.len() == b_pixels.len()
        && a_pixels
            .iter()
            .zip(b_pixels.iter())
            .all(|(x, y)| ((*x - *y).abs() as f64) <= epsilon);

    if rgb_matches {
        ConsensusResult::Match
    } else {
        ConsensusResult::RgbMismatch
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn matches_within_epsilon() {
        let a = vec![0.500, 0.500, 0.500];
        let b = vec![0.504, 0.500, 0.499];
        assert_eq!(compare_submissions(&a, 42, &b, 42, 0.005), ConsensusResult::Match);
    }

    #[test]
    fn detects_rgb_mismatch() {
        let a = vec![0.5, 0.5, 0.5];
        let b = vec![0.6, 0.5, 0.5];
        assert_eq!(
            compare_submissions(&a, 42, &b, 42, 0.005),
            ConsensusResult::RgbMismatch
        );
    }

    #[test]
    fn detects_step_count_mismatch() {
        let a = vec![0.5, 0.5, 0.5];
        let b = vec![0.5, 0.5, 0.5];
        assert_eq!(
            compare_submissions(&a, 42, &b, 43, 0.005),
            ConsensusResult::StepCountMismatch
        );
    }
}
