#include "frontend/scene/CourtesyGate.h"

namespace klina::scene
{

std::size_t Utf8Length(const std::string& text)
{
    std::size_t count = 0;
    for (const unsigned char byte : text)
    {
        if ((byte & 0xC0U) != 0x80U)
        {
            ++count;
        }
    }
    return count;
}

bool IsCourtesyExchange(const std::string& command, const std::string& reply)
{
    (void)command;
    // Courtesy answers are short and formulaic. Match the formula, not the
    // command: a real request can also open with "在吗", and only a reply that
    // offers help without content is a greeting.
    const std::size_t length = Utf8Length(reply);
    if (length == 0 || length > 40)
    {
        return false;
    }
    // The help-offer phrases only appear in courtesy answers.
    static const char* const kOffers[] = {
        "有什么我可以帮忙", "有什么可以帮", "随时吩咐", "听候吩咐",
        "很高兴为您服务",
    };
    for (const char* phrase : kOffers)
    {
        if (reply.find(phrase) != std::string::npos)
        {
            return true;
        }
    }
    // "在的"/"我在" also open substantive answers, so they only count when
    // the whole reply is a short acknowledgement.
    if (length > 24)
    {
        return false;
    }
    static const char* const kAcknowledgements[] = {"在的", "我在"};
    for (const char* phrase : kAcknowledgements)
    {
        if (reply.find(phrase) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

} // namespace klina::scene
