#pragma once

#include <vector>

#include <QString>
#include <QStringList>

#include "doc/Document.h"
#include "sch/Geometry.h"

// S3.2 — the wiring layer: ELECTRICAL snaps and the construction primitives
// (WIRE, JUNCTION, NLABEL, POWER, PORT, BUS).
//
// Everything here works on the same ConductorSet the netlist reads
// (sch/Geometry), so the editor cannot build a document the netlist reads
// differently. The snap MOVES a given point onto the electrical target, so what
// lands in the document is an exact coincidence: the netlist's 1e-6 test is
// never what decides whether a wire connects.
//
// The snap target order is Altium's, and it is the one the S3.0 specification
// made a bar to beat:
//
//   junction > pin tip > wire vertex > wire interior > grid
//
// An electrical target beats the grid, always: a point 0.05 mm from a pin tip
// and 0.05 mm from a grid node snaps to the PIN, never to the grid. The grid
// itself is the canvas's (it owns the step and the toggle for the mouse); the
// command channel takes coordinates as typed, so a headless build is exact and
// reproducible. `SnapOptions::grid` lets a caller opt into magnetisation anyway
// (used by the snap tests to prove the priority).
namespace viki {
namespace sch {

enum class SnapTarget { None, Junction, PinTip, WireVertex, WireInterior, Grid };

QString snapTargetName(SnapTarget t);

struct SnapOptions {
    bool enabled = true;
    double tolerance = kSnapTol;
    double grid = 0.0; // 0 = no grid magnetisation
};

struct WiringSnap {
    Vec2d raw;
    Vec2d point;      // what to store: the target when one was hit, else `raw`
    SnapTarget target = SnapTarget::None;
    EntityId entity = kInvalidEntityId; // the conductor/junction that was hit
    QString designator;                // PinTip only
    QString pin;                       // PinTip only

    double moved() const;
    bool hit() const { return target != SnapTarget::None; }
};

// Nearest electrical target within tolerance, by the priority above.
WiringSnap snapPoint(const ConductorSet& set, const Vec2d& raw, const SnapOptions& opt = {});

// Common result shape of every construction primitive. `notes` is what the
// command layer prints, so CLI, IPC and the GUI command line say the same
// thing about the same gesture.
struct WiringResult {
    bool ok = false;
    QString error;
    EntityId id = kInvalidEntityId;
    QStringList notes;
    int junctions = 0; // dots created (WIRE) or present (JUNCTION)
    int conductors = 0; // conductors the object connects to
};

// WIRE — a conductor through the given points, snapped; T-connections get a
// junction dot, crossings do not (and are reported as NOT connected).
WiringResult addWire(Document& doc, const std::vector<Vec2d>& rawPoints,
                     const SnapOptions& opt = {});

// JUNCTION — a dot at the snapped point. Idempotent: a second dot at the same
// point is reported, not duplicated.
WiringResult addJunction(Document& doc, const Vec2d& raw, const SnapOptions& opt = {});

// NLABEL — a net label naming the node at its anchor.
WiringResult addNetLabel(Document& doc, const QString& name, const Vec2d& raw,
                         double height = 2.0, const SnapOptions& opt = {});

// POWER — a power port (global name) with the importer's ring glyph.
WiringResult addPowerPort(Document& doc, const QString& name, const Vec2d& raw,
                          double height = 2.0, const SnapOptions& opt = {});

// PORT — a hierarchical port (chevron body, anchored at LOCATION, second anchor
// candidate at the far end of the body, as Altium does).
WiringResult addPort(Document& doc, const QString& name, const Vec2d& raw,
                     double width = 0.0, const SnapOptions& opt = {});

// BUS — a bus, drawn thicker and named. It carries members, not a net: the
// netlist counts it and never uses it as a conductor (member expansion is S4's).
WiringResult addBus(Document& doc, const QString& name, const std::vector<Vec2d>& points,
                    const SnapOptions& opt = {});

} // namespace sch
} // namespace viki
