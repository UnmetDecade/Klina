#include "apps/assistant/ExplorationCamera.h"

#include <algorithm>
#include <cmath>

namespace klina::app
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;
// Pitch never reaches the pole: at exactly 90 degrees the up vector and the
// view direction are parallel and LookAt degenerates.
constexpr float kMaxPitch = 85.0f * kDegToRad;
constexpr float kMaxFrameDt = 0.05f;
// Velocity reaches ~63% of its target in 1/9 s (~111 ms) and, on release,
// decays to under 5% in ~250 ms: inside the 150-300 ms stop band the spec
// pins, quick enough that the camera does not glide like it is on ice.
constexpr float kAccelRate = 9.0f;
constexpr float kDampRate = 12.0f;
constexpr float kWheelStep = 1.12f;

float Clamp(float value, float low, float high)
{
    return std::max(low, std::min(high, value));
}

khse::Vec3 HorizontalRight(float yaw)
{
    // cross(forward, worldUp) with forward = (sin(yaw), 0, -cos(yaw)).
    return khse::Vec3{std::cos(yaw), 0.0f, std::sin(yaw)};
}

} // namespace

bool ExplorationCamera::Begin(const khse::CameraState& from,
                              const ExplorationWorld& world,
                              const ExplorationCameraSettings& settings)
{
    khse::Vec3 forward = khse::Normalize(khse::Sub(from.target, from.position));
    if (khse::Length(forward) <= 1.0e-6f)
    {
        forward = khse::Vec3{0.0f, 0.0f, -1.0f};
    }
    m_Yaw = std::atan2(forward.x, -forward.z);
    m_Pitch = std::asin(Clamp(forward.y, -1.0f, 1.0f));
    m_Position = from.position;
    m_Velocity = khse::Vec3{0.0f, 0.0f, 0.0f};
    m_World = world;
    m_Settings = settings;
    m_BaseSpeed = Clamp(settings.moveSpeed, settings.minSpeed,
                        settings.maxSpeed);
    m_ForwardInput = 0.0f;
    m_RightInput = 0.0f;
    m_UpInput = 0.0f;
    m_Sprint = false;
    m_Blocked = false;
    if (m_World.farPlane <= m_World.nearPlane)
    {
        m_World.farPlane = m_World.nearPlane + 1.0f;
    }
    if (m_World.safeRadius <= 0.0f)
    {
        m_World.safeRadius = 0.05f;
    }
    // The director shot is already inside the scene bounds; clamping here
    // keeps a handoff from a deliberately wide establishing shot legal.
    m_Position = ApplyCollision(m_Position);
    m_Active = true;
    return true;
}

void ExplorationCamera::End()
{
    m_Active = false;
    m_Velocity = khse::Vec3{0.0f, 0.0f, 0.0f};
    m_ForwardInput = 0.0f;
    m_RightInput = 0.0f;
    m_UpInput = 0.0f;
    m_Sprint = false;
}

bool ExplorationCamera::Look(float dxPixels, float dyPixels)
{
    if (!m_Active)
    {
        return false;
    }
    const float scale = m_Settings.mouseSensitivity * kDegToRad;
    m_Yaw += dxPixels * scale;
    // Screen y grows downward, so a physical mouse-up delta is negative; the
    // un-inverted camera must pitch up for it.
    m_Pitch += (m_Settings.invertY ? dyPixels : -dyPixels) * scale;
    m_Pitch = Clamp(m_Pitch, -kMaxPitch, kMaxPitch);
    // Keep yaw bounded so a long session cannot lose float precision.
    if (m_Yaw > kPi)
    {
        m_Yaw -= 2.0f * kPi;
    }
    else if (m_Yaw < -kPi)
    {
        m_Yaw += 2.0f * kPi;
    }
    return true;
}

void ExplorationCamera::SetMove(float forward, float right, float up)
{
    m_ForwardInput = Clamp(forward, -1.0f, 1.0f);
    m_RightInput = Clamp(right, -1.0f, 1.0f);
    m_UpInput = Clamp(up, -1.0f, 1.0f);
}

void ExplorationCamera::SetSprint(bool sprint)
{
    m_Sprint = sprint;
}

void ExplorationCamera::AdjustSpeed(float steps)
{
    if (!m_Active || std::abs(steps) < 1.0e-4f)
    {
        return;
    }
    m_BaseSpeed = Clamp(m_BaseSpeed * std::pow(kWheelStep, steps),
                        m_Settings.minSpeed, m_Settings.maxSpeed);
}

khse::Vec3 ExplorationCamera::Forward() const
{
    const float cosPitch = std::cos(m_Pitch);
    return khse::Normalize(khse::Vec3{cosPitch * std::sin(m_Yaw),
                                      std::sin(m_Pitch),
                                      -cosPitch * std::cos(m_Yaw)});
}

khse::Vec3 ExplorationCamera::Position() const
{
    return m_Position;
}

float ExplorationCamera::YawDegrees() const
{
    return m_Yaw * kRadToDeg;
}

float ExplorationCamera::PitchDegrees() const
{
    return m_Pitch * kRadToDeg;
}

