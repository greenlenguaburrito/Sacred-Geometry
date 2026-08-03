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

// Reverses escape() above: \", \\, \/, \n, \r, \t, \b, \f, and \u00XX (the
// only \u form escape() ever emits — control chars < 0x20; not a full
// UTF-16 surrogate-pair decoder). Without this, a field like glsl_source
// comes back with literal two-character `\n` sequences instead of real
// newlines — which is invalid GLSL, not just cosmetically wrong (this was
// caught for real: glslangValidator rejected the harness-wrapped shader
// with "illegal use of escape character" until this existed).
inline std::string unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '\\' || i + 1 >= s.size()) {
            out += s[i];
            continue;
        }
        char next = s[i + 1];
        switch (next) {
            case '"': out += '"'; i++; break;
            case '\\': out += '\\'; i++; break;
            case '/': out += '/'; i++; break;
            case 'n': out += '\n'; i++; break;
            case 'r': out += '\r'; i++; break;
            case 't': out += '\t'; i++; break;
            case 'b': out += '\b'; i++; break;
            case 'f': out += '\f'; i++; break;
            case 'u':
                if (i + 5 < s.size()) {
                    unsigned int codepoint =
                        static_cast<unsigned int>(std::strtoul(s.substr(i + 2, 4).c_str(), nullptr, 16));
                    out += static_cast<char>(codepoint & 0xFF);
                    i += 5;
                } else {
                    out += s[i];
                }
                break;
            default:
                out += s[i];
                break;
        }
    }
    return out;
}

// Extracts the value of `"key":"..."`. Unescapes standard JSON escapes (see
// unescape() above) so the returned value matches the original string, not
// its JSON-encoded form. Still a naive scanner for the *closing* quote —
// safe as long as the value contains no literal `"` character (true for
// every field this scaffold's clients currently read: UUIDs, timestamps,
// and shared/fixed_test_shader.h's GLSL, which has none). A real JSON
// library is the fix once that stops being true.
inline std::string extract_string_field(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\":\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return "";
    size_t start = pos + needle.size();
    size_t end = json.find('"', start);
    if (end == std::string::npos) return "";
    return unescape(json.substr(start, end - start));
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
