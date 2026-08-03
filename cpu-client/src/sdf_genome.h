#pragma once

// A2's real evolutionary/genetic GLSL generator (master_plan_1.md §2 A2:
// "local evolutionary/genetic algorithm that mutates SDF primitives —
// spatial folding, modulo repetition, boolean ops — into new GLSL fragment
// shader strings"). This is the mutation half of "evolutionary"; the plan
// puts fitness selection in human hands (§7.3 curation review), not an
// automated fitness function here — so there's no population, no scoring,
// just a running genome that gets nudged into a new variant each
// generation.
//
// Deliberately scoped to operators that stay true distance fields under
// composition (so the fixed raymarch loop below stays correct without
// per-shader step-size tuning): axis-aligned reflection folds and modulo
// domain repetition both preserve the Lipschitz/distance property; boolean
// min/max combinators are exact. Domain warps like twist/bend do NOT
// preserve that property in general (they can make the SDF a lower bound
// rather than the true distance, risking raymarch overshoot) — left out on
// purpose rather than included with a known correctness caveat.
//
// Shader contract: emitted shaders define mainImage(out vec4 fragColor,
// out int fragSteps, in vec2 fragCoord, in vec2 resolution) — see
// shared/shader_harness.h and shared/fixed_test_shader.h for why fragSteps
// is an explicit out-param.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace sdf_genome {

enum class PrimType { Sphere, Box, Torus, Cylinder };
enum class ModType { FoldX, FoldY, FoldZ, RepeatX, RepeatY, RepeatZ, RepeatXZ };
// SmoothUnion is the polynomial smooth-min technique (Quilez's widely-taught
// formula for organic, blended joins between shapes) — still an exact
// distance field in the limit k->0 (reduces to plain min), and a reasonable
// (if not perfectly exact) approximation for k>0, same tradeoff every
// raymarcher accepts for this technique.
enum class BoolType { Union, Subtract, Intersect, SmoothUnion };
enum class NodeKind { Primitive, Modifier, Boolean };

inline bool is_repeat(ModType m) {
    return m == ModType::RepeatX || m == ModType::RepeatY || m == ModType::RepeatZ || m == ModType::RepeatXZ;
}

struct Node {
    NodeKind kind = NodeKind::Primitive;

    // Primitive fields.
    PrimType primType = PrimType::Sphere;
    // sphere: radius (p0). box: half-extents x,y,z. torus: major R, minor r.
    // cylinder: radius (p0), half-height (p1), axis along Y.
    double p0 = 0.5, p1 = 0.0, p2 = 0.0;
    double ox = 0.0, oy = 0.0, oz = 0.0; // world-space offset.

    // Modifier fields (one child, in childA).
    ModType modType = ModType::FoldX;
    double modParam = 1.4; // repeat spacing; unused for folds.

    // Boolean fields (two children).
    BoolType boolType = BoolType::Union;
    double boolParam = 0.3; // SmoothUnion's blend radius k; unused otherwise.

    std::unique_ptr<Node> childA;
    std::unique_ptr<Node> childB;
};

inline int count_nodes(const Node* n) {
    if (!n) return 0;
    return 1 + count_nodes(n->childA.get()) + count_nodes(n->childB.get());
}

// ---- random generation ----

