#pragma once

#include <QJsonObject>
#include <QString>

namespace viki {

// The TITLE BLOCK of a schematic sheet, as data (S3.4).
//
// It lives on the Document, not on each text entity: the fields are the truth,
// the frame and the box drawn in the sheet are their PROJECTION (sch/TitleBlock
// rebuilds them on demand). That way the values survive an edit of the frame, a
// re-import of the sheet, or a save/reopen — and there is exactly one place to
// read "what is this sheet called, whose is it, which of N is it".
//
// Everything here is optional: an empty SheetInfo means "no title block was
// ever given", and the sheet keeps the bare frame S1 draws.
struct SheetInfo {
    QString title;
    QString revision;
    QString date;    // free text: ISO or the project's convention
    QString author;
    QString company;
    QString comment; // one free line (drawn under the author)
    int number = 0;  // this sheet's index, 1-based; 0 = unset
    int total = 0;   // how many sheets in the project; 0 = unset
    double pageW = 0.0; // page frame width in mm; 0 = take it from the drawn frame
    double pageH = 0.0;

    bool isEmpty() const;
    // "3/7" when both are set, "3" when only the number is, empty otherwise.
    QString sheetOfTotal() const;

    QJsonObject toJson() const;
    static SheetInfo fromJson(const QJsonObject& o);
};

} // namespace viki
