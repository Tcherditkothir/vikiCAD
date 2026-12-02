#pragma once

#include <map>
#include <memory>

#include <QStringList>

#include "Command.h"
#include "CommandContext.h"

namespace viki {

// The single command brain. The GUI command bar, mouse tools, script runner,
// headless CLI and IPC server all drive commands exclusively through this.
class CommandProcessor {
public:
    explicit CommandProcessor(CommandContext& ctx);

    void registerCommand(CommandFactory factory, const QStringList& aliases = {});

    struct Result {
        bool ok = true;
        QString error;
        // True when a command is still waiting for interactive input.
        bool pending = false;
        QString prompt;
    };

    // Submit a text line. If a command is active, the line is fed to it as
    // input values; otherwise the first token is the command name.
    // strict = headless: a command left incomplete after all tokens (and one
    // implicit Finish) is an error instead of staying pending.
    Result submit(const QString& line, bool strict = false);

    // Feed one structured input (mouse click, Enter, Escape) to the active command.
    Result provideInput(const InputValue& value);

    bool hasActiveCommand() const { return m_active != nullptr; }
    Command* activeCommand() { return m_active.get(); }
    const InputRequest& currentRequest() const { return m_currentRequest; }
    void cancelActive();

    // All registered command names and aliases, sorted — for autocompletion.
    QStringList commandNames() const;

    // Autocompletion rows: canonical names as-is, aliases as "REC → RECT"
    // (the arrow teaches what the alias runs). Sorted.
    QStringList completionEntries() const;

    // Resolve typed text to a registered command key: exact name/alias
    // first, then UNIQUE-prefix resolution over the whole registry (REC →
    // RECT). Aliases of the SAME command don't make a prefix ambiguous
    // (REC matches RECT and RECTANGLE — one command). Returns the canonical
    // (uppercase) name, or an empty string with `errorOut` filled when the
    // text is unknown or ambiguous (the candidates are listed so the user
    // can type more letters — nothing is ever run on an ambiguous prefix).
    QString resolveName(const QString& typed, QString* errorOut = nullptr) const;

    CommandContext& ctx() { return m_ctx; }

    // The prompt an active command was waiting at when it cancelled itself,
    // and the command's name — read by the strict-mode silent-cancellation
    // guard (issue #12). Cleared by every non-cancelled step.
    QString cancelledAt() const { return m_cancelPrompt; }
    QString cancelledCommand() const { return m_cancelCommand; }

private:
    Result drive(Step step);
    Result feedPendingTokens();
    // strict mode only: a command that CANCELLED itself while leaving not one
    // message is the silent-failure trap of issue #12 — the caller sees
    // {"ok":true,...} with nothing done and nothing said. Returns the error
    // Result instead, or `r` unchanged when the guard does not apply.
    Result guardSilentCancellation(const Result& r, size_t messagesBefore);
    // Parse one token for the currently requested input kind.
    std::optional<InputValue> parseToken(const QString& token, QString& error);
    void finishCommand(bool cancelled);

