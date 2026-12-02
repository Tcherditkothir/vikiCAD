#include "io/ComponentArchive.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>

#include "io/ZipArchive.h"
#include "io/altium/PcbLibBlock.h"
#include "io/altium/PcbLibIo.h"
#include "io/altium/SchLibIo.h"
#include "io/kicad/KicadModBlock.h"
#include "io/kicad/KicadModIo.h"
#include "io/kicad/KicadSymIo.h"
#include "pcb/FootprintLib.h"

namespace viki {
namespace io {
namespace {

struct FormatInfo {
    PackageFormat format;
    const char* token;
    const char* label;
};

// The ONE table: a format's token, its label, and (below) the extensions that
// classify it. An extension this table does not know is `Other` and is COUNTED,
// never dropped silently.
const FormatInfo kFormats[] = {
    {PackageFormat::AltiumFootprintLibrary, "pcblib", "Altium footprint library (.PcbLib)"},
    {PackageFormat::AltiumIntegratedLibrary, "intlib", "Altium integrated library (.IntLib)"},
    {PackageFormat::AltiumSymbolLibrary, "schlib", "Altium symbol library (.SchLib)"},
    {PackageFormat::AltiumBoard, "pcbdoc", "Altium board (.PcbDoc)"},
    {PackageFormat::AltiumSheet, "schdoc", "Altium schematic (.SchDoc)"},
    {PackageFormat::AltiumProject, "prjpcb", "Altium project (.PrjPcb)"},
    {PackageFormat::KicadFootprint, "kicad_mod", "KiCad footprint (.kicad_mod)"},
    {PackageFormat::KicadSymbol, "kicad_sym", "KiCad symbol library (.kicad_sym)"},
    {PackageFormat::KicadFootprintLegacy, "kicad_mod_legacy", "KiCad 5 footprint (.mod) — NOT read"},
    {PackageFormat::Step, "step", "STEP 3D model (.step/.stp)"},
    {PackageFormat::Stl, "stl", "STL 3D model (.stl)"},
    {PackageFormat::Wrl, "wrl", "VRML 3D model (.wrl)"},
    {PackageFormat::Pdf, "pdf", "PDF document (.pdf)"},
    {PackageFormat::Eagle, "eagle", "EAGLE library/board/schematic (.lbr/.brd/.sch)"},
    {PackageFormat::Other, "other", "other"},
};

PackageFormat classify(const QString& path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("pcblib"))
        return PackageFormat::AltiumFootprintLibrary;
    if (suffix == QLatin1String("intlib"))
        return PackageFormat::AltiumIntegratedLibrary;
    if (suffix == QLatin1String("schlib"))
        return PackageFormat::AltiumSymbolLibrary;
    if (suffix == QLatin1String("pcbdoc"))
        return PackageFormat::AltiumBoard;
    if (suffix == QLatin1String("schdoc"))
        return PackageFormat::AltiumSheet;
    if (suffix == QLatin1String("prjpcb"))
        return PackageFormat::AltiumProject;
    if (suffix == QLatin1String("kicad_mod"))
        return PackageFormat::KicadFootprint;
    if (suffix == QLatin1String("kicad_sym"))
        return PackageFormat::KicadSymbol;
    if (suffix == QLatin1String("mod"))
        return PackageFormat::KicadFootprintLegacy;
    // `.lib` is NOT classified: CADSTAR, PADS, EAGLE's own flows and KiCad 5 all
    // use it, and calling a CADSTAR parts file a "KiCad 5 symbol library" is a
    // claim the extension does not support (measured on the real SamacSys
    // archive: two `.lib` files, neither of them KiCad). It stays `Other`.
    if (suffix == QLatin1String("step") || suffix == QLatin1String("stp"))
        return PackageFormat::Step;
    if (suffix == QLatin1String("stl"))
        return PackageFormat::Stl;
    if (suffix == QLatin1String("wrl"))
        return PackageFormat::Wrl;
    if (suffix == QLatin1String("pdf"))
        return PackageFormat::Pdf;
    if (suffix == QLatin1String("lbr") || suffix == QLatin1String("brd")
        || suffix == QLatin1String("sch"))
        return PackageFormat::Eagle;
    return PackageFormat::Other;
}

bool isNoise(const QString& entryName)
{
    const QString base = QFileInfo(entryName).fileName();
    return base.isEmpty() || base == QLatin1String("__MACOSX")
        || base.startsWith(QLatin1String("._")) || base == QLatin1String(".DS_Store")
        || base == QLatin1String("Thumbs.db");
}

QString tempPackageFolder()
{
    const QString unique =
        QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    return QDir::tempPath() + QStringLiteral("/vikicad-import-%1").arg(unique);
}

QString readError(const QString& path)
{
    return QStringLiteral("cannot read '%1'").arg(path);
}

} // namespace

// --------------------------------------------------------------- the formats

QString packageFormatToken(PackageFormat f)
{
    for (const FormatInfo& i : kFormats)
        if (i.format == f)
            return QString::fromLatin1(i.token);
    return QStringLiteral("other");
}

QString packageFormatLabel(PackageFormat f)
{
    // fromUtf8, not fromLatin1: the labels carry an em dash, and a Latin-1 read
    // of its three UTF-8 bytes prints mojibake (the pitfall docs/LESSONS.md
    // records for QLatin1String on a UTF-8 literal).
    for (const FormatInfo& i : kFormats)
        if (i.format == f)
            return QString::fromUtf8(i.label);
    return QStringLiteral("other");
}

bool packageFormatIsAltiumFootprint(PackageFormat f)
{
    return f == PackageFormat::AltiumFootprintLibrary
        || f == PackageFormat::AltiumIntegratedLibrary;
}

bool packageFormatIsKicadFootprint(PackageFormat f)
{
    return f == PackageFormat::KicadFootprint;
}

// --------------------------------------------------------------- the package

Package::~Package()
{
    if (ownsFolder && !folder.isEmpty())
        QDir(folder).removeRecursively();
}

Package::Package(Package&& other) noexcept
    : ok(other.ok),
      error(std::move(other.error)),
      source(std::move(other.source)),
      zipped(other.zipped),
      bytes(other.bytes),
      folder(std::move(other.folder)),
      ownsFolder(other.ownsFolder),
      files(std::move(other.files)),
      warnings(std::move(other.warnings))
{
    other.ownsFolder = false; // the ownership moved with the folder
}

Package& Package::operator=(Package&& other) noexcept
{
    if (this != &other) {
        if (ownsFolder && !folder.isEmpty())
            QDir(folder).removeRecursively();
        ok = other.ok;
        error = std::move(other.error);
        source = std::move(other.source);
        zipped = other.zipped;
        bytes = other.bytes;
        folder = std::move(other.folder);
        ownsFolder = other.ownsFolder;
        files = std::move(other.files);
        warnings = std::move(other.warnings);
        other.ownsFolder = false;
    }
    return *this;
}

bool Package::has(PackageFormat f) const
{
    return std::any_of(files.begin(), files.end(),
                       [f](const PackageFile& file) { return file.format == f; });
}

int Package::count(PackageFormat f) const
{
    int n = 0;
    for (const PackageFile& file : files)
        if (file.format == f)
            ++n;
    return n;
}

std::vector<PackageFile> Package::filesOf(PackageFormat f) const
{
    std::vector<PackageFile> out;
    for (const PackageFile& file : files)
        if (file.format == f)
            out.push_back(file);
    return out;
}

QStringList Package::entryNamesOf(PackageFormat f) const
{
    QStringList out;
    for (const PackageFile& file : files)
        if (file.format == f)
            out << file.entryName;
    return out;
}

QStringList Package::inventoryLines() const
{
    QStringList lines;
    if (!ok) {
        lines << QStringLiteral("IMPORTLIB: REFUSED — %1").arg(error);
        return lines;
    }
    qint64 total = 0;
    for (const PackageFile& file : files)
        total += file.size;
    lines << QStringLiteral("  source: %1 — %2, %3 file(s), %4 byte(s)")
                 .arg(source, zipped ? QStringLiteral("ZIP archive") : QStringLiteral("folder"))
                 .arg(files.size())
                 .arg(total);
    // The formats present, in the table's order (deterministic), with counts.
    QStringList present;
    for (const FormatInfo& info : kFormats) {
        const int n = count(info.format);
        if (n > 0) {
            present << QStringLiteral("%1 %2 (%3)")
                           .arg(QString::fromUtf8(info.token))
                           .arg(n)
                           .arg(packageFormatLabel(info.format));
        }
    }
    if (!present.isEmpty())
        lines << QStringLiteral("  formats: %1").arg(present.join(QStringLiteral(" · ")));
    // The files that decide the import, named, in archive order.
    const auto listOf = [&](PackageFormat f, const char* label) {
        for (const PackageFile& file : filesOf(f)) {
            lines << QStringLiteral("  %1: '%2' (%3 byte(s))")
                         .arg(QString::fromLatin1(label), file.entryName)
                         .arg(file.size);
        }
    };
    listOf(PackageFormat::AltiumFootprintLibrary, "pcblib");
    listOf(PackageFormat::AltiumIntegratedLibrary, "intlib");
    listOf(PackageFormat::KicadFootprint, "kicad_mod");
    listOf(PackageFormat::AltiumSymbolLibrary, "schlib");
    listOf(PackageFormat::KicadSymbol, "kicad_sym");
    listOf(PackageFormat::Step, "step");
    listOf(PackageFormat::Pdf, "pdf");
    // What is present but not usable, COUNTED rather than ignored.
    for (PackageFormat f : {PackageFormat::KicadFootprintLegacy}) {
        const QStringList names = entryNamesOf(f);
        if (!names.isEmpty())
            lines << QStringLiteral("  note: %1 — %2 file(s), not read by this build: %3")
                         .arg(packageFormatLabel(f))
                         .arg(names.size())
                         .arg(names.join(QStringLiteral(", ")));
    }
    if (has(PackageFormat::Eagle))
        lines << QStringLiteral("  note: EAGLE content present (%1 file(s)) — no EAGLE "
                                "footprint reader in this build")
                     .arg(count(PackageFormat::Eagle));
    return lines;
}

Package openPackage(const QString& path)
{
    Package package;
    package.source = path;
    const QFileInfo info(path);
    if (!info.exists()) {
        package.error = QStringLiteral("'%1' does not exist").arg(path);
        return package;
    }

    if (info.isDir()) {
        package.folder = info.absoluteFilePath();
        package.ownsFolder = false;
        int skipped = 0;
        QDirIterator it(package.folder, QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
                        QDirIterator::Subdirectories);
        QStringList names;
        while (it.hasNext())
            names << it.next();
        names.sort();
        for (const QString& file : names) {
            const QString relative = QDir(package.folder).relativeFilePath(file);
            if (isNoise(relative)) {
                ++skipped;
                continue;
            }
            PackageFile entry;
            entry.path = file;
            entry.entryName = relative;
            entry.size = QFileInfo(file).size();
            entry.format = classify(file);
            package.bytes += entry.size;
            package.files.push_back(std::move(entry));
        }
        if (skipped > 0)
            package.warnings << QStringLiteral("%1 noise file(s) ignored (.DS_Store, __MACOSX, "
                                               "AppleDouble)")
                                    .arg(skipped);
        if (package.files.empty()) {
            package.error = QStringLiteral("the folder '%1' holds no file").arg(path);
            return package;
        }
        package.ok = true;
        return package;
    }

    // A FILE: is it a ZIP? Sniff the magic, not the extension — a vendor that
    // names its archive `.zip` (all of them do) and one that does not are the
    // same bytes.
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        package.error = QStringLiteral("cannot open '%1': %2").arg(path, f.errorString());
        return package;
    }
    const QByteArray magic = f.read(4);
    f.close();
    if (magic.size() < 4 || magic.at(0) != 'P' || magic.at(1) != 'K' || magic.at(2) != 3
        || magic.at(3) != 4) {
        package.error = QStringLiteral("'%1' is a file and not a ZIP archive (it does not start "
                                       "with a local file header) — IMPORTLIB takes a .zip or a "
                                       "folder")
                            .arg(path);
        return package;
    }

