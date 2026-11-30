#pragma once

#include <memory>

#include <QString>

#include "doc/Document.h"

namespace viki {

// SQLite-based native format (.vkd). One call saves/loads the whole document
// in a single SQLite transaction; atomicity and crash-safety come from SQLite.
class NativeStore {
public:
    // Overwrites the document tables in `path` (creating the file if needed).
    // Returns false and sets `error` on failure.
    //
    // The path must NAME the container we write: `.vkd` (any case) or no
    // suffix at all. Anything else is refused BEFORE the file is opened, so a
    // refusal leaves the disk untouched (issue #14 — `connect save
    // travail.pcbdoc` used to write a .vkd under that name and answer ok:true,
    // and only the next open said "not an OLE2 compound document").
    static bool save(const Document& doc, const QString& path, QString& error);

    // The rule `save` applies, exposed so a caller can explain itself BEFORE
    // attempting the write (and so a test can pin it without a file).
    static bool savePathIsNative(const QString& path);
    // The refusal `save` would give for `path`; empty when the path is native.
    static QString nativeSaveRefusalFor(const QString& path);

    // Loads `path` into a fresh Document; nullptr and `error` on failure.
    static std::unique_ptr<Document> load(const QString& path, QString& error);

    static constexpr int kSchemaVersion = 1;
    static constexpr int32_t kApplicationId = 0x56494B44; // 'VIKD'
};

} // namespace viki