    CommandContext& m_ctx;
    std::map<QString, CommandFactory> m_registry; // key: uppercase name/alias
    std::map<QString, QString> m_canonical;       // key -> canonical name
    std::unique_ptr<Command> m_active;
    InputRequest m_currentRequest;
    QStringList m_pendingTokens;
    // Set by drive() when a command finished with Step::repush: the token
    // that triggered the finish was NOT consumed and must start a new
    // command line (only meaningful under feedPendingTokens, where the raw
    // token text is known). Reset on every drive().
    bool m_repushPending = false;
    bool m_strict = false; // strictness of the submit() currently running
    // Where the last self-cancellation happened (issue #12): the prompt the
    // command was waiting at, and its name. Empty when nothing cancelled.
    QString m_cancelPrompt;
    QString m_cancelCommand;
};

// Registers every built-in command (drawing, editing, view).
void registerBuiltinCommands(CommandProcessor& processor);
// Individual groups (called by registerBuiltinCommands).
void registerDrawCommands2(CommandProcessor& processor);
void registerLayerCommands(CommandProcessor& processor);
void registerModifyCommands(CommandProcessor& processor);
void registerClipboardCommands(CommandProcessor& processor);
void registerEditCommands(CommandProcessor& processor);
void registerAnnotateCommands(CommandProcessor& processor);
void registerBlockCommands(CommandProcessor& processor);
void registerArrayNoteCommands(CommandProcessor& processor);
void registerLayoutCommands(CommandProcessor& processor);
void registerSolidCommands(CommandProcessor& processor);
void registerSolidFinishCommands(CommandProcessor& processor);
void registerMeasureCommands(CommandProcessor& processor);
void registerCamCommands(CommandProcessor& processor);
void registerGearCommands(CommandProcessor& processor);
void registerAssemblyCommands(CommandProcessor& processor);
void registerPattern3DCommands(CommandProcessor& processor);
void registerParamCommands(CommandProcessor& processor);
void registerSketchCommands(CommandProcessor& processor);
void registerInspectCommands(CommandProcessor& processor);
void registerDescribeCommands(CommandProcessor& processor);
void registerSchCommands(CommandProcessor& processor);
// S3.1 — schematic symbols (SYMBOL, SYMBLIB).
void registerSymbolCommands(CommandProcessor& processor);
// S3.2 — schematic wiring (WIRE, JUNCTION, NLABEL, POWER, PORT, BUS).
void registerWiringCommands(CommandProcessor& processor);
// S3.3 — schematic annotation and electrical properties (ANNOTATE, SCHPROPS,
// SETPROP).
void registerSchPropsCommands(CommandProcessor& processor);
// S3.4 — SHEET, SHEETENTRY, SHEETINFO (multi-sheet + title block).
void registerHierarchyCommands(CommandProcessor& processor);
// S4 — schematic gateways (EXPORTNET, SCHPLOT).
void registerSchGatewayCommands(CommandProcessor& processor);
// LIB-4b — symbol library gateways (IMPORTSCHLIB, IMPORTKICADSYM,
// EXPORTSCHLIB, EXPORTKICADSYM).
void registerSymbolGatewayCommands(CommandProcessor& processor);
void registerPcbCommands(CommandProcessor& processor);
// A2 — EXPORTPCBDOC: rewrite the Altium board the document came from, carrying
// the edits (io/PcbDocWriter.h).
void registerPcbDocWriteCommands(CommandProcessor& processor);
// E4 — PCBRULE (edit / inspect the design model) and PCBCLASS (class members).
void registerPcbRulesCommands(CommandProcessor& processor);
// PCB-A3 — PCBDRAG: the mouse gestures (component / segment / track end) with
// no mouse, so a drag is replayable and provable (pcb/Drag.h).
void registerPcbDragCommands(CommandProcessor& processor);
// PCB-A4 — PCBPOLY: copper zones (create / edit the contour / rebuild the fill
// against the effective clearances) — pcb/Polygon.h.
void registerPcbPolyCommands(CommandProcessor& processor);
// E6 — the declarative keymap (cmd/Keymap.h) and its read-out command, KEYS.
void registerKeymapCommands(CommandProcessor& processor);
// M3 — cross-select between the schematic and the board (SELECTPCB, SELECTSCH)
// and the placement it drives (REPOSITION, ARRANGE, CLASSPCB).
void registerCrossSelectCommands(CommandProcessor& processor);
// M2 (PCB-B3) — ALIGN / DISTRIBUTE on the selection (edit/Arrange.h).
void registerArrangeCommands(CommandProcessor& processor);
// M4 — the filter language (QUERY / FILTER) and its mask (query/Query.h).
void registerQueryCommands(CommandProcessor& processor);
// E2 — board selection priority (PCBPICK) and inspection (PCBINSPECT).
void registerPcbInspectCommands(CommandProcessor& processor);
// PCB-A1 — the ratsnest: the connections a board still misses (PCBRATSNEST).
void registerPcbRatsnestCommands(CommandProcessor& processor);
// M8 (PCB-B6) — ACTIVEROUTE: a bundle of nets routed along a hand-drawn guide,
// one lane per net (pcb/ActiveRoute.h).
void registerPcbActiveRouteCommands(CommandProcessor& processor);
// M5c — constraints stated on the schematic and the headless Constraint
// Manager (SCHCONSTRAINT, PCBCONSTRAINT).
void registerConstraintCommands(CommandProcessor& processor);
// M11 (PCB-B4) — ECODIFF / ECO: the schematic→board update, one entry per
// change with its own status and a partial application (pcb/Eco.h).
void registerPcbEcoCommands(CommandProcessor& processor);
// M9 — PCBPADSTACK: the per-layer copper of one pad (pcb/PadStack.h).
void registerPcbPadStackCommands(CommandProcessor& processor);
// LIB-1 — FOOTPRINT (pour a library footprint onto a board) and FOOTLIB (list /
// inspect the footprint library, trio links included) — pcb/FootprintLib.h.
void registerFootprintCommands(CommandProcessor& processor);
// LIB-7 — IMPORTLIB: a real component archive (UltraLibrarian/SnapEDA style
// .zip or folder) in — inventory, source choice, native entry, FOOTCHECK.
void registerImportLibCommands(CommandProcessor& processor);
// LIB-8 — PCB3D: the board in 3D — substrate extruded from the document's own
// outline (Board6) plus the placed component bodies (pcb/Board3d.h). A view:
// the document is never written.
void registerPcb3dCommand(CommandProcessor& processor);
void registerFeatEditCommands(CommandProcessor& processor);
void registerSubShapeOpCommands(CommandProcessor& processor);

} // namespace viki