    const ZipArchive zip = readZipArchive(path);
    if (!zip.ok) {
        package.error = zip.error;
        return package;
    }
    package.zipped = true;
    package.bytes = QFileInfo(path).size();
    const QString folder = tempPackageFolder();
    if (!QDir().mkpath(folder)) {
        package.error = QStringLiteral("cannot create the temporary folder '%1'").arg(folder);
        return package;
    }
    package.folder = folder;
    package.ownsFolder = true;
    QStringList written;
    QString error;
    if (!extractZipArchive(zip, folder, &written, &error)) {
        package.error = error;
        return package;
    }
    package.warnings << zip.warnings;
    const QDir root(folder);
    for (const QString& file : written) {
        const QString relative = root.relativeFilePath(file);
        if (isNoise(relative))
            continue;
        PackageFile entry;
        entry.path = file;
        entry.entryName = relative;
        entry.size = QFileInfo(file).size();
        entry.format = classify(file);
        package.files.push_back(std::move(entry));
    }
    if (package.files.empty()) {
        package.error = QStringLiteral("the archive '%1' holds no usable file").arg(path);
        return package;
    }
    package.ok = true;
    return package;
}

// ----------------------------------------------------------------- the plan

QString packagePriorityText()
{
    return QStringLiteral("Altium .PcbLib/.IntLib first, KiCad .kicad_mod second (the vendor "
                          "generates the Altium library first; the KiCad one is a translation of "
                          "it, so when the two disagree the Altium one is the reference)");
}

