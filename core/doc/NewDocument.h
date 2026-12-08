#pragma once

#include <memory>

#include <QString>

#include "doc/Document.h"

namespace viki {

// ONE routine for a NEW TYPED DOCUMENT, shared by File > New Schematic/PCB,
// `vikicad-cli new --kind` and `connect new KIND` (issue #11: the menu and its
// two headless twins must call the same code). A typed document is EMPTY — no
// placeholder entity, no template file, no modal — and carries its kind in
// Document::docKind(), the field pcb::sideOf() reads.
struct NewDocumentResult {
    std::unique_ptr<Document> document; // null on refusal
    QString error;                      // named refusal, empty on success
};

// `kind` is a canonical mode key: "schematic" or "pcb". Plain "drawing" is NOT
// accepted here: Ctrl+N creates that document on its own path, unchanged.
NewDocumentResult newDocument(const QString& kind);

} // namespace viki
