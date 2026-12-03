#include "apps/assistant/TurnService.h"

#include <utility>

#include "klina/common/Error.h"
#include "klina/common/Uuid.h"

namespace klina::app
{

namespace
{

const char* ToolErrorSpeech(const common::Error& error)
{
    switch (error.code)
    {
    case common::ErrorCode::PolicyDenied:
        return "抱歉，这个操作目前不被允许。";
    case common::ErrorCode::EmergencyStop:
        return "紧急停止已生效，命令没有执行。";
    case common::ErrorCode::PermissionRevoked:
        return "权限已失效，命令没有执行。";
    case common::ErrorCode::SchemaViolation:
        return "抱歉，这个操作参数无效。";
    case common::ErrorCode::UnknownTool:
        return "抱歉，这个设备操作不可用。";
    default:
        return "抱歉，操作没有完成。";
    }
}

} // namespace

TurnService::TurnService(skills::SkillRouter router)
    : m_Router(std::move(router))
{
}

TurnService::TurnService(skills::SkillRouter router,
                         std::shared_ptr<domain::IToolInvoker> tools,
                         domain::Principal principal)
    : m_Router(std::move(router))
    , m_Tools(std::move(tools))
    , m_Principal(std::move(principal))
{
}

skills::SkillResult TurnService::RunTurn(const std::string& utterance)
{
    return m_Router.Route(utterance);
}

skills::SkillResult TurnService::RunTurn(
    const std::string& utterance, const domain::TaskContext& context)
{
    skills::SkillResult result = m_Router.Route(utterance);
    if (result.tool_calls.empty() || !m_Tools)
    {
        return result;
    }
    return ExecuteToolCalls(std::move(result), context);
}

skills::SkillResult TurnService::ExecuteToolCalls(
    skills::SkillResult result, const domain::TaskContext& context)
{
    std::string speech;
    for (const skills::ToolIntent& intent : result.tool_calls)
    {
        domain::ToolSubmitRequest request;
        request.principal = m_Principal;
        request.context = context;
        request.call.tool_id = intent.tool_id;
        request.call.arguments = intent.arguments;
        request.call.task_id = context.task_id;
        request.call.turn_id = context.turn_id;
        request.call.session_id = context.session_id;
        request.call.correlation_id = context.correlation_id;
        request.call.submission_id =
            domain::SubmissionId(common::Uuid::Generate());
        request.call.idempotency_key =
            domain::IdempotencyKey(common::Uuid::Generate());

        const common::Result<domain::ToolCallReceipt> receipt =
            m_Tools->Submit(request);
        if (!receipt.ok())
        {
            result.speech = ToolErrorSpeech(receipt.GetError());
            return result;
        }
        if (!receipt.Value().message.empty())
        {
            speech += receipt.Value().message;
        }
    }

    if (!speech.empty())
    {
        result.speech = std::move(speech);
    }
    return result;
}

} // namespace klina::app