inline std::unique_ptr<Node> random_primitive(std::mt19937& rng) {
    auto node = std::make_unique<Node>();
    node->kind = NodeKind::Primitive;

    std::uniform_int_distribution<int> typeDist(0, 3);
    node->primType = static_cast<PrimType>(typeDist(rng));

    std::uniform_real_distribution<double> offsetDist(-0.8, 0.8);
    node->ox = offsetDist(rng);
    node->oy = offsetDist(rng);
    node->oz = offsetDist(rng);

    switch (node->primType) {
        case PrimType::Sphere: {
            std::uniform_real_distribution<double> r(0.3, 1.1);
            node->p0 = r(rng);
            break;
        }
        case PrimType::Box: {
            std::uniform_real_distribution<double> h(0.25, 0.9);
            node->p0 = h(rng);
            node->p1 = h(rng);
            node->p2 = h(rng);
            break;
        }
        case PrimType::Torus: {
            std::uniform_real_distribution<double> R(0.5, 0.95);
            std::uniform_real_distribution<double> r(0.12, 0.35);
            node->p0 = R(rng);
            node->p1 = r(rng);
            break;
        }
        case PrimType::Cylinder: {
            std::uniform_real_distribution<double> r(0.2, 0.55);
            std::uniform_real_distribution<double> h(0.3, 0.9);
            node->p0 = r(rng);
            node->p1 = h(rng);
            break;
        }
    }
    return node;
}

inline void randomize_bool_param_if_needed(Node* node, std::mt19937& rng) {
    if (node->boolType == BoolType::SmoothUnion) {
        std::uniform_real_distribution<double> k(0.1, 0.5);
        node->boolParam = k(rng);
    }
}

inline std::unique_ptr<Node> random_modifier_param(std::mt19937& rng, std::unique_ptr<Node> child) {
    auto node = std::make_unique<Node>();
    node->kind = NodeKind::Modifier;
    std::uniform_int_distribution<int> modDist(0, 6);
    node->modType = static_cast<ModType>(modDist(rng));
    if (is_repeat(node->modType)) {
        std::uniform_real_distribution<double> spacing(0.9, 2.4);
        node->modParam = spacing(rng);
    }
    node->childA = std::move(child);
    return node;
}

// depthBudget caps how many more levels this call may add; 0 forces a leaf.
inline std::unique_ptr<Node> random_tree(std::mt19937& rng, int depthBudget) {
    if (depthBudget <= 0) return random_primitive(rng);

    std::uniform_real_distribution<double> choice(0.0, 1.0);
    double c = choice(rng);

    if (c < 0.45) {
        return random_primitive(rng);
    } else if (c < 0.75) {
        return random_modifier_param(rng, random_tree(rng, depthBudget - 1));
    } else {
        auto node = std::make_unique<Node>();
        node->kind = NodeKind::Boolean;
        std::uniform_int_distribution<int> boolDist(0, 3);
        node->boolType = static_cast<BoolType>(boolDist(rng));
        randomize_bool_param_if_needed(node.get(), rng);
        node->childA = random_tree(rng, depthBudget - 1);
        node->childB = random_tree(rng, depthBudget - 1);
        return node;
    }
}

// ---- mutation ----

inline void jitter_primitive(Node* n, std::mt19937& rng) {
    std::uniform_real_distribution<double> delta(-0.12, 0.12);
    std::uniform_real_distribution<double> odelta(-0.15, 0.15);
    n->ox = std::clamp(n->ox + odelta(rng), -1.2, 1.2);
    n->oy = std::clamp(n->oy + odelta(rng), -1.2, 1.2);
    n->oz = std::clamp(n->oz + odelta(rng), -1.2, 1.2);

    switch (n->primType) {
        case PrimType::Sphere:
            n->p0 = std::clamp(n->p0 + delta(rng), 0.2, 1.3);
            break;
        case PrimType::Box:
            n->p0 = std::clamp(n->p0 + delta(rng), 0.15, 1.0);
            n->p1 = std::clamp(n->p1 + delta(rng), 0.15, 1.0);
            n->p2 = std::clamp(n->p2 + delta(rng), 0.15, 1.0);
            break;
        case PrimType::Torus:
            n->p0 = std::clamp(n->p0 + delta(rng), 0.3, 1.1);
            n->p1 = std::clamp(n->p1 + delta(rng), 0.08, 0.45);
            break;
        case PrimType::Cylinder:
            n->p0 = std::clamp(n->p0 + delta(rng), 0.15, 0.65);
            n->p1 = std::clamp(n->p1 + delta(rng), 0.2, 1.0);
            break;
    }
}