PackagePlan planPackage(const Package& package)
{
    PackagePlan plan;
    if (!package.ok)
        return plan;

    // 1. ALTIUM FIRST. A `.PcbLib` IS the library; an `.IntLib` is a container
    //    that holds one (plus a `.SchLib`), so it is the same rank one step
    //    weaker — a package that ships both is read through the `.PcbLib`.
    if (package.has(PackageFormat::AltiumFootprintLibrary)) {
        plan.primaryFootprint = PackageFormat::AltiumFootprintLibrary;
        plan.primaryFootprints = package.filesOf(PackageFormat::AltiumFootprintLibrary);
    } else if (package.has(PackageFormat::AltiumIntegratedLibrary)) {
        plan.primaryFootprint = PackageFormat::AltiumIntegratedLibrary;
        plan.primaryFootprints = package.filesOf(PackageFormat::AltiumIntegratedLibrary);
    }

    // 2. KICAD SECOND. Present: it is read too and COMPARED to the Altium one.
    //    Alone: it is the source, and the entry will say the Altium twin is
    //    absent rather than pretending there was never one.
    if (package.has(PackageFormat::KicadFootprint)) {
        if (plan.hasFootprintSource()) {
            plan.twinFootprint = PackageFormat::KicadFootprint;
            plan.twinFootprints = package.filesOf(PackageFormat::KicadFootprint);
        } else {
            plan.primaryFootprint = PackageFormat::KicadFootprint;
            plan.primaryFootprints = package.filesOf(PackageFormat::KicadFootprint);
        }
    }

    // 3. THE SYMBOL, on the same rule (Altium first, KiCad second).
    if (package.has(PackageFormat::AltiumSymbolLibrary)) {
        plan.symbol = PackageFormat::AltiumSymbolLibrary;
        plan.symbols = package.filesOf(PackageFormat::AltiumSymbolLibrary);
    } else if (package.has(PackageFormat::KicadSymbol)) {
        plan.symbol = PackageFormat::KicadSymbol;
        plan.symbols = package.filesOf(PackageFormat::KicadSymbol);
    }

    plan.steps = package.filesOf(PackageFormat::Step);
    plan.pdfs = package.filesOf(PackageFormat::Pdf);

    // A KiCad-only package is imported AND named: the absence of the Altium
    // library is a fact the user has to see, not a silent fallback.
    if (plan.hasFootprintSource() && plan.primaryFootprint == PackageFormat::KicadFootprint) {
        plan.notes << QStringLiteral("no Altium footprint library (.PcbLib/.IntLib) in the "
                                     "package: the KiCad footprint is the source, and the entry "
                                     "is built from it alone");
    }
    if (!plan.hasFootprintSource()) {
        QStringList held;
        for (const PackageFile& f : package.files)
            if (f.format != PackageFormat::Other)
                held << packageFormatToken(f.format);
        held.removeDuplicates();
        plan.notes << QStringLiteral("no Altium footprint library (.PcbLib/.IntLib) and no KiCad "
                                     "footprint (.kicad_mod): nothing can be imported as a "
                                     "footprint (the package holds: %1)")
                          .arg(held.isEmpty() ? QStringLiteral("only unclassified files")
                                              : held.join(QStringLiteral(", ")));
    }
    if (plan.symbol == PackageFormat::Other)
        plan.notes << QStringLiteral("no symbol library (.SchLib/.kicad_sym): the entry will be "
                                     "footprint-only");
    if (plan.steps.empty())
        plan.notes << QStringLiteral("no STEP model (.step/.stp): the entry will carry no 3D body");
    if (plan.pdfs.empty())
        plan.notes << QStringLiteral("no PDF datasheet in the package");
    return plan;
}

