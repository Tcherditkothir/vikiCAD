#include "NativeStore.h"

#include <algorithm>

#include <sqlite3.h>

#include <QFileInfo>
#include <QJsonDocument>

#include "doc/EntityFactory.h"
#include "solid/SolidOps.h"

namespace viki {
namespace {

struct DbCloser {
    void operator()(sqlite3* db) const { sqlite3_close(db); }
};
using DbPtr = std::unique_ptr<sqlite3, DbCloser>;

bool exec(sqlite3* db, const char* sql, QString& error)
{
    char* msg = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        error = QString::fromUtf8(msg ? msg : "sqlite error");
        sqlite3_free(msg);
        return false;
    }
    return true;
}

const char* kSchema = R"sql(
CREATE TABLE IF NOT EXISTS meta (
    key   TEXT PRIMARY KEY,
    value TEXT
);
CREATE TABLE IF NOT EXISTS layers (
    id          INTEGER PRIMARY KEY,
    name        TEXT UNIQUE NOT NULL,
    color       INTEGER NOT NULL DEFAULT 0xFFFFFF,
    visible     INTEGER NOT NULL DEFAULT 1,
    locked      INTEGER NOT NULL DEFAULT 0,
    printable   INTEGER NOT NULL DEFAULT 1,
    sort        INTEGER NOT NULL DEFAULT 0,
    alpha       INTEGER NOT NULL DEFAULT 100,
    paint_rank  INTEGER NOT NULL DEFAULT 0,
    gerber_role TEXT NOT NULL DEFAULT '',
    cam_meta    TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS layouts (
    id      INTEGER PRIMARY KEY,
    name    TEXT UNIQUE NOT NULL,
    paper_w REAL NOT NULL,
    paper_h REAL NOT NULL,
    sort    INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS viewports (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    layout_id INTEGER NOT NULL,
    x REAL, y REAL, w REAL, h REAL,
    center_x REAL, center_y REAL,
    scale REAL NOT NULL DEFAULT 1
);
CREATE TABLE IF NOT EXISTS blocks (
    id     INTEGER PRIMARY KEY,
    name   TEXT UNIQUE NOT NULL,
    base_x REAL NOT NULL DEFAULT 0,
    base_y REAL NOT NULL DEFAULT 0,
    meta   TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS dim_styles (
    name TEXT PRIMARY KEY,
    data TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS params (
    name TEXT PRIMARY KEY,
    expr TEXT NOT NULL,
    sort INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS sketches (
    id    INTEGER PRIMARY KEY,
    name  TEXT NOT NULL,
    plane TEXT NOT NULL,
    sort  INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS sketch_members (
    entity_id INTEGER PRIMARY KEY,
    sketch_id INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS entities (
    id         INTEGER PRIMARY KEY,
    owner_kind INTEGER NOT NULL DEFAULT 0,
    owner_id   INTEGER NOT NULL DEFAULT 0,
    type       TEXT NOT NULL,
    layer_id   INTEGER NOT NULL DEFAULT 0,
    sort       INTEGER NOT NULL,
    data       TEXT NOT NULL,
    brep       BLOB
);
)sql";

// Nine full-precision doubles "ox oy oz nx ny nz xx xy xz" — the same format
// as the "workplane" meta entry.
QString planeToString(const WorkPlane& wp)
{
    const auto num = [](double d) { return QString::number(d, 'g', 17); };
    return QStringLiteral("%1 %2 %3 %4 %5 %6 %7 %8 %9")
        .arg(num(wp.origin.X()), num(wp.origin.Y()), num(wp.origin.Z()),
             num(wp.normal.X()), num(wp.normal.Y()), num(wp.normal.Z()),
             num(wp.xDir.X()), num(wp.xDir.Y()), num(wp.xDir.Z()));
}

std::optional<WorkPlane> planeFromString(const QString& value)
{
    const QStringList parts = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() != 9)
        return std::nullopt;
    bool ok = true;
    double c[9];
    for (int i = 0; i < 9 && ok; ++i)
        c[i] = parts[i].toDouble(&ok);
    // Only accept non-degenerate direction vectors; gp_Dir throws on a
    // zero-magnitude vector, so guard before constructing.
    if (!ok || (c[3] * c[3] + c[4] * c[4] + c[5] * c[5]) <= 1e-18 ||
        (c[6] * c[6] + c[7] * c[7] + c[8] * c[8]) <= 1e-18)
        return std::nullopt;
    return WorkPlane{gp_Pnt(c[0], c[1], c[2]), gp_Dir(c[3], c[4], c[5]),
                     gp_Dir(c[6], c[7], c[8])};
}

// Issue #14 — a save must never lie about the container it writes.
//
// The bytes are a SQLite database whose application_id is 'VIKD', whatever the
// name says. Written as `travail.pcbdoc`, that file is a .vkd that no .PcbDoc
// reader can open, and the failure only surfaces at the NEXT open, phrased in
// the importer's vocabulary ("not an OLE2 compound document") — i.e. miles from
// the gesture that caused it. The name is therefore checked HERE, before
// sqlite3_open, so no file (not even an empty one) is created on refusal.
//
// A bare name (no suffix) promises nothing it cannot keep, so it is allowed:
// `open` dispatches it on CONTENT and reports `dispatch: "vkd"`.
QString nativeSaveRefusal(const QString& path)
{
    const QFileInfo fi(path);
    const QString suffix = fi.suffix();
    const QString suggested = fi.completeBaseName() + QStringLiteral(".vkd");
    return QStringLiteral(
               "refusing to save '%1': vikiCAD writes its native .vkd container "
               "(SQLite, application_id 'VIKD'), and '.%2' names another format — the "
               "file would be a .vkd that no .%2 reader can open. Name it '%3', or "
               "export: EXPORTPCBDOC <out.PcbDoc> writes an Altium board back, "
               "`export OUT.<ext>` writes STEP/DXF/STL/Gerber.")
        .arg(path, suffix, suggested);
}

} // namespace

bool NativeStore::savePathIsNative(const QString& path)
{
    const QString suffix = QFileInfo(path).suffix();
    return suffix.isEmpty() || suffix.compare(QLatin1String("vkd"), Qt::CaseInsensitive) == 0;
}

QString NativeStore::nativeSaveRefusalFor(const QString& path)
{
    return savePathIsNative(path) ? QString() : nativeSaveRefusal(path);
}

bool NativeStore::save(const Document& doc, const QString& path, QString& error)
{
    if (path.isEmpty()) {
        error = QStringLiteral("refusing to save: no file path");
        return false;
    }
    if (!savePathIsNative(path)) {
        error = nativeSaveRefusal(path);
        return false;
    }
    sqlite3* rawDb = nullptr;
    if (sqlite3_open(path.toUtf8().constData(), &rawDb) != SQLITE_OK) {
        error = QStringLiteral("cannot open %1").arg(path);
        sqlite3_close(rawDb);
        return false;
    }
    DbPtr db(rawDb);

    const QString pragmas =
        QStringLiteral("PRAGMA journal_mode=WAL;"
                       "PRAGMA application_id=%1;"
                       "PRAGMA user_version=%2;")
            .arg(kApplicationId)
            .arg(kSchemaVersion);
    if (!exec(db.get(), pragmas.toUtf8().constData(), error))
        return false;
    if (!exec(db.get(), kSchema, error))
        return false;
    // Saving over a file written before the layer-stack columns existed:
    // CREATE TABLE IF NOT EXISTS keeps the old shape, so upgrade in place.
    // Each ALTER fails harmlessly when the column is already there.
    {
        QString ignored;
        exec(db.get(),
             "ALTER TABLE layers ADD COLUMN alpha INTEGER NOT NULL DEFAULT 100;",
             ignored);
        exec(db.get(),
             "ALTER TABLE layers ADD COLUMN paint_rank INTEGER NOT NULL DEFAULT 0;",
             ignored);
        exec(db.get(),
             "ALTER TABLE layers ADD COLUMN gerber_role TEXT NOT NULL DEFAULT '';",
             ignored);
        exec(db.get(),
             "ALTER TABLE layers ADD COLUMN cam_meta TEXT NOT NULL DEFAULT '';",
             ignored);
        // The block tag bag (LIB-1): a footprint states its metadata there.
        exec(db.get(),
             "ALTER TABLE blocks ADD COLUMN meta TEXT NOT NULL DEFAULT '';",
             ignored);
    }
    if (!exec(db.get(), "BEGIN;", error))
        return false;

    // Full rewrite: simple and correct at this document scale.
    if (!exec(db.get(),
               "DELETE FROM meta; DELETE FROM layers; DELETE FROM entities; "
               "DELETE FROM dim_styles; DELETE FROM blocks; "
               "DELETE FROM layouts; DELETE FROM viewports; DELETE FROM params; "
               "DELETE FROM sketches; DELETE FROM sketch_members;",
               error))
        return false;

    sqlite3_stmt* stmt = nullptr;

    sqlite3_prepare_v2(db.get(), "INSERT INTO meta(key,value) VALUES(?,?);", -1, &stmt, nullptr);
    const auto putMeta = [&](const char* key, const QString& value) {
        sqlite3_reset(stmt);
        sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, value.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
    };
    putMeta("display_units",
            doc.displayUnits() == DisplayUnits::Inches ? QStringLiteral("in")
                                                       : QStringLiteral("mm"));
    putMeta("next_id", QString::number(doc.nextId()));
    putMeta("current_layer", QString::number(doc.currentLayer()));
    // Persist the current work plane as nine full-precision doubles.
    putMeta("workplane", planeToString(documentWorkplane(doc)));
    // The currently-open sketch survives save/load (0 = none).
    putMeta("active_sketch", QString::number(doc.activeSketch()));
    // A new typed document keeps its kind across save/load: a sheet or a board
    // with no entities yet is still that side when reopened.
    if (doc.hasDocKind())
        putMeta("doc_kind", doc.docKind());
    // The PCB design model (net classes + design rules) of an imported board:
    // one compact JSON object, so a saved .vkd carries the rules with the
    // drawing and PCBRULES / PCBDRC work on it without the .PcbDoc.
    // The import report travels with the drawing: `query --describe` answers
    // `unknownObjects` from it without re-importing the source file.
    if (doc.hasImportReport())
        putMeta("import_report",
                QString::fromUtf8(QJsonDocument(doc.importReport())
                                      .toJson(QJsonDocument::Compact)));
    if (doc.hasPcbDesign())
        putMeta("pcb_design",
                QString::fromUtf8(QJsonDocument(doc.pcbDesign()).toJson(QJsonDocument::Compact)));
    // The component table of an imported board (E2): the footprint of every
    // designator, which the entity tags do not carry. Travels with the drawing
    // so PCBINSPECT and the Properties dock still answer after a save/reload.
    if (doc.hasPcbComponents())
        putMeta("pcb_components",
                QString::fromUtf8(
                    QJsonDocument(doc.pcbComponents()).toJson(QJsonDocument::Compact)));
    // LIB-8 — the board itself: the outline ring a 3D substrate is extruded
    // from and the layer stack that gives it a thickness. Travels with the
    // drawing so PCB3D works on a board that no longer has its .PcbDoc beside
    // it (a .vkd moved to another machine), which is the whole point of
    // persisting it.
    if (doc.hasPcbBoard())
        putMeta("pcb_board",
                QString::fromUtf8(QJsonDocument(doc.pcbBoard()).toJson(QJsonDocument::Compact)));
    // The .PcbDoc this board was imported from: provenance for EXPORTPCBDOC,
    // which has to rewrite the container the document came out of.
    if (doc.hasPcbSource())
        putMeta("pcb_source", doc.pcbSource());
    // The title block of a schematic sheet: five strings + sheet n/N + page size.
    if (doc.hasSheetInfo())
        putMeta("sheet_info",
                QString::fromUtf8(QJsonDocument(doc.sheetInfo().toJson()).toJson(
                    QJsonDocument::Compact)));
    // The document's SAVED QUERIES (M4): the named filters travel with the
    // drawing, so a colleague opening the .vkd can replay them verbatim.
    if (doc.hasSavedQueries())
        putMeta("query_saved",
                QString::fromUtf8(QJsonDocument(doc.savedQueries()).toJson(
                    QJsonDocument::Compact)));
    sqlite3_finalize(stmt);

    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO sketches(id,name,plane,sort) VALUES(?,?,?,?);",
                       -1, &stmt, nullptr);
    {
        int ssort = 0;
        for (const SketchInfo& s : doc.sketches()) {
            const QByteArray plane = planeToString(s.plane).toUtf8();
            sqlite3_reset(stmt);
            sqlite3_bind_int64(stmt, 1, s.id);
            sqlite3_bind_text(stmt, 2, s.name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, plane.constData(), plane.size(), SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 4, ssort++);
            sqlite3_step(stmt);
        }
    }
    sqlite3_finalize(stmt);

    // Membership tags of LIVE entities only (stale tags of removed entities
    // are an in-session undo convenience, not document state).
    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO sketch_members(entity_id,sketch_id) VALUES(?,?);",
                       -1, &stmt, nullptr);
    for (const EntityId id : doc.drawOrder()) {
        const int64_t sk = doc.entitySketch(id);
        if (sk == 0)
            continue;
        sqlite3_reset(stmt);
        sqlite3_bind_int64(stmt, 1, id);
        sqlite3_bind_int64(stmt, 2, sk);
        sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);

    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO layers(id,name,color,visible,locked,printable,sort,"
                       "alpha,paint_rank,gerber_role,cam_meta) "
                       "VALUES(?,?,?,?,?,?,?,?,?,?,?);",
                       -1, &stmt, nullptr);
    int sort = 0;
    for (const Layer& l : doc.layers()) {
        // Compact JSON, empty string when the layer carries no CAM tables.
        const QByteArray camMeta =
            l.camMeta.isEmpty()
                ? QByteArray()
                : QJsonDocument(l.camMeta).toJson(QJsonDocument::Compact);
        sqlite3_reset(stmt);
        sqlite3_bind_int64(stmt, 1, l.id);
        sqlite3_bind_text(stmt, 2, l.name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, l.rgb);
        sqlite3_bind_int(stmt, 4, l.visible ? 1 : 0);
        sqlite3_bind_int(stmt, 5, l.locked ? 1 : 0);
        sqlite3_bind_int(stmt, 6, l.printable ? 1 : 0);
        sqlite3_bind_int(stmt, 7, sort++);
        sqlite3_bind_int(stmt, 8, l.alpha);
        sqlite3_bind_int(stmt, 9, l.rank);
        sqlite3_bind_text(stmt, 10, l.gerberRole.toUtf8().constData(), -1,
                          SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 11, camMeta.constData(), camMeta.size(),
                          SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            error = QString::fromUtf8(sqlite3_errmsg(db.get()));
            sqlite3_finalize(stmt);
            return false;
        }
    }
    sqlite3_finalize(stmt);

    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO layouts(id,name,paper_w,paper_h,sort) VALUES(?,?,?,?,?);",
                       -1, &stmt, nullptr);
    {
        int lsort = 0;
        for (const Layout& l : doc.layouts()) {
            sqlite3_reset(stmt);
            sqlite3_bind_int64(stmt, 1, l.id);
            sqlite3_bind_text(stmt, 2, l.name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_double(stmt, 3, l.paperW);
            sqlite3_bind_double(stmt, 4, l.paperH);
            sqlite3_bind_int(stmt, 5, lsort++);
            sqlite3_step(stmt);
        }
    }
    sqlite3_finalize(stmt);
    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO viewports(layout_id,x,y,w,h,center_x,center_y,scale) "
                       "VALUES(?,?,?,?,?,?,?,?);",
                       -1, &stmt, nullptr);
    for (const Layout& l : doc.layouts()) {
        for (const Viewport& vp : l.viewports) {
            sqlite3_reset(stmt);
            sqlite3_bind_int64(stmt, 1, l.id);
            sqlite3_bind_double(stmt, 2, vp.x);
            sqlite3_bind_double(stmt, 3, vp.y);
            sqlite3_bind_double(stmt, 4, vp.w);
            sqlite3_bind_double(stmt, 5, vp.h);
            sqlite3_bind_double(stmt, 6, vp.center.x);
            sqlite3_bind_double(stmt, 7, vp.center.y);
            sqlite3_bind_double(stmt, 8, vp.scale);
            sqlite3_step(stmt);
        }
    }
    sqlite3_finalize(stmt);

    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO blocks(id,name,base_x,base_y,meta) VALUES(?,?,?,?,?);", -1,
                       &stmt, nullptr);
    for (const auto& blk : doc.blocks()) {
        sqlite3_reset(stmt);
        sqlite3_bind_int64(stmt, 1, blk->id);
        sqlite3_bind_text(stmt, 2, blk->name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(stmt, 3, blk->basePoint.x);
        sqlite3_bind_double(stmt, 4, blk->basePoint.y);
        // The tag bag: written compact, and an empty bag stays an empty string
        // (a block without metadata saves byte-identically to what it was).
        const QByteArray meta = blk->meta.isEmpty()
            ? QByteArray()
            : QJsonDocument(blk->meta).toJson(QJsonDocument::Compact);
        sqlite3_bind_text(stmt, 5, meta.constData(), meta.size(), SQLITE_TRANSIENT);
        sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);

    sqlite3_prepare_v2(db.get(), "INSERT INTO dim_styles(name,data) VALUES(?,?);", -1,
                       &stmt, nullptr);
    for (const DimStyle& ds : doc.dimStyles()) {
        const QByteArray data =
            QJsonDocument(ds.toJson()).toJson(QJsonDocument::Compact);
        sqlite3_reset(stmt);
        sqlite3_bind_text(stmt, 1, ds.name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, data.constData(), data.size(), SQLITE_TRANSIENT);
        sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);

    sqlite3_prepare_v2(db.get(), "INSERT INTO params(name,expr,sort) VALUES(?,?,?);", -1,
                       &stmt, nullptr);
    {
        int psort = 0;
        for (const Param& pm : doc.params().params()) {
            sqlite3_reset(stmt);
            sqlite3_bind_text(stmt, 1, pm.name.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, pm.expr.toUtf8().constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 3, psort++);
            sqlite3_step(stmt);
        }
    }
    sqlite3_finalize(stmt);

    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO entities(id,owner_kind,owner_id,type,layer_id,sort,data) "
                       "VALUES(?,0,0,?,?,?,?);",
                       -1, &stmt, nullptr);
    sort = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QByteArray data =
            QJsonDocument(e->toJson()).toJson(QJsonDocument::Compact);
        sqlite3_reset(stmt);
        sqlite3_bind_int64(stmt, 1, id);
        sqlite3_bind_text(stmt, 2, e->typeName(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, e->layerId());
        sqlite3_bind_int(stmt, 4, sort++);
        sqlite3_bind_text(stmt, 5, data.constData(), data.size(), SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            error = QString::fromUtf8(sqlite3_errmsg(db.get()));
            sqlite3_finalize(stmt);
            return false;
        }
    }
    sqlite3_finalize(stmt);

    // Block definition entities: owner_kind=1, auto row ids.
    sqlite3_prepare_v2(db.get(),
                       "INSERT INTO entities(owner_kind,owner_id,type,layer_id,sort,data) "
                       "VALUES(1,?,?,?,?,?);",
                       -1, &stmt, nullptr);
    for (const auto& blk : doc.blocks()) {
        int bsort = 0;
        for (const auto& e : blk->entities) {
            const QByteArray data =
                QJsonDocument(e->toJson()).toJson(QJsonDocument::Compact);
            sqlite3_reset(stmt);
            sqlite3_bind_int64(stmt, 1, blk->id);
            sqlite3_bind_text(stmt, 2, e->typeName(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(stmt, 3, e->layerId());
            sqlite3_bind_int(stmt, 4, bsort++);
            sqlite3_bind_text(stmt, 5, data.constData(), data.size(), SQLITE_TRANSIENT);
            sqlite3_step(stmt);
        }
    }
    sqlite3_finalize(stmt);

    return exec(db.get(), "COMMIT;", error);
}

std::unique_ptr<Document> NativeStore::load(const QString& path, QString& error)
{
    sqlite3* rawDb = nullptr;
    if (sqlite3_open_v2(path.toUtf8().constData(), &rawDb, SQLITE_OPEN_READONLY, nullptr) !=
        SQLITE_OK) {
        error = QStringLiteral("cannot open %1").arg(path);
        sqlite3_close(rawDb);
        return nullptr;
    }
    DbPtr db(rawDb);

    auto doc = std::make_unique<Document>();
    doc->setFilePath(path);

    sqlite3_stmt* stmt = nullptr;
    int64_t activeSketch = 0; // applied after the sketch registry is restored

    if (sqlite3_prepare_v2(db.get(), "SELECT key,value FROM meta;", -1, &stmt, nullptr) ==
        SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString key = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
            const QString value = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
            if (key == QLatin1String("display_units"))
                doc->setDisplayUnits(value == QLatin1String("in") ? DisplayUnits::Inches
                                                                  : DisplayUnits::Millimeters);
            else if (key == QLatin1String("next_id"))
                doc->setNextId(value.toLongLong());
            else if (key == QLatin1String("current_layer"))
                doc->setCurrentLayer(value.toLongLong());
            else if (key == QLatin1String("workplane")) {
                if (const auto wp = planeFromString(value))
                    documentWorkplane(*doc) = *wp;
            }
            else if (key == QLatin1String("active_sketch"))
                activeSketch = value.toLongLong();
            else if (key == QLatin1String("doc_kind"))
                doc->setDocKind(value);
            else if (key == QLatin1String("import_report")) {
                const QJsonDocument jd = QJsonDocument::fromJson(value.toUtf8());
                if (jd.isObject())
                    doc->setImportReport(jd.object());
            } else if (key == QLatin1String("pcb_design")) {
                const QJsonDocument jd = QJsonDocument::fromJson(value.toUtf8());
                if (jd.isObject())
                    doc->setPcbDesign(jd.object());
            } else if (key == QLatin1String("pcb_source")) {
                doc->setPcbSource(value);
            } else if (key == QLatin1String("pcb_components")) {
                const QJsonDocument jd = QJsonDocument::fromJson(value.toUtf8());
                if (jd.isObject())
                    doc->setPcbComponents(jd.object());
            } else if (key == QLatin1String("pcb_board")) {
                const QJsonDocument jd = QJsonDocument::fromJson(value.toUtf8());
                if (jd.isObject())
                    doc->setPcbBoard(jd.object());
            } else if (key == QLatin1String("sheet_info")) {
                const QJsonDocument jd = QJsonDocument::fromJson(value.toUtf8());
                if (jd.isObject())
                    doc->setSheetInfo(SheetInfo::fromJson(jd.object()));
            } else if (key == QLatin1String("query_saved")) {
                const QJsonDocument jd = QJsonDocument::fromJson(value.toUtf8());
                if (jd.isObject())
                    doc->setSavedQueries(jd.object());
            }
        }
        sqlite3_finalize(stmt);
    }

    // Layer columns grew twice (G2 stack: alpha/paint_rank/gerber_role, then
    // G2 inspection: cam_meta). Try the newest SELECT first and degrade so
    // every earlier file still loads (missing columns keep their defaults).
    int layerColumnTier = 2; // 2 = +cam_meta, 1 = +stack columns, 0 = legacy
    if (sqlite3_prepare_v2(db.get(),
                           "SELECT id,name,color,visible,locked,printable,"
                           "alpha,paint_rank,gerber_role,cam_meta FROM layers "
                           "ORDER BY sort;",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        layerColumnTier = 1;
        stmt = nullptr;
        if (sqlite3_prepare_v2(db.get(),
                               "SELECT id,name,color,visible,locked,printable,"
                               "alpha,paint_rank,gerber_role FROM layers "
                               "ORDER BY sort;",
                               -1, &stmt, nullptr) != SQLITE_OK) {
            layerColumnTier = 0;
            stmt = nullptr;
            sqlite3_prepare_v2(db.get(),
                               "SELECT id,name,color,visible,locked,printable "
                               "FROM layers ORDER BY sort;",
                               -1, &stmt, nullptr);
        }
    }
    // Fab-kit documents live WITHOUT the default layer "0" (dropped by the
    // importer): when no id-0 row comes back, the constructor's default is
    // a ghost to drop after the entities are restored.
    bool sawLayerZeroRow = false;
    if (stmt) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            Layer l;
            l.id = sqlite3_column_int64(stmt, 0);
            l.name = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
            l.rgb = uint32_t(sqlite3_column_int64(stmt, 2));
            l.visible = sqlite3_column_int(stmt, 3) != 0;
            l.locked = sqlite3_column_int(stmt, 4) != 0;
            l.printable = sqlite3_column_int(stmt, 5) != 0;
            if (layerColumnTier >= 1) {
                l.alpha = std::clamp(sqlite3_column_int(stmt, 6), 0, 100);
                l.rank = sqlite3_column_int(stmt, 7);
                l.gerberRole = QString::fromUtf8(
                    reinterpret_cast<const char*>(sqlite3_column_text(stmt, 8)));
            }
            if (layerColumnTier >= 2) {
                const QByteArray raw(
                    reinterpret_cast<const char*>(sqlite3_column_text(stmt, 9)),
                    sqlite3_column_bytes(stmt, 9));
                if (!raw.isEmpty())
                    l.camMeta = QJsonDocument::fromJson(raw).object();
            }
            if (l.id == 0)
                sawLayerZeroRow = true;
            doc->restoreLayer(l);
        }
        sqlite3_finalize(stmt);
        stmt = nullptr;
    }

    if (sqlite3_prepare_v2(db.get(), "SELECT data FROM dim_styles;", -1, &stmt, nullptr) ==
        SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QByteArray data(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)),
                sqlite3_column_bytes(stmt, 0));
            doc->upsertDimStyle(
                DimStyle::fromJson(QJsonDocument::fromJson(data).object()));
        }
        sqlite3_finalize(stmt);
    }

    // params table may be absent in files written before this feature.
    if (sqlite3_prepare_v2(db.get(), "SELECT name,expr FROM params ORDER BY sort;", -1,
                           &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const QString name = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
            const QString expr = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
            doc->params().restore(name, expr);
        }
        sqlite3_finalize(stmt);
        doc->params().reevaluate();
    }

    // sketch tables may be absent in files written before this feature.
    if (sqlite3_prepare_v2(db.get(), "SELECT id,name,plane FROM sketches ORDER BY sort;",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            SketchInfo info;
            info.id = sqlite3_column_int64(stmt, 0);
            info.name = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
            if (const auto wp = planeFromString(QString::fromUtf8(
                    reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)))))
                info.plane = *wp;
            doc->restoreSketch(info);
        }
        sqlite3_finalize(stmt);
    }
    if (sqlite3_prepare_v2(db.get(), "SELECT entity_id,sketch_id FROM sketch_members;",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW)
            doc->setEntitySketch(sqlite3_column_int64(stmt, 0),
                                 sqlite3_column_int64(stmt, 1));
        sqlite3_finalize(stmt);
    }
    if (activeSketch != 0 && doc->sketchById(activeSketch))
        doc->setActiveSketch(activeSketch);

    if (sqlite3_prepare_v2(db.get(),
                           "SELECT id,name,paper_w,paper_h FROM layouts ORDER BY sort;", -1,
                           &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            Layout* l = doc->ensureLayout(QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1))));
            l->id = sqlite3_column_int64(stmt, 0);
            l->paperW = sqlite3_column_double(stmt, 2);
            l->paperH = sqlite3_column_double(stmt, 3);
        }
        sqlite3_finalize(stmt);
    }
    if (sqlite3_prepare_v2(db.get(),
                           "SELECT layout_id,x,y,w,h,center_x,center_y,scale FROM viewports;",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const int64_t lid = sqlite3_column_int64(stmt, 0);
            for (const Layout& cl : doc->layouts()) {
                if (cl.id == lid) {
                    Viewport vp;
                    vp.x = sqlite3_column_double(stmt, 1);
                    vp.y = sqlite3_column_double(stmt, 2);
                    vp.w = sqlite3_column_double(stmt, 3);
                    vp.h = sqlite3_column_double(stmt, 4);
                    vp.center = {sqlite3_column_double(stmt, 5),
                                 sqlite3_column_double(stmt, 6)};
                    vp.scale = sqlite3_column_double(stmt, 7);
                    const_cast<Layout&>(cl).viewports.push_back(vp);
                    break;
                }
            }
        }
        sqlite3_finalize(stmt);
    }

    // The blocks table gained a `meta` column (LIB-1, the block tag bag). Try the
    // newest shape first and degrade to the legacy one, the same way the layers
    // read does: a `.vkd` written before that column existed must still open.
    for (int tier = 1; tier >= 0; --tier) {
        const char* sql = tier == 1
            ? "SELECT id,name,base_x,base_y,meta FROM blocks ORDER BY id;"
            : "SELECT id,name,base_x,base_y FROM blocks ORDER BY id;";
        if (sqlite3_prepare_v2(db.get(), sql, -1, &stmt, nullptr) != SQLITE_OK)
            continue;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const int64_t bid = sqlite3_column_int64(stmt, 0);
            const QString name = QString::fromUtf8(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
            BlockDef* def = doc->createBlock(
                name, {sqlite3_column_double(stmt, 2), sqlite3_column_double(stmt, 3)});
            def->id = bid;
            if (tier == 1 && sqlite3_column_text(stmt, 4)) {
                const QByteArray meta(
                    reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4)),
                    sqlite3_column_bytes(stmt, 4));
                if (!meta.isEmpty())
                    def->meta = QJsonDocument::fromJson(meta).object();
            }
        }
        sqlite3_finalize(stmt);
        break;
    }

    if (sqlite3_prepare_v2(db.get(),
                           "SELECT owner_id,data FROM entities WHERE owner_kind=1 "
                           "ORDER BY sort;",
                           -1, &stmt, nullptr) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const int64_t bid = sqlite3_column_int64(stmt, 0);
            const QByteArray data(
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
                sqlite3_column_bytes(stmt, 1));
            auto entity = entityFromJson(QJsonDocument::fromJson(data).object());
            if (!entity)
                continue;
            for (const auto& blk : doc->blocks()) {
                if (blk->id == bid) {
                    const_cast<BlockDef*>(blk.get())->entities.push_back(std::move(entity));
                    break;
                }
            }
        }
        sqlite3_finalize(stmt);
    }

    if (sqlite3_prepare_v2(db.get(),
                           "SELECT id,data FROM entities WHERE owner_kind=0 ORDER BY sort;",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        error = QStringLiteral("not a VikiCAD file (no entities table): %1").arg(path);
        return nullptr;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const EntityId id = sqlite3_column_int64(stmt, 0);
        const QByteArray data(
            reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
            sqlite3_column_bytes(stmt, 1));
        const QJsonObject obj = QJsonDocument::fromJson(data).object();
        auto entity = entityFromJson(obj);
        if (entity)
            doc->restoreEntity(std::move(entity), id);
    }
    sqlite3_finalize(stmt);

    // Files saved without a layer-"0" row (fab-kit documents): the layer the
    // constructor pre-created is residue, not document state — drop it if
    // nothing ended up referencing it.
    if (!sawLayerZeroRow)
        doc->dropEmptyLayerZero();

    return doc;
}

} // namespace viki