// Mutates nodeRef (and its subtree) in place. Recurses by reference rather
// than tracking parent pointers, so structural changes (replace/unwrap) can
// just reassign the unique_ptr the caller is holding — no separate
// parent-link bookkeeping needed.
inline void mutate_node(std::unique_ptr<Node>& nodeRef, std::mt19937& rng, int depth, int maxDepth, int maxNodes,
                         int& currentNodeCount) {
    if (!nodeRef) return;
    std::uniform_real_distribution<double> chance(0.0, 1.0);

    // Rare macro-mutation: replace this whole subtree with a fresh random
    // one, bounded to a shallow depth so total size stays in check.
    if (chance(rng) < 0.04) {
        int oldCount = count_nodes(nodeRef.get());
        int freshDepth = std::min(2, maxDepth - depth);
        auto fresh = random_tree(rng, std::max(0, freshDepth));
        currentNodeCount += count_nodes(fresh.get()) - oldCount;
        nodeRef = std::move(fresh);
        return;
    }

    switch (nodeRef->kind) {
        case NodeKind::Primitive:
            if (chance(rng) < 0.5) {
                jitter_primitive(nodeRef.get(), rng);
            } else if (depth < maxDepth && currentNodeCount < maxNodes && chance(rng) < 0.3) {
                nodeRef = random_modifier_param(rng, std::move(nodeRef));
                currentNodeCount += 1;
            }
            break;

        case NodeKind::Modifier:
            if (chance(rng) < 0.12) {
                // Shrink: unwrap, replacing this node with its child.
                nodeRef = std::move(nodeRef->childA);
                currentNodeCount -= 1;
                mutate_node(nodeRef, rng, depth, maxDepth, maxNodes, currentNodeCount);
                return;
            }
            if (chance(rng) < 0.35) {
                std::uniform_int_distribution<int> modDist(0, 6);
                nodeRef->modType = static_cast<ModType>(modDist(rng));
                if (is_repeat(nodeRef->modType)) {
                    std::uniform_real_distribution<double> spacing(0.9, 2.4);
                    nodeRef->modParam = spacing(rng);
                }
            }
            mutate_node(nodeRef->childA, rng, depth + 1, maxDepth, maxNodes, currentNodeCount);
            break;

        case NodeKind::Boolean:
            if (chance(rng) < 0.25) {
                std::uniform_int_distribution<int> boolDist(0, 3);
                nodeRef->boolType = static_cast<BoolType>(boolDist(rng));
                randomize_bool_param_if_needed(nodeRef.get(), rng);
            } else if (nodeRef->boolType == BoolType::SmoothUnion && chance(rng) < 0.3) {
                // Jitter the blend radius even when not switching type.
                std::uniform_real_distribution<double> kDelta(-0.08, 0.08);
                nodeRef->boolParam = std::clamp(nodeRef->boolParam + kDelta(rng), 0.05, 0.6);
            }
            mutate_node(nodeRef->childA, rng, depth + 1, maxDepth, maxNodes, currentNodeCount);
            mutate_node(nodeRef->childB, rng, depth + 1, maxDepth, maxNodes, currentNodeCount);
            break;
    }
}

inline void mutate(std::unique_ptr<Node>& root, std::mt19937& rng, int maxDepth = 3, int maxNodes = 9) {
    int currentNodeCount = count_nodes(root.get());
    mutate_node(root, rng, 0, maxDepth, maxNodes, currentNodeCount);
}

// ---- GLSL codegen ----

// Always emits a decimal point so GLSL never sees a bare integer literal
// where a float is expected (GLSL is strict about this in a way that bites
// silently if you format numbers without decimals).
inline std::string format_float(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    return std::string(buf);
}

