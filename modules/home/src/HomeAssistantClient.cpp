#include "klina/home/HomeAssistantClient.h"

#include <cstddef>
#include <utility>

namespace klina::home
{

namespace
{

std::string TrimTrailingSlashes(std::string url)
{
    while (!url.empty() && url.back() == '/')
    {
        url.pop_back();
    }
    return url;
}

bool IsUnreserved(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
        || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'
        || c == '~';
}

std::string EncodePathSegment(const std::string& text)
{
    static const char* hex = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(text.size());
    for (const char c : text)
    {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (IsUnreserved(c))
        {
            encoded.push_back(c);
        }
        else
        {
            encoded.push_back('%');
            encoded.push_back(hex[(byte >> 4) & 0x0F]);
            encoded.push_back(hex[byte & 0x0F]);
        }
    }
    return encoded;
}

// Best-effort wipe so the bearer token does not linger in a long-lived
// allocation. The token is still never logged or persisted.
void Wipe(std::string& secret)
{
    volatile char* data = secret.data();
    for (std::size_t i = 0; i < secret.size(); ++i)
    {
        data[i] = '\0';
    }
    secret.clear();
}

} // namespace

HomeAssistantClient::HomeAssistantClient(
    std::string base_url, IHttpClient& http,
    security::ICredentialStore& credentials,
    security::CredentialRef read_credential,
    security::CredentialRef write_credential, int timeout_ms)
    : m_BaseUrl(TrimTrailingSlashes(std::move(base_url)))
    , m_Http(http)
    , m_Credentials(credentials)
    , m_Read(std::move(read_credential))
    , m_Write(std::move(write_credential))
    , m_TimeoutMs(timeout_ms > 0 ? timeout_ms : 5000)
{
}

bool HomeAssistantClient::IsSuccess(const HttpResponse& response)
{
    return response.transport_ok && response.status_code >= 200
        && response.status_code < 300;
}

common::Result<HttpResponse> HomeAssistantClient::Send(
    const std::string& method, const std::string& path,
    const std::string& body, bool write)
{
    if (m_BaseUrl.empty())
    {
        return common::Result<HttpResponse>::Err(common::MakeError(
            common::ErrorCode::Unavailable, "Home Assistant base URL is empty"));
    }
    const security::CredentialRef& credential =
        write ? m_Write : m_Read;
    if (!credential.IsValid())
    {
        // Fail before any byte is sent. The error names no secret.
        return common::Result<HttpResponse>::Err(common::MakeError(
            common::ErrorCode::PermissionDenied,
            write ? "write credential is not configured"
                  : "read credential is not configured"));
    }
    const common::Result<std::string> secret =
        m_Credentials.Resolve(credential);
    if (!secret.ok())
    {
        return common::Result<HttpResponse>::Err(secret.GetError());
    }

    HttpRequest request;
    request.method = method;
    request.url = m_BaseUrl + path;
    request.body = body;
    request.timeout_ms = m_TimeoutMs;
    request.headers["Content-Type"] = "application/json";
    request.headers["Accept"] = "application/json";
    std::string token = secret.Value();
    request.headers["Authorization"] = "Bearer " + token;
    Wipe(token);

    common::Result<HttpResponse> response = m_Http.Send(request);
    // Clear the header copy as soon as the request returns, whatever the
    // outcome.
    for (auto& header : request.headers)
    {
        if (header.first == "Authorization")
        {
            Wipe(header.second);
        }
    }
    return response;
}

common::Result<HttpResponse> HomeAssistantClient::GetStates()
{
    return Send("GET", "/api/states", "", false);
}

common::Result<HttpResponse> HomeAssistantClient::GetState(
    const std::string& entity_id)
{
    return Send("GET", "/api/states/" + EncodePathSegment(entity_id), "",
                false);
}

common::Result<HttpResponse> HomeAssistantClient::RenderTemplate(
    const std::string& template_text)
{
    // Rendering a template does not change any entity state, so it uses the
    // read credential and the read (non-write) transport path.
    common::JsonValue body(common::JsonValue::Object{
        {"template", common::JsonValue(template_text)},
    });
    return Send("POST", "/api/template", body.Dump(), false);
}

common::Result<HttpResponse> HomeAssistantClient::CallService(
    const std::string& domain, const std::string& service,
    const common::JsonValue& data)
{
    const std::string path = "/api/services/" + EncodePathSegment(domain)
        + "/" + EncodePathSegment(service);
    return Send("POST", path, data.Dump(), true);
}

} // namespace klina::home
