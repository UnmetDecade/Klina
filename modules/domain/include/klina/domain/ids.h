#pragma once

#include <cstdint>
#include <string>

#include "klina/common/StrongId.h"
#include "klina/common/Uuid.h"

namespace klina::domain
{
namespace tags
{
struct SessionTag;
struct TaskTag;
struct TurnTag;
struct EventTag;
struct ToolCallTag;
struct SubmissionTag;
struct IdempotencyKeyTag;
struct CommandRecordTag;
struct AttemptTag;
struct RetryRequestTag;
struct CorrelationTag;
struct PrincipalTag;
struct AuditTag;
struct DispatchPermitTag;
struct DeviceTag;
struct MessageTag;
struct MemoryTag;
} // namespace tags

// Semantic IDs live here and nowhere else. klina_common only owns the generic
// StrongId template, so a competing definition of these names is a boundary
// violation.
using SessionId = common::StrongId<tags::SessionTag, common::Uuid>;
using TaskId = common::StrongId<tags::TaskTag, common::Uuid>;
using TurnId = common::StrongId<tags::TurnTag, common::Uuid>;
using EventId = common::StrongId<tags::EventTag, common::Uuid>;
using ToolCallId = common::StrongId<tags::ToolCallTag, common::Uuid>;
using SubmissionId = common::StrongId<tags::SubmissionTag, common::Uuid>;
using IdempotencyKey = common::StrongId<tags::IdempotencyKeyTag, common::Uuid>;
using CommandRecordId = common::StrongId<tags::CommandRecordTag, common::Uuid>;
using AttemptId = common::StrongId<tags::AttemptTag, common::Uuid>;
using RetryRequestId = common::StrongId<tags::RetryRequestTag, common::Uuid>;
using CorrelationId = common::StrongId<tags::CorrelationTag, common::Uuid>;
using PrincipalId = common::StrongId<tags::PrincipalTag, common::Uuid>;
using AuditId = common::StrongId<tags::AuditTag, common::Uuid>;
using DispatchPermitId =
    common::StrongId<tags::DispatchPermitTag, common::Uuid>;
// Home devices are identified by the gateway's stable string id (for example
// a Home Assistant entity_id), not by a local UUID.
using DeviceId = common::StrongId<tags::DeviceTag, std::string>;
using MessageId = common::StrongId<tags::MessageTag, common::Uuid>;
using MemoryId = common::StrongId<tags::MemoryTag, common::Uuid>;

using AttemptNo = std::uint32_t;
using DispatchGeneration = std::uint64_t;
using RetryPolicyVersion = std::uint64_t;

} // namespace klina::domain