inline std::string emit_point(const Node* n, const std::string& pExpr) {
    switch (n->modType) {
        case ModType::FoldX: return "foldX(" + pExpr + ")";
        case ModType::FoldY: return "foldY(" + pExpr + ")";
        case ModType::FoldZ: return "foldZ(" + pExpr + ")";
        case ModType::RepeatX: return "repeatX(" + pExpr + ", " + format_float(n->modParam) + ")";
        case ModType::RepeatY: return "repeatY(" + pExpr + ", " + format_float(n->modParam) + ")";
        case ModType::RepeatZ: return "repeatZ(" + pExpr + ", " + format_float(n->modParam) + ")";
        case ModType::RepeatXZ: return "repeatXZ(" + pExpr + ", " + format_float(n->modParam) + ")";
    }
    return pExpr; // unreachable, keeps MSVC's exhaustiveness warning quiet
}

inline std::string emit_dist(const Node* n, const std::string& pExpr) {
    switch (n->kind) {
        case NodeKind::Primitive: {
            std::string offsetExpr = pExpr + " - vec3(" + format_float(n->ox) + ", " + format_float(n->oy) + ", " +
                                      format_float(n->oz) + ")";
            switch (n->primType) {
                case PrimType::Sphere:
                    return "sdSphere(" + offsetExpr + ", " + format_float(n->p0) + ")";
                case PrimType::Box:
                    return "sdBox(" + offsetExpr + ", vec3(" + format_float(n->p0) + ", " + format_float(n->p1) +
                           ", " + format_float(n->p2) + "))";
                case PrimType::Torus:
                    return "sdTorus(" + offsetExpr + ", vec2(" + format_float(n->p0) + ", " + format_float(n->p1) +
                           "))";
                case PrimType::Cylinder:
                    return "sdCylinder(" + offsetExpr + ", " + format_float(n->p1) + ", " + format_float(n->p0) +
                           ")";
            }
            break;
        }
        case NodeKind::Modifier:
            return emit_dist(n->childA.get(), emit_point(n, pExpr));
        case NodeKind::Boolean: {
            std::string a = emit_dist(n->childA.get(), pExpr);
            std::string b = emit_dist(n->childB.get(), pExpr);
            switch (n->boolType) {
                case BoolType::Union: return "min(" + a + ", " + b + ")";
                case BoolType::Subtract: return "max(-(" + a + "), " + b + ")";
                case BoolType::Intersect: return "max(" + a + ", " + b + ")";
                case BoolType::SmoothUnion:
                    return "smin(" + a + ", " + b + ", " + format_float(n->boolParam) + ")";
            }
            break;
        }
    }
    return "0.0"; // unreachable
}

