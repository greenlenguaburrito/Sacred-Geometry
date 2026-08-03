#pragma once

#include <string>

// Windows-only for this scaffold pass (see CMakeLists.txt comments) — uses
// WinHTTP rather than a hand-rolled socket/HTTP parser, since the wire
// protocol details (chunked transfer, header parsing) are exactly the kind
// of thing worth delegating to a tested OS library instead of re-deriving.

struct HttpResponse {
    int status_code = 0;
    std::string body;
    bool network_error = false; // true if the request never got a response at all
    bool ok() const { return !network_error && status_code >= 200 && status_code < 300; }
};

// POSTs `json_body` (Content-Type: application/json) to http://host:port/path.
HttpResponse http_post_json(const std::wstring& host, int port, const std::wstring& path,
                             const std::string& json_body);
