#pragma once

// Deliberately not a general-purpose JSON library: cpu-client and
// gpu-client only ever produce/consume the small, fixed set of shapes this
// scaffold's server routes define (server/src/models.rs). A real JSON
// library (nlohmann/json, etc.) should replace this once the client-side
// protocol surface grows beyond a handful of known fields.

#include <string>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace json_min {

inline std::string escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

inline bool is_null_body(const std::string& body) {
    size_t start = body.find_first_not_of(" \t\r\n");
    size_t end = body.find_last_not_of(" \t\r\n");
    if (start == std::string::npos) return true;
    return body.substr(start, end - start + 1) == "null";
}

// Extracts the value of `"key":"..."` (a simple, non-escaped string field —
// fine for UUIDs and timestamps, NOT safe for arbitrary escaped text like
// glsl_source). Returns empty string if not found.
inline std::string extract_string_field(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\":\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return "";
    size_t start = pos + needle.size();
    size_t end = json.find('"', start);
    if (end == std::string::npos) return "";
    return json.substr(start, end - start);
}

// Extracts the integer value of `"key":<number>` (no quotes). Returns false
// if the key isn't found or doesn't parse as an integer.
inline bool extract_int_field(const std::string& json, const std::string& key, long& out) {
    std::string needle = "\"" + key + "\":";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    size_t start = pos + needle.size();
    size_t i = start;
    if (i < json.size() && (json[i] == '-' || json[i] == '+')) i++;
    size_t digitsStart = i;
    while (i < json.size() && std::isdigit(static_cast<unsigned char>(json[i]))) i++;
    if (i == digitsStart) return false;
    out = std::strtol(json.substr(start, i - start).c_str(), nullptr, 10);
    return true;
}

} // namespace json_min
