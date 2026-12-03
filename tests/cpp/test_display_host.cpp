#include "doctest.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "frontend/display/ArtifactStore.h"
#include "frontend/display/DisplayBackend.h"
#include "frontend/display/DisplayHost.h"
#include "frontend/display/DisplayTypes.h"
#include "klina/artifacts/Sha256.h"
#include "klina/common/Uuid.h"

namespace fs = std::filesystem;

using klina::display::ArtifactStore;
using klina::display::BackendRegistry;
using klina::display::DisplayArtifact;
using klina::display::DisplayArtifactFile;
using klina::display::DisplayContext;
using klina::display::DisplayHost;
using klina::display::DisplayLifecycleEvent;
using klina::display::DisplayLifecycleKind;
using klina::display::DisplayLimits;
using klina::display::DisplaySize;
using klina::display::DisplayStatus;
using klina::display::IDisplayBackend;
using klina::display::IBackendFactory;

namespace
{

std::atomic<int> g_live_backends{0};

// A backend that behaves like a loaded page without WebKit: it reports ready,
// counts Load() calls (so reuse can be distinguished from a reload) and can be
// told to report a crash. It is deliberately not a second DisplayHost: the
// host under test owns every policy decision.
class FakeBackend final : public IDisplayBackend
{
public:
    FakeBackend()
    {
        ++g_live_backends;
    }
    ~FakeBackend() override
    {
        --g_live_backends;
    }

    klina::display::DisplayCapabilities Capabilities() const override
    {
        klina::display::DisplayCapabilities caps;
        caps.backend = "fake";
        caps.input_formats = {"web_bundle"};
        caps.render_apis = {"none"};
        caps.platform = "headless";
        return caps;
    }
    bool Create(const DisplayContext&, std::string&) override { return true; }
    bool Load(const DisplayArtifact&, std::string& error) override
    {
        ++loads;
        state = "ready";
        if (fail_load)
        {
            error = "fake load failure";
            return false;
        }
        return true;
    }
    void Resize(DisplaySize) override {}
    void SetVisible(bool value) override { visible = value; }
    std::uint64_t BeginEvidenceEpoch() override { return ++epoch; }
    void Pause() override { paused = true; }
    void Resume() override { paused = false; }
    bool Capture(const std::string&, std::string&) override { return false; }
    DisplayStatus Status() const override
    {
        DisplayStatus out;
        out.state = state;
        out.error = error;
        out.visible = visible;
        out.evidence_epoch = epoch;
        out.context_losses = context_losses;
        return out;
    }
    void Cancel() override { state = "cancelled"; }
    void Dispose() override { disposed = true; state = "disposed"; }

    int loads = 0;
    bool fail_load = false;
    bool paused = false;
    bool visible = false;
    bool disposed = false;
    std::uint64_t epoch = 0;
    std::uint64_t context_losses = 0;
    std::string state = "ready";
    std::string error;
};

class FakeFactory final : public IBackendFactory
{
public:
    std::string Id() const override { return "fake"; }
    klina::display::DisplayCapabilities Capabilities() const override
    {
        FakeBackend backend;
        return backend.Capabilities();
    }
    std::unique_ptr<IDisplayBackend> Create() const override
    {
        auto backend = std::make_unique<FakeBackend>();
        last = backend.get();
        return backend;
    }

    // Tests are single-threaded; the factory records the last backend so the
    // test can steer it after Prepare().
    mutable FakeBackend* last = nullptr;
};

struct Fixture
{
    fs::path root = fs::temp_directory_path()
        / ("klina-display-" + klina::common::Uuid::Generate().ToString());
    BackendRegistry registry;
    FakeFactory* factory = nullptr;
    std::unique_ptr<ArtifactStore> store;
    std::unique_ptr<DisplayHost> host;

    Fixture()
    {
        fs::create_directories(root);
        auto owned = std::make_unique<FakeFactory>();
        factory = owned.get();
        REQUIRE(registry.Register(std::move(owned)));
        DisplayLimits limits;
        limits.max_instances = 3;
        store = std::make_unique<ArtifactStore>(root.string(), limits);
        host = std::make_unique<DisplayHost>(registry, *store, limits, "");
    }

