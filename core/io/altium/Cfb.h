#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>

// MS-CFB (OLE2 compound document) reader, shared by the Altium importers.
//
// vikiCAD reads two Altium containers and both are MS-CFB:
//
//   .SchDoc  one stream "FileHeader" holding a flat run of property records;
//   .PcbDoc  one STORAGE per record type ("Nets6", "Pads6", "Tracks6", ...),
//            each holding a "Header" and a "Data" stream.
//
// The difference that matters is that a .PcbDoc repeats the stream name "Data"
// inside every storage, so a reader keyed by BARE stream name cannot tell
// Nets6/Data from Pads6/Data — the last one parsed wins and the board silently
// reads as empty. This reader walks the directory's red-black tree and keys
// every stream by its FULL PATH ("Nets6/Data", "FileHeader"), which is the name
// olefile reports and the only unambiguous one. The .SchDoc path keeps working
// unchanged because its stream lives at the root, so its path IS its name.
//
// Sizes measured here were checked byte-for-byte against olefile on the two
// reference boards (2026-11-29), stream by stream: Nets6 24 406,
// Components6 32 148, Pads6 75 359, Tracks6 42 660, Arcs6 1 495, Vias6 34 906,
// Fills6 0, Regions6 121 127, Polygons6 4 360, Texts6 24 996, Classes6 5 088.
namespace viki {
namespace altium {

quint16 rd16(const QByteArray& d, int o);
quint32 rd32(const QByteArray& d, int o);
quint64 rd64(const QByteArray& d, int o);

// Windows-1252 -> QString. The C1 range is remapped to its printable Unicode
// points; everything else is Latin-1. No QTextCodec, no ICU: the same bytes
// must read the same on every build.
QString cp1252(const QByteArray& b);

class Cfb {
public:
    // The 8-byte MS-CFB signature. Works on a partial buffer on purpose: a
    // caller sniffing a file only has to read 8 bytes.
    static bool looksLike(const QByteArray& d);

    // Parses the container and every stream. `error` names the reason on
    // failure (bad signature, short file, no directory, no root entry, empty
    // allocation table).
    bool open(const QByteArray& data, QString& error);

    bool contains(const QString& path) const { return m_streams.contains(path); }
    QByteArray stream(const QString& path) const { return m_streams.value(path); }
    // Every stream, full path, in the order the directory tree lists them.
    QStringList paths() const { return m_order; }

private:
    struct DirEntry {
        QString name;
        int type = 0;      // 0 unused, 1 storage, 2 stream, 5 root
        quint32 left = 0xFFFFFFFF;
        quint32 right = 0xFFFFFFFF;
        quint32 child = 0xFFFFFFFF;
        quint32 start = 0xFFFFFFFE;
        quint64 size = 0;
    };

    QByteArray sector(quint32 i) const;
    QVector<quint32> chain(quint32 start) const;
    QByteArray readStream(const DirEntry& e) const;
    // Depth-first walk of the directory tree (left, node, right), building
    // "Storage/Stream" paths. `seen` stops a malformed tree from looping.
    void walk(quint32 index, const QString& prefix, QVector<bool>& seen);

    QByteArray m_data;
    int m_secSize = 512;
    int m_miniSize = 64;
    quint32 m_cutoff = 4096;
    QVector<quint32> m_fat;
    QVector<quint32> m_miniFat;
    QByteArray m_miniStream;
    QHash<QString, QByteArray> m_streams;
    QStringList m_order;
    // Directory entries, only alive during open(): walk() needs random access
    // to the tree while it builds the paths.
    QVector<DirEntry> m_entries;
};

} // namespace altium
} // namespace viki
