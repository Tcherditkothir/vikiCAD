#include "io/ZipArchive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <zlib.h>

#include <cstring>

// See io/ZipArchive.h for the contract. The layout read here is APPNOTE.TXT's:
// the END OF CENTRAL DIRECTORY record, then one CENTRAL DIRECTORY HEADER per
// entry, then each entry's LOCAL FILE HEADER followed by its data. The local
// header is read only to find where the data starts — its sizes may be zero
// when the entry was written with a data descriptor (flag bit 3), so the
// authoritative sizes and CRC are the ones the directory states.
namespace viki {
namespace io {
namespace {

constexpr quint32 kEndOfCentralDir = 0x06054b50u;
constexpr quint32 kCentralDirEntry = 0x02014b50u;
constexpr quint32 kLocalFileHeader = 0x04034b50u;

// A bounds-checked little-endian cursor over a byte array.
struct Cursor {
    const QByteArray& bytes;
    qsizetype pos = 0;
    bool ok = true;

    explicit Cursor(const QByteArray& b, qsizetype start = 0) : bytes(b), pos(start) {}

    bool need(qsizetype n) const { return ok && pos >= 0 && n >= 0 && pos + n <= bytes.size(); }
    void fail() { ok = false; }

    quint16 u16()
    {
        if (!need(2)) {
            fail();
            return 0;
        }
        const auto* p = reinterpret_cast<const unsigned char*>(bytes.constData() + pos);
        pos += 2;
        return quint16(p[0] | (p[1] << 8));
    }
    quint32 u32()
    {
        if (!need(4)) {
            fail();
            return 0;
        }
        const auto* p = reinterpret_cast<const unsigned char*>(bytes.constData() + pos);
        pos += 4;
        return quint32(p[0]) | (quint32(p[1]) << 8) | (quint32(p[2]) << 16) | (quint32(p[3]) << 24);
    }
    QByteArray take(qsizetype n)
    {
        if (!need(n)) {
            fail();
            return {};
        }
        const QByteArray out = bytes.mid(pos, n);
        pos += n;
        return out;
    }
    void skip(qsizetype n)
    {
        if (!need(n))
            fail();
        else
            pos += n;
    }
};

// A name that could escape the extraction folder is refused, not sanitised: a
// silent rewrite would put a file under a name the archive never stated.
bool safeEntryName(const QString& raw, QString& out, QString* why)
{
    QString name = raw;
    name.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (name.isEmpty()) {
        *why = QStringLiteral("an entry states an empty name");
        return false;
    }
    if (name.startsWith(QLatin1Char('/'))) {
        *why = QStringLiteral("entry '%1' states an absolute path").arg(raw);
        return false;
    }
    if (name.size() >= 2 && name.at(1) == QLatin1Char(':')) {
        *why = QStringLiteral("entry '%1' states a drive letter").arg(raw);
        return false;
    }
    const QStringList parts = name.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList kept;
    for (const QString& part : parts) {
        if (part == QLatin1String("."))
            continue;
        if (part == QLatin1String("..")) {
            *why = QStringLiteral("entry '%1' climbs out of the extraction folder").arg(raw);
            return false;
        }
        kept << part;
    }
    if (kept.isEmpty()) {
        *why = QStringLiteral("entry '%1' names no file").arg(raw);
        return false;
    }
    out = kept.join(QLatin1Char('/'));
    return true;
}

QString decodeName(const QByteArray& raw, bool utf8)
{
    return utf8 ? QString::fromUtf8(raw) : QString::fromLatin1(raw);
}

// Inflate a raw deflate stream (the ZIP method 8 has no zlib wrapper).
bool inflateRaw(const QByteArray& in, qsizetype expectedSize, QByteArray& out, QString* error)
{
    z_stream s{};
    if (inflateInit2(&s, -MAX_WBITS) != Z_OK) {
        *error = QStringLiteral("zlib could not be initialised");
        return false;
    }
    out.clear();
    out.reserve(expectedSize > 0 ? expectedSize : 4096);
    s.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.constData()));
    s.avail_in = uInt(in.size());
    QByteArray chunk(64 * 1024, Qt::Uninitialized);
    bool ok = true;
    while (true) {
        s.next_out = reinterpret_cast<Bytef*>(chunk.data());
        s.avail_out = uInt(chunk.size());
        const int rc = inflate(&s, Z_NO_FLUSH);
        const qsizetype produced = chunk.size() - qsizetype(s.avail_out);
        if (produced > 0)
            out.append(chunk.constData(), produced);
        if (rc == Z_STREAM_END)
            break;
        if (rc != Z_OK) {
            *error = QStringLiteral("the deflate stream is corrupt (zlib: %1)").arg(rc);
            ok = false;
            break;
        }
        if (produced == 0 && s.avail_in == 0) {
            *error = QStringLiteral("the deflate stream ends before its stated size");
            ok = false;
            break;
        }
    }
    inflateEnd(&s);
    return ok;
}

} // namespace

