#pragma once

// Reference geometry and fixed scenes.
//
// The old domain templates (aircraft takeoff, four-stroke engine, solar
// system, atom, gear train, generic concept) are gone: nothing in the
// presentation path can request or rebuild a canned scene. What remains here
// is the procedural geometry registry used by the hand-written reference
// scenes and by the asset renderer, plus the one fixed scene (home devices)
// that reads only this turn's tool audit. Weather is not fixed: the brain
// authors it.

#include <string>
#include <vector>

#include "frontend/khse/KhseRuntime.h"

namespace klina::khse
{

struct TemplateResult
{
    bool ok = false;
    // Template id, e.g. "aircraft_takeoff"; empty when no template matched.
    std::string id;
    std::string json;
    std::string error;
};

// --- Fixed scenes ----------------------------------------------------------
//
// One turn always uses a fixed scene instead of a brain-authored document:
// a home-device command. The scene is still an ordinary KHSE document (same
// validator, compiler and renderer); what is fixed is the subject, not the
// protocol. Everything the scene claims about the world comes from the turn's
// tool audit, which the app parses into this input. Weather is deliberately
// absent: the brain authors its visual.

struct FixedSceneDevice
{
    std::string name;
    std::string status;
    std::string kind;
    std::string area;
    bool hasState = false; // the audit reported an explicit on/off
    bool on = false;
    bool confirmed = false; // status is a confirmed/success value
};

struct FixedSceneInput
{
    // Devices named by `presentation.audit.devices`. Empty when the turn had
    // no audit (or the audit was rejected): the scene then shows an
    // unconfirmed hub and must not invent device state.
    std::vector<FixedSceneDevice> devices;
};

struct FixedSceneResult
{
    // False when the command is not a device command; the caller then falls
    // through to the brain document / template router.
    bool matched = false;
    // Empty only when `matched` is true but the document failed to build; the
    // caller must surface that as a failure rather than drawing a 2D fallback.
    TemplateResult document;
};

// Routes the one fixed scene (id "home_devices"). Weather does not match.
FixedSceneResult ResolveFixedScene(const std::string& command,
                                   const FixedSceneInput& input);

// Procedural builders used by the hand-written reference scenes:
// `aircraft.*`, `engine.*`, `solar.*`, `atom.*`, `machine.*`, `generic.core`.
// They are geometry only - no document/template builder remains. Deterministic,
// unit/real-meter meshes with structural edges; cutaway frames, orbits and
// shells are edge-only by design.
const GeometryRegistry& DomainGeometryRegistry();

// Deterministic takeoff trajectory used only by the reference document that
// still lives in the aircraft template source: pure functions of scene time,
// nothing reads a wall clock or the delivery path.
struct AircraftMotion
{
    float distance = 0.0f;  // meters travelled along -Z
    float speed = 0.0f;     // m/s
    float altitude = 0.0f;  // meters above the runway
    float pitchDeg = 0.0f;  // nose-up rotation about X at the main gear pivot
};

AircraftMotion EvaluateAircraftMotion(float time);

inline constexpr float kAircraftTakeoffDuration = 12.0f;

} // namespace klina::khse
