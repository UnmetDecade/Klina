#include "apps/assistant/voice/AudioPlayer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "klina/common/Log.h"

#if defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#include <chrono>
#include <atomic>
#endif

namespace klina::voice
{

namespace
{

struct WavClip
{
    std::vector<std::int16_t> samples;
    std::uint32_t sampleRate = 0;
    std::uint16_t channels = 1;
    std::vector<float> envelope;
    double duration = 0.0;
};

std::uint16_t ReadU16(const std::vector<unsigned char>& bytes, std::size_t offset)
{
    return static_cast<std::uint16_t>(bytes[offset]
        | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8));
}

std::uint32_t ReadU32(const std::vector<unsigned char>& bytes, std::size_t offset)
{
    return static_cast<std::uint32_t>(bytes[offset])
        | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8)
        | (static_cast<std::uint32_t>(bytes[offset + 2]) << 16)
        | (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

// Minimal RIFF/WAVE reader for the 16-bit PCM files Kokoro writes. The data
// never leaves this process, so the parser only has to be strict, not fast.
bool LoadWav(const std::string& path, WavClip& clip)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        LOG_ERROR("Audio: cannot open " << path);
        return false;
    }
    std::vector<unsigned char> bytes(
        (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    if (bytes.size() < 44
        || std::memcmp(bytes.data(), "RIFF", 4) != 0
        || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
    {
        LOG_ERROR("Audio: not a WAV file: " << path);
        return false;
    }

    std::uint16_t formatTag = 0;
    std::uint16_t channels = 0;
    std::uint16_t bitsPerSample = 0;
    std::uint32_t sampleRate = 0;
    std::size_t dataOffset = 0;
    std::size_t dataSize = 0;

    std::size_t offset = 12;
    while (offset + 8 <= bytes.size())
    {
        const unsigned char* id = bytes.data() + offset;
        const std::uint32_t size = ReadU32(bytes, offset + 4);
        const std::size_t body = offset + 8;
        if (body > bytes.size())
        {
            break;
        }

        if (std::memcmp(id, "fmt ", 4) == 0 && size >= 16
            && body + 16 <= bytes.size())
        {
            formatTag = ReadU16(bytes, body);
            channels = ReadU16(bytes, body + 2);
            sampleRate = ReadU32(bytes, body + 4);
            bitsPerSample = ReadU16(bytes, body + 14);
        }
        else if (std::memcmp(id, "data", 4) == 0)
        {
            dataOffset = body;
            dataSize = std::min<std::size_t>(size, bytes.size() - body);
        }

        offset = body + size + (size & 1u);
    }

    // 0xFFFE is WAVE_FORMAT_EXTENSIBLE; its sub-format is PCM for our files.
    if ((formatTag != 1 && formatTag != 0xFFFE) || bitsPerSample != 16
        || channels == 0 || channels > 8 || sampleRate == 0
        || dataOffset == 0 || dataSize == 0)
    {
        LOG_ERROR("Audio: unsupported WAV format in " << path);
        return false;
    }

    const std::size_t frameCount = dataSize / (2u * channels);
    if (frameCount == 0)
    {
        LOG_ERROR("Audio: empty WAV " << path);
        return false;
    }

    clip.sampleRate = sampleRate;
    clip.channels = channels;
    clip.duration = static_cast<double>(frameCount) / sampleRate;
    clip.samples.resize(frameCount * channels);
    std::memcpy(clip.samples.data(), bytes.data() + dataOffset,
                frameCount * channels * sizeof(std::int16_t));

    // One RMS value per ~30 ms, normalised and smoothed, for the HUD.
    const std::size_t window =
        std::max<std::size_t>(1, sampleRate / 30u);
    const std::size_t buckets = (frameCount + window - 1) / window;
    clip.envelope.assign(buckets, 0.0f);

    float peak = 0.0f;
    for (std::size_t b = 0; b < buckets; ++b)
    {
        const std::size_t begin = b * window;
        const std::size_t end = std::min(frameCount, begin + window);
        double sum = 0.0;
        for (std::size_t f = begin; f < end; ++f)
        {
            double mono = 0.0;
            for (std::size_t c = 0; c < channels; ++c)
            {
                mono += static_cast<double>(
                    clip.samples[f * channels + c]) / 32768.0;
            }
            mono /= static_cast<double>(channels);
            sum += mono * mono;
        }
        const float rms = static_cast<float>(
            std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1,
                                                                     end - begin))));
        clip.envelope[b] = rms;
        peak = std::max(peak, rms);
    }

    if (peak > 0.0f)
    {
        float previous = 0.0f;
        for (float& value : clip.envelope)
        {
            value = std::pow(std::min(1.0f, value / peak), 0.65f);
            // Fast attack, slow release so the ring does not strobe.
            previous = std::max(value, previous * 0.80f);
            value = previous;
        }
    }
    return true;
}

} // namespace

bool LoadAudioEnvelope(const std::string& wavPath, AudioEnvelope& envelope)
{
    WavClip clip;
    if (!LoadWav(wavPath, clip))
    {
        return false;
    }
    envelope.duration = static_cast<float>(clip.duration);
    envelope.levels = std::move(clip.envelope);
    return true;
}