const ZipEntry* ZipArchive::find(const QString& name) const
{
    for (const ZipEntry& e : entries)
        if (e.name.compare(name, Qt::CaseInsensitive) == 0)
            return &e;
    return nullptr;
}

int ZipArchive::fileCount() const
{
    int n = 0;
    for (const ZipEntry& e : entries)
        if (!e.directory)
            ++n;
    return n;
}

qint64 ZipArchive::totalUncompressed() const
{
    qint64 n = 0;
    for (const ZipEntry& e : entries)
        if (!e.directory)
            n += qint64(e.uncompressedSize);
    return n;
}

ZipArchive readZipArchive(const QString& path)
{
    ZipArchive zip;
    zip.path = path;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        zip.error = QStringLiteral("cannot open '%1': %2").arg(path, f.errorString());
        return zip;
    }
    const QByteArray bytes = f.readAll();
    f.close();
    zip.bytes = bytes.size();
    if (bytes.size() < 22) {
        zip.error = QStringLiteral("'%1' is %2 byte(s) — too small to be a ZIP archive")
                        .arg(path)
                        .arg(bytes.size());
        return zip;
    }

    // The END OF CENTRAL DIRECTORY record is the last thing in the file, but a
    // trailing comment (up to 65 535 bytes) may follow it: scan back for it.
    const qsizetype searchFrom = qMax<qsizetype>(0, bytes.size() - 22 - 65535);
    qsizetype eocd = -1;
    for (qsizetype i = bytes.size() - 22; i >= searchFrom; --i) {
        Cursor c(bytes, i);
        if (c.u32() == kEndOfCentralDir) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        zip.error = QStringLiteral("'%1' states no ZIP end-of-central-directory record").arg(path);
        return zip;
    }

    Cursor c(bytes, eocd);
    c.u32(); // signature
    const quint16 disk = c.u16();
    const quint16 cdDisk = c.u16();
    const quint16 entriesOnDisk = c.u16();
    const quint16 totalEntries = c.u16();
    c.u32(); // central directory size
    const quint32 cdOffset = c.u32();
    if (!c.ok) {
        zip.error = QStringLiteral("'%1': the end-of-central-directory record is truncated")
                        .arg(path);
        return zip;
    }
    if (totalEntries == 0xFFFFu || entriesOnDisk == 0xFFFFu || cdOffset == 0xFFFFFFFFu) {
        zip.error = QStringLiteral(
            "'%1' is a ZIP64 archive (more than 65 535 entries or 4 GiB): this reader does "
            "not do ZIP64, and says so rather than guess");
        return zip;
    }
    if (disk != 0 || cdDisk != 0) {
        zip.error = QStringLiteral("'%1' is a spanned (multi-disk) archive: not read").arg(path);
        return zip;
    }

    Cursor e(bytes, cdOffset);
    for (quint16 i = 0; i < totalEntries; ++i) {
        const quint32 sig = e.u32();
        if (!e.ok || sig != kCentralDirEntry) {
            zip.error = QStringLiteral("'%1': central directory entry %2 is not a directory "
                                       "header (the archive is corrupt)")
                            .arg(path)
                            .arg(i);
            return zip;
        }
        e.u16(); // version made by
        e.u16(); // version needed
        const quint16 flags = e.u16();
        const quint16 method = e.u16();
        e.u16(); // modification time
        e.u16(); // modification date
        ZipEntry entry;
        entry.crc32 = e.u32();
        entry.compressedSize = e.u32();
        entry.uncompressedSize = e.u32();
        const quint16 nameLen = e.u16();
        const quint16 extraLen = e.u16();
        const quint16 commentLen = e.u16();
        e.u16(); // disk number start
        e.u16(); // internal attributes
        e.u32(); // external attributes
        entry.localOffset = e.u32();
        const QByteArray rawName = e.take(nameLen);
        e.skip(extraLen);
        e.skip(commentLen);
        if (!e.ok) {
            zip.error = QStringLiteral("'%1': central directory entry %2 is truncated")
                            .arg(path)
                            .arg(i);
            return zip;
        }
        entry.utf8 = (flags & 0x0800u) != 0;
        entry.method = method;
        entry.directory = rawName.endsWith('/');
        entry.name = decodeName(rawName, entry.utf8);
        if (flags & 0x0001u) {
            zip.error = QStringLiteral("'%1' states an encrypted entry ('%2'): not read")
                            .arg(path, entry.name);
            return zip;
        }
        if (entry.compressedSize == 0xFFFFFFFFu || entry.uncompressedSize == 0xFFFFFFFFu) {
            zip.error = QStringLiteral("'%1' entry '%2' uses a ZIP64 size: not read")
                            .arg(path, entry.name);
            return zip;
        }
        if (method != 0 && method != 8) {
            zip.error = QStringLiteral("'%1' entry '%2' uses compression method %3 (only stored "
                                       "and deflate are read)")
                            .arg(path, entry.name)
                            .arg(method);
            return zip;
        }
        zip.entries.push_back(std::move(entry));
    }
    zip.ok = true;
    return zip;
}