// ------------------------------------------------------------- the readers

bool readFootprintSource(const QString& file, PackageFormat format,
                         std::vector<NativeFootprint>& out, QString* error)
{
    out.clear();
    if (packageFormatIsAltiumFootprint(format)) {
        const PcbLibLibrary lib = readPcbLib(file);
        if (!lib.ok) {
            *error = lib.error.isEmpty() ? readError(file) : lib.error;
            return false;
        }
        for (const PcbLibFootprint& fp : lib.footprints) {
            out.emplace_back();
            NativeFootprint& native = out.back();
            BlockDef block;
            const PcbLibBlockResult built = buildPcbLibBlock(fp, block);
            if (!built.ok) {
                *error = QStringLiteral("'%1', footprint '%2': %3")
                             .arg(file, fp.name, built.error);
                out.pop_back();
                return false;
            }
            native.block = std::move(block);
            native.name = fp.name;
            native.sourceFile = file;
            native.sourceFormat = packageFormatToken(format);
            native.pads = fp.padCount();
            native.notes = lib.warnings;
            native.notes << built.notes;
            native.statedModel = fp.models.empty() ? QString() : fp.models.front().name;
            if (!fp.models.empty()) {
                const PcbLibModel& m = fp.models.front();
                pcb::FootprintModelRef& ref = native.statedRef;
                ref.path = m.name;
                ref.offsetX = m.offset2d.x;
                ref.offsetY = m.offset2d.y;
                ref.offsetZ = m.dz;
                ref.rotateX = m.rotX;
                ref.rotateY = m.rotY;
                ref.rotateZ = m.rotZ;
                ref.rotate2d = m.rotation2d;
                ref.id = m.id;
                ref.modelType = m.modelType;
                ref.checksum = m.checksum;
                ref.source = QStringLiteral("pcblib");
                // The body can travel INSIDE an `.IntLib`; if it does, inflate it
                // here so the caller has bytes to write beside the `.vkd`. A
                // broken stream is named, never handed on as a truncated STEP.
                if (!m.body.isEmpty()) {
                    QByteArray bytes;
                    QString bodyError;
                    if (inflatePcbLibModelBody(m, bytes, &bodyError))
                        native.embeddedModelBytes = bytes;
                    else
                        native.notes << QStringLiteral("the embedded 3D body '%1' could not be "
                                                       "inflated: %2")
                                            .arg(m.name, bodyError);
                }
            }
        }
        return true;
    }
    if (packageFormatIsKicadFootprint(format)) {
        const KicadModFootprint fp = readKicadMod(file);
        if (!fp.ok) {
            *error = fp.error.isEmpty() ? readError(file) : fp.error;
            return false;
        }
        out.emplace_back();
        NativeFootprint& native = out.back();
        BlockDef block;
        const KicadModBlockResult built = buildKicadModBlock(fp, block);
        if (!built.ok) {
            *error = QStringLiteral("'%1': %2").arg(file, built.error);
            out.pop_back();
            return false;
        }
        native.block = std::move(block);
        native.name = fp.name;
        native.sourceFile = file;
        native.sourceFormat = packageFormatToken(format);
        native.pads = fp.padCount();
        native.statedModel = fp.models.empty() ? QString() : fp.models.front().path;
        if (!fp.models.empty()) {
            const KicadModModel& m = fp.models.front();
            pcb::FootprintModelRef& ref = native.statedRef;
            ref.path = m.path;
            ref.scaleX = m.scaleX;
            ref.scaleY = m.scaleY;
            ref.scaleZ = m.scaleZ;
            ref.offsetX = m.offsetX;
            ref.offsetY = m.offsetY;
            ref.offsetZ = m.offsetZ;
            ref.rotateX = m.rotateX;
            ref.rotateY = m.rotateY;
            ref.rotateZ = m.rotateZ;
            ref.source = QStringLiteral("kicad_mod");
        }
        native.notes = fp.warnings;
        native.notes << built.notes;
        return true;
    }
    *error = QStringLiteral("'%1': %2 is not a footprint source this reader knows")
                 .arg(file, packageFormatLabel(format));
    return false;
}

