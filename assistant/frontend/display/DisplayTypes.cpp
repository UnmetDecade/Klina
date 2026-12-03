#include "frontend/display/DisplayTypes.h"

#include <sstream>

namespace klina::display
{
namespace
{

// Status strings can carry WebKit error text, which includes quotes,
// backslashes and newlines. Serializing them raw produced JSON that the host
// check and the daemon could not parse, losing exactly the error that was
// meant to be reported.
void AppendJsonString(std::ostringstream& out, const std::string& value)
{
    static constexpr char kHex[] = "0123456789abcdef";
    out << '"';
    for (const unsigned char ch : value)
    {
        switch (ch)
        {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (ch < 0x20)
                {
                    out << "\\u00" << kHex[ch >> 4] << kHex[ch & 0x0F];
                }
                else
                {
                    out << static_cast<char>(ch);
                }
        }
    }
    out << '"';
}

} // namespace

const char* DisplayStateName(DisplayState state)
{
    switch (state)
    {
    case DisplayState::Created: return "created";
    case DisplayState::Loading: return "loading";
    case DisplayState::Ready: return "ready";
    case DisplayState::Visible: return "visible";
    case DisplayState::Paused: return "paused";
    case DisplayState::Disposing: return "disposing";
    case DisplayState::Disposed: return "disposed";
    case DisplayState::Failed: return "failed";
    case DisplayState::Cancelled: return "cancelled";
    case DisplayState::Crashed: return "crashed";
    case DisplayState::ResourceLimited: return "resource_limited";
    }
    return "failed";
}

const char* DisplayInputTypeName(DisplayInputType type)
{
    switch (type)
    {
    case DisplayInputType::PointerDown: return "pointerdown";
    case DisplayInputType::PointerMove: return "pointermove";
    case DisplayInputType::PointerUp: return "pointerup";
    case DisplayInputType::Wheel: return "wheel";
    case DisplayInputType::KeyDown: return "keydown";
    case DisplayInputType::KeyUp: return "keyup";
    }
    return "pointermove";
}

std::string DisplayStatus::ToJson() const
{
    std::ostringstream out;
    out.setf(std::ios::fixed);
    out.precision(2);
    out << "{\"instance_id\":";
    AppendJsonString(out, instance_id);
    out << ",\"task_id\":";
    AppendJsonString(out, task_id);
    out << ",\"backend\":";
    AppendJsonString(out, backend);
    out << ",\"requested_backend\":";
    AppendJsonString(out, requested_backend);
    out << ",\"fallback\":" << (fallback ? "true" : "false")
        << ",\"state\":";
    AppendJsonString(out, state);
    out << ",\"artifact_id\":";
    AppendJsonString(out, artifact_id);
    out << ",\"artifact_version\":";
    AppendJsonString(out, artifact_version);
    out << ",\"instance_role\":";
    AppendJsonString(out, instance_role);
    out << ",\"switch_basis\":";
    AppendJsonString(out, switch_basis);
    out << ",\"real_first_frame\":"
        << (real_first_frame ? "true" : "false");
    out << ",\"first_frame_evidence\":";
    AppendJsonString(out, first_frame_evidence);
    out << ",\"content_verified\":"
        << (content_verified ? "true" : "false");
    out << ",\"evidence_epoch\":" << evidence_epoch;
    out << ",\"user_input_events\":" << user_input_events
        << ",\"last_user_input\":";
    AppendJsonString(out, last_user_input);
    out << ",\"visible\":" << (visible ? "true" : "false")
        << ",\"dismissed\":" << (dismissed ? "true" : "false")
        << ",\"frames\":" << frames << ",\"load_ms\":" << load_ms
        << ",\"render_telemetry_available\":"
        << (render_telemetry_available ? "true" : "false")
        << ",\"first_frame_source\":";
    AppendJsonString(out, first_frame_source);
    out << ",\"first_frame_ms\":";
    if (first_frame_source.empty())
    {
        out << "null";
    }
    else
    {
        out << first_frame_ms;
    }
    out << ",\"fps\":";
    if (render_telemetry_available)
    {
        out << fps;
    }
    else
    {
        out << "null";
    }
    out << ",\"frame_p50_ms\":";
    if (render_telemetry_available)
    {
        out << frame_p50_ms;
    }
    else
    {
        out << "null";
    }
    out << ",\"frame_p95_ms\":";
    if (render_telemetry_available)
    {
        out << frame_p95_ms;
    }
    else
    {
        out << "null";
    }
    out << ",\"dropped_frames\":" << dropped_frames
        << ",\"context_losses\":" << context_losses
        << ",\"gpu_context\":";
    if (gpu_context.empty())
    {
        out << "null";
    }
    else
    {
        AppendJsonString(out, gpu_context);
    }
    out << ",\"viewport_css\":";
    if (viewport_width > 0 && viewport_height > 0)
    {
        out << "{\"width\":" << viewport_width
            << ",\"height\":" << viewport_height << "}";
    }
    else
    {
        out << "null";
    }
    out << ",\"viewport_dpr\":";
    if (viewport_dpr > 0.0)
    {
        out << viewport_dpr;
    }
    else
    {
        out << "null";
    }
    out << ",\"viewport_measured_at\":";
    if (viewport_measured_at > 0.0)
    {
        out << viewport_measured_at;
    }
    else
    {
        out << "null";
    }
    out << ",\"viewport_source\":";
    if (viewport_source.empty())
    {
        out << "null";
    }
    else
    {
        AppendJsonString(out, viewport_source);
    }
    out << ",\"error_count\":" << error_count << ",\"last_error\":";
    if (last_error.empty())
    {
        out << "null";
    }
    else
    {
        AppendJsonString(out, last_error);
    }
    if (!fallback_reason.empty())
    {
        out << ",\"fallback_reason\":";
        AppendJsonString(out, fallback_reason);
    }
    if (!error.empty())
    {
        out << ",\"error\":";
        AppendJsonString(out, error);
    }
    if (!details_json.empty())
    {
        out << ",\"details\":" << details_json;
    }
    out << '}';
    return out.str();
}

} // namespace klina::display
