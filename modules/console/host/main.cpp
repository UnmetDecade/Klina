// klina_console: a local web console for the Klina daemon.
//
// Data views open the SQLite database read-only. The device page forwards
// token-authenticated control requests to the daemon over its Unix socket, so
// the daemon stays the only executor. Run it next to the daemon; point it at
// the same runtime directory.
//
// Environment:
//   KLINA_RUNTIME_DIR   same runtime directory the daemon uses
//   KLINA_DB_PATH       overrides the database file location
//   KLINA_CONSOLE_PORT  default port (8787)
//
// The page is served from modules/console/web/index.html (compiled-in path).

#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <thread>

#include <unistd.h>

#include "klina/common/Log.h"
#include "klina/console/ConsoleServer.h"
#include "klina/console/DaemonLauncher.h"
#include "klina/console/HomeConnection.h"
#include "klina/ipc/RuntimePaths.h"

#ifndef KLINA_CONSOLE_WEB_DIR
#define KLINA_CONSOLE_WEB_DIR "modules/console/web"
#endif

namespace common = klina::common;
namespace console = klina::console;
namespace ipc = klina::ipc;

namespace
{

volatile std::sig_atomic_t g_StopRequested = 0;

void HandleSignal(int)
{
    g_StopRequested = 1;
}

void InstallSignalHandlers()
{
    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);
}

std::string Environment(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

void PrintUsage()
{
    std::cout
        << "klina_console - local web console for Klina\n"
        << "\n"
        << "Usage: klina_console [options]\n"
        << "\n"
        << "  --db <path>     SQLite database (default: KLINA_DB_PATH or the\n"
        << "                  daemon runtime directory)\n"
        << "  --port <n>      loopback port (default: KLINA_CONSOLE_PORT or\n"
        << "                  8787; 0 picks a free port)\n"
        << "  --bind <ipv4>   bind address (default: 127.0.0.1)\n"
        << "  --daemon <path> klina_daemon_host used by the setup wizard\n"
        << "  --no-spawn      never start a daemon automatically\n"
        << "  --no-open       do not open the browser automatically\n"
        << "  --help          show this message\n"
        << "\n"
        << "The console reads data views read-only and forwards device control\n"
        << "to the daemon over the local socket with the daemon access token.\n"
        << "If a saved Home Assistant connection exists, the console starts the\n"
        << "daemon for it unless --no-spawn is given.\n";
}

bool ParsePort(const std::string& text, int* port)
{
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || value < 0 || value > 65535)
    {
        return false;
    }
    *port = static_cast<int>(value);
    return true;
}

void OpenBrowser(const std::string& url)
{
    const pid_t pid = ::fork();
    if (pid == 0)
    {
#if defined(__APPLE__)
        ::execlp("open", "open", url.c_str(), nullptr);
#elif defined(__linux__)
        ::execlp("xdg-open", "xdg-open", url.c_str(), nullptr);
#endif
        ::_exit(127);
    }
}

