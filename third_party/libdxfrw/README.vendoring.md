# Vendored libdxfrw

**Provenance:** LibreCAD fork of libdxfrw, extracted from the Ubuntu source
tarball `librecad_2.2.0.2.orig.tar.gz` (path `libraries/libdxfrw/src`),
downloaded 2026-07-07 from
http://archive.ubuntu.com/ubuntu/pool/universe/libr/librecad/
(GitHub was unreachable — IPv6-only network; the Ubuntu pool is the same code,
pinned to LibreCAD's 2.2.0.2 release).

Upstream: https://github.com/LibreCAD/libdxfrw — compare against it before
upgrading.

Built as static target `dxfrw` by the local `CMakeLists.txt`.

Local patches go in `patches/`, each one logged in `docs/DEVLOG.md`:
- 0001 — writeSpline: emit fit points (codes 11/21/31)
- 0002 — writeEntity: emit entity XDATA (sticky notes)
- 0003 — MTEXT: write the embedded object (group 101)
- 0004 — tolerate (and rejoin) raw newlines in ASCII DXF values
- 0005 — writeEntity: emit the owner handle (330)
- 0006 — MTEXT: write the direction vector (11/21/31)
- 0007 — DWG reader: strip the NUL terminator a "T" string counts in its length

The top-level build treats this directory as optional: if `src/` is missing,
VikiCAD compiles without DXF support (`VIKICAD_HAS_DXF=OFF`).
