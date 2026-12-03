#pragma once

// Canonical JSON serialization of a KHSE Document.
//
// Templates build a typed Document, serialize it once, and then send the text
// through exactly the same Validate -> Compile pipeline as a live brain reply.
// There is no second code path: if the template document is wrong, the
// validator rejects it like any other author's document.
//
// Canonical means:
//   * fixed member order (schema, version, scene, environment, visual_style,
//     camera, objects, animations, annotations, timeline);
//   * fields that equal the schema default are omitted;
//   * numbers use the shortest representation that round-trips through the
//     validator's float fields (7 significant digits);
//   * strings keep their UTF-8 bytes and escape only what JSON requires.
//
// Serialize(Validate(Serialize(d))) == Serialize(d) for every valid document;
// the aircraft template relies on that fix point.

#include <string>

#include "frontend/khse/KhseDocument.h"

namespace klina::khse
{

std::string SerializeDocument(const Document& document);

} // namespace klina::khse
