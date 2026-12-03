#pragma once

// Free-fly camera for post-answer exploration.
//
// Deliberately GL-free: the class is pure geometry so the state machine,
// input mapping, damping, collision and bounds can be tested headlessly with a
// virtual clock. The desktop feeds it pointer/keyboard deltas and hands the
// resulting khse::CameraState to SubmitKhseScene, which skips the director
// camera in exploration mode.

#include <vector>

#include "frontend/khse/KhseMath.h"
#include "frontend/khse/KhseRuntime.h"

namespace klina::app
{

struct ExplorationCameraSettings
{
    // Degrees of rotation per pixel of pointer travel.
    float mouseSensitivity = 0.12f;
    // Base movement, scene units per second.
    float moveSpeed = 3.0f;
    float sprintMultiplier = 2.5f;
    bool invertY = false;
    bool collisionEnabled = true;
    // Wheel steps scale the base speed by 1.12^step, clamped to the scene's
    // useful range. Scroll-to-speed is the one wheel behaviour; it never
    // zooms the camera, so the setting is predictable.
    float minSpeed = 0.4f;
    float maxSpeed = 18.0f;
};

// Axis-aligned obstacle in world space. Procedural parts supply one per
// visible body; the camera is a sphere of `safeRadius` against them. This is
// the documented simplified collision: no per-triangle intersection.
struct ExplorationCollider
{
    khse::Vec3 center;
    khse::Vec3 halfExtents;
};

struct ExplorationWorld
{
    khse::Vec3 boundsMin{-10.0f, -10.0f, -10.0f};
    khse::Vec3 boundsMax{10.0f, 10.0f, 10.0f};
    std::vector<ExplorationCollider> colliders;
    // Camera sphere radius. Callers scale it with the subject so a 20 m
    // aircraft and a 1 m engine both keep a sensible clearance.
    float safeRadius = 0.25f;
    float nearPlane = 0.05f;
    float farPlane = 500.0f;
    float fovDegrees = 45.0f;
};

class ExplorationCamera
{
public:
    // Starts at the director camera's current pose, so the handoff has no
    // jump to an origin or a fixed "player" position.
    bool Begin(const khse::CameraState& from, const ExplorationWorld& world,
               const ExplorationCameraSettings& settings);
    void End();
    bool Active() const { return m_Active; }

    // Pointer travel in pixels. Signs are physical: right/up rotate right/up
    // unless invert_y is set. Applies the pitch clamp and returns true when
    // the look was applied.
    bool Look(float dxPixels, float dyPixels);

    // Movement axes in [-1, 1]. Physical key semantics (W = forward along the
    // current view, not world -Z).
    void SetMove(float forward, float right, float up);
    void SetSprint(bool sprint);
    // Wheel steps; positive zooms the movement speed in.
    void AdjustSpeed(float steps);
    float Speed() const { return m_BaseSpeed; }

    // Advances acceleration, damping, collision and bounds. dt is clamped to
    // 50 ms so a stalled frame cannot teleport the camera through a wall.
    void Update(float dt);

    khse::CameraState CameraState(float aspect) const;
    khse::Vec3 Position() const;
    khse::Vec3 Forward() const;
    float YawDegrees() const;
    float PitchDegrees() const;
    // True when the last Update hit a bound or an obstacle. Diagnostics use
    // it; rendering ignores it.
    bool Blocked() const { return m_Blocked; }

private:
    khse::Vec3 ApplyCollision(const khse::Vec3& candidate) const;

    bool m_Active = false;
    ExplorationWorld m_World;
    ExplorationCameraSettings m_Settings;
    khse::Vec3 m_Position{};
    khse::Vec3 m_Velocity{};
    float m_Yaw = 0.0f;   // radians
    float m_Pitch = 0.0f; // radians
    float m_ForwardInput = 0.0f;
    float m_RightInput = 0.0f;
    float m_UpInput = 0.0f;
    bool m_Sprint = false;
    float m_BaseSpeed = 3.0f;
    bool m_Blocked = false;
};

} // namespace klina::app
