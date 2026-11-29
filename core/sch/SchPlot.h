#pragma once

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// S4 — SCHEMATIC PLOT GATEWAYS (PDF / SVG / DXF).
//
// A schematic leaves the application in one of the three formats a mechanical
// or electrical shop actually opens: PDF for the human, SVG for the web, DXF
// for the draughtsman who will paste the sheet into a mechanical drawing. All
// three are drawn from the SAME primitive stream the canvas draws
// (`Entity::buildPrimitives`), so what the plot shows and what the screen shows
// cannot drift: there is no second renderer to keep in step.
//
// The page is the drawing's own extent plus a 10 mm margin, at 1:1 in
// millimetres — a 100 mm line measures 100 mm on the page. Nothing is fitted,
// nothing is scaled: a scale that is not written on the sheet is a lie.
namespace viki {
namespace sch {

struct SchPlotResult {
    bool ok = false;
    QString error;
    QString format;    // "svg" | "pdf" | "dxf"
    QString path;
    double widthMm = 0.0;  // page size, margin included
    double heightMm = 0.0;
    int entities = 0;
    int strokes = 0;
    int texts = 0;
    int skipped = 0;       // entities on hidden / non-printable layers
    qint64 bytes = 0;
    QStringList warnings;
};

// `.svg` / `.pdf` / `.dxf` — the extension picks the writer; an unknown one is
// refused BY NAME rather than guessed.
SchPlotResult plotSch(const Document& doc, const QString& path);

SchPlotResult plotSchToSvg(const Document& doc, const QString& path);
SchPlotResult plotSchToPdf(const Document& doc, const QString& path);
SchPlotResult plotSchToDxf(const Document& doc, const QString& path);

// The page box (world mm) a plot of `doc` would use: extent + 2 x 10 mm.
BBox2d plotPageBox(const Document& doc, double marginMm = 10.0);

} // namespace sch
} // namespace viki
