#include "klina/intelligence/HttpTransport.h"

#include <curl/curl.h>

#include <cstddef>
#include <mutex>
#include <string>
#include <utility>

namespace klina::intelligence
{

namespace
{

void EnsureCurl()
{
    static std::once_flag once;
    std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::size_t WriteBody(char* data, std::size_t size, std::size_t count,
                      void* user)
{
    auto* body = static_cast<std::string*>(user);
    const std::size_t length = size * count;
    if (body->size() + length > kMaxHttpResponseBytes)
    {
        return 0;
    }
    body->append(data, length);
    return length;
}

struct StreamState
{
    HttpResponse* response = nullptr;
    const HttpLineSink* on_line = nullptr;
    std::string pending;
};

bool EmitLine(StreamState& state, std::string line)
{
    if (state.on_line == nullptr || !*state.on_line)
    {
        return true;
    }
    if (line.size() > kMaxHttpStreamLineBytes)
    {
        return false;
    }
    try
    {
        (*state.on_line)(line);
    }
    catch (...)
    {
        // A consumer must not kill the HTTP transfer; the final response is
        // still delivered through the buffered contract.
    }
    return true;
}

std::size_t WriteBodyStream(char* data, std::size_t size, std::size_t count,
                            void* user)
{
    auto* state = static_cast<StreamState*>(user);
    const std::size_t length = size * count;
    if (state->response->body.size() + length > kMaxHttpResponseBytes)
    {
        return 0;
    }
    state->response->body.append(data, length);
    state->pending.append(data, length);
    std::size_t newline = 0;
    while ((newline = state->pending.find('\n')) != std::string::npos)
    {
        std::string line = state->pending.substr(0, newline);
        state->pending.erase(0, newline + 1);
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (!EmitLine(*state, std::move(line)))
        {
            return 0;
        }
    }
    if (state->pending.size() > kMaxHttpStreamLineBytes)
    {
        return 0;
    }
    return length;
}

} // namespace

common::Result<HttpResponse> CurlHttpPost(const HttpRequest& request)
{
    EnsureCurl();
    CURL* curl = curl_easy_init();
    if (curl == nullptr)
    {
        return common::Result<HttpResponse>::Err(common::MakeError(
            common::ErrorCode::Unavailable, "cannot initialize the HTTP client"));
    }

    struct curl_slist* headers = nullptr;
    for (const auto& header : request.headers)
    {
        headers = curl_slist_append(headers,
                                    (header.first + ": " + header.second)
                                        .c_str());
    }
    HttpResponse response;
    curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(request.body.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                     static_cast<long>(request.timeout_ms));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(request.connect_timeout_ms));
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    const CURLcode result = curl_easy_perform(curl);
    std::string transport_error;
    if (result != CURLE_OK)
    {
        transport_error = curl_easy_strerror(result);
    }
    else
    {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response.status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (!transport_error.empty())
    {
        return common::Result<HttpResponse>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "transport failed: " + transport_error));
    }
    return common::Result<HttpResponse>::Ok(std::move(response));
}

common::Result<HttpResponse> CurlHttpPostStream(const HttpRequest& request,
                                                const HttpLineSink& on_line)
{
    EnsureCurl();
    CURL* curl = curl_easy_init();
    if (curl == nullptr)
    {
        return common::Result<HttpResponse>::Err(common::MakeError(
            common::ErrorCode::Unavailable, "cannot initialize the HTTP client"));
    }

    struct curl_slist* headers = nullptr;
    for (const auto& header : request.headers)
    {
        headers = curl_slist_append(headers,
                                    (header.first + ": " + header.second)
                                        .c_str());
    }
    HttpResponse response;
    StreamState state;
    state.response = &response;
    state.on_line = &on_line;
    curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(request.body.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteBodyStream);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &state);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                     static_cast<long>(request.timeout_ms));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(request.connect_timeout_ms));
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    const CURLcode result = curl_easy_perform(curl);
    std::string transport_error;
    if (result != CURLE_OK)
    {
        transport_error = curl_easy_strerror(result);
    }
    else
    {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response.status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (!transport_error.empty())
    {
        return common::Result<HttpResponse>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "transport failed: " + transport_error));
    }
    if (!state.pending.empty())
    {
        if (!EmitLine(state, std::move(state.pending)))
        {
            return common::Result<HttpResponse>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "transport failed: stream line exceeds the limit"));
        }
    }
    return common::Result<HttpResponse>::Ok(std::move(response));
}

} // namespace klina::intelligence
