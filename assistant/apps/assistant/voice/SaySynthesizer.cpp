#include "apps/assistant/voice/SaySynthesizer.h"

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "klina/common/Log.h"

extern char** environ;

namespace klina::voice
{

namespace
{

std::string EnvOr(const char* name, const std::string& fallback)
{
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' ? std::string(value)
                                                : fallback;
}

bool Run(const std::string& program, const std::vector<std::string>& args)
{
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back(program);
    for (const std::string& argument : args)
    {
        storage.push_back(argument);
    }
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& argument : storage)
    {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);

    pid_t pid = 0;
    const int spawned = posix_spawn(&pid, program.c_str(), nullptr, nullptr,
                                    argv.data(), environ);
    if (spawned != 0)
    {
        LOG_ERROR("Say: cannot spawn " << program << " (" << spawned << ")");
        return false;
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid)
    {
        LOG_ERROR("Say: waitpid failed for " << program);
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        LOG_ERROR("Say: " << program << " failed, status " << status);
        return false;
    }
    return true;
}

} // namespace

SaySynthesizer::Config SaySynthesizer::DefaultConfig()
{
    return {
        EnvOr("KLINA_SAY_PATH", "/usr/bin/say"),
        EnvOr("KLINA_AFCONVERT_PATH", "/usr/bin/afconvert"),
        EnvOr("KLINA_SAY_VOICE", "Tingting"),
    };
}

SaySynthesizer::SaySynthesizer(Config config) : m_Config(std::move(config)) {}

void SaySynthesizer::SetVoice(const std::string& voice)
{
    const bool kokoro_id = voice.size() > 3
        && (voice.compare(0, 3, "zf_") == 0 || voice.compare(0, 3, "zm_") == 0);
    if (voice.empty() || kokoro_id)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Config.voice = voice;
}

bool SaySynthesizer::Synthesize(const std::string& text,
                                const std::string& wavPath)
{
    const std::string aiffPath = wavPath + ".aiff";
    std::string voice;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        voice = m_Config.voice;
    }
    const bool spoken = Run(m_Config.sayPath,
                            {"-v", voice, "-o", aiffPath, text});
    if (!spoken)
    {
        ::unlink(aiffPath.c_str());
        return false;
    }
    const bool converted = Run(
        m_Config.convertPath,
        {"-f", "WAVE", "-d", "LEI16@24000", "-c", "1", aiffPath, wavPath});
    ::unlink(aiffPath.c_str());
    return converted;
}

} // namespace klina::voice
