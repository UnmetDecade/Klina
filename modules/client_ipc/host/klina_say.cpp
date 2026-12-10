// klina_say: submit one text turn to the local daemon and print the event
// stream. Useful for exercising the LLM agent, tool plans and recoveries
// without the GUI or microphone.
//
//   KLINA_RUNTIME_DIR=/tmp/klina-wizard ./klina_say "打开电风扇"
//
// KLINA_SESSION_ID keeps a stable conversation across calls (default: a fixed
// local session so follow-up questions have context).

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "klina/client/ClientEvents.h"
#include "klina/common/Uuid.h"
#include "klina/ipc/IpcClient.h"
#include "klina/ipc/RuntimePaths.h"
#include "klina/protocol/IpcProtocol.h"

namespace client = klina::client;
namespace common = klina::common;
namespace ipc = klina::ipc;
namespace protocol = klina::protocol;

namespace
{

constexpr const char* kDefaultSession =
    "11111111-1111-4111-8111-111111111111";

std::string Environment(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr,
                     "usage: klina_say <text>   (daemon runtime from "
                     "KLINA_RUNTIME_DIR)\n");
        return 1;
    }
    std::string text;
    for (int index = 1; index < argc; ++index)
    {
        if (!text.empty())
        {
            text += ' ';
        }
        text += argv[index];
    }

    const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();
    const auto token = ipc::ReadAccessToken(paths.token_path);
    if (!token.ok())
    {
        std::fprintf(stderr, "klina_say: %s\n", token.GetError().message.c_str());
        return 1;
    }
    ipc::IpcClient client;
    const auto connected = client.Connect(
        paths.socket_path, token.Value(), std::chrono::milliseconds(3000));
    if (!connected.ok())
    {
        std::fprintf(stderr, "klina_say: %s\n",
                     connected.GetError().message.c_str());
        return 1;
    }

    client::SubmitTurnRequest request;
    common::Uuid session;
    if (!common::Uuid::TryParse(
            Environment("KLINA_SESSION_ID").empty()
                ? kDefaultSession
                : Environment("KLINA_SESSION_ID"),
            session))
    {
        session = common::Uuid::Generate();
    }
    request.session_id = klina::domain::SessionId(session);
    request.correlation_id =
        klina::domain::CorrelationId(common::Uuid::Generate());
    request.utterance = text;

    const auto payload = protocol::EncodeSubmitTurnPayload(request);
    if (!payload.ok())
    {
        std::fprintf(stderr, "klina_say: %s\n",
                     payload.GetError().message.c_str());
        return 1;
    }
    // SubmitTurn returns after durable admission; this CLI waits for the
    // terminal event by polling events below.
    const auto response = client.Request(
        protocol::IpcKind::SubmitTurn, payload.Value(),
        std::chrono::milliseconds(60000));
    if (!response.ok())
    {
        std::fprintf(stderr, "klina_say: %s\n",
                     response.GetError().message.c_str());
        return 1;
    }
    const auto handle =
        protocol::DecodeTurnHandlePayload(response.Value().payload_json);
    if (!handle.ok())
    {
        std::fprintf(stderr, "klina_say: %s\n",
                     handle.GetError().message.c_str());
        return 1;
    }
    std::printf("task: %s\n", handle.Value().task_id.Value().ToString().c_str());

    // The daemon has one shared event queue: whoever polls first drains it.
    // The desktop assistant adopts turns submitted elsewhere by watching that
    // queue, so a waiting CLI steals the reply from the window. Scripted
    // sessions (screen recording) set KLINA_SAY_NO_WAIT=1 to submit and leave
    // the events to the desktop. Default behaviour is unchanged.
    if (Environment("KLINA_SAY_NO_WAIT") == "1")
    {
        client.Disconnect();
        return 0;
    }

    // Ephemeral stream diagnostics: the same events the desktop previews.
    // Off unless the daemon was also started with KLINA_TURN_STREAM=1.
    const bool stream_enabled = Environment("KLINA_TURN_STREAM") == "1";
    const std::string turn_id =
        handle.Value().turn_id.Value().ToString();

    bool terminal = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (!terminal && std::chrono::steady_clock::now() < deadline)
    {
        if (stream_enabled)
        {
            const auto stream_poll = client.Request(
                protocol::IpcKind::PollStreamEvents,
                protocol::EncodeStreamPollPayload(
                    protocol::StreamPollRequest{turn_id, 64}),
                std::chrono::milliseconds(5000));
            if (stream_poll.ok())
            {
                const auto streamed = protocol::DecodeClientStreamEventsPayload(
                    stream_poll.Value().payload_json);
                if (streamed.ok())
                {
                    for (const client::ClientStreamEvent& event :
                         streamed.Value())
                    {
                        std::string preview = event.data_json;
                        if (preview.size() > 200)
                        {
                            preview.resize(200);
                            preview += "...";
                        }
                        std::printf("stream/%-12s seq=%llu %s\n",
                                    event.event.c_str(),
                                    static_cast<unsigned long long>(event.seq),
                                    preview.c_str());
                    }
                }
            }
        }
        const auto poll = client.Request(
            protocol::IpcKind::PollEvents, protocol::EncodePollPayload(64),
            std::chrono::milliseconds(30000));
        if (!poll.ok())
        {
            std::fprintf(stderr, "klina_say: %s\n",
                         poll.GetError().message.c_str());
            break;
        }
        const auto events = protocol::DecodeClientEventsPayload(
            poll.Value().payload_json);
        if (!events.ok())
        {
            std::fprintf(stderr, "klina_say: %s\n",
                         events.GetError().message.c_str());
            break;
        }
        for (const client::ClientEvent& event : events.Value())
        {
            std::printf("%-14s %s\n",
                        client::ClientEventKindName(event.kind),
                        event.text.c_str());
            if (event.kind == client::ClientEventKind::TurnCompleted
                || event.kind == client::ClientEventKind::TurnFailed
                || event.kind == client::ClientEventKind::TurnCancelled)
            {
                terminal = true;
            }
        }
        if (!terminal)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    client.Disconnect();
    return terminal ? 0 : 1;
}
