#pragma once

// Structural honesty gate for a completed turn's reply text.
//
// This lived inside the retired version-5 extraction contract; the turn loop
// still needs it because the model must not claim a device action or live
// weather unless the bridge's tool audit backs it. It reads only the payload's
// `audit` evidence (top-level, falling back to `presentation.audit` for older
// payloads) and never touches scene geometry.

#include <string>

#include "frontend/hologram/detail/FixedScene.h"

namespace klina::app
{

struct ReplyHonesty
{
    bool weatherTopic = false;
    bool hasLiveData = false;
    bool replyHasHedge = false;
    bool replyNamesSource = false;
    // Device turns: the reply may only claim success for actions the tool
    // audit confirmed. These fields are diagnostics for the audit log.
    bool deviceCommand = false;
    bool hasDeviceAudit = false;
    int confirmedDevices = 0;
    int rejectedDevices = 0;
    bool replyClaimsDeviceSuccess = false;
};

ReplyHonesty AssessReplyHonesty(const std::string& command,
                                const std::string& reply,
                                const std::string& payloadJson);

// Returns `reply` unchanged when it is already honest or the turn is not a
// live-data turn. Otherwise appends one short, deterministic limitation/source
// sentence. Never removes or rewrites model text.
std::string GuardReplyHonesty(const std::string& command,
                              const std::string& reply,
                              const std::string& payloadJson);

// Builds the fixed scene spec for this turn: which subject the command asks
// for, and the facts `presentation.audit` reports (devices with state and
// confirmation; weather with source, retrieval time, condition and
// temperature). This is the only world state a fixed scene is allowed to
// show; an unreadable payload yields an empty input, never guessed values.
// `kind` is None when the command is not a fixed-scene turn.
void ReadFixedSceneInput(const std::string& command,
                         const std::string& reply,
                         const std::string& payloadJson,
                         klina::hologram::detail::FixedSceneSpec& out);

} // namespace klina::app
