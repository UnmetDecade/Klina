#pragma once

#include <string>

namespace klina::daemon
{

// Reads $runtime_dir/visual-runtime-context.json and formats the bounded
// <visual_runtime> block that the Daemon appends to the assistant context.
//
// The file is written by the desktop process. This layer never invents a
// viewport: a missing, corrupt, foreign-schema or dead-process file produces
// an explicit unavailable/error status instead of a default 1280x720.
//
// The result is always a complete block, including a reason when the facts
// are unavailable, so the model can distinguish "no window" from "1280x720".
std::string BuildVisualRuntimePrompt(const std::string& runtime_dir);

} // namespace klina::daemon