    ~Fixture()
    {
        if (host != nullptr)
        {
            host->DisposeAll();
        }
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    DisplayArtifact MakeArtifact(const std::string& id,
                                 const std::string& body = "<html>x</html>")
    {
        const fs::path directory = root / id;
        fs::create_directories(directory);
        {
            std::ofstream file(directory / "index.html",
                               std::ios::binary | std::ios::trunc);
            REQUIRE(file.good());
            file.write(body.data(),
                       static_cast<std::streamsize>(body.size()));
        }
        DisplayArtifact artifact;
        artifact.kind = "web_bundle";
        artifact.backend = "fake";
        artifact.version = "1.0";
        artifact.artifact_id = id;
        artifact.entry = "index.html";
        DisplayArtifactFile file;
        file.path = "index.html";
        file.bytes = body.size();
        file.sha256 = klina::artifacts::Sha256Hex(body);
        artifact.files.push_back(file);
        return artifact;
    }
};

std::vector<std::string> Kinds(
    const std::vector<DisplayLifecycleEvent>& events)
{
    std::vector<std::string> kinds;
    for (const DisplayLifecycleEvent& event : events)
    {
        kinds.push_back(klina::display::DisplayLifecycleKindName(event.kind));
    }
    return kinds;
}

} // namespace

TEST_CASE("DisplayHost reports lifecycle and returns to baseline")
{
    Fixture fixture;
    const DisplayArtifact artifact = fixture.MakeArtifact("dalpha");
    std::string error;
    const std::string id = fixture.host->Prepare(
        artifact, "turn-1", reinterpret_cast<void*>(1), {640, 480}, error);
    REQUIRE_FALSE(id.empty());
    REQUIRE(error.empty());

    auto usage = fixture.host->Resources();
    CHECK(usage.instances == 1);
    CHECK(usage.prepared == 1);
    CHECK(usage.backends == 1);
    CHECK(usage.artifact_bytes == artifact.files[0].bytes);
    CHECK(usage.created_total == 1);
    CHECK(usage.loaded_total == 1);
    CHECK(usage.peak_instances == 1);
    CHECK(Kinds(fixture.host->TakeLifecycleEvents())
          == std::vector<std::string>{"created", "loaded"});

    const auto activation = fixture.host->Activate(id);
    REQUIRE(activation.ok);
    usage = fixture.host->Resources();
    CHECK(usage.active == 1);
    CHECK(usage.foreground == 1);
    CHECK(Kinds(fixture.host->TakeLifecycleEvents())
          == std::vector<std::string>{"activated"});

    REQUIRE(fixture.host->Pause(id));
    REQUIRE(fixture.host->Resume(id));
    CHECK(Kinds(fixture.host->TakeLifecycleEvents())
          == std::vector<std::string>{"paused", "resumed"});

    REQUIRE(fixture.host->Dispose(id));
    usage = fixture.host->Resources();
    CHECK(usage.instances == 0);
    CHECK(usage.foreground == 0);
    CHECK(usage.backends == 0);
    CHECK(usage.artifact_bytes == 0);
    CHECK(usage.disposed_total == 1);
    CHECK(Kinds(fixture.host->TakeLifecycleEvents())
          == std::vector<std::string>{"disposed"});
    CHECK(g_live_backends.load() == 0);
}

TEST_CASE("One hundred load-display-dispose cycles leave no host resources")
{
    Fixture fixture;
    const DisplayArtifact artifact = fixture.MakeArtifact("dcycle");
    const std::size_t expected_bytes = artifact.files[0].bytes;
    for (int cycle = 0; cycle < 100; ++cycle)
    {
        std::string error;
        const std::string id = fixture.host->Prepare(
            artifact, "turn", reinterpret_cast<void*>(1), {320, 180}, error);
        REQUIRE_MESSAGE(!id.empty(), "cycle " << cycle << ": " << error);
        REQUIRE(fixture.host->Activate(id).ok);
        REQUIRE(fixture.host->Dispose(id));
        const auto usage = fixture.host->Resources();
        REQUIRE(usage.instances == 0);
        REQUIRE(usage.foreground == 0);
        REQUIRE(usage.backends == 0);
        REQUIRE(usage.artifact_bytes == 0);
        const auto events = fixture.host->TakeLifecycleEvents();
        REQUIRE(Kinds(events)
                == std::vector<std::string>{"created", "loaded",
                                            "activated", "disposed"});
    }
    const auto usage = fixture.host->Resources();
    CHECK(usage.created_total == 100);
    CHECK(usage.loaded_total == 100);
    CHECK(usage.disposed_total == 100);
    CHECK(usage.failed_total == 0);
    CHECK(usage.load_failed_total == 0);
    CHECK(usage.peak_instances <= 1);
    CHECK(usage.lifecycle_events_dropped == 0);
    CHECK(usage.artifact_bytes == 0);
    CHECK(expected_bytes > 0);
    CHECK(g_live_backends.load() == 0);
}

TEST_CASE("Reactivating an old artifact reuses the same loaded instance")
{
    Fixture fixture;
    const DisplayArtifact artifact = fixture.MakeArtifact("dold");
    std::string error;
    const std::string id = fixture.host->Prepare(
        artifact, "turn-1", reinterpret_cast<void*>(1), {640, 480}, error);
    REQUIRE_FALSE(id.empty());
    REQUIRE(fixture.host->Activate(id).ok);
    const int loads_after_show = fixture.factory->last->loads;

    std::uint64_t epoch = 0;
    REQUIRE(fixture.host->Reactivate(id, "turn-2", epoch, error));
    CHECK(epoch > 0);
    CHECK(fixture.factory->last->loads == loads_after_show);
    const DisplayStatus status = fixture.host->Status(id);
    CHECK(status.artifact_id == "dold");
    CHECK(status.artifact_version == "1.0");
    CHECK(status.task_id == "turn-2");
    CHECK(fixture.host->Dispose(id));
    CHECK(fixture.host->Resources().instances == 0);
    CHECK(g_live_backends.load() == 0);
}

TEST_CASE("Crashed displays reload once and then fail once")
{
    Fixture fixture;
    const DisplayArtifact artifact = fixture.MakeArtifact("dcrash");
    std::string error;
    const std::string id = fixture.host->Prepare(
        artifact, "turn", reinterpret_cast<void*>(1), {640, 480}, error);
    REQUIRE_FALSE(id.empty());
    REQUIRE(fixture.host->Activate(id).ok);
    FakeBackend* backend = fixture.factory->last;
    REQUIRE(backend != nullptr);
    fixture.host->TakeLifecycleEvents();
    const int loads_before_crash = backend->loads;

    backend->state = "crashed";
    backend->error = "renderer crashed";
    fixture.host->Poll(1.0);
    CHECK(backend->loads == loads_before_crash + 1);
    CHECK(fixture.host->Resources().reloaded_total == 1);
    CHECK(Kinds(fixture.host->TakeLifecycleEvents())
          == std::vector<std::string>{"reloaded"});

    backend->state = "crashed";
    backend->error = "renderer crashed again";
    fixture.host->Poll(2.0);
    fixture.host->Poll(3.0);
    const auto usage = fixture.host->Resources();
    CHECK(usage.failed_total == 1);
    CHECK(usage.reloaded_total == 1);
    const auto events = fixture.host->TakeLifecycleEvents();
    CHECK(std::count_if(
              events.begin(), events.end(),
              [](const DisplayLifecycleEvent& event) {
                  return event.kind == DisplayLifecycleKind::Failed;
              }) == 1);
    CHECK(fixture.host->Dispose(id));
    CHECK(g_live_backends.load() == 0);
}

TEST_CASE("Context losses are counted once and survive disposal")
{
    Fixture fixture;
    const DisplayArtifact artifact = fixture.MakeArtifact("dcontext");
    std::string error;
    const std::string id = fixture.host->Prepare(
        artifact, "turn", reinterpret_cast<void*>(1), {640, 480}, error);
    REQUIRE_FALSE(id.empty());
    REQUIRE(fixture.host->Activate(id).ok);
    fixture.factory->last->context_losses = 1;
    fixture.host->Poll(1.0);
    fixture.host->Poll(2.0);
    CHECK(fixture.host->Resources().context_losses_total == 1);
    CHECK(fixture.host->ResourcesJson().find("\"gpu_context\":null")
          != std::string::npos);
    REQUIRE(fixture.host->Dispose(id));
    CHECK(fixture.host->Resources().context_losses_total == 1);
    CHECK(fixture.host->Resources().instances == 0);
}

TEST_CASE("Failed preparation releases the backend and is counted")
{
    Fixture fixture;
    const DisplayArtifact artifact = fixture.MakeArtifact("dfail");
    // A missing artifact id resolves against the store root and fails before
    // any instance exists; the backend count must not grow.
    DisplayArtifact missing = artifact;
    missing.artifact_id = "dmissing";
    std::string error;
    CHECK(fixture.host->Prepare(missing, "turn", reinterpret_cast<void*>(1),
                                {640, 480}, error)
              .empty());
    CHECK_FALSE(error.empty());
    CHECK(fixture.host->Resources().load_failed_total == 1);
    CHECK(fixture.host->Resources().instances == 0);
    CHECK(g_live_backends.load() == 0);
    CHECK(fixture.host->TakeLifecycleEvents().empty());
}
