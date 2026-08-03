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
static DEFINE_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?m)^\s*#define\s+([A-Za-z_][A-Za-z0-9_]*)\s+([0-9]+)\s*$").unwrap());

/// Expands simple single-token numeric `#define NAME N` macros before the
/// loop-bound check below runs — without this, `#define MAX_STEPS 64` +
/// `for (...; i < MAX_STEPS; ...)` (exactly what shared/fixed_test_shader.h
/// does) reads as an unbounded loop and gets rejected, since the bound
/// isn't a literal in the source text. Deliberately narrow: only whole-line
/// single-numeric-literal defines are expanded; function-like macros or
/// multi-token expressions are left alone and still treated as unbounded
/// if used as a loop bound, which is the safe default.
fn expand_simple_defines(source: &str) -> String {
    let mut expanded = source.to_string();
    for caps in DEFINE_RE.captures_iter(source) {
        let name = &caps[1];
        let value = &caps[2];
        let ident_re = Regex::new(&format!(r"\b{}\b", regex::escape(name))).unwrap();
        expanded = ident_re.replace_all(&expanded, value).into_owned();
    }
    expanded
}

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

    let expanded = expand_simple_defines(source);

    let all_for_loops = FOR_KEYWORD_RE.find_iter(&expanded).count();
    let mut bounded_loops_seen = 0;

    for caps in FOR_LOOP_RE.captures_iter(&expanded) {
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
    fn accepts_define_bounded_loop() {
        // Regression test: shared/fixed_test_shader.h's actual pattern
        // (`#define MAX_STEPS 64` + `for (...; i < MAX_STEPS; ...)`) was
        // rejected as unbounded until expand_simple_defines was added.
        let src = "#define MAX_STEPS 64\nvoid main() { for (int i = 0; i < MAX_STEPS; i++) {} }";
        assert!(check_glsl_source(src, 256).is_ok());
    }

    #[test]
    fn still_rejects_define_bound_over_cap() {
        let src = "#define MAX_STEPS 10000\nvoid main() { for (int i = 0; i < MAX_STEPS; i++) {} }";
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
