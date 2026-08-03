#pragma once

// Standard table-based base64 encoder (RFC 4648), no padding tricks, no
// external dependency. Used to ship raw pixel float arrays as
// `pixels_base64` in TaskSubmission (server/src/models.rs).

#include <string>
#include <cstdint>
#include <vector>

namespace base64_min {

inline std::string encode(const uint8_t* data, size_t len) {
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    out.reserve(((len + 2) / 3) * 4);

    size_t i = 0;
    while (i + 3 <= len) {
        uint32_t n = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8) | uint32_t(data[i + 2]);
        out += table[(n >> 18) & 0x3F];
        out += table[(n >> 12) & 0x3F];
        out += table[(n >> 6) & 0x3F];
        out += table[n & 0x3F];
        i += 3;
    }

    size_t remaining = len - i;
    if (remaining == 1) {
        uint32_t n = uint32_t(data[i]) << 16;
        out += table[(n >> 18) & 0x3F];
        out += table[(n >> 12) & 0x3F];
        out += "==";
    } else if (remaining == 2) {
        uint32_t n = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8);
        out += table[(n >> 18) & 0x3F];
        out += table[(n >> 12) & 0x3F];
        out += table[(n >> 6) & 0x3F];
        out += "=";
    }

    return out;
}

inline std::string encode_floats(const std::vector<float>& values) {
    return encode(reinterpret_cast<const uint8_t*>(values.data()), values.size() * sizeof(float));
}

} // namespace base64_min
