#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "klina/common/Result.h"
#include "klina/console/ConsoleQueries.h"
#include "klina/console/DeviceClient.h"

namespace klina::console
{

// Local web console. A tiny HTTP/1.1 server binds one loopback address and
// serves an embedded page plus JSON projections of the daemon database. Data
// views are read-only; the device page and memory edits forward
// token-authenticated requests to the daemon over the local Unix socket. The
// console itself never writes the database, and the page is only served on
// 127.0.0.1.
struct ConsoleServerOptions
{
    ConsoleEnvironment environment;
    std::string bind_address = "127.0.0.1";
    int port = 8787;
    // Absolute path to the single-page UI. Loaded once at Start().
    std::string web_index_path;
    // Optional klina_daemon_host path used by the setup wizard. Empty means
    // "look next to this console binary".
    std::string daemon_path;
};

struct ConsoleResponse
{
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
};

// One parsed HTTP request. Only GET and POST are accepted; POST bodies are
// bounded JSON and never reach the browser's token.
struct ConsoleRequest
{
    std::string method;
    std::string target;
    std::map<std::string, std::string> headers;
    std::string body;
};

class ConsoleServer
{
public:
    explicit ConsoleServer(ConsoleServerOptions options);
    ~ConsoleServer();

    ConsoleServer(const ConsoleServer&) = delete;
    ConsoleServer& operator=(const ConsoleServer&) = delete;

    // Binds, listens and starts the accept thread. Fails when the page or the
    // socket cannot be loaded; the database may still be missing (the console
    // reports that in /api/overview and starts empty).
    common::Result<void> Start();
    void Stop();

    bool Running() const { return m_Running.load(); }
    // Actual bound port; useful when port 0 (ephemeral) was requested.
    int Port() const { return m_Port.load(); }
    std::string Url() const;
    const std::string& DatabasePath() const
    {
        return m_Options.environment.database_path;
    }

private:
    void AcceptLoop();
    void HandleConnection(int client_fd);
    std::shared_ptr<ConsoleQueries> Queries();
    std::string UnavailableOverview(const std::string& reason) const;
    ConsoleResponse Route(const ConsoleRequest& request);
    ConsoleResponse RouteDeviceControl(const std::string& path,
                                       const ConsoleRequest& request);
    ConsoleResponse RouteMemory(const ConsoleRequest& request);
    // POST /api/knowledge/cards/<id>[/update|/archive|/restore|
    // /versions/<n>/restore]. Same-origin JSON only; writes stay under the
    // runtime knowledge directory.
    ConsoleResponse RouteKnowledge(const std::string& path,
                                   const ConsoleRequest& request);
    ConsoleResponse RouteVisualLifecycle(const std::string& artifact_id,
                                         const ConsoleRequest& request);
    ConsoleResponse RouteHomeSetup(const ConsoleRequest& request);
    ConsoleResponse RouteAssistantSettings(const ConsoleRequest& request);
    ConsoleResponse RouteAssistantTurn(const ConsoleRequest& request);
    ConsoleResponse RespondTurnJob(const std::string& job_id);
    // Serves one file under web_root/assets. Only regular files inside the
    // canonical web root are readable; `..`, absolute paths and symlinks are
    // rejected before the response is built.
    ConsoleResponse ServeStatic(const std::string& relative);

    ConsoleServerOptions m_Options;
    std::string m_IndexHtml;
    std::string m_WebRoot;

    std::atomic<bool> m_Running{false};
    std::atomic<bool> m_Stop{false};
    std::atomic<int> m_Port{0};
    std::int64_t m_StartedAtMs = 0;
    int m_ListenFd = -1;
    std::thread m_AcceptThread;

    // Only touched by the accept thread.
    std::shared_ptr<ConsoleQueries> m_Queries;
    std::string m_OpenError;
    std::unique_ptr<DeviceClient> m_Devices;

    // Assistant turns run off the accept thread: SubmitTurn can take tens of
    // seconds while a cloud model plans. The UI polls the job instead.
    struct TurnJob
    {
        bool done = false;
        bool ok = false;
        std::string error_code;
        std::string error_message;
        AssistantTurnResult result;
        std::int64_t created_ms = 0;
        // The exact submitted text. Repeating the same question while this
        // job is still running must reuse the job instead of paying for a
        // second model turn.
        std::string utterance;
    };
    std::mutex m_TurnMutex;
    std::condition_variable m_TurnReady;
    std::map<std::string, TurnJob> m_Turns;
    std::deque<std::pair<std::string, std::string>> m_TurnQueue;
    bool m_TurnStop = false;
    std::thread m_TurnWorker;

    void TurnLoop();
};

} // namespace klina::console
