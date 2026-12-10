#pragma once

#include <cstddef>
#include <string>

namespace klina::domain
{

// Where a usage number came from. Unknown is deliberately distinct from 0:
// a provider that returns no usage block did not spend zero tokens.
enum class UsageSource
{
    Unknown = 0,
    Provider,
    Estimated,
};

inline const char* UsageSourceName(UsageSource source)
{
    switch (source)
    {
    case UsageSource::Unknown:
        return "unknown";
    case UsageSource::Provider:
        return "provider";
    case UsageSource::Estimated:
        return "estimated";
    }
    return "unknown";
}

// Token accounting for one model call. Field-level known flags are required
// because providers differ: Anthropic reports input/output (and optional
// cache counters), some OpenAI-compatible servers report only total.
struct TokenUsage
{
    UsageSource source = UsageSource::Unknown;
    bool input_known = false;
    std::size_t input_tokens = 0;
    bool output_known = false;
    std::size_t output_tokens = 0;
    bool total_known = false;
    std::size_t total_tokens = 0;
    bool cache_read_known = false;
    std::size_t cache_read_tokens = 0;
    bool cache_write_known = false;
    std::size_t cache_write_tokens = 0;
    std::string model;
    std::string provider;

    bool Known() const { return source != UsageSource::Unknown; }

    // Input + output when either is known, else the provider's total.
    std::size_t KnownTotal() const
    {
        if (input_known || output_known)
        {
            return input_tokens + output_tokens;
        }
        return total_known ? total_tokens : 0;
    }

    // Sums a second call into this one. Unknown fields stay unknown unless
    // both sides know them; the source degrades to Unknown if either source
    // is Unknown, and to Estimated if either is an estimate.
    void Accumulate(const TokenUsage& other)
    {
        // A default-constructed value is the identity element, not an
        // unknown call. Skipping it keeps an empty executor usage from
        // degrading a provider-reported brain usage to Unknown.
        const auto is_identity = [](const TokenUsage& usage) {
            return usage.source == UsageSource::Unknown
                && !usage.input_known && !usage.output_known
                && !usage.total_known && !usage.cache_read_known
                && !usage.cache_write_known && usage.input_tokens == 0
                && usage.output_tokens == 0 && usage.total_tokens == 0
                && usage.cache_read_tokens == 0
                && usage.cache_write_tokens == 0;
        };
        if (is_identity(other))
        {
            return;
        }
        if (is_identity(*this))
        {
            *this = other;
            return;
        }
        input_tokens += other.input_tokens;
        input_known = input_known && other.input_known;
        output_tokens += other.output_tokens;
        output_known = output_known && other.output_known;
        total_tokens += other.total_tokens;
        total_known = total_known && other.total_known;
        cache_read_tokens += other.cache_read_tokens;
        cache_read_known = cache_read_known && other.cache_read_known;
        cache_write_tokens += other.cache_write_tokens;
        cache_write_known = cache_write_known && other.cache_write_known;
        if (other.source == UsageSource::Unknown
            || source == UsageSource::Unknown)
        {
            source = UsageSource::Unknown;
        }
        else if (other.source == UsageSource::Estimated
                 || source == UsageSource::Estimated)
        {
            source = UsageSource::Estimated;
        }
        if (model.empty())
        {
            model = other.model;
        }
        if (provider.empty())
        {
            provider = other.provider;
        }
    }
};

} // namespace klina::domain
