#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "klina/common/Result.h"

namespace klina::intelligence
{

// Minimal HTTP POST contract shared by the model providers and the external
// agent backend. Production uses libcurl; a caller can inject a transport so
// planning and parsing run without opening a socket.
struct HttpRequest
{
    std::string url;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    int timeout_ms = 30000;
    int connect_timeout_ms = 5000;
};

struct HttpResponse
{
    long status = 0;
    std::string body;
};

using HttpPostFn =
    std::function<common::Result<HttpResponse>(const HttpRequest&)>;

// One complete NDJSON line. The callback runs on the transport thread while
// the response is still arriving; it must not throw.
using HttpLineSink = std::function<void(const std::string& line)>;

// Streaming variant. It invokes `on_line` for every complete line as bytes
// arrive instead of waiting for the full body. The returned HttpResponse still
// carries the whole body (bounded), so a caller can fall back to the buffered
// contract when the peer did not stream.
using HttpStreamFn = std::function<common::Result<HttpResponse>(
    const HttpRequest& request, const HttpLineSink& on_line)>;

// Hard ceiling for any response body; providers are external and untrusted.
constexpr std::size_t kMaxHttpResponseBytes = 2 * 1024 * 1024;
// A single stream line is smaller than a whole response; a peer that sends a
// giant line is cut off instead of growing the daemon's memory.
constexpr std::size_t kMaxHttpStreamLineBytes = 64 * 1024;

// Raw HTTP(S) POST via libcurl. Redirects are not followed and the response
// body is bounded. Error text never contains headers, so it cannot leak a
// credential.
common::Result<HttpResponse> CurlHttpPost(const HttpRequest& request);

// Raw HTTP(S) POST that reports lines while the body arrives. Same limits and
// no redirects. A line longer than kMaxHttpStreamLineBytes aborts the request.
common::Result<HttpResponse> CurlHttpPostStream(const HttpRequest& request,
                                                const HttpLineSink& on_line);

} // namespace klina::intelligence
