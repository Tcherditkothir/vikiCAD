#pragma once

#include <memory>

#include <QString>

// THE VIEW SIDE OF PCB3D (card LIB-8).
//
// PCB3D composes a board — substrate + placed bodies — and the composition is
// NOT a document edit: the board's own entities, its design objects and its
// digest are untouched (a view, not a mutation). So the composed solids cannot
// travel as entities; they travel as a throwaway `Document` this hook takes
// ownership of and displays.
//
// Null hook (CLI, tests) = no view: the command still composes, measures and
// exports, and only the display half is absent — the same contract as
// ViewHook / LinkHook in cmd/CommandContext.h.
namespace viki {

class Document;

class Pcb3dView {
public:
    virtual ~Pcb3dView() = default;

    // Show `assembly` in the 3D view (taking ownership). `caption` is the line
    // the view can print beside the model; false = this front end has no 3D
    // view (the caller reports it, the composition still stands).
    virtual bool showPcb3d(std::unique_ptr<Document> assembly, const QString& caption) = 0;

    // Drop the overlay: back to the document as it is.
    virtual void clearPcb3d() = 0;

    // True while a composed board is displayed.
    virtual bool hasPcb3d() const = 0;
};

} // namespace viki
