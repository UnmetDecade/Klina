#include "frontend/display/DisplayBackend.h"

#include <algorithm>

namespace klina::display
{
namespace
{

bool Declares(const DisplayCapabilities& caps, const std::string& kind)
{
    return std::find(caps.input_formats.begin(), caps.input_formats.end(),
                     kind) != caps.input_formats.end();
}

std::string Join(const std::vector<std::string>& ids)
{
    std::string out;
    for (const std::string& id : ids)
    {
        out += (out.empty() ? "" : ", ") + id;
    }
    return out;
}

} // namespace

bool BackendRegistry::Register(std::unique_ptr<IBackendFactory> factory)
{
    if (factory == nullptr || factory->Id().empty())
    {
        return false;
    }
    const std::string id = factory->Id();
    if (m_Factories.find(id) != m_Factories.end())
    {
        return false;
    }
    m_Order.push_back(id);
    m_Factories.emplace(id, std::move(factory));
    return true;
}

std::unique_ptr<IDisplayBackend> BackendRegistry::Create(
    const std::string& id) const
{
    const auto found = m_Factories.find(id);
    if (found == m_Factories.end())
    {
        return nullptr;
    }
    return found->second->Create();
}

bool BackendRegistry::Has(const std::string& id) const
{
    return m_Factories.find(id) != m_Factories.end();
}

std::vector<std::string> BackendRegistry::Ids() const
{
    return m_Order;
}

std::vector<DisplayCapabilities> BackendRegistry::Describe() const
{
    std::vector<DisplayCapabilities> out;
    out.reserve(m_Order.size());
    for (const std::string& id : m_Order)
    {
        const auto found = m_Factories.find(id);
        if (found != m_Factories.end())
        {
            out.push_back(found->second->Capabilities());
        }
    }
    return out;
}

std::vector<std::string> BackendRegistry::Compatible(
    const std::string& kind) const
{
    std::vector<std::string> out;
    for (const std::string& id : m_Order)
    {
        const auto found = m_Factories.find(id);
        if (found != m_Factories.end()
            && Declares(found->second->Capabilities(), kind))
        {
            out.push_back(id);
        }
    }
    return out;
}

BackendSelection BackendRegistry::Select(const std::string& requested,
                                         const std::string& kind) const
{
    BackendSelection selection;
    for (const std::string& id : m_Order)
    {
        const auto found = m_Factories.find(id);
        if (found == m_Factories.end())
        {
            continue;
        }
        const DisplayCapabilities caps = found->second->Capabilities();
        selection.diagnosis += (selection.diagnosis.empty() ? "" : "; ") + id;
        selection.diagnosis += Declares(caps, kind)
            ? " supports " + kind
            : " does not support " + kind;
    }

    const bool auto_select = requested.empty() || requested == "auto";
    if (!auto_select)
    {
        const auto found = m_Factories.find(requested);
        if (found != m_Factories.end())
        {
            if (Declares(found->second->Capabilities(), kind))
            {
                selection.id = requested;
                return selection;
            }
            const std::vector<std::string> compatible = Compatible(kind);
            selection.error = "display backend '" + requested
                + "' does not support artifact kind '" + kind + "'";
            selection.error += compatible.empty()
                ? "; no registered backend supports it"
                : "; compatible backends: " + Join(compatible);
            return selection;
        }
        selection.reason = "requested display backend '" + requested
            + "' is not registered";
    }

    const std::vector<std::string> compatible = Compatible(kind);
    if (compatible.empty())
    {
        selection.error = "no registered display backend supports artifact kind '"
            + kind + "'; " + selection.diagnosis;
        return selection;
    }
    selection.id = compatible.front();
    if (!auto_select)
    {
        selection.fallback = true;
        selection.reason += "; using '" + selection.id + "' which supports '"
            + kind + "'";
    }
    return selection;
}

} // namespace klina::display
