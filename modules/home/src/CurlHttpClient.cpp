#include "klina/home/CurlHttpClient.h"

#include <curl/curl.h>

#include <cctype>
#include <cstddef>
#include <mutex>
#include <string>
#include <utility>

namespace klina::home
{

namespace
{

constexpr std::size_t kMaxResponseBytes = 4 * 1024 * 1024;

void EnsureCurlGlobal()
{
    static std::once_flag once;
    std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::size_t WriteBody(char* data, std::size_t size, std::size_t count,
                      void* user)
{
    auto* body = static_cast<std::string*>(user);
    const std::size_t length = size * count;
    if (body->size() + length > kMaxResponseBytes)
    {
        // Abort. The caller sees a transport failure; the response is not
        // silently truncated into something that looks valid.
        return 0;
    }
    body->append(data, length);
    return length;
}

std::size_t WriteHeader(char* data, std::size_t size, std::size_t count,
                        void* user)
{
    auto* headers =
        static_cast<std::map<std::string, std::string>*>(user);
    const std::size_t length = size * count;
    std::string line(data, length);
    const std::size_t colon = line.find(':');
    if (colon != std::string::npos)
    {
        std::string key = line.substr(0, colon);
        for (char& c : key)
        {
            c = static_cast<char>(
                std::tolower(static_cast<unsigned char>(c)));
        }
        std::string value = line.substr(colon + 1);
        while (!value.empty()
               && (value.front() == ' ' || value.front() == '\t'))
        {
            value.erase(value.begin());
        }
        while (!value.empty()
               && (value.back() == '\r' || value.back() == '\n'
                   || value.back() == ' '))
        {
            value.pop_back();
        }
        (*headers)[key] = std::move(value);
    }
    return length;
}

// Failures that provably happened before any request byte left the process.
// Everything else is conservatively treated as possibly received.
bool IsPreSendFailure(CURLcode code)
{
    switch (code)
    {
    case CURLE_UNSUPPORTED_PROTOCOL:
    case CURLE_URL_MALFORMAT:
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_CONNECT:
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_ISSUER_ERROR:
        return true;
    default:
        return false;
    }
}

} // namespace

CurlHttpClient::CurlHttpClient()
{
    EnsureCurlGlobal();
}

CurlHttpClient::~CurlHttpClient() = default;

bool CurlHttpClient::IsCompiled()
{
    return true;
}

common::Result<HttpResponse> CurlHttpClient::Send(const HttpRequest& request)
{
    CURL* curl = curl_easy_init();
    if (curl == nullptr)
    {
        return common::Result<HttpResponse>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "could not initialize HTTP transport"));
    }

    HttpResponse response;
    curl_slist* header_list = nullptr;
    for (const auto& header : request.headers)
    {
        header_list = curl_slist_append(
            header_list, (header.first + ": " + header.second).c_str());
    }

    const std::string& body = request.body;
    curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                     static_cast<long>(request.timeout_ms));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(request.timeout_ms));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Klina/0.1");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, WriteHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response.headers);
    if (request.method == "POST")
    {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                         static_cast<long>(body.size()));
    }
    else if (request.method != "GET")
    {
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
    }

    const CURLcode code = curl_easy_perform(curl);
    response.transport_ok = code == CURLE_OK;
    if (response.transport_ok)
    {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        response.status_code = static_cast<int>(status);
        response.request_sent = true;
    }
    else
    {
        response.request_sent = !IsPreSendFailure(code);
    }

    curl_slist_free_all(header_list);
    curl_easy_cleanup(curl);
    return common::Result<HttpResponse>::Ok(std::move(response));
}

} // namespace klina::home
