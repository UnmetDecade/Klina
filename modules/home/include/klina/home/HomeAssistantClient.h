#pragma once

#include <string>

#include "klina/common/Json.h"
#include "klina/common/Result.h"
#include "klina/home/Http.h"
#include "klina/security/Credential.h"

namespace klina::home
{

// REST surface of the Home Assistant API. Transport only: it never decides
// whether a write is allowed (the executor and write gate do) and never logs
// or returns the bearer token.
class HomeAssistantClient
{
public:
    // Reads use the read-only credential, writes use the write credential.
    // Keeping them separate is a write-gate prerequisite.
    HomeAssistantClient(std::string base_url, IHttpClient& http,
                        security::ICredentialStore& credentials,
                        security::CredentialRef read_credential,
                        security::CredentialRef write_credential,
                        int timeout_ms = 5000);

    common::Result<HttpResponse> GetStates();
    common::Result<HttpResponse> GetState(const std::string& entity_id);
    // Renders a read-only Jinja template through /api/template. The template is
    // fixed in code (area lookup); no user input is interpolated. HA exposes
    // the area registry only through templates (or WebSocket), so this is the
    // smallest read-only way to resolve entity areas.
    common::Result<HttpResponse> RenderTemplate(
        const std::string& template_text);
    common::Result<HttpResponse> CallService(
        const std::string& domain, const std::string& service,
        const common::JsonValue& data);

    // True when the response is a transport success with a 2xx status.
    static bool IsSuccess(const HttpResponse& response);

    const std::string& BaseUrl() const { return m_BaseUrl; }

private:
    common::Result<HttpResponse> Send(const std::string& method,
                                      const std::string& path,
                                      const std::string& body,
                                      bool write);

    std::string m_BaseUrl;
    IHttpClient& m_Http;
    security::ICredentialStore& m_Credentials;
    security::CredentialRef m_Read;
    security::CredentialRef m_Write;
    int m_TimeoutMs;
};

} // namespace klina::home