int Run(int argc, char** argv)
{
    const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();

    console::ConsoleServerOptions options;
    options.environment.database_path = Environment("KLINA_DB_PATH");
    options.environment.socket_path = paths.socket_path;
    options.environment.device_socket_path = paths.device_socket_path;
    options.environment.token_path = paths.token_path;
    options.environment.runtime_dir = paths.directory;
    options.port = 8787;
    if (!Environment("KLINA_CONSOLE_PORT").empty()
        && !ParsePort(Environment("KLINA_CONSOLE_PORT"), &options.port))
    {
        std::cerr << "klina_console: invalid KLINA_CONSOLE_PORT\n";
        return 1;
    }
    options.web_index_path =
        std::string(KLINA_CONSOLE_WEB_DIR) + "/index.html";
    bool open_browser = true;
    bool spawn_daemon = true;
    std::string daemon_override = Environment("KLINA_DAEMON_BIN");

    for (int index = 1; index < argc; ++index)
    {
        const std::string argument = argv[index];
        const auto next = [&index, argc, argv]() -> std::string {
            return index + 1 < argc ? std::string(argv[index + 1])
                                    : std::string();
        };
        if (argument == "--help" || argument == "-h")
        {
            PrintUsage();
            return 0;
        }
        if (argument == "--no-open")
        {
            open_browser = false;
            continue;
        }
        if (argument == "--no-spawn")
        {
            spawn_daemon = false;
            continue;
        }
        if (argument == "--daemon")
        {
            daemon_override = next();
            if (daemon_override.empty())
            {
                std::cerr << "klina_console: --daemon needs a path\n";
                return 1;
            }
            ++index;
            continue;
        }
        if (argument == "--db")
        {
            options.environment.database_path = next();
            if (options.environment.database_path.empty())
            {
                std::cerr << "klina_console: --db needs a path\n";
                return 1;
            }
            ++index;
            continue;
        }
        if (argument == "--port")
        {
            const std::string value = next();
            if (!ParsePort(value, &options.port))
            {
                std::cerr << "klina_console: invalid --port value\n";
                return 1;
            }
            ++index;
            continue;
        }
        if (argument == "--bind")
        {
            options.bind_address = next();
            if (options.bind_address.empty())
            {
                std::cerr << "klina_console: --bind needs an IPv4 address\n";
                return 1;
            }
            ++index;
            continue;
        }
        std::cerr << "klina_console: unknown option '" << argument << "'\n";
        PrintUsage();
        return 1;
    }

    if (options.environment.database_path.empty())
    {
        options.environment.database_path = paths.directory + "/klina.db";
    }
    options.daemon_path = daemon_override;

    // If a Home Assistant connection was saved earlier, bring the daemon up
    // automatically so the panel opens connected. A daemon that is already
    // listening (possibly started by the user) is left alone.
    if (spawn_daemon)
    {
        const auto saved = console::LoadHomeConnection(paths.directory);
        if (saved.ok()
            && !console::IsDaemonRunning(paths.socket_path, paths.token_path))
        {
            const auto daemon =
                console::LocateDaemonBinary(daemon_override);
            if (!daemon.ok())
            {
                std::cerr << "klina_console: " << daemon.GetError().message
                          << "\n";
            }
            else
            {
                console::DaemonLaunchConfig launch;
                launch.daemon_path = daemon.Value();
                launch.runtime_dir = paths.directory;
                launch.url = saved.Value().url;
                launch.read_credential = saved.Value().read_credential;
                launch.write_credential = saved.Value().write_credential;
                const auto spawned = console::SpawnDaemon(launch);
                if (!spawned.ok())
                {
                    std::cerr << "klina_console: "
                              << spawned.GetError().message << "\n";
                }
                else
                {
                    const auto ready = console::WaitForDaemon(
                        paths.socket_path, paths.token_path,
                        std::chrono::milliseconds(15000));
                    if (!ready.ok())
                    {
                        std::cerr << "klina_console: "
                                  << ready.GetError().message << "\n"
                                  << console::TailDaemonLog(paths.directory,
                                                            2000)
                                  << "\n";
                    }
                }
            }
        }
        else if (!saved.ok()
                 && saved.GetError().code != common::ErrorCode::NotFound)
        {
            std::cerr << "klina_console: saved HA connection is invalid: "
                      << saved.GetError().message << "\n";
        }
    }

    console::ConsoleServer server(std::move(options));
    const auto started = server.Start();
    if (!started.ok())
    {
        std::cerr << "klina_console: " << started.GetError().message << "\n";
        return 1;
    }

    std::cout << "Klina 控制台: " << server.Url() << "\n"
              << "数据库 (只读): " << server.DatabasePath() << "\n"
              << "按 Ctrl+C 退出\n";
    if (open_browser)
    {
        OpenBrowser(server.Url());
    }

    InstallSignalHandlers();
    while (g_StopRequested == 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.Stop();
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    try
    {
        return Run(argc, argv);
    }
    catch (const std::exception& error)
    {
        std::cerr << "klina_console: fatal error: " << error.what() << "\n";
        return 1;
    }
    catch (...)
    {
        std::cerr << "klina_console: fatal unknown error\n";
        return 1;
    }
}
