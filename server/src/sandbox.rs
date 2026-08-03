//! §4 security/sandboxing: static analysis pass every incoming GLSL script
//! must clear before it's ever queued for distribution. Regex-based, as
//! specified — good enough to catch the concrete rules called out, not a
//! full GLSL parser.

use regex::Regex;
use std::sync::LazyLock;

#[derive(Debug, thiserror::Error)]
pub enum SandboxViolation {
    #[error("`for` loop exceeds the {0}-iteration cap")]
    LoopCapExceeded(u32),
    #[error("forbidden primitive `{0}` is not reachable from a sandboxed GLSL context")]
    ForbiddenPrimitive(String),
    #[error("script is empty")]
    EmptySource,
}

// Matches `for (... ; i < N ; ...)` / `i <= N` style bounds so we can pull
// the literal iteration count out. This intentionally only catches the
// common literal-bound case — non-literal bounds (loop count from a
// variable) are rejected outright below since they can't be statically
// proven safe.
static FOR_LOOP_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"for\s*\([^;]*;[^<>=!]*[<>]=?\s*([0-9]+)[^)]*\)").unwrap());
static FOR_KEYWORD_RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"\bfor\s*\(").unwrap());

// No filesystem/network/external-call primitives should ever be reachable
// from GLSL, but the plan is explicit that this must be verified against
// the actual headless runner rather than assumed — this list is the
// static-analysis half of that defense, not the whole of it.
const FORBIDDEN_PRIMITIVES: &[&str] = &[
    "#include",
    "texture(", // no external texture/network fetch primitives in a pure-SDF context
    "imageLoad",
    "imageStore",
];

pub fn check_glsl_source(source: &str, max_loop_iterations: u32) -> Result<(), SandboxViolation> {
    if source.trim().is_empty() {
        return Err(SandboxViolation::EmptySource);
    }

    for primitive in FORBIDDEN_PRIMITIVES {
        if source.contains(primitive) {
            return Err(SandboxViolation::ForbiddenPrimitive(primitive.to_string()));
        }
    }

    let all_for_loops = FOR_KEYWORD_RE.find_iter(source).count();
    let mut bounded_loops_seen = 0;

    for caps in FOR_LOOP_RE.captures_iter(source) {
        bounded_loops_seen += 1;
        let bound: u32 = caps[1].parse().unwrap_or(u32::MAX);
        if bound > max_loop_iterations {
            return Err(SandboxViolation::LoopCapExceeded(max_loop_iterations));
        }
    }

    // Any `for (` our bound-extraction regex couldn't parse a literal
    // numeric bound from is a loop we can't statically prove terminates
    // within the cap — treat it as exceeding the cap rather than letting
    // it through unchecked.
    if bounded_loops_seen < all_for_loops {
        return Err(SandboxViolation::LoopCapExceeded(max_loop_iterations));
    }

    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn accepts_bounded_loop() {
        let src = "void main() { for (int i = 0; i < 64; i++) {} }";
        assert!(check_glsl_source(src, 256).is_ok());
    }

    #[test]
    fn rejects_loop_over_cap() {
        let src = "void main() { for (int i = 0; i < 10000; i++) {} }";
        assert!(matches!(
            check_glsl_source(src, 256),
            Err(SandboxViolation::LoopCapExceeded(_))
        ));
    }

    #[test]
    fn rejects_unbounded_loop() {
        let src = "void main() { for (int i = 0; i < n; i++) {} }";
        assert!(matches!(
            check_glsl_source(src, 256),
            Err(SandboxViolation::LoopCapExceeded(_))
        ));
    }

    #[test]
    fn rejects_forbidden_primitive() {
        let src = "void main() { vec4 c = texture(tex, uv); }";
        assert!(matches!(
            check_glsl_source(src, 256),
            Err(SandboxViolation::ForbiddenPrimitive(_))
        ));
    }
}
