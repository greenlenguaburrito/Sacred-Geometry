#pragma once

// Generates a distinct-per-process placeholder wallet address when a client
// isn't given an explicit --wallet. This matters as soon as a user runs
// more than one worker on the same machine (e.g. one gpu-client per GPU):
// without this, every unflagged instance would default to the exact same
// literal address, and the server's self-collision guard
// (server/src/routes/worker.rs::poll) would then treat every tile as
// "already held by this worker" for ALL of them, since they'd all share one
// identity. This is not cryptographic — just needs to not collide between
// processes on one machine, which PID + a high-resolution counter covers.

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <string>

namespace wallet_id {

inline uint64_t fnv1a64(const void* data, size_t len, uint64_t seed) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    uint64_t hash = seed;
    for (size_t i = 0; i < len; i++) {
        hash ^= bytes[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

// Produces "0x" + 40 hex chars, matching the schema's VARCHAR(42) columns.
inline std::string generate_default_wallet_address() {
    DWORD pid = GetCurrentProcessId();
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);

    struct {
        DWORD pid;
        LONGLONG counter;
    } seed{pid, counter.QuadPart};

    uint64_t h1 = fnv1a64(&seed, sizeof(seed), 0xcbf29ce484222325ULL);
    uint64_t h2 = fnv1a64(&seed, sizeof(seed), 0x9e3779b97f4a7c15ULL);

    char buf[43];
    std::snprintf(buf, sizeof(buf), "0x%016llx%016llx%08lx",
                  static_cast<unsigned long long>(h1), static_cast<unsigned long long>(h2),
                  static_cast<unsigned long>(pid));
    return std::string(buf);
}

} // namespace wallet_id
