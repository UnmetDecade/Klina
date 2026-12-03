#pragma once

#include "klina/home/Http.h"

namespace klina::home
{

// libcurl-backed transport. Only compiled when KLINA_BUILD_HA is ON; the
// default build has no network client at all, and callers can substitute a
// transport.
//
// The client never logs request or response bodies or headers, does not
// follow redirects (a bearer token must not be replayed to another host) and
// verifies TLS with the platform trust store.
class CurlHttpClient final : public IHttpClient
{
public:
    CurlHttpClient();
    ~CurlHttpClient() override;

    common::Result<HttpResponse> Send(const HttpRequest& request) override;

    // True when this binary was built with the libcurl transport.
    static bool IsCompiled();
};

} // namespace klina::home
