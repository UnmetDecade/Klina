#pragma once

// Private hooks between the template files and the public router.
//
// Each template owns its builders and its document; the router
// (KhseTemplateRouter.cpp) is the single place that decides ids, keyword
// matching order and how a TemplateResult is produced. Adding a template
// means adding one Register*/Build*/Matches* trio here, not editing the
// validator, the runtime or the renderer.

#include <string>

#include "frontend/khse/KhseRuntime.h"
#include "frontend/khse/KhseTemplates.h"

namespace klina::khse::internal
{

std::string LowerAscii(const std::string& text);

// Aircraft takeoff builders.
void RegisterAircraftBuilders(GeometryRegistry& registry);
std::string BuildAircraftTakeoffJson();
bool MatchesAircraftIntent(const std::string& commandLower);

// Four-stroke engine builders.
void RegisterEngineBuilders(GeometryRegistry& registry);
std::string BuildEngineFourStrokeJson();
bool MatchesEngineIntent(const std::string& commandLower);

// Solar system, atom structure, gear train and generic concept-map builders.
void RegisterSolarBuilders(GeometryRegistry& registry);
std::string BuildSolarSystemJson();
bool MatchesSolarIntent(const std::string& commandLower);

void RegisterAtomBuilders(GeometryRegistry& registry);
std::string BuildAtomStructureJson();
bool MatchesAtomIntent(const std::string& commandLower);

void RegisterMachineBuilders(GeometryRegistry& registry);
std::string BuildGearTrainJson();
bool MatchesMachineIntent(const std::string& commandLower);

void RegisterGenericBuilders(GeometryRegistry& registry);
// The generic strategy reads the turn itself: it turns the command and reply
// into clauses and builds a concept graph from them.
std::string BuildGenericConceptJson(const std::string& command,
                                    const std::string& reply);

// Fixed scene. It is built only from primitives, so it needs no geometry
// builders; its match predicate lives with its document.
bool MatchesDeviceCommand(const std::string& commandLower);
std::string BuildHomeDevicesJson(const FixedSceneInput& input);

} // namespace klina::khse::internal
