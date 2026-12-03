#include "apps/assistant/voice/KokoroSynthesizer.h"

#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <string>
#include <vector>

#include "klina/common/Log.h"

extern char** environ;

namespace klina::voice
{

namespace
{

constexpr int kServerTimeoutMs = 180000;

std::string EnvOr(const char* name, const std::string& fallback)
{
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' ? value : fallback;
}

std::string DirectoryOf(const std::string& path)
{
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

// One JSON string literal. Newlines and control characters are escaped so the
// worker's line protocol stays one request per line.
std::string JsonString(const std::string& text)
{
    std::string out = "\"";
    for (const unsigned char character : text)
    {
        switch (character)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (character < 0x20)
            {
                static const char* kHex = "0123456789abcdef";
                out += "\\u00";
                out += kHex[(character >> 4) & 0x0F];
                out += kHex[character & 0x0F];
            }
            else
            {
                out += static_cast<char>(character);
            }
            break;
        }
    }
    out += '"';
    return out;
}

bool WriteAll(int fd, const std::string& bytes)
{
    std::size_t written = 0;
    while (written < bytes.size())
    {
        const ssize_t count =
            ::write(fd, bytes.data() + written, bytes.size() - written);
        if (count < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        written += static_cast<std::size_t>(count);
    }
    return true;
}

// Reads one newline-terminated response from the worker, bounded so a stuck
// synthesis can never hang the interaction thread forever.
bool ReadLine(int fd, std::string& line)
{
    line.clear();
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(kServerTimeoutMs);
    while (true)
    {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0)
        {
            return false;
        }
        pollfd descriptor{fd, POLLIN, 0};
        const int ready = ::poll(&descriptor, 1,
                                 static_cast<int>(remaining.count()));
        if (ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        if (ready == 0)
        {
            return false;
        }
        char buffer[4096];
        const ssize_t count = ::read(fd, buffer, sizeof(buffer));
        if (count <= 0)
        {
            return false;
        }
        line.append(buffer, static_cast<std::size_t>(count));
        const std::size_t newline = line.find('\n');
        if (newline != std::string::npos)
        {
            line.resize(newline);
            return true;
        }
        if (line.size() > 64 * 1024)
        {
            return false;
        }
    }
}

} // namespace

KokoroSynthesizer::Config KokoroSynthesizer::DefaultConfig()
{
    // The in-tree tts/ directory; KLINA_TTS_PYTHON / KLINA_TTS_SCRIPT still
    // override it for installed or out-of-tree layouts.
#ifdef KLINA_TTS_DIR
    const std::string defaultRoot = KLINA_TTS_DIR;
#else
    const std::string defaultRoot = "tts";
#endif
    return {
        EnvOr("KLINA_TTS_PYTHON", defaultRoot + "/.venv/bin/python"),
        EnvOr("KLINA_TTS_SCRIPT", defaultRoot + "/say.py"),
        EnvOr("KLINA_TTS_VOICE", "zf_001"),
    };
}

KokoroSynthesizer::KokoroSynthesizer(Config config)
    : m_Config(std::move(config))
{
}

KokoroSynthesizer::~KokoroSynthesizer()
{
    StopServer();
}

bool KokoroSynthesizer::Synthesize(const std::string& text,
                                   const std::string& wavPath)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (EnsureServer() && SynthesizeOnServer(text, wavPath))
    {
        return true;
    }
    // The worker is optional: a fresh say.py process still produces the file.
    StopServer();
    return SynthesizeOneShot(text, wavPath);
}

void KokoroSynthesizer::WarmUp()
{
    // Spawning the worker is cheap even though the child then loads torch and
    // the Kokoro pipeline. Holding the synthesis mutex here only serialises
    // against a reply already in flight, which would have started it anyway.
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!EnsureServer())
    {
        LOG_WARN("Kokoro: warm-up could not start the synthesis worker");
    }
}

void KokoroSynthesizer::SetVoice(const std::string& voice)
{
    if (voice.empty())
    {
        return;
    }
    std::lock_guard<std::mutex> lock(m_VoiceMutex);
    if (voice == m_Config.voiceId)
    {
        return;
    }
    m_Config.voiceId = voice;
    LOG_INFO("Kokoro: voice set to " << voice);
}

