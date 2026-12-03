#pragma once

#include <functional>
#include <string>

#include "klina/common/Result.h"
#include "klina/domain/Principal.h"
#include "klina/memory/MemoryManager.h"
#include "klina/protocol/IpcProtocol.h"

namespace klina::daemon
{

class DaemonService;
class DeviceService;

// Adapts the client contract to versioned IPC envelopes. Authentication and
// Ping are handled by the transport, so this class only sees authenticated
// request kinds and never touches the access token.
class DaemonIpcHandler
{
public:
    // `devices` is optional: without it the daemon answers the device kinds
    // with an Unavailable error and the console shows a configuration hint.
    // `device_only` is used by the second IPC server; it refuses turn and
    // lifecycle kinds so a long turn cannot deadlock the agent's own device
    // calls. MemoryCommand is allowed there so console memory edits do not
    // queue behind a long turn.
    // `reindex_visual` forwards the fixed Visual Project reindex operation to
    // the claude bridge. It is empty when no bridge-backed executor is
    // configured; the handler then reports the capability unavailable instead
    // of running a local shell or writing the index itself.
    // `visual_lifecycle` forwards one already-decoded metadata-only lifecycle
    // payload to the same bridge. Files are never moved or deleted.
    explicit DaemonIpcHandler(
        DaemonService& service, DeviceService* devices = nullptr,
        bool device_only = false, memory::MemoryManager* memory = nullptr,
        domain::Principal memory_principal = {},
        std::function<common::Result<std::string>()> reindex_visual = {},
        std::function<common::Result<std::string>(const std::string&)>
            visual_lifecycle = {});

    common::Result<std::string> Handle(
        const protocol::IpcEnvelope& request);

private:
    common::Result<std::string> HandleMemory(const std::string& payload_json);
    common::Result<std::string> HandleVisualProjectFile(
        const std::string& payload_json);

    DaemonService& m_Service;
    DeviceService* m_Devices;
    bool m_DeviceOnly;
    memory::MemoryManager* m_Memory;
    domain::Principal m_MemoryPrincipal;
    std::function<common::Result<std::string>()> m_ReindexVisual;
    std::function<common::Result<std::string>(const std::string&)>
        m_VisualLifecycle;
};

} // namespace klina::daemon