// Assembles a complete shader satisfying the mainImage contract
// (shared/shader_harness.h). Raymarch/camera/lighting logic mirrors
// shared/fixed_test_shader.h exactly — A2 varies sceneSDF, not the
// rendering pipeline around it.
inline std::string build_shader_source(const Node* root) {
    std::ostringstream src;
    src << "// A2-generated SDF shader (cpu-client/src/sdf_genome.h)\n"
        << "#define MAX_STEPS 64\n"
        << "#define MAX_DIST 20.0\n"
        << "#define SURF_DIST 0.001\n"
        << "\n"
        << "float sdSphere(vec3 p, float r) { return length(p) - r; }\n"
        << "float sdBox(vec3 p, vec3 b) {\n"
        << "    vec3 q = abs(p) - b;\n"
        << "    return length(max(q, vec3(0.0))) + min(max(q.x, max(q.y, q.z)), 0.0);\n"
        << "}\n"
        << "float sdTorus(vec3 p, vec2 t) {\n"
        << "    vec2 q = vec2(length(p.xz) - t.x, p.y);\n"
        << "    return length(q) - t.y;\n"
        << "}\n"
        << "float sdCylinder(vec3 p, float h, float r) {\n"
        << "    vec2 d = abs(vec2(length(p.xz), p.y)) - vec2(r, h);\n"
        << "    return min(max(d.x, d.y), 0.0) + length(max(d, vec2(0.0)));\n"
        << "}\n"
        << "// Polynomial smooth-min (standard technique for organic, blended\n"
        << "// joins between SDFs) -- reduces to plain min() as k approaches 0.\n"
        << "float smin(float a, float b, float k) {\n"
        << "    float h = max(k - abs(a - b), 0.0) / k;\n"
        << "    return min(a, b) - h * h * k * 0.25;\n"
        << "}\n"
        << "\n"
        << "vec3 foldX(vec3 p) { p.x = abs(p.x); return p; }\n"
        << "vec3 foldY(vec3 p) { p.y = abs(p.y); return p; }\n"
        << "vec3 foldZ(vec3 p) { p.z = abs(p.z); return p; }\n"
        << "vec3 repeatX(vec3 p, float s) { p.x = mod(p.x + 0.5 * s, s) - 0.5 * s; return p; }\n"
        << "vec3 repeatY(vec3 p, float s) { p.y = mod(p.y + 0.5 * s, s) - 0.5 * s; return p; }\n"
        << "vec3 repeatZ(vec3 p, float s) { p.z = mod(p.z + 0.5 * s, s) - 0.5 * s; return p; }\n"
        << "vec3 repeatXZ(vec3 p, float s) { p.xz = mod(p.xz + vec2(0.5 * s), s) - vec2(0.5 * s); return p; }\n"
        << "\n"
        << "float sceneSDF(vec3 p) {\n"
        << "    return " << emit_dist(root, "p") << ";\n"
        << "}\n"
        << "\n"
        << "vec3 rayDir(vec2 uv, vec3 camPos, vec3 lookAt) {\n"
        << "    vec3 forward = normalize(lookAt - camPos);\n"
        << "    vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), forward));\n"
        << "    vec3 up = cross(forward, right);\n"
        << "    return normalize(uv.x * right + uv.y * up + 1.5 * forward);\n"
        << "}\n"
        << "\n"
        << "void mainImage(out vec4 fragColor, out int fragSteps, in vec2 fragCoord, in vec2 resolution) {\n"
        << "    vec2 uv = (fragCoord - 0.5 * resolution) / resolution.y;\n"
        << "    vec3 camPos = vec3(0.0, 0.0, -3.0);\n"
        << "    vec3 rd = rayDir(uv, camPos, vec3(0.0));\n"
        << "\n"
        << "    float dO = 0.0;\n"
        << "    int steps = 0;\n"
        << "    for (int i = 0; i < MAX_STEPS; i++) {\n"
        << "        steps = i;\n"
        << "        vec3 p = camPos + rd * dO;\n"
        << "        float dS = sceneSDF(p);\n"
        << "        dO += dS;\n"
        << "        if (dO > MAX_DIST || dS < SURF_DIST) break;\n"
        << "    }\n"
        << "    fragSteps = steps;\n"
        << "\n"
        << "    if (dO < MAX_DIST) {\n"
        << "        vec3 p = camPos + rd * dO;\n"
        << "        float e = 0.001;\n"
        << "        vec3 n = normalize(vec3(\n"
        << "            sceneSDF(p + vec3(e,0,0)) - sceneSDF(p - vec3(e,0,0)),\n"
        << "            sceneSDF(p + vec3(0,e,0)) - sceneSDF(p - vec3(0,e,0)),\n"
        << "            sceneSDF(p + vec3(0,0,e)) - sceneSDF(p - vec3(0,0,e))\n"
        << "        ));\n"
        << "        float light = clamp(dot(n, normalize(vec3(1.0, 1.0, -1.0))), 0.0, 1.0);\n"
        << "        fragColor = vec4(vec3(light), 1.0);\n"
        << "    } else {\n"
        << "        fragColor = vec4(0.0, 0.0, 0.0, 1.0);\n"
        << "    }\n"
        << "}\n";
    return src.str();
}

} // namespace sdf_genome
