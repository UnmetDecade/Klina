#pragma once

#include <map>
#include <string>

#include "klina/common/Result.h"

namespace klina::home
{

struct HttpRequest
{
    std::string method = "GET";
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
    int timeout_ms = 5000;
};

// `request_sent` distinguishes "never left this process" from "may have
// reached the peer". The write path uses it as retry evidence: only a request
// that provably was not sent can be reported as cleanly failed.
struct HttpResponse
{
    bool transport_ok = false;
    bool request_sent = false;
    int status_code = 0;
    std::string body;
    std::map<std::string, std::string> headers;
};

class IHttpClient
{
public:
    virtual ~IHttpClient() = default;

    // Err() is reserved for local failures before any request byte could be
    // written (invalid URL, allocation). Network failures return Ok() with
    // transport_ok=false and request_sent set truthfully.
    virtual common::Result<HttpResponse> Send(
        const HttpRequest& request) = 0;
};

} // namespace klina::home