bool readSymbolSource(const QString& file, PackageFormat format, std::vector<NativeSymbol>& out,
                      QString* error, QStringList* notes)
{
    out.clear();
    if (format == PackageFormat::AltiumSymbolLibrary) {
        const altium::SchLibReadResult r = altium::readSchLib(file);
        if (!r.ok) {
            *error = r.error.isEmpty() ? readError(file) : r.error;
            return false;
        }
        for (const altium::SchLibSymbol& s : r.lib.symbols)
            out.push_back(nativeFromSchLib(s));
        if (notes) {
            *notes << r.lib.warnings;
            if (r.skipped > 0)
                *notes << QStringLiteral("%1 record(s) of a kind this reader does not model (%2)")
                              .arg(r.skipped)
                              .arg(r.skippedTypes.join(QStringLiteral(", ")));
        }
        return true;
    }
    if (format == PackageFormat::KicadSymbol) {
        const KicadSymReadResult r = readKicadSym(file);
        if (!r.ok) {
            *error = r.error.isEmpty() ? readError(file) : r.error;
            return false;
        }
        for (const KicadSymSymbol& s : r.lib.symbols)
            out.push_back(nativeFromKicadSym(s));
        if (notes) {
            *notes << r.lib.warnings;
            if (r.skipped > 0)
                *notes << QStringLiteral("%1 s-expression(s) of a kind this reader does not "
                                         "model (%2)")
                              .arg(r.skipped)
                              .arg(r.skippedTypes.join(QStringLiteral(", ")));
        }
        return true;
    }
    *error = QStringLiteral("'%1': %2 is not a symbol source this reader knows")
                 .arg(file, packageFormatLabel(format));
    return false;
}