void ExplorationCamera::Update(float dt)
{
    if (!m_Active)
    {
        return;
    }
    dt = Clamp(dt, 0.0f, kMaxFrameDt);
    if (dt <= 0.0f)
    {
        return;
    }

    const khse::Vec3 forward = Forward();
    const khse::Vec3 right = HorizontalRight(m_Yaw);
    const khse::Vec3 worldUp{0.0f, 1.0f, 0.0f};
    khse::Vec3 direction = khse::Add(
        khse::Add(khse::Scale(forward, m_ForwardInput),
                  khse::Scale(right, m_RightInput)),
        khse::Scale(worldUp, m_UpInput));
    const float length = khse::Length(direction);
    if (length > 1.0f)
    {
        direction = khse::Scale(direction, 1.0f / length);
    }

    const float sprint = m_Sprint ? m_Settings.sprintMultiplier : 1.0f;
    const float speed = m_BaseSpeed * sprint;
    const khse::Vec3 target = khse::Scale(direction, speed);
    const float rate = length > 1.0e-5f ? kAccelRate : kDampRate;
    const float blend = 1.0f - std::exp(-rate * dt);
    m_Velocity = khse::Lerp(m_Velocity, target, blend);

    // A sprint tier raises the allowed speed, but the wheel cap still wins so
    // a user cannot chain scroll and sprint into an unusable fly-through.
    const float velocityLength = khse::Length(m_Velocity);
    const float maxVelocity = m_Settings.maxSpeed * sprint;
    if (velocityLength > maxVelocity)
    {
        m_Velocity = khse::Scale(m_Velocity, maxVelocity / velocityLength);
    }

    const khse::Vec3 candidate =
        khse::Add(m_Position, khse::Scale(m_Velocity, dt));
    const khse::Vec3 resolved = ApplyCollision(candidate);
    m_Blocked = khse::Length(khse::Sub(resolved, candidate)) > 1.0e-6f;
    // Follow the resolved slide instead of keeping an outward velocity that
    // would pin the camera to the wall for the rest of the session.
    m_Position = resolved;
    if (m_Blocked)
    {
        m_Velocity = khse::Vec3{0.0f, 0.0f, 0.0f};
    }
}

khse::Vec3 ExplorationCamera::ApplyCollision(const khse::Vec3& candidate) const
{
    khse::Vec3 position = candidate;
    const float radius = m_World.safeRadius;

    // Bounds are authored per scene and already padded away from the subject.
    // Clamping inside by the camera radius keeps the near plane out of the
    // wall.
    position.x = Clamp(position.x, m_World.boundsMin.x + radius,
                       m_World.boundsMax.x - radius);
    position.y = Clamp(position.y, m_World.boundsMin.y + radius,
                       m_World.boundsMax.y - radius);
    position.z = Clamp(position.z, m_World.boundsMin.z + radius,
                       m_World.boundsMax.z - radius);

    if (!m_Settings.collisionEnabled)
    {
        return position;
    }

    // Two passes resolve a corner where pushing out of one box enters another.
    for (int pass = 0; pass < 2; ++pass)
    {
        bool moved = false;
        for (const ExplorationCollider& collider : m_World.colliders)
        {
            const khse::Vec3 low =
                khse::Sub(collider.center, collider.halfExtents);
            const khse::Vec3 high =
                khse::Add(collider.center, collider.halfExtents);
            const float minX = low.x - radius;
            const float maxX = high.x + radius;
            const float minY = low.y - radius;
            const float maxY = high.y + radius;
            const float minZ = low.z - radius;
            const float maxZ = high.z + radius;
            if (position.x <= minX || position.x >= maxX
                || position.y <= minY || position.y >= maxY
                || position.z <= minZ || position.z >= maxZ)
            {
                continue;
            }
            // Inside the expanded box: leave through the nearest face.
            const float dxLow = position.x - minX;
            const float dxHigh = maxX - position.x;
            const float dyLow = position.y - minY;
            const float dyHigh = maxY - position.y;
            const float dzLow = position.z - minZ;
            const float dzHigh = maxZ - position.z;
            float best = dxLow;
            int axis = 0;
            bool positive = false;
            if (dxHigh < best)
            {
                best = dxHigh;
                positive = true;
            }
            if (dyLow < best)
            {
                best = dyLow;
                axis = 1;
                positive = false;
            }
            if (dyHigh < best)
            {
                best = dyHigh;
                axis = 1;
                positive = true;
            }
            if (dzLow < best)
            {
                best = dzLow;
                axis = 2;
                positive = false;
            }
            if (dzHigh < best)
            {
                best = dzHigh;
                axis = 2;
                positive = true;
            }
            const float amount = best + 1.0e-4f;
            if (axis == 0)
            {
                position.x += positive ? amount : -amount;
            }
            else if (axis == 1)
            {
                position.y += positive ? amount : -amount;
            }
            else
            {
                position.z += positive ? amount : -amount;
            }
            moved = true;
        }
        if (!moved)
        {
            break;
        }
    }
    // A push-out may have left the world; the bounds are the final authority.
    position.x = Clamp(position.x, m_World.boundsMin.x + radius,
                       m_World.boundsMax.x - radius);
    position.y = Clamp(position.y, m_World.boundsMin.y + radius,
                       m_World.boundsMax.y - radius);
    position.z = Clamp(position.z, m_World.boundsMin.z + radius,
                       m_World.boundsMax.z - radius);
    return position;
}

khse::CameraState ExplorationCamera::CameraState(float aspect) const
{
    khse::CameraState state;
    state.position = m_Position;
    state.target = khse::Add(m_Position, Forward());
    state.up = khse::Vec3{0.0f, 1.0f, 0.0f};
    state.nearPlane = m_World.nearPlane;
    state.farPlane = m_World.farPlane;
    state.shotPreset = khse::ShotPreset::Custom;
    state.autoFrameWeight = 0.0f;
    state.view = khse::LookAt(state.position, state.target, state.up);
    state.projection = khse::Perspective(
        m_World.fovDegrees, std::max(aspect, 0.01f), state.nearPlane,
        state.farPlane);
    return state;
}

} // namespace klina::app
