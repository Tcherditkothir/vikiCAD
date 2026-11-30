#pragma once

#include <QJsonArray>
#include <QJsonObject>

#include "doc/Document.h"

namespace viki {

// JSON views of the document, shared by the headless CLI and the IPC server
// so agents see one identical surface everywhere.
namespace queryjson {

QJsonObject entityJson(const Document& doc, EntityId id);
QJsonArray entitiesJson(const Document& doc);
QJsonArray layersJson(const Document& doc);
QJsonValue boundsJson(const Document& doc);
QJsonArray notesJson(const Document& doc);
QJsonArray blocksJson(const Document& doc);
QJsonArray layoutsJson(const Document& doc);

// The document's IDENTITY, as a string: sha256 over every entity in draw order,
// typeName + its full JSON. Two documents with the same digest are the same
// state — which the .vkd CONTAINER cannot say (SQLite rewrites pages, a save
// after an undo can differ byte-wise without the document differing at all).
// This is what "one ctrl+z restores the document exactly" is measured with
// (docs/SPEC-ergonomie-schema.md, scénario SC).
QString documentDigest(const Document& doc);

// The document's CONTENT, as a string: sha256 over every entity's typeName + full
// JSON, SORTED and WITHOUT the entity id. Two documents with the same content
// digest hold the same objects — whichever order they sit in, and whatever ids
// they were given.
//
// WHY IT EXISTS, and why it does not replace documentDigest. `documentDigest`
// answers "is this the same state, slot for slot" — which is what an undo and a
// byte-faithful round trip must prove. But a board that GAINED three tracks (a
// PCBROUTE) can never come back with the same ids: the re-import draws the new
// records where they sit in the stream, so every later entity shifts. Comparing
// ids there would fail on a board that is in fact identical copper for copper.
// This is the instrument for create/delete: "aucune entité perdue, aucun doublon".
QString contentDigest(const Document& doc);

// The machine half of "understand the model": a COMPUTED summary of the
// whole document with numbers as numbers and NO brep blobs anywhere.
//   units/entityCount/layerCount,
//   solids[]   id, component, volume (mm3), area (mm2), bbox{min,max} xyz,
//              centroid xyz, features[] (param-bearing nodes: extrude/hole/
//              shell, flattened param names/values — featureparams parity),
//   sketches[] id, name, plane origin/normal, entityCount,
//   layers[]   name, count + per-type counts of the 2D entities on it.
// Served by BOTH query paths ('vikicad-cli query FILE --describe' and the
// IPC 'query describe') and consumed by the DESCRIBE command for its text
// rendering, so the two views can never drift apart.
QJsonObject describeJson(const Document& doc);

} // namespace queryjson
} // namespace viki
