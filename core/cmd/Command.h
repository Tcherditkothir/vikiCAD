#pragma once

#include <memory>

#include <TopoDS_Shape.hxx>

#include "Input.h"

namespace viki {

class CommandContext;

// Transient 3D ghost of a command's pending result, drawn by the 3D view while
// the mouse moves. The effect drives the colour (Fusion convention): Remove =
// red translucent (material will be cut away), Add = blue translucent
// (material will be added), Neutral = grey.
struct Preview3d {
    TopoDS_Shape shape;
    enum class Effect { Neutral, Add, Remove } effect = Effect::Neutral;
};

// An interactive command as an explicit state machine. start() returns the
// first request (or Done for immediate commands); each onInput() consumes one
// value and returns the next step. The command opens/commits its own document
// transaction through the context.
class Command {
public:
    virtual ~Command() = default;
    virtual const char* name() const = 0;
    virtual Step start(CommandContext& ctx) = 0;
    virtual Step onInput(CommandContext& ctx, const InputValue& value) = 0;
    // PCB-M8g — "this command is a ROUTING gesture": the canvas feeds it the
    // KeyScope::Route keys, builds its context menu from that scope, and lists
    // the routing actions in the Route menu while it runs.
    //
    // A PREDICATE, not a string comparison. Before this, the canvas compared
    // `active->name()` to "PCBROUTE" in three places (key feeding, context menu,
    // Route-menu routing), so every new routing gesture had to be taught to
    // three string comparisons in a file that owns none of them. A gesture now
    // answers this once, where it is defined.
    //
    // WHY NOT "this command takes points": LINE, PLINE, RECT and every other
    // point-driven command take points too, and feeding them BACK / NEXTLAYER /
    // GLOSS would be a lie about what they do. The question the canvas asks is
    // narrower than that — "are the routing keys this command's keys?".
    virtual bool isRoutingGesture() const { return false; }
    // Live preview points for the GUI overlay (rubber band). Optional.
    virtual void previewAt(CommandContext& ctx, const Vec2d& cursor, PrimitiveList& out)
    {
        (void)ctx; (void)cursor; (void)out;
    }
    // Live 3D ghost at `cursor` (work-plane coords). Return true and fill
    // `out` to show it; the 3D view colours it by out.effect. Optional.
    virtual bool preview3d(CommandContext& ctx, const Vec2d& cursor, Preview3d& out)
    {
        (void)ctx; (void)cursor; (void)out;
        return false;
    }
    // Called by the processor when the USER abandons the command (Escape, or a
    // cancel from another channel), BEFORE it rolls back the open transaction. The
    // default does nothing. A command whose gesture journals MORE THAN ONE step —
    // PCBROUTE once a live gloss has split its journal — uses it to unwind what it
    // pushed, so "Escape abandons the gesture" stays true whatever the step count.
    virtual void onCancel(CommandContext&) {}
};

using CommandFactory = std::unique_ptr<Command> (*)();

} // namespace viki