namespace
{

#if defined(__APPLE__)

class MacAudioPlayer final : public IAudioPlayer
{
public:
    ~MacAudioPlayer() override { Stop(); }

    bool Play(const std::string& wavPath) override;
    void Stop() override;
    bool IsPlaying() const override { return m_Playing.load(); }
    float Level() const override;
    float Progress() const override;
    float Duration() const override
    {
        return static_cast<float>(m_Clip.duration);
    }

private:
    static void OnBufferDone(void* userData, AudioQueueRef queue,
                             AudioQueueBufferRef buffer);
    void Teardown();

    WavClip m_Clip;
    AudioQueueRef m_Queue = nullptr;
    AudioQueueBufferRef m_Buffer = nullptr;
    std::atomic<bool> m_Playing{false};
    std::chrono::steady_clock::time_point m_Start{};
};

void MacAudioPlayer::OnBufferDone(void* userData, AudioQueueRef,
                                  AudioQueueBufferRef)
{
    static_cast<MacAudioPlayer*>(userData)->m_Playing.store(false);
}

void MacAudioPlayer::Teardown()
{
    if (m_Queue != nullptr)
    {
        AudioQueueStop(m_Queue, true);
        AudioQueueDispose(m_Queue, true);
        m_Queue = nullptr;
        m_Buffer = nullptr;
    }
    m_Playing.store(false);
}

void MacAudioPlayer::Stop()
{
    Teardown();
}

bool MacAudioPlayer::Play(const std::string& wavPath)
{
    Stop();

    if (!LoadWav(wavPath, m_Clip))
    {
        return false;
    }

    AudioStreamBasicDescription format = {};
    format.mSampleRate = m_Clip.sampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger
                        | kLinearPCMFormatFlagIsPacked;
    format.mBitsPerChannel = 16;
    format.mChannelsPerFrame = m_Clip.channels;
    format.mFramesPerPacket = 1;
    format.mBytesPerFrame = 2 * m_Clip.channels;
    format.mBytesPerPacket = format.mBytesPerFrame;

    OSStatus status = AudioQueueNewOutput(
        &format, &MacAudioPlayer::OnBufferDone, this, nullptr, nullptr, 0,
        &m_Queue);
    if (status != noErr || m_Queue == nullptr)
    {
        LOG_ERROR("Audio: AudioQueueNewOutput failed (" << status << ")");
        m_Queue = nullptr;
        return false;
    }

    const UInt32 byteSize =
        static_cast<UInt32>(m_Clip.samples.size() * sizeof(std::int16_t));
    status = AudioQueueAllocateBuffer(m_Queue, byteSize, &m_Buffer);
    if (status != noErr || m_Buffer == nullptr)
    {
        LOG_ERROR("Audio: AudioQueueAllocateBuffer failed (" << status << ")");
        Teardown();
        return false;
    }

    std::memcpy(m_Buffer->mAudioData, m_Clip.samples.data(), byteSize);
    m_Buffer->mAudioDataByteSize = byteSize;

    status = AudioQueueEnqueueBuffer(m_Queue, m_Buffer, 0, nullptr);
    if (status != noErr)
    {
        LOG_ERROR("Audio: AudioQueueEnqueueBuffer failed (" << status << ")");
        Teardown();
        return false;
    }

    m_Start = std::chrono::steady_clock::now();
    m_Playing.store(true);

    status = AudioQueueStart(m_Queue, nullptr);
    if (status != noErr)
    {
        LOG_ERROR("Audio: AudioQueueStart failed (" << status << ")");
        Teardown();
        return false;
    }

    LOG_INFO("Audio: playing " << wavPath << " ("
                                << m_Clip.duration << " s)");
    return true;
}

float MacAudioPlayer::Level() const
{
    if (!m_Playing.load() || m_Clip.envelope.empty())
    {
        return 0.0f;
    }
    const float progress = Progress();
    const std::size_t index = std::min(
        m_Clip.envelope.size() - 1,
        static_cast<std::size_t>(progress
            * static_cast<float>(m_Clip.envelope.size())));
    return m_Clip.envelope[index];
}

float MacAudioPlayer::Progress() const
{
    if (m_Clip.duration <= 0.0)
    {
        return 0.0f;
    }
    const double elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - m_Start).count();
    return static_cast<float>(
        std::clamp(elapsed / m_Clip.duration, 0.0, 1.0));
}

#else

class NullAudioPlayer final : public IAudioPlayer
{
public:
    bool Play(const std::string&) override { return false; }
    void Stop() override {}
    bool IsPlaying() const override { return false; }
    float Level() const override { return 0.0f; }
    float Progress() const override { return 0.0f; }
};

#endif

} // namespace

std::unique_ptr<IAudioPlayer> CreateAudioPlayer()
{
#if defined(__APPLE__)
    return std::make_unique<MacAudioPlayer>();
#else
    return std::make_unique<NullAudioPlayer>();
#endif
}

} // namespace klina::voice