std::string KokoroSynthesizer::CurrentVoice()
{
    std::lock_guard<std::mutex> lock(m_VoiceMutex);
    return m_Config.voiceId;
}

bool KokoroSynthesizer::EnsureServer()
{
    if (m_ServerPid > 0 && m_ServerIn >= 0 && m_ServerOut >= 0)
    {
        return true;
    }
    StopServer();

    const std::string server =
        EnvOr("KLINA_TTS_SERVER", DirectoryOf(m_Config.scriptPath)
                                      + "/server.py");
    if (::access(server.c_str(), R_OK) != 0)
    {
        LOG_WARN("Kokoro: worker script is missing at " << server);
        return false;
    }

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0)
    {
        LOG_ERROR("Kokoro: cannot create worker pipes");
        if (in_pipe[0] >= 0) { ::close(in_pipe[0]); ::close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
        return false;
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in_pipe[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, out_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, in_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, in_pipe[1]);
    posix_spawn_file_actions_addclose(&actions, out_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, out_pipe[1]);

    std::vector<std::string> args = {
        m_Config.pythonPath, server, CurrentVoice()};
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (std::string& arg : args)
    {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    pid_t pid = 0;
    const int spawn_result = posix_spawn(
        &pid, m_Config.pythonPath.c_str(), &actions, nullptr, argv.data(),
        environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    if (spawn_result != 0)
    {
        LOG_WARN("Kokoro: cannot start the synthesis worker ("
                 << spawn_result << ")");
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        return false;
    }

    m_ServerPid = pid;
    m_ServerIn = in_pipe[1];
    m_ServerOut = out_pipe[0];
    LOG_INFO("Kokoro: synthesis worker started (pid " << pid << ")");
    return true;
}

void KokoroSynthesizer::StopServer()
{
    if (m_ServerIn >= 0)
    {
        ::close(m_ServerIn);
        m_ServerIn = -1;
    }
    if (m_ServerOut >= 0)
    {
        ::close(m_ServerOut);
        m_ServerOut = -1;
    }
    if (m_ServerPid > 0)
    {
        ::kill(m_ServerPid, SIGTERM);
        int status = 0;
        while (::waitpid(m_ServerPid, &status, 0) < 0 && errno == EINTR)
        {
        }
        m_ServerPid = -1;
    }
}

bool KokoroSynthesizer::SynthesizeOnServer(const std::string& text,
                                           const std::string& wavPath)
{
    const std::string request =
        "{\"text\":" + JsonString(text) + ",\"wav\":" + JsonString(wavPath)
        + ",\"voice\":" + JsonString(CurrentVoice()) + "}\n";
    if (!WriteAll(m_ServerIn, request))
    {
        LOG_WARN("Kokoro: worker stopped accepting requests");
        return false;
    }
    std::string reply;
    if (!ReadLine(m_ServerOut, reply))
    {
        LOG_WARN("Kokoro: worker did not answer");
        return false;
    }
    if (reply.find("\"ok\": true") == std::string::npos)
    {
        LOG_WARN("Kokoro: worker reported an error: " << reply);
        return false;
    }
    return true;
}

bool KokoroSynthesizer::SynthesizeOneShot(const std::string& text,
                                          const std::string& wavPath)
{
    std::vector<std::string> args = {
        m_Config.pythonPath,
        m_Config.scriptPath,
        text,
        wavPath,
        CurrentVoice(),
    };

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (std::string& arg : args)
    {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    pid_t pid = 0;
    const int spawnResult = posix_spawn(&pid, m_Config.pythonPath.c_str(),
                                        nullptr, nullptr, argv.data(), environ);
    if (spawnResult != 0)
    {
        LOG_ERROR("Kokoro: posix_spawn failed (" << spawnResult << ")");
        return false;
    }

    int status = 0;
    if (waitpid(pid, &status, 0) != pid)
    {
        LOG_ERROR("Kokoro: waitpid failed");
        return false;
    }
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (!ok)
    {
        LOG_ERROR("Kokoro: synthesis failed, exit status " << status);
    }
    return ok;
}

} // namespace klina::voice