// ------------------------------------------------------------ the comparison

FootprintComparison compareFootprints(const NativeFootprint& a, const NativeFootprint& b,
                                      double toleranceMm)
{
    FootprintComparison c;
    c.aName = a.name;
    c.bName = b.name;
    c.aFormat = a.sourceFormat;
    c.bFormat = b.sourceFormat;
    c.toleranceMm = toleranceMm;

    const std::vector<pcb::FootprintPad> padsA = pcb::readBlockPads(a.block);
    const std::vector<pcb::FootprintPad> padsB = pcb::readBlockPads(b.block);
    c.aPads = int(padsA.size());
    c.bPads = int(padsB.size());

    // By DESIGNATOR, never by index: the two formats state their pads in their
    // own order (measured on the real pair: Altium writes 4, 3, 2, 1).
    QMap<QString, const pcb::FootprintPad*> byA;
    for (const pcb::FootprintPad& p : padsA)
        if (!byA.contains(p.designator))
            byA.insert(p.designator, &p);
    QMap<QString, const pcb::FootprintPad*> byB;
    for (const pcb::FootprintPad& p : padsB)
        if (!byB.contains(p.designator))
            byB.insert(p.designator, &p);

    for (auto it = byA.constBegin(); it != byA.constEnd(); ++it) {
        const auto other = byB.constFind(it.key());
        if (other == byB.constEnd()) {
            c.onlyInA << it.key();
            continue;
        }
        ++c.shared;
        const pcb::FootprintPad& pa = *it.value();
        const pcb::FootprintPad& pb = *other.value();
        const double centre = std::hypot(pa.centre.x - pb.centre.x, pa.centre.y - pb.centre.y);
        // SIZES ARE COMPARED AS EXTENTS, not as the two numbers the source
        // states: an OVAL pad whose long axis is vertical is carried rotated (a
        // 90° rotation with the sides swapped — measured: (1.98, 3.23) reads as
        // (3.23, 1.98) through the Altium bridge), and comparing the raw pair
        // would report a 1.25 mm "disagreement" on two identical pads. What the
        // comparison is about is the copper each format covers.
        const auto extents = [](const pcb::FootprintPad& p, double& w, double& h) {
            const double r = p.rotationDeg * M_PI / 180.0;
            const double cs = std::abs(std::cos(r));
            const double sn = std::abs(std::sin(r));
            w = p.size.w * cs + p.size.h * sn;
            h = p.size.w * sn + p.size.h * cs;
        };
        double aw = 0.0, ah = 0.0, bw = 0.0, bh = 0.0;
        extents(pa, aw, ah);
        extents(pb, bw, bh);
        const double size = std::max(std::abs(aw - bw), std::abs(ah - bh));
        const double worst = std::max(centre, size);
        const double currentWorst = std::max(c.maxCentreDeltaMm, c.maxSizeDeltaMm);
        if (worst > currentWorst || c.worstPad.isEmpty()) {
            c.worstPad = it.key();
            c.worstAWidth = aw;
            c.worstAHeight = ah;
            c.worstBWidth = bw;
            c.worstBHeight = bh;
            c.worstCentreMm = centre;
        }
        c.maxCentreDeltaMm = std::max(c.maxCentreDeltaMm, centre);
        c.maxSizeDeltaMm = std::max(c.maxSizeDeltaMm, size);
    }
    for (auto it = byB.constBegin(); it != byB.constEnd(); ++it)
        if (!byA.contains(it.key()))
            c.onlyInB << it.key();
    return c;
}

} // namespace io
} // namespace viki
