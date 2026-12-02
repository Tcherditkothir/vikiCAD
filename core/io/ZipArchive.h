#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <vector>

// THE ZIP DOOR (card LIB-7): a component archive ships as a ZIP, and nothing in
// this repository could open one. This is a READER, deliberately small: the
// central directory, the two compression methods a ZIP of CAD files uses
// (stored and deflate — the same zlib the `.IntLib` reader already links), and
// the CRC32 the format states, so a truncated or corrupt entry is REFUSED BY
// NAME instead of being handed on as bytes.
//
// WHAT IT IS NOT: a ZIP writer, an encryption layer, a ZIP64 reader, or a
// multi-disk reader. Those are NAMED refusals (`encrypted`, `ZIP64`, `spanned`)
// rather than silent misreads — none of them occurs in the archives this
// repository imports, and a refusal that says which feature stopped it is worth
// more than a guess.
//
// ENTRY NAMES. A ZIP states whether its names are UTF-8 (`flags & 0x800`) or
// the legacy IBM code page 437. The first is read as UTF-8; the second is read
// as Latin-1, which is the same for every ASCII name (all of them here) and a
// declared approximation for the rest — an archive with an accented non-ASCII
// name is not something this reader claims to spell exactly.
//
// PATHS. An entry name is a path INSIDE the archive, and it is a path this
// reader will write on disk when it extracts: `..`, an absolute path, a drive
// letter and a backslash separator are all refused, so a hostile archive cannot
// write outside the folder it was told to use.
namespace viki {
namespace io {

struct ZipEntry {
    QString name;            // as the archive states it, '/' separators
    quint16 method = 0;      // 0 = stored, 8 = deflate
    quint32 crc32 = 0;
    quint64 compressedSize = 0;
    quint64 uncompressedSize = 0;
    quint32 localOffset = 0;
    bool directory = false;
    bool utf8 = false;
};

struct ZipArchive {
    bool ok = false;
    QString error;           // the NAMED refusal, when ok is false
    QString path;
    qint64 bytes = 0;
    std::vector<ZipEntry> entries;
    QStringList warnings;    // entries whose name could not be decoded, etc.

    const ZipEntry* find(const QString& name) const;
    int fileCount() const;
    qint64 totalUncompressed() const;
};

// The central directory, read and validated. This does NOT extract anything.
ZipArchive readZipArchive(const QString& path);

// One entry, decompressed and CRC-checked. False with a named reason on a
// method this reader does not implement, a corrupt stream, a size or CRC that
// disagrees with the directory.
bool readZipEntry(const ZipArchive& archive, const ZipEntry& entry, QByteArray& out,
                  QString* error);

// Every file entry under `folder` (created when needed). `written` receives the
// absolute paths, in archive order. All-or-nothing: an entry that fails stops
// the extraction with its reason, and the caller owns whatever was written.
bool extractZipArchive(const ZipArchive& archive, const QString& folder, QStringList* written,
                       QString* error);

} // namespace io
} // namespace viki
