# Patch 0007 — strip the NUL terminator a DWG "T" string counts in its length

**File:** `src/intern/dwgbuffer.cpp` (`dwgBuffer::get8bitStr`)

**Problem.** In DWG a `T` (8-bit, pre-2007) string is NUL-terminated **and its
length bytes include that terminator**. Stock `get8bitStr` returned the bytes
as-is, so every string read by the DWG reader (`getVariableText` → `getCP8Text`
→ `get8bitStr`) arrived with a trailing `'\0'`: layer names, block names,
texts, header variables.

The DXF reader is not affected (different path), and the R2007+ (`TU`) path was
not either — which is why this stayed invisible: vikiCAD's own native reader
handles AC1015, and no AC1018 file existed in the corpus until the DWG-C5
bench built one from `dxf2dwg --as r2004`. On that fixture the chain answered
`ok` (libdxfrw) and the **save then failed**:

```
E_SAVE: UNIQUE constraint failed: layers.name
```

because the document held both `0` and `0\0` and SQLite's TEXT comparison
treats them as the same value. The same NULs were visible in `DESCRIBE`
(`"layer 'CART\u0000'"`) and would have reached every consumer of a name.

**Fix.** Drop the trailing NUL run in `get8bitStr`, where the string is built.
A NUL is never payload in a DWG text field, so stripping it is safe for
writers that do *not* count the terminator (the loop then does nothing).

**Why here and not in the caller.** `vikiCAD` converts `std::string` to
`QString` at twelve call sites in its `DRW_Interface` builder (entity layer,
layer/block/dimension names, texts, XDATA). Sanitizing each one would leave the
next call site to forget it, and `dwgR` is the only consumer of this buffer
path.

**Tests.** `tests/test_dwg_corpus.cpp` (DWG-C5): the AC1018 row of the
per-version corpus imports **and saves** through `libdxfrw`, and the saved
`.vkd` reloads with three clean layer names (`0`, `MUR`, `COTE`) — no
`'\\0'`. Before the patch the case failed at the save with the `E_SAVE` above.
