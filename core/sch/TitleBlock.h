#pragma once

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// S3.4 — the sheet frame and its TITLE BLOCK, projected from the document.
//
// The values (title, revision, date, author, company, comment, sheet n/N) live
// in Document::sheetInfo(); this module DRAWS them. Drawing is a projection,
// not a second copy of the truth: a rebuild throws away the entities it made
// last time and redraws from the document, so a sheet can never show a title
// that is no longer the document's.
//
// Everything is tagged so it can be found again and so the exports carry it:
//   sch.role  = "sheetframe"   every stroke (outer frame, inner frame, box, rules)
//   sch.role  = "titlefield"   every field text, plus sch.field = "title" | ...
//
// Geometry is in millimetres, page origin at the bottom-left (S1's convention):
// outer frame on the page rectangle, inner frame inset 5 mm, title block
// 110 x 28 mm tucked into the bottom-right corner of the inner frame.
namespace viki {
namespace sch {

constexpr double kFrameMargin = 5.0;
constexpr double kTitleBlockW = 110.0;
constexpr double kTitleBlockH = 28.0;

struct TitleBlockResult {
    bool ok = false;
    QString error;
    int strokes = 0;
    int texts = 0;
    double pageW = 0.0;
    double pageH = 0.0;
};

// Redraws the frame + title block of `doc` from doc.sheetInfo().
// The page size comes from the info; when it is unset, the frame already drawn
// on the sheet is reused (that is what S1 leaves on an imported .SchDoc), and
// when there is neither, this fails rather than invent a paper size.
// The CALLER owns the transaction: this only adds and removes entities.
TitleBlockResult rebuildSheetFrame(Document& doc);

// The field texts currently ON THE SHEET, as "field=value" lines read back from
// the entities (never from the meta). Empty when no title block was drawn.
QStringList sheetFrameFields(const Document& doc);

} // namespace sch
} // namespace viki