bool readZipEntry(const ZipArchive& archive, const ZipEntry& entry, QByteArray& out,
                  QString* error)
{
    out.clear();
    QFile f(archive.path);
    if (!f.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("cannot open '%1': %2").arg(archive.path, f.errorString());
        return false;
    }
    if (!f.seek(entry.localOffset)) {
        *error = QStringLiteral("'%1' entry '%2': local header offset %3 is past the end")
                     .arg(archive.path, entry.name)
                     .arg(entry.localOffset);
        return false;
    }
    const QByteArray local = f.read(30);
    Cursor h(local);
    if (h.u32() != kLocalFileHeader) {
        *error = QStringLiteral("'%1' entry '%2' states no local file header")
                     .arg(archive.path, entry.name);
        return false;
    }
    h.u16(); // version needed
    h.u16(); // flags — the directory's are authoritative
    h.u16(); // method
    h.u16(); // time
    h.u16(); // date
    h.u32(); // crc — from the directory
    h.u32(); // compressed size — from the directory (a data descriptor may zero it)
    h.u32(); // uncompressed size
    const quint16 nameLen = h.u16();
    const quint16 extraLen = h.u16();
    if (!h.ok) {
        *error = QStringLiteral("'%1' entry '%2': the local header is truncated")
                     .arg(archive.path, entry.name);
        return false;
    }
    const qint64 dataAt = qint64(entry.localOffset) + 30 + nameLen + extraLen;
    if (entry.compressedSize > quint64(std::numeric_limits<qint64>::max()) ||
        dataAt + qint64(entry.compressedSize) > archive.bytes) {
        *error = QStringLiteral("'%1' entry '%2': %3 byte(s) of data run past the end of the file")
                     .arg(archive.path, entry.name)
                     .arg(entry.compressedSize);
        return false;
    }
    if (!f.seek(dataAt)) {
        *error = QStringLiteral("'%1' entry '%2': cannot seek to the data").arg(archive.path,
                                                                                entry.name);
        return false;
    }
    const QByteArray raw = f.read(qint64(entry.compressedSize));
    f.close();
    if (quint64(raw.size()) != entry.compressedSize) {
        *error = QStringLiteral("'%1' entry '%2': %3 of %4 byte(s) could be read")
                     .arg(archive.path, entry.name)
                     .arg(raw.size())
                     .arg(entry.compressedSize);
        return false;
    }

    if (entry.method == 0) {
        out = raw;
    } else if (!inflateRaw(raw, qsizetype(entry.uncompressedSize), out, error)) {
        *error = QStringLiteral("'%1' entry '%2': %3").arg(archive.path, entry.name, *error);
        return false;
    }
    if (quint64(out.size()) != entry.uncompressedSize) {
        *error = QStringLiteral("'%1' entry '%2' states %3 byte(s) and yields %4")
                     .arg(archive.path, entry.name)
                     .arg(entry.uncompressedSize)
                     .arg(out.size());
        return false;
    }
    // THE CRC IS THE FORMAT'S OWN CHECK: a reader that skips it cannot tell a
    // good archive from a damaged one.
    const uLong crc = crc32(crc32(0L, Z_NULL, 0),
                            reinterpret_cast<const Bytef*>(out.constData()), uInt(out.size()));
    if (quint32(crc) != entry.crc32) {
        *error = QStringLiteral("'%1' entry '%2': CRC32 %3 in the file, %4 computed — the entry "
                                "is corrupt")
                     .arg(archive.path, entry.name)
                     .arg(entry.crc32, 8, 16, QLatin1Char('0'))
                     .arg(quint32(crc), 8, 16, QLatin1Char('0'));
        return false;
    }
    return true;
}

bool extractZipArchive(const ZipArchive& archive, const QString& folder, QStringList* written,
                       QString* error)
{
    if (!archive.ok) {
        *error = archive.error;
        return false;
    }
    QDir root(folder);
    if (!root.exists() && !QDir().mkpath(folder)) {
        *error = QStringLiteral("cannot create the folder '%1'").arg(folder);
        return false;
    }
    for (const ZipEntry& entry : archive.entries) {
        if (entry.directory)
            continue;
        QString relative;
        QString why;
        if (!safeEntryName(entry.name, relative, &why)) {
            *error = why;
            return false;
        }
        const QString target = root.filePath(relative);
        const QFileInfo info(target);
        if (!QDir().mkpath(info.absolutePath())) {
            *error = QStringLiteral("cannot create '%1'").arg(info.absolutePath());
            return false;
        }
        QByteArray bytes;
        if (!readZipEntry(archive, entry, bytes, error))
            return false;
        QFile out(target);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            *error = QStringLiteral("cannot write '%1': %2").arg(target, out.errorString());
            return false;
        }
        if (out.write(bytes) != bytes.size()) {
            *error = QStringLiteral("'%1' could not be written completely").arg(target);
            return false;
        }
        out.close();
        if (written)
            written->append(target);
    }
    return true;
}

} // namespace io
} // namespace viki
