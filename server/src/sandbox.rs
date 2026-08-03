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
    let bounded_loops_seen = FOR_LOOP_RE.find_iter(&expanded).count();

    // Any `for (` our bound-extraction regex couldn't parse a literal
    // numeric bound from is a loop we can't statically prove terminates
    // within the cap — treat it as exceeding the cap rather than letting
    // it through unchecked.
    if bounded_loops_seen < all_for_loops {
        return Err(SandboxViolation::LoopCapExceeded(max_loop_iterations));
    }

    check_loop_nesting(&expanded, max_loop_iterations)
}

struct LoopSpan {
    header_start: usize,
    body_start: usize,
    body_end: usize,
    bound: u32,
}

/// Finds the `}` matching the `{` at `open_pos` via simple depth counting.
fn find_matching_brace(bytes: &[u8], open_pos: usize) -> Option<usize> {
    let mut depth: i32 = 0;
    for (i, &b) in bytes.iter().enumerate().skip(open_pos) {
        match b {
            b'{' => depth += 1,
            b'}' => {
                depth -= 1;
                if depth == 0 {
                    return Some(i);
                }
            }
            _ => {}
        }
    }
    None
}

/// Each individual `for` loop passing the 256-iteration cap on its own
/// bound isn't enough — nested loops multiply. `for(i<256){ for(j<256){} }`
/// has both loops individually within cap but executes 65536+ iterations.
/// For every loop, multiplies its bound by every ancestor loop's bound
/// (any other loop whose body span contains this loop's header) and
/// rejects if that product exceeds the cap.
fn check_loop_nesting(source: &str, max_loop_iterations: u32) -> Result<(), SandboxViolation> {
    let bytes = source.as_bytes();
    let mut loops = Vec::new();

    for caps in FOR_LOOP_RE.captures_iter(source) {
        let m = caps.get(0).unwrap();
        let bound: u32 = caps[1].parse().unwrap_or(u32::MAX);

        let Some(body_start) = bytes[m.end()..].iter().position(|&b| b == b'{').map(|p| p + m.end()) else {
            // No body brace found within the rest of the source (malformed
            // or a brace-less single-statement loop) — can't establish
            // nesting bounds for it, so treat it as unbounded rather than
            // silently skipping the nesting check.
            return Err(SandboxViolation::LoopCapExceeded(max_loop_iterations));
        };
        let Some(body_end) = find_matching_brace(bytes, body_start) else {
            return Err(SandboxViolation::LoopCapExceeded(max_loop_iterations));
        };

        loops.push(LoopSpan { header_start: m.start(), body_start, body_end, bound });
    }

    for (idx, l) in loops.iter().enumerate() {
        let mut product: u64 = l.bound as u64;
        for (other_idx, other) in loops.iter().enumerate() {
            if other_idx == idx {
                continue;
            }
            if other.body_start < l.header_start && l.header_start < other.body_end {
                product = product.saturating_mul(other.bound as u64);
            }
        }
        if product > max_loop_iterations as u64 {
            return Err(SandboxViolation::LoopCapExceeded(max_loop_iterations));
        }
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
    fn rejects_nested_loops_whose_product_exceeds_cap() {
        // Each loop individually is within the 256 cap, but nested they
        // execute 256*256 = 65536 total iterations.
        let src = "void main() { for (int i = 0; i < 256; i++) { for (int j = 0; j < 256; j++) {} } }";
        assert!(matches!(
            check_glsl_source(src, 256),
            Err(SandboxViolation::LoopCapExceeded(_))
        ));
    }

    #[test]
    fn accepts_nested_loops_within_product_cap() {
        let src = "void main() { for (int i = 0; i < 16; i++) { for (int j = 0; j < 16; j++) {} } }";
        assert!(check_glsl_source(src, 256).is_ok());
    }

    #[test]
    fn accepts_sibling_loops_not_nested() {
        // Two loops at the same level (not nested in each other) shouldn't
        // have their bounds multiplied together.
        let src = "void main() { for (int i = 0; i < 200; i++) {} for (int j = 0; j < 200; j++) {} }";
        assert!(check_glsl_source(src, 256).is_ok());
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
