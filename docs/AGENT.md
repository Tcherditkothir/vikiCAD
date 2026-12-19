# AGENT.md — Driving VikiCAD headlessly

The complete guide for an AI agent (or any script) that drives VikiCAD
without a mouse. Every example below was executed verbatim against the
build in `build/debug` before being written down; outputs shown are real.

Conventions used throughout:

```sh
cd /path/to/vikicad                       # the repo root
CLI=$PWD/build/debug/cli/vikicad-cli
cd "$(mktemp -d)"                         # keep artifacts out of the repo
```

All CLI output is exactly one JSON object per invocation on stdout:
`{"ok":true,"result":{...}}` or `{"ok":false,"error":{"code","message"}}`.
Exit code is 0 on ok, 1 on error. Geometry is **millimetres everywhere**.

---

## 1. The two channels

### 1a. Offline CLI — batch work on `.vkd` files, no GUI needed

| Verb | One-line example |
|---|---|
| `new` | `$CLI new --exec "RECT 0,0 40,30" --exec "EXTRUDE 10 1" --save-as part.vkd` |
| `open` | `$CLI open part.vkd --exec "INSPECT 2 All"` — add `--save` / `--save-as out.vkd` to persist. **`open` dispatches by extension exactly like the GUI's File>Open** (`.vkd` natively; `.dxf` `.dwg` `.step` `.igs` `.stl`; EAGLE `.brd`/`.sch`/`.lbr`; Altium `.SchDoc`; a Gerber kit directory or a lone fab
file), so `open file.stl` works wherever `import file.stl` did — it is the same import behind the same routing. The reply carries a `dispatch` field naming the arm taken (`vkd` `dxf` `dwg` `step` `iges` `stl` `eagle` `schdoc` `gerberkit`) plus the `import` verb's counters (`solids` `triangles` `imported` `skipped` `files` `entities` `layers`…). An imported document needs `--save-as` — a bare `--save` is refused, because it would overwrite the SOURCE file with a `.vkd` payload |
| `query` | `$CLI query part.vkd --entities --bounds` (also `--layers --notes --blocks --layouts --describe --digest`) — `--digest` is the document's IDENTITY (sha256 of every entity in draw order, the state a save/undo round-trip is judged on; the `.vkd` container's own sha256 cannot say that) |
| `export` | `$CLI export part.vkd part.step` (extension picks the format: `.dxf` `.pdf` `.step` `.stl` `.obj`, fab extensions `.gtl`...`.gko`/`.gbr`/`.txt` for one layer — §7d; a DIRECTORY target exports the whole Gerber kit) |
| `import` | `$CLI import drawing.dxf --save-as drawing.vkd` (also `.dwg`, `.step` and `.stl`) |
| script | `$CLI new --run script.vks --save-as out.vkd` — a `.vks` file, one input line per row (AutoCAD `.scr` semantics) |
| `anim` | `$CLI anim render --pose p.json --avatar a.json --out DIR` — animated GLB + transparent looping WebP of a kinematic chain (§8; CLI-native, not a CommandProcessor command) |

**`--save` / `--save-as` obey the same format rule as `connect save`** (issue
#14): the target must be `.vkd` (any case) or bare — a `.PcbDoc`/`.step`/`.dxf`
name is refused with `E_SAVE` BEFORE anything is written, and the message names
the `.vkd` name to use and the export verb that actually produces that format.
A successful save carries `format:"vkd"` in its result, so no script has to
infer the container from the extension it typed.

`--exec` runs ONE complete command per flag, in order, left to right; the
first failure aborts with `E_EXEC` (the message names the failing line).
A `;` inside one `--exec` value separates complete commands —
`--exec "RECT 0,0 40,30; EXTRUDE 10 1"` runs both, still first-failure
aborts. **One invocation = one document**: every `new`/`open` process
starts from a FRESH in-memory document, so state (an open sketch, the
selection, ids just created) never carries across invocations — put the
WHOLE sequence in one call (chain `--exec` flags, `;`-separate them, or
use `--run script.vks`). When you forget, errors say so: `SKETCH CLOSE`
after a sketch was opened in an EARLIER invocation answers "no sketch is
open — each CLI invocation starts from a fresh document...". `--run`
feeds a script file where a command may span several lines (see §2 on
when you need that).

### 1b. Live IPC — drive the running GUI over the `vikicad` local socket

Start the GUI (from an agent sandbox, ALWAYS as a systemd user unit —
anything else gets reaped with the sandbox):

```sh
systemd-run --user --unit=vikicad-gui --collect \
    --setenv=QT_QPA_PLATFORM=xcb ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    /path/to/vikicad/build/debug/gui/vikicad
# when done:  systemctl --user stop vikicad-gui
```

The socket is named `vikicad` by default and **`VIKICAD_SOCKET` overrides it on
both sides** (GUI and `connect`). Give a run its own name whenever a human may
have VikiCAD open — otherwise your `connect` calls drive THEIR window and their
document (measured accident, LESSONS 2026-11-29). `scripts/gui-smoke.sh` does
this per run and additionally refuses to start unless the socket belongs to its
own unit's MainPID. A second instance never displaces a live one: it declines
to listen and says so in the command bar.

| Method | One-line example | Effect |
|---|---|---|
| `ping` | `$CLI connect ping` | `{"pong":true}` — poll this after starting the unit |
| `exec` | `$CLI connect exec "CIRCLE 50,50 10"` | run any command; result carries `messages` |
| `new` | `$CLI connect new schematic` · `connect new pcb` | File > New Schematic / New PCB without a mouse: an EMPTY typed document in a NEW TAB (t_839cde4f). Reply: `mode`, `label`, `tab`, `entityCount`, `documentDigest`, `message`. `new --kind schematic|pcb` is the offline twin; both call the same `newDocument()` + `newDocumentTab()`. An unknown kind is a named error (`expected schematic or pcb`) and adds no tab. Without `--kind` the CLI still answers `mode:"drawing"` / `DESSIN` |
| `query` | `$CLI connect query bounds` | kinds: `entities` (default), `layers`, `bounds`, `notes`, `blocks`, `layouts`, `describe` (§4), `ui`, `view`, `digest`, `openDialog`. `openDialog` (also published inside `query ui` as `openDialog`, and reachable as `query ui.openDialog`) is the file-dialog state File > Open would use NOW — `{kind, startDir, lastDir, docDir, recentDir, recentDirs, places:[{label,path,role}], lastDirs}` (t_a27ebb22, §1b.2). `view` publishes the world->screen mapping (`canvas{x,y,w,h}` in GLOBAL pixels, `center`, `pixels_per_mm`) — a headless driver clicks by world point instead of guessing pixels; `digest` is the document's identity (same value as `query FILE --digest`). `ui` also publishes `mode{doc,label,view,companion}` (the chip's own source), `windowTitle`, `tabs` and `modeChipRect` — a harness reads the mode and the title without a window-manager decoration |
| `open` | `$CLI connect open part.vkd` | File>Open dispatch by extension: `.vkd` `.dxf` `.dwg` `.step` `.igs` `.stl`, EAGLE `.brd`/`.sch`/`.lbr`, Altium `.SchDoc`; Gerber kit dir or lone fab file too. **Each open lands in a NEW document tab** (t_f8cdf536): the document already open stays open — see `tab` for the tab surface. **Several paths in a row are routed by CONTENT, never by cardinality** (t_bd5a0302): if EVERY member is a directory or sniffs as Gerber/Excellon, the selection is ONE kit `connect open A.GTL B.GBL` (`"paths":[...]`) — one layer per file, one undo; otherwise it is **one tab per document**, in selection order (`connect open board.vkd sheet.SchDoc` -> 2 tabs), and a member that cannot be opened is REFUSED BY NAME in the command bar while the others still open (`! unsupported file type: …`, also on the status bar) — never a modal that cancels the lot (the modal raised over the file picker's event loop is what took the process down, coredump 3246119). Two DOCUMENTS used to be sent to the Gerber kit importer purely because there were two of them. Importer warnings (e.g. valid-but-empty fab file) come back in the reply's `warnings` array, and a refusal comes back with the importer's own reason. **The reply only travels once the whole file finished loading** — on heavy documents raise the wait window first (see §1c below). The offline `open` verb takes the SAME routing (issue #11), so both channels accept the same files |
| `tab` | `$CLI connect tab list` · `tab open FILE` · `tab activate N` · `tab close [N]` | the DOCUMENT TABS, without a mouse (t_f8cdf536). `list` returns `tabs:[{index,active,path,title,modified,mode}]` + `active`; `open FILE` is `open` with a tab-shaped reply; `activate N` switches and answers with the tab's `selection` and `view` (the centre and px/mm it came back with — a restored framing is a measured claim); `close [N]` (default: the active tab) applies the SAME unsaved-changes guard as File>Open, and **over IPC it never prompts**: a modified tab is REFUSED with `tab N (name) has unsaved changes` and nothing is discarded. Closing the last tab leaves a fresh empty document (a window always has one). `query ui` publishes the same `tabs` list, `activeTab`, `tabBarVisible`, and `tabKeys` (`{doc.tab.next, doc.tab.prev, doc.tab.close}` read from `core/cmd/Keymap.cpp`: Ctrl+Tab / Ctrl+Shift+Tab / Ctrl+F4) |
| `drop` | `$CLI connect drop part.vkd` | the file-manager DRAG-AND-DROP, without a mouse (t_59a9787d): the same path list `dropEvent` receives. **ONE file that is the OTHER side of the open document opens the companion pane** (a sheet dropped on a board, `query ui` -> `mode.companion.open/side/path`) instead of replacing it; anything else REPLACES the document behind the same unsaved-changes guard File>Open uses — and a SELECTION is routed by content exactly like `open` (t_bd5a0302): every member fab -> ONE kit (one layer per file, replacing the active document); otherwise the FIRST document replaces and the rest open as tabs, a refused member is named in the command bar and never cancels the drop. The reply carries the verbatim command-bar line in `message` (`drop: N fichier(s) → …`) and the new entity count; a refusal comes back as an `error` whose message is the reason (`not a VikiCAD file …`, `the open document has unsaved changes`) — the command bar always names it too. The window also accepts real drags: `setAcceptDrops(true)` + `dragEnter/dragMove/dropEvent`, the drag gate being loadFile()'s extension table (a payload with nothing openable is ignored, so the cursor says "no") |
| `save` | `$CLI connect save out.vkd` | save the live document. **The name must SAY what is written**: `.vkd` (any case) or no suffix at all. The container is always SQLite `'VIKD'`, so any other extension is REFUSED before the file is opened (`{"ok":false,"error":…}` naming the container, the extension and the cure) — issue #14: `connect save travail.pcbdoc` used to write a `.vkd` under that name and answer `ok:true`, and only the next open said "*not an OLE2 compound document*". A success replies `savedTo` **and** `format:"vkd"`. Want an Altium board back: `EXPORTPCBDOC` (§7g). Want STEP/DXF/STL/Gerber: `export` |
| `export` | `$CLI connect export out.step` | File>Export by extension: `.step` `.dxf` `.stl` `.obj`, fab extensions (one layer, optional layer-name arg), directory = Gerber kit (§7d) |
| `screenshot` | `$CLI connect screenshot shot.png` | 2D canvas grab, or the OCCT framebuffer when in 3D. Add `clean` (`… screenshot shot.png clean`) for the 2D document WITHOUT overlays (grid/UCS/crosshair) — image-diff friendly, works even while the 3D view is up |
| `view3d` | `$CLI connect view3d on` | toggle the 3D view (`on`/`off`); returns `is3d` |
| `viewdir` | `$CLI connect viewdir FRONT` | aim the 3D camera along `TOP BOTTOM FRONT BACK LEFT RIGHT ISO` and refit the scene (3D view only — §5a) |
| `pick3d` | `$CLI connect pick3d 400 300` | click at physical view pixels; no coords = view centre; returns e.g. `"picked face 2 of solid #3"` |
| `sketchface` | `$CLI connect sketchface` | start a sketch on the currently selected face (pick3d a face first) |
| `insertstep` | `$CLI connect insertstep other.step` | additive STEP **or STL** import as an assembly component (the verb name predates STL). The reply names every inserted solid: `inserted[{id,name,triangles}]` + `triangles` total — the mesh triangle count is your MESH2SOLID cost estimate (sewing ≈ one face per triangle, 20k cap); the 3D refresh runs AFTER the reply (deferred, coalesced — issue #7). A heavy mesh may still need a raised wait window (§1c) or the offline `import` |
| `anim` | `$CLI connect anim load pose.json avatar.json [chain.json]` | drive the Timeline dock: `load` (chain resolves like §8 unless given), `frame N` (scrub), `play` / `stop`, `clear`, `status` (JSON state: loaded/frames/frame/playing/keyframes) |
| `passerelle` | `$CLI connect passerelle [show] [context] [transport hermes\|endpoint] [profile NAME] [session NAME] [base-url URL] [model NAME] [api-key-env VAR] [context on\|off] [new-session] [fake] [capture PATH] [send TEXT...]` | drive the « Passerelle » agent dock (t_45cbcfde) through the SAME slots its widgets call and return its own state (`passerelle`). `context` builds and returns the LIVE context block (title, tabs, active document `mode`/entities/digest, selection, view, last 20 command-bar lines, `VIKICAD_SOCKET` name, `vikicad-cli` path, GitHub target). `fake` installs an in-process echo backend (no `hermes` process, no network, no `gh`) so a harness proves the wiring. `query ui.passerelle` publishes the same state (transport, profile/session or baseUrl/model/`apiKeyEnv` + `apiKeyPresent` — never the key value —, `running`/`status`/`elapsedMs`, transcript, `contextPreview`, `lastIssueUrl`, plus t_7076f11d `visible` — the dock strip's current tab is Passerelle — and `action` = the status-bar button's `{label,visible}`). Preferences live in `~/.config/VikiCAD/passerelle.json` (`VIKICAD_PASSERELLE_PREFS` overrides for harnesses). Offline failures are NAMED in the status (`profil inconnu`, `hermes absent du PATH`, `hermes code de sortie N`, `clé d'environnement absente: VAR`, `HTTP N`, `endpoint injoignable`) with no modal and no blocking of the GUI thread; the message stays in the transcript and `resend` / the Réessayer button retries it |

Everything registered in the single CommandProcessor is available through
BOTH channels — a command that works in `--exec` works in `connect exec`
and in the GUI command line, unchanged.

**A dialog is a SHELL, never a capability.** Every menu entry is a thin
wrapper over a routine the two channels already reach; the dialog picks paths
and nothing else. "Open several Gerbers at once" is therefore not a
GUI-automation problem: it is `open A.GTL B.GBL`, `import A.GTL B.GBL
--save-as OUT.vkd`, or IPC `open` with `"paths":[...]` — one layer per file,
one transaction. When a capability is added, its headless twin is expected in
the same commit (issue #11 made that a rule for file routing).

The WIDGETS are deliberately not drivable: no verb clicks a button or fills a
dialog, and `scripts/gui-smoke.sh` drives state through
`exec`/`open`/`query`/`screenshot`. What that leaves untested is only the
wiring — that File>Open still asks for a multi-selection and hands it to
`MainWindow::openPaths()`. Dialogs and their twins:

| Dialog | Headless twin |
|---|---|
| File > New Schematic / New PCB (t_839cde4f) | `new --kind schematic` or `new --kind pcb` · `connect new schematic` or `connect new pcb` — same empty typed document, same `mode` reply; opens a NEW TAB, never replaces the current one. `Ctrl+N` / no `--kind` remains `DESSIN` |
| File > Open (one file, a DOCUMENT multi-selection, or a fab multi-selection) | `open PATH...` / `connect open PATH...` — routed by content (t_bd5a0302). The FILE DIALOG's own state (start folder + places) is published by `query ui.openDialog` / `query openDialog` (§1b.2) |
| Drag a file (or a selection) from the file manager onto the window | `connect drop PATH...` — same routing, same companion rule, same guard; the drop itself is proven by `tests/gui/test_drop.cpp` (posted `QDropEvent`s) and `scripts/gui-drop-proof.sh` (IPC on the real S5M0 sheet/kit) |
| File > Open Gerber kit… | `open DIR` / `connect open DIR` |
| File > Import DXF/DWG…, Import EAGLE… | `open FILE.ext` (dispatch by extension) |
| File > Insert STEP/STL as component… | `connect insertstep FILE` |
| File > Export…, Export > Gerber kit (directory)… | `export FILE.vkd OUT.ext` / `connect export OUT.ext [layer]` / a directory target exports the whole kit |
| File > Save / Save As… | `connect save OUT.vkd` / `--save-as`. Save is the NATIVE store only: the dialog's non-`.vkd` filters call the export path (a STEP/DXF/STL choice exports and leaves the working file alone), and an IPC/CLI save to another extension is refused (issue #14) |
| View > Board view, Zoom… | `connect exec "BOARDVIEW TOP"`, `ZOOM …` |
| View > Passerelle (Ctrl+Shift+P), bouton « Passerelle » de la barre d'état, commande `PASSERELLE` | `connect exec "PASSERELLE"` — même slot (`MainWindow::showPasserelleDock`, show + raise) que le bouton et le menu ; `query ui.passerelle.visible` dit si le dock est au premier plan (`action.label`/`action.visible` = le bouton de la barre d'état) |
| File > Preferences… | **no command**: the dialog writes `~/.config/VikiCAD/prefs.json` and `shortcuts.json`, which an agent edits directly (applied at the next start) |
| Route (menu), every keyboard shortcut | `KEYS` lists the table, `KEYS <action>` one row; the file is `~/(config)/VikiCAD/keymap.json`, re-read with `KEYS RELOAD` |

#### 1b.2 File dialogs — start folder, places sidebar, remembered folders (t_a27ebb22)

Every file picker in the window (File > Open, Import DXF/DWG, Import EAGLE,
Open Gerber kit, Save As, Export / Gerber kit dir / layer file, Insert STEP,
View > Open the other side, Timeline pose/avatar/export) is built by
`gui/FileDialog.{h,cpp}` (`runFileDialog()`):

- **Start folder** — `core/io/DialogDirs.{h,cpp}` `resolveDialogStartDir()`, in
  this order: (a) folder of the active document when it has a path; (b) folder
  of the most recent EXISTING `recent.json` entry (a vanished entry is skipped,
  a directory entry — Gerber kit — is its own folder); (c) the last folder
  ACCEPTED for THIS dialog kind; (d) `$HOME`. **Never the process cwd.**
- **Remembered folders** — `~/.config/VikiCAD/dialogdirs.json`
  (`$VIKICAD_DIALOG_DIRS` overrides for harnesses):
  `{version, lastDirs:{open, import_dxf, import_eagle, gerber_kit, save_as,
  export, insert_step, companion, timeline_pose, timeline_avatar,
  timeline_export}, recentDirs:[… ≤ 8]}`. The accepted folder is written on
  accept (never on cancel).
- **Places sidebar** — readable labels painted by a delegate over Qt's own
  `QUrlModel` (navigation unchanged): the mounted volumes under `/mnt` via
  `QStorageInfo::displayName()` (`LSB — /mnt/ssd120`, `MODELS — /mnt/models`,
  `Media_and_Games_SSD — /mnt/models489`, `ssd240-data — /mnt/ssd240-data`),
  `Accueil — /home/lex`, `Document — <tail>` for the open document, and
  `Dernier dossier — <tail>` for the MRU visited folders (full path in the
  tooltip and in `places[].path`).
- **Path entry** — a visible `Aller au chemin… (Ctrl+L)` button (and the
  `Ctrl+L` chord) focuses the path entry pre-filled with the current folder.
- **Look** — `gui/Theme.cpp` dark rules for `QFileDialog` (sidebar, items,
  selection, headers, splitter, path entry); the Name column is 300 px wide and
  the Date Modified column stretches.
- **IPC state** — `query ui.openDialog` (or `query openDialog`) →
  `{kind, startDir, lastDir, docDir, recentDir, recentDirs,
  places:[{label,path,role}], lastDirs}`. No modal needed to read it.
- **Isolation** — every GUI test binary redirects `VIKICAD_RECENT` and
  `VIKICAD_DIALOG_DIRS` to a temp dir (`tests/gui/TestIsolation.h`), and
  `scripts/gui-smoke.sh` passes its own both to the systemd unit; no test or
  harness writes `~/.config/VikiCAD/recent.json`. `vikicad-cli recent
  list|clear|forget SUBSTRING` edits the store through its own code.

#### 1b.1 Passerelle — the agent dock (`t_45cbcfde`)

The right-hand dock strip carries one more tab, **« Passerelle »**: a session with
the dessinateur agent from inside vikiCAD. Lex's ruling (2026-12-17) is **two
transports**, chosen by a combo box in the dock:

- **Profil Hermes** (default profile `bigb-dessinateur-trafic`, list read from
  `~/.hermes/profiles/`, `VIKICAD_HERMES_PROFILES_DIR` overrides for harnesses).
  Each message runs
  `hermes -p <profil> chat --continue <session> --create-if-missing --query-file - --oneshot -Q --format text`
  with the prompt on **stdin** (never shell-interpreted). Default session
  `vikicad-passerelle`; « Nouvelle session » starts a timestamped thread
  (`vikicad-passerelle-YYYYMMDD-HHMMSS-msz`). One run at a time (Envoyer is
  disabled while a message is in flight; 300 s ceiling, then the process is
  stopped by name). The agent already owns a terminal: the context block gives
  it the socket name and the `vikicad-cli` path, so it drives this very window
  with `connect exec` (one transaction, Ctrl+Z) and opens issues itself with
  `gh issue create --repo Tcherditkothir/vikiCAD`.
- **Endpoint OpenAI-compatible** — asynchronous `POST <baseUrl>/chat/completions`
  (`QNetworkAccessManager`, never blocking the GUI thread). The key is read from
  the environment variable **named** by `apiKeyEnv` (`apiKeyEnv` empty = no
  Authorization header, e.g. local llama-server); its value never enters
  `passerelle.json`, the transcript, a log or the request body's text. Three
  native tools are advertised and executed inside vikiCAD (max **8** iterations
  per message): `vikicad_exec {command}` (same `CommandProcessor` as the command
  bar → its journal echoes `> command`, one undo), `vikicad_query {kind,x?,y?}`
  (`describe`/`ui`/`bounds`/`entities`/`digest`/`pick`…), and
  `github_issue_create {title, body, labels?}` (`QProcess` `gh issue create
  --repo Tcherditkothir/vikiCAD`, arguments as a LIST, never via shell; the URL
  returned by `gh` is validated against the repo and shown in the transcript and
  `lastIssueUrl`). Every tool call and its result are visible in the transcript.

**Context block** — built **at send time** from the live window (not the cached
preview) unless « Joindre le contexte » is unchecked: window title, host, mode
(2D/3D), `VIKICAD_SOCKET` name and how to call the CLI against it, the
`vikicad-cli` path, the GitHub target/account, every tab (index, active, path,
title, modified, mode, entities), the active document (mode, entity count,
digest), the selection (ids + role/comp/net summary, capped at 12), and the last
20 lines of the command-bar journal. The same text is shown in the dock's
« contexte » preview so Lex can read what will be sent.

**Preferences** — `~/.config/VikiCAD/passerelle.json` (transport, profile,
session, baseUrl, model, apiKeyEnv, joinContext). No secret ever lands there;
`VIKICAD_PASSERELLE_PREFS` redirects the file for tests/gui-smoke. Offline/failure
cases name their reason in the status label (no modal): `profil inconnu`,
`hermes absent du PATH`, `hermes code de sortie N: <stderr>`, `clé
d'environnement absente: VAR`, `HTTP N: <body>`, `endpoint injoignable: <err>`,
`délai dépassé`; the message stays in the transcript and « Réessayer »
(`resend`) retries it.

**Reachable in one action (t_7076f11d).** Lex: « je ne vois rien de différent en
ouvrant vikicad ». The dock used to be the 9th tab of the 505 px right strip
(all nine labels elided to « Pa… »), with no shortcut, no button and no command —
and the old gui-smoke capture called the IPC `show` verb itself, so it never
proved accessibility from a fresh window. Now three entry points end on the
SAME slot (`MainWindow::showPasserelleDock`, `show()` + `raise()`):

- a **status-bar button labelled « Passerelle »** (objectName `passerelleButton`,
  full text, never elided; `query ui.passerelle.action` publishes `{label,visible}`);
- **View ▸ Passerelle**, carrying **`Ctrl+Shift+P`** read from the keymap table
  (`view.passerelle`, menu-owned like `view.3d`; the chord is vikiCAD's own —
  Altium has no agent dock — and the collision test guards it; the action's
  checked-trigger also calls `raise()`, because Qt's toggle alone re-shows a
  tabified dock BEHIND the current tab);
- the command **`PASSERELLE`** in the command bar (`ViewHook::showDock("passerelle")`
  → the canvas forwards to the window handler). It touches no document state —
  no transaction, no undo step — and headless (CLI) it refuses with a NAMED
  message (`no window is attached here`), never a silent `ok:true`.

`query ui.passerelle.visible` answers what the user SEES: the dock strip's
current tab is « Passerelle » (a tabified QDockWidget keeps `isVisible() == true`
behind another tab on Qt 6.10 — measured on a fresh window where Properties is
in front). Properties remains the front tab on a fresh window; the layout, the
9-tab strip and the `EXPECTED_DOCKS` invariant are unchanged (505 px cannot hold
nine full labels; widening the strip moves the fit zoom of every Gerber
reference capture — the status-bar button is the never-truncated label).

**Proof** — `tests/gui/test_passerelle.cpp` runs both transports against
injected fake backends (no network, no `gh`, no `hermes` process) plus the real
`MainWindow` over the `passerelle` IPC verb; its `freshWindowPasserelleIsOneActionAway`
case proves the fresh window starts with Properties in front and `visible:false`,
then opens the dock by EACH path without any prior `show` (button click,
`PASSERELLE` command, real `Ctrl+Shift+P` keypress). Catch2
`tests/test_keymap.cpp` checks the `view.passerelle` row and the headless
refusal. `scripts/gui-smoke.sh` adds « passerelle: accessible sur fenêtre neuve
(PASSERELLE ouvre le dock sans show préalable) » plus the button label, the View
shortcut and then drives the dock with `fake` and captures `passerelle-dock.png`.

### 1c. The reply wait window: `--timeout` / `VIKICAD_CONNECT_TIMEOUT`

The CLI is a SYNCHRONOUS RPC client: it sends the request, then keeps
waiting for the reply (in chunks) until a window of socket SILENCE
expires — and the GUI answers only once the whole method finished
(`open`/`insertstep` finish when the file fully loaded and its OCC shapes
built; `save`/`export` when everything is serialized). The default
window is 10 s of silence: plenty for every interactive method, but a
100+ MB `.vkd` (112 OCC solids took ~1-5 min here) blows through it and
the caller used to see a FAKE `E_TIMEOUT` while the open was still
progressing fine — issue #10. The window is now tunable per call:

```sh
$CLI connect open big.vkd --timeout 900000     # 15 min, flag anywhere on the line
VIKICAD_CONNECT_TIMEOUT=900000 $CLI connect open big.vkd   # or the env var
$CLI connect --timeout 900000 open big.vkd     # same thing, flag first
```

- Value in MILLISECONDS (`--timeout 900` = 0.9 s). Bad values refuse
  with `E_ARGS` naming the accepted form; unknown `--` options refuse
  too. The env var wins over the flag (export once, forget the flag).
- The window is a SILENCE budget re-armed by every chunk: a big `query
  entities` reply flowing in chunks is never killed mid-transfer; a
  silent/hung GUI still aborts after the window. Timeout errors now say
  so: `no response within 900000 ms (tune with connect --timeout MS or
  VIKICAD_CONNECT_TIMEOUT)`.
- Rule of thumb: interactive methods (`ping exec query screenshot`)
  keep the 10 s default — a timeout there means something is genuinely
  wrong. Heavy whole-document methods (`open` on >50 MB, `save`,
  `export` of a big kit, `insertstep` of a big mesh) deserve a raised
  window sized to the file. A still-running open that outlived your
  window keeps running in the GUI: re-poll with `connect ping` + `query
  entities` to see the document it finished loading.

### 1d. A reproducible update pass: `scripts/vikicad-maj.sh`

A "bring the checkout up to date, then prove it still works" round is ONE command, not a
dozen. The script is versioned in the repo, defaults to the checkout that contains it (no
home-directory path baked in), and writes a text + JSON report to `/tmp`:

```sh
scripts/vikicad-maj.sh                 # full pass: refusal checks, git, build, suite, gui-smoke,
                                       #   binary freshness, business proof, final state
scripts/vikicad-maj.sh --verify        # 4.7 s measured here: checks everything, mutates nothing
scripts/vikicad-maj.sh --verify --with-tests --with-smoke
```

Install it with a symlink, never a copy, so `git pull` also updates the installed tool:

```sh
ln -sfn "$PWD/scripts/vikicad-maj.sh" ~/.local/bin/vikicad-maj.sh
```

The script resolves its own path through symlinks, so the symlink still points at the
checkout; a copy sitting outside any clone refuses with rc=2 and names `--repo` /
`VIKICAD_REPO` rather than guessing a repository.

It REFUSES rather than repairs: a branch other than `main`, unpushed commits, a dirty
tracked tree, a failed `fetch`, an upstream rewritten with no reflog proof (a backup branch
is created BEFORE any `reset --keep`), and a `--verify` pass on a checkout that is behind
or not compiled. Untracked files are compared by name+size+mtime before and after any
sync: they are never silently replaced.

**Exit codes** — read the number before the log; every one of them was produced on purpose:

| rc | verdict | meaning |
|---|---|---|
| 0 | OK | build, suite, gui-smoke, proofs green; the three binaries newer than the newest source |
| 2 | USAGE | bad option, missing dependency (named by `need`), or `--proof` without `--doc` |
| 3 | REFUSED | git state: unpushed commits, dirty tracked tree, failed fetch, behind in `--verify` |
| 4 | BUILD RED | `cmake --build` failed (last 25 lines of the log are in the report) |
| 5 | SUITE RED | the unit suite failed or reported a failing case |
| 6 | GUI-SMOKE RED | the harness returned non-zero or printed a `FAIL` line |
| 7 | PROOF SILENT | the binary ran but the expected measurement was missing or `ok:false` |
| 8 | STALE BINARIES | a binary is older than the newest source, or the tree is not compiled |
| 9 | LOCKED | another pass holds `/tmp/vikicad-maj.lock` (`--lock-wait SEC`, default 1800) |

**The trap this section exists to kill — and how it was killed.** `vikicad-cli --version`
used to answer `0.1.0`, typed by hand in `core/Version.cpp` while `CMakeLists.txt` declared
`0.2.0`: the flag named nothing, and a six-hour-old binary answered exactly like a fresh one.
It is derived now. `project(VikiCAD VERSION …)` is the single source of truth; CMake stamps
it, together with the short commit SHA of the tree, into
`build/debug/generated/vikicad/VersionInfo.h` (template `core/VersionInfo.h.in`), so no
constant can drift and nothing is copied by hand:

```sh
$ vikicad-cli --version
{"ok":true,"result":{"app":"vikicad-cli","occt":"7.9.2","occtSmoke":true,
                     "sha":"98fe222","version":"0.2.0"}}
```

`version` is the project version, `sha` the commit the binary was compiled from (`unknown`
outside a git checkout), and the GUI About box prints the same SHA. `tests/test_version.cpp`
enforces the link: it reads the `VERSION` line out of `CMakeLists.txt` at test time and runs
the real `vikicad-cli --version`, failing if either disagrees with the binary.

What it still does NOT prove is that the binary is newer than the sources: `--version`
identifies the commit, not the moment of compilation. The proof that a build is current is
still the DATE of the three binaries (`build/debug/cli/vikicad-cli`,
`build/debug/gui/vikicad`, `build/debug/tests/vikicad-tests`): each must be NEWER than the
newest source file. The script prints all three mtimes, compares them to the newest
`.cpp/.h/.ui/CMakeLists.txt` and refuses with rc=8 when one loses.

Invocation for a test card — the report path is the deliverable to cite:

```sh
scripts/vikicad-maj.sh --report /tmp/maj-$(date +%Y%m%d-%H%M).txt
# after it, or before driving anything else, the cheap re-check:
scripts/vikicad-maj.sh --verify --report /tmp/verify-$(date +%Y%m%d-%H%M).txt
```

Limits are NAMED in the report (`LIMITE:` lines), never absorbed into a green verdict:

- no `--doc` given: only the default geometry proof runs (`RECT 0,0 40,30` +
  `EXTRUDE 10 1` -> `volume=12000.0 mm3`); nothing is proved about a business format
  (`.PcbDoc`, `.SchDoc`, Gerber). `--proof` without `--doc` refuses with rc=2 — the repo
  ships no sample board on purpose.
- reference Altium kits absent (`~/computer/pcbdoc-ref`, `~/computer/sch-ref`): test cases
  and gui-smoke phases SKIP; the counts are printed, a skip is not a pass.
- `--no-smoke`, `--offline`, `--verify` without `--with-tests`: the skipped phase is named
  with what it would have covered.

Dependencies, all checked before any action (absent -> rc=2, named): `git`, `cmake`,
`ninja`, `python3`, `stat`, `flock`, `timeout`; `xvfb-run` only when gui-smoke will
actually run. The regression bench for the git decisions sits next door:
`scripts/tests-vikicad-maj.sh [--maj PATH]` — 10 checks on throwaway repos, no network.

**Every failure path is produced on purpose, not hoped for.** Each binary path and each
phase command of the script is injectable — `VIKICAD_MAJ_CLI`, `_GUI`, `_TESTS`,
`_BUILD_CMD`, `_NINJA_DRY`, `_SMOKE_CMD`, `_REFS`, plus `_LOCK` / `_SOCKET` — and
`scripts/tests-vikicad-maj-echecs.sh [--maj PATH] [--no-gui] [--keep]` uses exactly that to
make rc 4, 5, 6, 7 and 8 happen for real: 23 checks, `23 PASS, 0 FAIL` in ~49 s on
throwaway `/tmp` repos, with doubles for the CLI, the suite, gui-smoke and the build. It also
covers a stale IPC socket (deleted only in a full pass, kept and named in `--verify`) and two
live-GUI cases that run the REAL binaries under a PID-scoped Xvfb: the document is saved over
IPC and readable back, the unit is relaunched under the SAME name with a new MainPID and the
current binary's inode, and a hand-started GUI is named as a LIMIT and never killed. The
bench runs at the end of `scripts/build-and-test.sh` (pointing `VIKICAD_REAL_CLI/_GUI` at the
build it just made), so a change that breaks a failure path shows up in the normal round.

---

### 1e. The parent card that wraps this pass: `docs/GABARIT-carte-prealable.md`

Doctrine (Lex, 2026-11-30): **every practitioner test card has this update pass as its
parent**. The body used to be re-improvised each time (three passes in one day, three
different reports); it is now a template, versioned next to the script:

- `docs/GABARIT-carte-prealable.md` — the card body to copy, the title convention, the
  **exit-code decision table** (rc=0 → the child card may start; 3 → a human decides the git
  state; 4/5/6 → product RED, do not start the child, open a fix card; 7 → the business
  proof is silent, so the feature the child judges is not in this binary; 8 → not compiled,
  re-run without `--verify`; 2/9 → nothing was proved), how to pick `--proof "CMD => REGEX"`
  from the feature under test, and what the pass does **not** prove.
- Vault copy for remote requesters and `fleetd` (which cannot read this repo):
  `_2_Dossiers/_AGENTS/vivi-agents/gabarits/` in the LSB vault — paste the body into
  `kanban_create --body`.

Two traps the template records, both measured: a regex wide enough to match the import
message (`net\(s\)`) does not prove the command ran — on `P0005P`, `edge\(s\)` does; and the
report prints only the FIRST `messages` line, so the full proof is the `proof-<n>.json` in
the run's `logs_dir`. `--version` names the commit a binary was built from, never how fresh
it is (§1d).

---

## 2. Command grammar

Commands are state machines fed by whitespace-separated tokens. The rules:

1. **Numeric parameters come BEFORE entity selection.** The entity-set
   stage is greedy: it swallows every remaining numeric token on the line.
   That is why every command reads `HOLE <diameter> <depth|T> <center> <solidId>`
   and never `HOLE <solidId> <diameter> ...`. Keep this order in mind when
   reading prompts.
2. **Keywords** are case-insensitive words at keyword prompts, usually with
   a one-letter short form: `EXTRUDE 10 Cut`, `HOLE 8 T ...` (T = through),
   `INSPECT 2 Faces`, `SECTION XY 5 2`. An empty line (or a lone click in
   the GUI) at a keyword prompt accepts the `<default>`.
3. **Points** are `x,y` in mm on the current work plane. Prefixes/suffixes:
   - `@dx,dy` — relative to the last point;
   - `dist<angle` — polar (degrees), `@` makes it relative;
   - units: `25.4`, `25.4mm`, `1in`, `1"` are all one inch.

   Verified example (a 40x30 L outline plus an inch-wide rectangle):

   ```sh
   $CLI new --exec "LINE 0,0 @40,0 @30<90 0,30" \
            --exec "RECT 50,0 @1in,20mm" --save-as gram.vkd
   ```
4. **One `--exec` = one complete command.** In strict mode a command left
   waiting for input is an error (`incomplete input for command X`) —
   except that up to three implicit Enters are applied first, so trailing
   optional stages (LINE's "next point", keyword defaults) self-finish.
5. **Multi-line commands need a script.** When two consecutive stages both
   read entity ids (e.g. EXTRUDE Cut: target, then profiles), a single line
   cannot separate them — the greedy gulp hands everything to the first
   stage. Put each answer on its own `.vks` line:

   ```sh
   printf 'EXTRUDE 10 CUT\n2\n3\n' > cut.vks    # target=2, profile=3
   $CLI new --exec "RECT 0,0 40,30" --exec "EXTRUDE 10 1" \
            --exec "CIRCLE 30,15 4" --run cut.vks --save-as cut.vkd
   ```

   When a line's tokens land inside a command that is STILL WAITING (the
   classic: a script line after an `EXTRUDE h id` that parked at "Select
   profiles"), the refusal names it:
   `expected entity ids for command EXTRUDE (waiting at "Select profiles:")
   — put the ids on their own line, or a blank line before the next
   command`. A blank `.vks` line = Enter = finishes the pending command.

   And when the SAME line feeds two selection stages (`SWEEP 1 2`,
   `EXTRUDE 10 CUT 3`), the greedy gulp leaves the second stage starved, the
   command cancels itself, and — since issue #12 — headless mode refuses
   instead of returning a silent `ok:true` with an untouched document:
   `SWEEP cancelled itself with nothing done and no explanation (waiting at
   "Select path:")`. Give each stage its own `.vks` line.
6. **Optional stages hand foreign tokens back.** A command waiting at an
   optional keyword stage (`WORKPLANE XZ` at its `[OFFSET]` prompt)
   finishes on its default when the next token is not one of its keywords,
   and that token starts the NEXT command — `WORKPLANE XZ` on one `.vks`
   line directly followed by `RECT 0,0 10,10` runs both, no blank line
   needed. (Historic trap, fixed 2026-07-23: the first token of the next
   line was swallowed as the terminating keyword and the REST of that line
   silently dropped — an empty document with ok:true.)

7. **Unique prefixes resolve; ambiguous ones refuse.** Typed text that is a
   unique prefix of exactly one command runs it (`REC 0,0 10,10` = RECT —
   verified through `--exec`, `connect exec` and the GUI bar alike). An
   ambiguous prefix (`R ...`) runs NOTHING and the error lists the
   candidates (`ambiguous command R — matches RECT, REDO, REVOLVE, ROTATE,
   ROTATE3D`). Exact names and registered aliases always win over prefix
   matching (`EXT` is EXTRUDE's alias even though EXTEND also starts EX).
8. **RECT has a Dimensions mode** (AutoCAD RECTANG semantics): `D` (or
   `DIMENSIONS`) at either corner prompt asks `Length:` then `Height:`
   (signed — negative grows to the other side), then `First corner:` when
   none was given yet. All equivalent (verified):
   `RECT D 30 20 5,5`, `RECT 5,5 D 30 20`, and `RECT 5,5 35,25`.

Useful command vocabulary (aliases in parentheses): 2D drawing
`LINE (L) CIRCLE (C) ARC (A) RECT (REC) PLINE (PL) ELLIPSE (EL) SPLINE (SPL)`,
editing `MOVE (M) COPY (CO) ROTATE (RO) MIRROR (MI) SCALE (SC) ERASE (E)
TRIM (TR) OFFSET (O) FILLET (F) UNDO (U) REDO`, clipboard
`COPYCLIP <ids>` / `CUTCLIP <ids>` / `PASTECLIP [x,y]` (no point = paste at
the original position; the offline CLI uses a process-local buffer, the GUI
over IPC uses the REAL system clipboard — and PASTECLIP SELECTS what it
pasted, so clear with a bare `SELECT` before the next id-explicit command,
or pickfirst eats the typed ids), 3D
`WORKPLANE (WP) EXTRUDE (EXT) REVOLVE (REV) UNION SUBTRACT (SUB)
INTERSECT (INT) HOLE (HO) SHELL (SH) SPLIT COMBINE SWEEP (SW) LOFT (LO)
FILLET3D (F3D) CHAMFER3D (CH3D) MOVE3D (M3) ROTATE3D (RO3)
SETCOLOR TRANSPARENCY (TRANS)`, and the
index-addressed set in §3.

### 2b. Coloring solids headlessly: SETCOLOR

`SETCOLOR <ids> <#RRGGBB|name> [alpha]` styles entities for 3D output —
the colour and alpha land in the entity JSON (`color`/`transparency`),
which the .vkd persists, the 3D viewer honours, and the STEP writer turns
into STYLED_ITEM/COLOUR_RGB (the same path §"STEP couleurs" uses). alpha
is 0-100 percent TRANSPARENT (Enter = opaque, 2D entities have no alpha
channel and are ignored for it). Names: `black white red green blue
yellow cyan magenta gray/orange`. Pickfirst works: `SELECT 3` then bare
`SETCOLOR red 50`. A bad colour refuses with the accepted forms in the
message. Both channels (verified):

```sh
$CLI new --exec "RECT 0,0 40,30" --exec "EXTRUDE 10 1" \
         --exec "SETCOLOR 2 #E8AD23 30" --save-as colored.vkd
#   messages: [..., "1 entity(ies) recoloured (#e8ad23), 30% alpha"]
$CLI open colored.vkd --exec "SETCOLOR 2 red"      # named, alpha kept
$CLI open colored.vkd --exec "SELECT 2" --exec "SETCOLOR blue 50"  # pickfirst
$CLI open colored.vkd --exec "SETCOLOR 2 notacolor"
#   ok:true BUT messages: ["bad colour \"NOTACOLOR\" — use #RRGGBB ..."]
```

(TRANSPARENCY remains the selection-based sibling: `TRANS <pct> <ids>`.)

### 2d. Schematic symbols and their library: SYMBOL, SYMBLIB

(Wiring — `WIRE`, `JUNCTION`, `NLABEL`, `POWER`, `PORT`, `BUS` — is §2e.)

A symbol is **a block**, not a second model: a `BlockDef` stored in a `.vkd` of
the library folder, whose pins are `PolylineEntity` entries of that block. A pin
is drawn from its `LOCATION` (the body end) to the **electrical tip**, which is
`location + direction × length` — the rule measured on the reference sheets
(S1: 122 of 172 Altium pin tips land on a wire vertex, 0 on the `LOCATION`). The
pin carries its own data in `extra()`: `sch.role="pin"`, `sch.pinnumber`,
`sch.pinname`, `sch.elec` (`input|output|bidir|tristate|passive|power`),
`sch.pindir` (degrees), `sch.pinlen` (mm). `DESIGNATOR`, `VALUE`, `FOOTPRINT` are
`ATTDEF` entries of the block, filled by the insert attributes.

```sh
SYMBOL R 20,20 0 NONE R1 10k      # name, point, rotation, mirror, designator, value
SYMBOL R 60,20 180 NONE R2 4k7   # turned 180°: the tips follow, the text stays upright
SYMBOL LED 20,60                 # bare: rotation 0, no mirror, auto designator, library value
SYMBLIB                          # the library: roots, symbols, warnings
SYMBLIB R                        # one symbol: every pin with role, LOCATION, dir, len, tip
SYMBLIB JSON R                   # the machine twin (roots/symbols/name/file/pins[])
WIRE 27.62,20 52.38,20           # a conductor, as data: sch.role="wire"
NETLIST                          # connectivity, recomputed on demand
```

Measured, both channels and the GUI bar:

```sh
$CLI new --exec "SYMBOL R 20,20 0 NONE R1 10k" --exec "SYMBOL R 60,20 180 NONE R2 4k7" \
         --exec "WIRE 27.62,20 52.38,20" --exec "NETLIST"
#   SYMBOL R at (20.000,20.000) rot=0.0 mirror=none designator=R1 value="10k" pins=2
#     pin 1 name="" role=passive tip=(17.460,20.000)
#     pin 2 name="" role=passive tip=(27.620,20.000)
#   netlist: entities=3 components=2 pins=4 nets=1 named=0 orphans=2
#   symbols: blocks=2 pins=4 (pins flattened from the block definitions, transformed by their insert)
#   net NetC1 kind=auto pins=2: R1-2 R2-2
```

- Stage order is fixed: **name, point, rotation, mirror, designator+value**.
  Rotation is a raw number (degrees), so it must be given before a mirror
  keyword; mirror is `X`|`Y`|`BOTH`|`NONE` (`X` flips about the X axis, i.e.
  negates Y); designator and value share ONE text stage (`R1 10k`, `R1`, or
  `NONE 100n` for an auto designator). Every stage after the point is optional —
  a bare `SYMBOL R 20,20` takes the library defaults.
- Designators auto-number per prefix (`R1`, `R2`, …) by scanning the insert
  attributes already in the document; an explicit designator wins. Renumbering
  on paste and a proper annotation pass are F3's.
- **The library** is a folder of `.vkd` (one symbol per file, block named after
  the symbol) plus an `index.json` naming each symbol's file, description,
  prefix and value. Search order: `$VIKICAD_SYMBOLS` (colon-separated) →
  `<appdir>/../share/vikicad/symbols` and the build tree's `share/symbols` →
  the compiled-in `share/symbols` of the source tree →
  `$XDG_DATA_HOME/vikicad/symbols`. A `.vkd` dropped in the folder is usable even
  if the index does not name it (the index is metadata, the `.vkd` is the truth).
- The shipped library (`share/symbols`, five symbols serving the S5M0 sheets:
  `R` `C` `LED` `REG3` `CONN2`) is **generated**, not hand-written:
  `cmake --build build/debug --target symbolc && ./build/debug/tools/symbolc share/symbols`.
- `NETLIST` **flattens** any block reference that carries pins: the clones are
  transformed by the insert (position, rotation, mirror) and take
  `designator`/`value`/`libref` from the insert attributes. A block without
  typed pins (title block, pad flash) is not a part and is left alone.
- Text drawn inside a block reference is kept **upright** (angle normalised to
  (−90°, 90°]): a designator printed upside down is never what is wanted, and
  the anchor still follows the insert.

### 2e. Wiring a schematic: WIRE, JUNCTION, NLABEL, POWER, PORT, BUS

Six verbs, one `CommandProcessor`, so the CLI `--exec`, the IPC `connect exec`
and the GUI command bar build **the same document** (proved by hash, §below).

```sh
WIRE x,y x,y [x,y ...]        # a conductor; electrical snaps + automatic junctions
JUNCTION x,y                  # a junction dot at the snapped point (idempotent)
NLABEL NAME x,y [height]      # net label naming the node at its anchor
POWER NAME x,y [height]       # power port — a global net name
PORT NAME x,y [width]         # hierarchical port (chevron body)
BUS NAME x,y x,y [x,y ...]    # a bus, drawn thicker and named
```

The NAME may come before or after the point: the point is the only token that
carries a comma, so `NLABEL SIG 10,0` and `NLABEL 10,0 SIG` are one gesture. The
trailing number is the text height (labels, power ports) or the body width
(ports); it is optional everywhere.

**Snaps are electrical, not geometric.** Every point goes through
`sch::snapPoint`, whose target order is

```
junction  >  pin tip  >  wire vertex  >  wire interior  >  grid
```

and the stored vertex is an **exact** copy of the target. The tolerance is
**0.1 mm**, inclusive (a point 0.1 mm from a pin tip snaps; 0.15 mm does not).
A pin's connection point is its **electrical tip**, never its `LOCATION` (the
body end) and never the symbol's insertion centre: a wire that stops at the
centre of a symbol connects nothing, and `NETLIST` reports the pin as an
orphan. The netlist's own coincidence test is 1e-6 mm — snapping leaves an exact
coincidence behind, so it is never the tighter number that decides.

**The grid is the canvas's**, not the command channel's: the 2D canvas
magnetises the *mouse* to its 10 mm step and gives the electrical target
priority, while typed coordinates are taken as typed (then snapped
electrically). That keeps a headless build exact and reproducible.
`sch::SnapOptions::grid` lets any caller opt into grid magnetisation; the tests
use it to prove that a pin tip beats a grid node even when the grid node is
closer.

**Junctions.** A dot is added automatically when

- a wire's end lands strictly **inside** another wire (T), or
- **three or more wires** meet at one point (pins are not counted: a wire
  between two pins sprouts nothing).

Two wires **crossing** (both segment interiors) get **no** dot and are **not
connected** — the command says so in its reply, naming the point and the
`JUNCTION x,y` that would join them. A junction joins every conductor passing
through it, interiors included; `JUNCTION` is idempotent (a second dot at the
same point is reported, not duplicated) and says how many conductors it joins.
Every gesture is **one transaction**: one `UNDO` takes back the wire and the
dots it created.

**A bus** is drawn (0.6 mm stroke) and named (`sch.busname` on the polyline, plus
a `buslabel` text), and it is counted by `NETLIST` — but it carries **no net**:
member expansion (`D[0..7]` → `D0`…`D7`) is S4's, by decision.

Measured, three channels, one hash (`query FILE --entities --blocks | sha256sum`):

```sh
# same twelve commands through the CLI, then IPC, then the GUI command bar
$CLI new --exec "SYMBOL R 20,20 0 NONE R1 10k" --exec "SYMBOL R 60,20 180 NONE R2 4k7" \
     --exec "WIRE 27.62,20 40,20" --exec "WIRE 40,20 52.38,20" --exec "WIRE 40,20 40,32" \
     --exec "JUNCTION 40,20" --exec "NLABEL SENSE 33,20" \
     --exec "WIRE 0,-10 6,-10" --exec "POWER GND 0,-10" \
     --exec "WIRE 20,-10 26,-10" --exec "PORT VOUT 26,-10" \
     --exec "BUS D 0,-30 40,-30" --save-as out.vkd
$CLI query out.vkd --entities --blocks | sha256sum
#   459968f0...aad2   (identical for the CLI, the IPC `connect save` and the GUI
#                      command bar driven by xdotool — 12/12 commands each)
#   netlist: net SENSE kind=label pins=2: R1-2 R2-2 ; orphan-pin R1-1, R2-1
```

Data written by these commands (all in `extra()`, read back by `NETLIST`):
`sch.role` = `wire` | `junction` | `netlabel` | `powerport` | `port` | `bus` |
`buslabel` | `powerglyph` | `portglyph`; anchors carry `sch.connx/conny` (and
`sch.connx2/conny2` for a port's far end), a bus carries `sch.busname`, and an
automatic dot carries `sch.note="automatic (wiring)"`.


### 2f. A multi-sheet project and its title block: SHEET, SHEETENTRY, SHEETINFO

A project is a root sheet plus the sheets its **sheet symbols** point to. On
the drawing that is three ordinary objects, and three verbs place them:

```sh
SHEET file x1,y1 x2,y2 [name]   # sheet symbol: the box standing for that sheet file
SHEETENTRY NAME x,y             # a named entry, snapped onto the border of the
                                # sheet symbol that holds the point
SHEETINFO [key=value ...]       # the title block; no argument = read it back
```

`SHEET` takes two opposite corners (like `RECT`); `SHEETENTRY` snaps to the
**nearest border point** and then to an **electrical target** within the 0.1 mm
magnet, so an entry dropped next to a wire really connects to it. A value of
`SHEETINFO` may contain spaces — every `key=` token starts a new field. Keys:
`title`, `rev`, `date`, `author`, `org`, `note`, `sheet=3/7`, `page=420x297`.

```sh
# child sheet: R2 -> wire -> hierarchical port CLK
$CLI new --exec "SYMBOL R 0,0 0 NONE R2 10k" --exec "WIRE 7.62,0 20,0" \
     --exec "PORT CLK 20,0" --save-as child.vkd
# root sheet: R1 -> wire -> entry CLK on the symbol PSU -> child.vkd
$CLI new --exec "SYMBOL R 0,0 0 NONE R1 10k" --exec "WIRE 7.62,0 30,20" \
     --exec "SHEET child.vkd 30,10 70,40 PSU" --exec "SHEETENTRY CLK 30.05,20.05" \
     --exec "SHEETINFO title=S5M0 controller rev=B date=2026-11-29 author=Lex sheet=1/2 page=420x297" \
     --save-as root.vkd
$CLI open root.vkd --exec "NETLIST"
#   hierarchy: sheets=2 symbols=1 entries=1
#   sheet root
#   sheet root/PSU
#   net CLK kind=port pins=2 sheets=2: R1-2@root R2-2@root/PSU
```

**`NETLIST` walks the hierarchy** whenever the document carries a sheet symbol
(a flat sheet reads exactly as before). Child files resolve against the root
document's directory and go through the same dispatch as `File>Open`, so a
child may be a `.vkd` **or** an imported `.SchDoc`. The linking rule is the one
that matters:

- a **hierarchical port** joins **only its own parent's sheet entry** — the join
  key is scoped to the sheet instance, so two instances of the same child file
  never meet through a shared port name;
- **net labels** join by name across the whole project, and a label that lands
  on more than one sheet is **reported** (joined, never merged silently);
- **power ports** stay global by name;
- a port with no entry, an entry with no port, a port or entry that touches no
  wire, a child file that cannot be opened and a hierarchy that contains itself
  are each reported **by name and by sheet** — nothing is dropped in silence.

Data written (all in `extra()`): a sheet symbol is a polyline with
`sch.role=sheetsymbol`, `sch.sheetfile`, `sch.sheetname` and `sch.boxx/y/w/h`; an
entry is a text with `sch.role=sheetentry`, `sch.name` and
`sch.connx/conny` (+ `connx2/conny2` for the inward end of its glyph). The
Altium importer writes the same tags, so a re-imported `.SchDoc` keeps its
hierarchy instead of a box that only looks like one.

**The title block** is document state, not drawing: `Document::sheetInfo()`
holds the fields, `SHEETINFO` writes them, and the frame + box are a
*projection* redrawn from them (every stroke carries `sch.role=sheetframe`,
every field text `sch.role=titlefield` + `sch.field`). Re-running `SHEETINFO`
replaces the frame instead of stacking a second one, and the values survive
save/reopen (meta `sheet_info`). The page size comes from `page=`, else from the
frame already drawn (that is what a `.SchDoc` import supplies); with neither,
the command refuses rather than invent a paper size. Because the fields are real
text entities, they land in the exports:

```sh
$CLI open root.vkd --exec "LAYOUT sheet 420 297 FIT" --exec "PLOT sheet root.pdf"
$ pdftotext -layout root.pdf - | grep -E "Title|Rev|Date|Author|Org"
                          Title: S5M0 controller
               Rev: B                   Sheet: 1/2
              child.vkd   Date: 2026-11-29         Author: Lex
                          Org: Elemental
```


### 2a. Starting a blank 3D project: WORKPLANE plane → SKETCH → draw → EXTRUDE

`WORKPLANE XY|XZ|YZ [OFFSET d]` sets a **world-aligned** sketch plane — the
entry point of every from-scratch part. The frames are deterministic and
match the standard views (§5a): a sketch on XY reads upright in the TOP
view, XZ in FRONT, YZ in RIGHT. `OFFSET d` shifts the plane `d` mm along
its normal. Mapping of a sketch point `(a,b)` to world coordinates:

| plane | u axis | v axis | normal | `(a,b)` + OFFSET d → world |
|-------|--------|--------|--------|-----------------------------|
| `XY`  | +X     | +Y     | +Z     | `(a, b, d)`                 |
| `XZ`  | +X     | +Z     | −Y     | `(a, −d, b)`                |
| `YZ`  | +Y     | +Z     | +X     | `(d, a, b)`                 |

Back-compat: bare `WORKPLANE` = XY at Z=0; `WORKPLANE OFFSET d` = XY at
Z=d. EXTRUDE height runs along the plane **normal** (XZ grows toward −Y,
the FRONT viewer).

A 40×30 face profile on the front plane, extruded 25 mm (executed):

```sh
$CLI new --exec "WORKPLANE XZ" --exec "SKETCH NEW Front-1" \
         --exec "RECT 0,0 40,30" --exec "SKETCH CLOSE" \
         --exec "EXTRUDE 25 1" --exec "DESCRIBE" --save-as bracket.vkd
#   messages: ["work plane: XZ (front) at Y=0",
#     "sketch 'Front-1' opened (id 1) — ...",
#     "sketch 'Front-1' closed (work plane kept)",
#     "solid 2 created (height 25)",
#     "solid 2: volume=30000.0 mm3 area=5900.0 mm2
#      bbox=(0.0,-25.0,0.0)-(40.0,0.0,30.0) centroid=(20.0,-12.5,15.0)", ...]
# RECT u=0..40 -> X 0..40, v=0..30 -> Z 0..30, EXTRUDE 25 along -Y -> Y -25..0.
```

A d=20 disc on the right plane offset to X=40 (executed):

```sh
$CLI new --exec "WORKPLANE YZ OFFSET 40" --exec "SKETCH NEW Rib-1" \
         --exec "CIRCLE 20,15 10" --exec "SKETCH CLOSE" \
         --exec "EXTRUDE 5 1" --exec "DESCRIBE" --save-as rib.vkd
#   messages: ["work plane: YZ (right) at X=40", ...,
#     "solid 2: volume=1570.8 mm3 area=942.5 mm2
#      bbox=(40.0,10.0,5.0)-(45.0,30.0,25.0) centroid=(42.5,20.0,15.0)",
#     "sketch 1 'Rib-1': origin=(40.0,0.0,0.0) normal=(1.0,0.0,0.0) entities=1"]
# CIRCLE (20,15) r=10 -> centre Y=20 Z=15; EXTRUDE 5 along +X -> X 40..45.
```

Sketch names must be **one token** (the tokenizer splits on spaces). In the
GUI the same flow is Solids → New sketch → Top/Front/Right (or right-click
empty space in the 3D view); it auto-creates `PlaneSketch-N` through the
same commands.

**The one gesture:** `EXTRUDE <h>` with **no ids** is the normal path. It takes
its profile from the open sketch, or — after `✓ Finish sketch` / `SKETCH CLOSE`
— from the newest sketch of the document. The profile entities are KEPT as a
reusable sketch reference. In the GUI, a successful extrusion switches to the
3D pane and fits the new solid on screen; the chip, window title and
`query ui.mode` all read `3d`. No entity has to be picked between Finish and
EXTRUDE. Supplying explicit ids (`EXTRUDE <h> <id>`) still works unchanged.

Bare `SKETCH` only **lists** sketches: it does not open one. A headless bench
of the blank-document path must open a sketch explicitly:

```sh
$CLI new --exec "WORKPLANE XZ" --exec "SKETCH NEW Front-1" \
         --exec "RECT 0,0 40,30" --exec "SKETCH CLOSE" \
         --exec "EXTRUDE 25" --exec "INSPECT 2" --save-as bracket.vkd
```

Refusals are named ERRORS (`ok:false`, JSON `error.message`) and build nothing:
`EXTRUDE refused: no sketch is open — … Solids > New sketch …`, `EXTRUDE
refused: sketch '<name>' (#id) profile is not closed: …`. Read `messages` on
success (`EXTRUDE: using sketch 'Front-1' (#1, 1 entities)`, `solid 2 created
(height 25)`); `ok:true` alone never proves an extrusion happened.

In the GUI, right-clicking a **closed extrudable profile** in the 3D view
(sketch curve, circle, closed polyline — the same `wiresFromEntities`
criterion the EXTRUDE command applies) offers **Extrude…** before Move: a
height dialog in mm (remembers the last value), then the widget selects
the entity and submits `EXTRUDE <h>` through the shared CommandProcessor,
holding at the `Mode [New/Join/Cut/Symmetric] <New>` prompt with the live
ghost — Enter commits New. The headless parity line is plain
`EXTRUDE <h> <id>`; there is no GUI-only path.

---


### S4 — passerelles schéma : `EXPORTNET` et `SCHPLOT`

```
EXPORTNET [protel|kicad] <fichier>     netlist pour un autre outil
SCHPLOT <fichier.svg|.pdf|.dxf>        la feuille à l'échelle 1:1 en mm
```

`EXPORTNET` écrit la netlist du **projet** (la hiérarchie de feuilles est résolue quand la feuille porte des
symboles de feuille ; sinon la feuille seule, et elle le dit). Sans format explicite, l'extension décide :
`.NET` → Protel/Altium, `.kicad_net` → s-expression KiCad. Les deux fichiers sont **déterministes** : composants
triés par désignateur, nets par nom, broches par (désignateur, pin), aucune date — deux exports du même design
sont identiques octet pour octet, ce qui est la condition pour qu'un tiers puisse en faire un diff.

`SCHPLOT` dessine la feuille avec **le même flux de primitives que le canevas** ; la page est l'étendue du dessin
plus 10 mm de marge, en millimètres, sans mise à l'échelle. Une extension inconnue est refusée en la nommant.

`open X.kicad_sch` lit un schéma KiCad 6+ **en consultation** (géométrie, `lib_symbols`, broches transformées) :
vikiCAD ne réécrit jamais un `.kicad_sch`. Pour partager vers Altium : `EXPORTNET protel` + `SCHPLOT .pdf`.

---

### M4 — le filtre par langage de requête : `QUERY` (et `query --filter`)

```
QUERY <expression>                    exécute et rend le compte + les ids en JSON
QUERY SELECT   <expression>           remplace la sélection par le résultat
QUERY DESELECT <expression>           retire le résultat de la sélection
QUERY ZOOM     <expression>           cadre le résultat
QUERY MASK     <expression>           atténue le RESTE et le rend non éditable
QUERY UNMASK                          lève le masque
QUERY MASKSTATE                       ce qui est masqué + le digest de visibilité
QUERY USING SELECTED <expression>     exécute DANS la sélection courante (composition)
QUERY OBJECTS  <expression>           le JSON par objet (pas seulement les ids)
QUERY PREDICATES                      la liste du Query Helper, en headless
QUERY HISTORY | FAV ADD <nom> | FAV LIST | FAV <nom> | SAVE
```

La grammaire est celle d'Altium : prédicats combinés par `And` / `Or` / `Not` (`&&`, `||`, `!` acceptés),
parenthèses, chaînes entre `'` ou `"` avec échappement `\`. `And` lie plus fort que `Or`. Les prédicats sont :

| famille | prédicats |
|---|---|
| PCB (tags `pcb.role`) | `IsPad` `IsTrack` `IsArc` `IsVia` `IsFill` `IsRegion`(`IsPolygon`) `IsBoardText`(`IsText`) |
| schéma (tags `sch.role`) | `IsWire` `IsBus` `IsBusEntry` `IsJunction` `IsNetLabel` `IsPowerPort` `IsPort` `IsPin` `IsSymbol` `IsSheetSymbol` `IsSheetEntry` `IsSchText` |
| appartenance (les deux) | `InNet('X')` `BelongsToComponent('U1')` `InNetClass('X')` (PCB, S6) `OnLayer('X')` `WithinRect(x1,y1,x2,y2)` `Like('champ','motif')` |

**L'univers adressable est la table d'entités** — le seul objet que le noyau modélise. Les nets, classes et
composants ne sont pas des lignes inventées : ils s'atteignent par appartenance, exactement comme Altium.
`InNet` sur une carte vise **les objets sur le net** (pad, piste, arc, via, fill, région) et pas le texte de
désignateur ni les anneaux de perçage d'un plan, qui portent pourtant `pcb.net` dans le fichier : c'est ce qui
fait tomber `InNet('GND')` sur les mêmes chiffres que `NETLIST PCB`. `WithinBoard` n'existe pas — le contour de
carte n'est pas un objet modélisé, et le deviner serait pire que de l'omettre ; `WithinRect` le remplace.

**Toute erreur est localisée** : la sortie nomme la position et le jeton, jamais « erreur de syntaxe ».
Exemple réel : `InNet('VBAT' And` →
`syntax error at 13: expected ',' or ')' after the arguments of InNet opened at 5, found 'And' (token: 'And')`.
Un prédicat inconnu cite son nom, sa position et la liste des prédicats connus ; une arité fausse, une chaîne
non fermée, un reste de ligne sont des erreurs, jamais des valeurs par défaut silencieuses. Un nom d'objet
absent (`InNet('3V3_reg')` sur une feuille qui écrit `+3V3_reg`) donne 0 objet **et le dit** :
`no net named '3V3_reg' in this schematic — did you mean +3V3_reg?`. Un prédicat de la mauvaise famille
(`IsPad` sur un schéma) est une erreur, pas un 0 : « IsPad is a PCB predicate, but this document is a schematic ».

**Le masque est un état, pas un effet.** `QUERY MASK` atténue **le résultat** de 70 % et le rend **non
éditable** (c'est la sémantique que `tests/test_query.cpp` fixe : après `QUERY MASK WithinRect(…)`, c'est
l'objet *dans* le rectangle qui est masqué) ; `SELECT`, `ERASE` et le clic sur le canevas refusent les objets
masqués et le disent. Pour le geste d'Altium — « garder ceci, atténuer tout le reste » — c'est
`QUERY FILTER` (§7f), qui n'inverse rien dans M4 : il masque le complément. `QUERY MASKSTATE` publie
son digest de visibilité (sha256 sur l'état du document : id · couche visible · masqué). Appliquer puis lever
rend le **même** digest — c'est la preuve de réversibilité.

En batch, la même requête passe par le verbe `query`, qui échoue avec un code de sortie non nul :

```sh
$CLI query board.vkd --filter "IsPad And InNet('GND')"
$CLI query board.vkd --filter "InNet('VBAT' And"   # → exit 1, E_QUERY, position + jeton
```

### M3 — cross-select schéma↔PCB et placement piloté depuis le schéma

Altium partage UNE sélection entre l'éditeur de schéma et celui de PCB (Shift+Ctrl+X), ce qui permet
`Tools » Select PCB Components` puis `Reposition Selected Components`, qui place **dans l'ordre de
sélection**. vikiCAD ouvre un document par fenêtre : l'état partagé est donc explicite — une liste
**ordonnée** de désignateurs, construite d'un côté, appliquée de l'autre, hachable et lisible en CLI/IPC.

```
SELECTPCB <sch.vkd|.SchDoc> WHERE <requête>   symboles de la feuille → composants de la carte
SELECTPCB <sch.vkd|.SchDoc> REFS <ref> …      idem, depuis une liste de références
SELECTPCB                                     l'état courant : ordre, ensemble trié, digest
SELECTSCH <sch.vkd|.SchDoc> WHERE <requête>   le sens inverse : requête sur la CARTE ouverte → symboles
SELECTSCH <sch.vkd|.SchDoc> REFS <ref> …
REPOSITION <x>,<y> …                          place la sélection (ou la croisée) DANS SON ORDRE, un point par composant
ARRANGE <x1>,<y1> <x2>,<y2>                   range la sélection (ou la croisée) dans un rectangle (rangée-major)
CLASSPCB <nom> [<sch file> WHERE <requête>]   classe PCB dont les membres sont EXACTEMENT les nets
```

L'ensemble se construit avec le langage de requête de M4, jamais à la main : « sélectionner le bloc
U3+C* » est une expression reproductible, et une faute de syntaxe est signalée avec sa position au lieu
de sélectionner zéro objet en silence. Exemple réel sur S5M0PCBA1 :

```
SELECTPCB S5M0PCBA1.SchDoc WHERE IsPin And InNet('GND')
  named by the sheet (29, sorted): C1 C101 … VREG-3V3 VREG-5V
  on the board      (28, sorted): C1 C101 … VREG-3V3
  named by the sheet, absent from the board (1): VREG-5V
  selection order: TOF_AVG TOF_AVD … PicKit
  selection digest 83358f3b…  (28 component(s), 180 board entities)
```

**L'écart est nommé, pas moyenné** : `VREG-5V` (feuille) et `VREG_5V` (carte) sont le même composant
sous deux graphies ; le rapport dit lequel des deux côtés manque.

**Un composant de carte n'est pas une entité.** Le `.PcbDoc` n'écrit pas de footprint : le composant
est l'ENSEMBLE des entités qui portent `pcb.comp` (pads + texte de désignateur), et son ancre est
**définie** comme le centre de la bbox des pads (le texte ne déplace pas le centre). Toutes les sorties
publient l'ancre, donc la définition est vérifiable sur le dessin.

**L'ordre fait partie de l'état** : le digest est un sha256 sur `ref\n` dans l'ordre de sélection ; deux
sélections des mêmes membres dans un ordre différent n'ont pas le même digest, parce qu'elles placent
différemment. La liste triée est publiée à côté pour les comparaisons d'ensembles.

**Le SUJET de `REPOSITION` / `ARRANGE` : deux états, une seule règle** (issue #15). L'ordre de résolution
est celui d'`ALIGN` : la **sélection du document** d'abord — une entité qui porte `pcb.comp` désigne son
composant, et le composant est son ENSEMBLE d'entités, donc cliquer une pastille déplace la pièce —, la
**sélection croisée** en repli. Conséquence directe : `QUERY SELECT BelongsToComponent('D10')` puis
`REPOSITION 130,13` **place** la pièce (c'était refusé : le refus n'admettait que `SELECTPCB`), et le même
état d'entrée veut dire la même chose dans `ALIGN` et dans `REPOSITION`. La croisée ne peut pas primer
toujours : aucune commande ne la vide, donc elle rendrait le chemin « sélection pure » inatteignable dès le
premier `SELECTPCB`.

Chaque rapport **imprime son sujet** (`subject = the document selection — 1 component(s)`), et si les deux
états sont posés et nomment des pièces différentes, il dit lequel a servi et que l'autre n'a pas été
utilisé. Une sélection **partielle** est permise et nommée (`C1: 1 of 3 entit(ies) selected — a component
is its entity set, so the whole part moves`) ; les objets **sans composant** sont comptés et ne sont pas
placés. **Rien de nommé ?** Le refus donne les **trois** voies — `SELECTPCB …, QUERY SELECT …, PCBDRAG
COMPONENT <ref> <from x,y> <to x,y>` — et un mauvais nombre de points imprime l'ordre **avec l'ancre de
chaque pièce**, c'est-à-dire le point `from` du drag, prêt à taper.

`MOVE` n'est pas l'équivalent : mesuré sur `LED?` d'un board réel, `MOVE 0,0 10,10` transforme ses 6
entités et laisse `PCBINSPECT COMPONENT` rendre **la même origine** (`78.0000 · 54.0000`) — le cuivre a
bougé, la table `Components6` non, et un export nommerait l'ancienne origine.

**Une seule transaction** par `REPOSITION` / `ARRANGE` : un seul `UNDO` remet la carte exactement dans
son état antérieur (le digest du document est la preuve : `78678575…` avant = `78678575…` après
placement+annulation). Un objet masqué (`QUERY MASK`) est hors de portée de l'édition : un composant
dont une entité est masquée n'est pas placé du tout, il est nommé.

`ARRANGE` place les **centres** sur une grille rangée-major depuis le coin haut-gauche, dans l'ordre de
sélection ; il publie chaque centre, la distance au suivant, la plus petite et la plus grande distance,
et la taille du plus gros footprint — car le rectangle borne les centres, pas les corps.
`CLASSPCB` écrit le **modèle de design** (comme `RULESET`) — il ne change ni géométrie ni verdict de
`PCBDRC`. Depuis E4 ce modèle est **journalisé** quand une transaction est ouverte (voir la section
« The rules are EDITABLE and INSPECTABLE from the screen ») : un geste, un undo.

### M2 — aligner et distribuer la sélection SANS casser le câblage (PCB-B3)

Verdict praticien du 2026-11-29 (classe n°2, 10-20×/semaine) : « 4 colonnes d'aplomb : 2 frappes vs
~20 repositionnements », avec la nuance qui commande tout : **« l'alignement doit préserver les fils
connectés, sinon contre-gain »**. KiCad 9 ne l'a pas (issue #6769 encore ouverte) : c'est un des rares
points où être supérieur ne demande pas de rattraper un concurrent.

```
ALIGN LEFT|RIGHT|TOP|BOTTOM|CENTER-H|CENTER-V [REFS <ref> …]
DISTRIBUTE H|V [CENTERS|EDGES] [GAP <mm>] [REFS <ref> …]
```

**Le sujet** est la sélection du document, résolue en **composants** (`sch.comp`, `pcb.comp`, ou
l'attribut `DESIGNATOR` d'un INSERT pour un symbole posé avec `SYMBOL`) : cliquer une broche déplace la
pièce entière. Sélection vide → la sélection croisée de M3 (`SELECTPCB …` puis `ALIGN LEFT`). Le
`REFS` tail nomme les composants directement — c'est le chemin d'un appelant headless.

**La référence** est l'**extrême** dans la direction demandée (le bord gauche le plus à gauche pour
`LEFT`, le plus haut pour `TOP`) ; `CENTER-H`/`CENTER-V` prennent le centre de la boîte de la sélection,
et le rapport dit lequel des deux. `DISTRIBUTE` laisse les deux extrêmes en place et espace les autres
— `CENTERS` (défaut) égalise les écarts entre **centres**, `EDGES` les jeux entre **corps** (le mot
d'Altium : « make the spacing equal »), `GAP <mm>` impose un jeu explicite et ancre le premier. Le
mode employé est toujours imprimé : rien n'est implicite.

**La préservation du câblage est une MESURE, pas une intention** (`core/edit/Arrange.cpp`) :

1. les sommets de fil qui tombent **exactement** sur la pointe d'une broche déplacée **suivent**
   (tolérance `sch::kCoincidentTol`, la même que le netlist) : le fil s'étire au lieu de se détacher ;
2. la transaction est ouverte, le déplacement écrit, puis la **signature électrique** (`ref.broche →
   net`, lue par `sch/buildNetlist`) est **recalculée** ;
3. si elle a changé, **ROLLBACK** immédiat et refus qui **nomme** les broches et les nets :

```
ALIGN RIGHT REFS R1 R3   (R1 et R2 se touchent broche à broche, sans fil)
  ALIGN RIGHT REFUSED — it would CHANGE the wiring (a connection lost or one made by
  contact). Nothing was written…
  R1/2: 'NetC1' → '(no net)'
  R2/1: 'NetC1' → '(no net)'
```

La netlist d'après est alors identique à celle d'avant : le refus n'écrit rien, il n'« annule » pas
après coup.

**Sur une carte**, les nets sont des **étiquettes** (`pcb.net`) : déplacer une pièce ne change aucun
net, ce qui casse est le **cuivre** qui la touchait. Le juge y est donc la **topologie du ratsnest**
(`pcb/computeRatsnest`, PCB-A1) — par net, le nombre d'objets, d'îlots déjà joints et de connexions
manquantes — et **jamais les coordonnées** (un ratsnest qui suit la pièce n'est pas une rupture). Sur
`S5M0PCBA1` (32 nets, 685 objets de cuivre, 0 net incomplet), aligner D9 et D10 est **refusé** en
nommant les nets : `+5V_reg` et `NetD8_4` passeraient de 1 à 2 îlots. Le cuivre attaché ne suit pas
(les pistes restent) : pour déplacer une pièce avec son cuivre c'est `PCBDRAG` et le re-routage.

**Combinaisons** : les six d'Altium entrent dans `Keymap` avec la page d'où elles ont été **lues**
(`shortcut-keys/schematic-editors` : `Shift+Ctrl+L/R/T/B` = aligner par ce bord, `Shift+Ctrl+H/V` =
espacer). `CENTER-H`/`CENTER-V` n'ont **pas** de combinaison Altium : ce sont des commandes, pas des
touches inventées. Elles apparaissent dans le menu construit depuis la table (groupe `Arrange`).

**Mesuré** (`scripts/sch-align-gestures.sh`, règle §1 de `SPEC-ergonomie-schema.md`) : 4 pièces
désalignées + 2 fils, **18 lignes / 151 caractères tapés** pour le faire à la main (4 `MOVE` + 3
`STRETCH` d'extrémités de fil) contre **2 lignes / 24 caractères** (`SELECT …` + `ALIGN LEFT`), même
état final, netlist identique ; le même chemin **sans** déplacer les fils **casse la netlist** — le
contre-gain est mesuré, pas raconté. L'unité prouve le reste (`tests/test_sch_align.cpp`) : arêtes
gauches à 1e-9, écarts de centres à 1e-6, `EDGES` sur deux largeurs différentes, un seul undo par
commande, et un second `ALIGN` sans effet n'ouvre **aucune** étape de journal.

### M11 — la mise à jour schéma→PCB : `ECODIFF` et `ECO` (PCB-B4)

Le verdict du praticien (2026-11-29) : « le cœur = **statut par entrée** + **application partielle** ;
les catégories configurables sont du confort secondaire ». L'exemple vécu : « rejouer proprement une
mise à jour schéma→PCB partielle — j'accepte les nouveaux nets, je refuse le re-placement ».

```
ECODIFF [<sch.vkd|.SchDoc>] [JSON]   le diff du PCB ouvert contre ce schéma, gardé en session
ECODIFF <sch> LIB <f.PcbLib|.IntLib> [AT <x>,<y> [ROT <deg>]]
                                     + la bibliothèque d'empreintes et le point où poser les
                                       pièces ajoutées (état de SESSION, comme le diff)
ECO                                  les statuts de la session (fait / refusé + raison / en attente)
ECO JSON                             le même, pour une machine
ECO APPLY <id> [<id>…] | ALL         applique ces entrées, UNE TRANSACTION CHACUNE
ECO SKIP <id> [<id>…] | ALL          écarte ces entrées de la session
```

**Une entrée = un changement**, avec un identifiant **lisible et stable** (`net.add:N$9`,
`net.rm:NetPIC24F_11`, `net.ren:NetC7`, `net.chg:GND`, `comp.add:C99`, `comp.rm:C105`,
`comp.desig:VREG-5V`, `fp.chg:C1`, `val.chg:R1`, `con.add:width/net/+3V3`, `con.chg:…`) : deux
exécutions sur les mêmes fichiers rendent **les mêmes identifiants dans le même ordre**, donc `ECO
APPLY <id>` s'écrit à la main.

**Ce que chaque entrée fait — et ce qu'elle refuse, dit AVANT tout apply :**

| entrée | applicable quand | refus (nommé, avec le compte) |
|---|---|---|
| `net.add` | tous les pads du net existent sur le PCB et ne portent aucun net | un pad absent (la pièce n'est pas sur la carte) ou déjà sur un autre net |
| `net.rm` | le net n'est pas routé | le net porte N objets de cuivre : vider le net laisserait du cuivre finir sur rien — `PCBTRACKDEL` d'abord |
| `net.ren` | aucune règle de conception n'est visée sur l'ANCIEN nom | une règle `InNet('<ancien>')` : renommer la re-ciblerait silencieusement sur rien |
| `net.chg` | tous les pads manquants existent et sont libres | un pad absent / déjà sur un autre net ; les pads EN TROP sont nommés mais non effacés (c'est l'affaire d'une autre entrée) |
| `comp.rm` | aucun net de la pièce n'est routé | ses pads sont sur des nets ROUTÉS (N objets) : supprimer la pièce laisserait du cuivre sur rien |
| `comp.add` | la feuille énonce l'empreinte, une bibliothèque nommée la porte (`ECODIFF … LIB`), les **noms de pastilles** du motif sont ceux des broches de la feuille, et une position est énoncée (`AT x,y [ROT deg]`) : verse pads, contour et texte de désignateur en **une transaction** | pas d'empreinte énoncée / pas de bibliothèque nommée / le motif absent de la bibliothèque (liste imprimée) / noms de pastilles divergents / pas de position — le refus **nomme** ce qui manque, dans cet ordre |
| `comp.desig` | toujours (même jeu de pads, candidat unique) : réécrit `pcb.comp`, le TEXTE de désignateur (Texts6) et la ligne de la table | — |
| `fp.chg` | jamais : la table porte un NOM d'empreinte, pas sa géométrie. **Aucune entrée sur `S5M0PCBA1`** : les 41 désignateurs partagés énoncent le MÊME nom des deux côtés | — |
| `val.chg` | la carte énonce une valeur (une carte native peut ; Components6 n'écrit que PATTERN) — sinon **aucune entrée**, et le rapport le dit une fois | — |
| `con.add` / `con.chg` | la directive M5c devient une règle de carte dans le set `eco` (priorité sous les sets importés), ou remplace la valeur d'une règle qui vise déjà ce sujet | — |

**Rien n'est inventé pour faire nombre.** Un net dont la seule divergence est une pièce déjà portée
par une entrée `comp.*` **n'est pas répété** : la liste des non-répétés est imprimée (`note:`), et la
pièce porte le changement. Sur S5M0PCBA1 cela retire exactement le `net.chg:+5V_reg` que la paire
`VREG-5V`/`VREG_5V` explique.

**D'où vient l'empreinte qu'une feuille énonce.** Le paramètre `RECORD=41 NAME=Footprint` n'est pas
la seule source : Altium écrit l'empreinte dans une **liste d'implémentation** — `RECORD=1` ←
`RECORD=44` ← `RECORD=45` (`MODELTYPE=PCBLIB`, `ISCURRENT=T`). `S5M0PCBA1.SchDoc` n'a **aucun**
paramètre `Footprint` et **44** listes d'implémentation : le lecteur marche la chaîne (le modèle
courant gagne, un périmé sert de recours, le paramètre reste prioritaire s'il existe), donc **44/44**
pièces énoncent leur empreinte. Conséquence mesurée sur cette paire : `ECODIFF` reste à **46
entrées / 26 applicables / 0 `fp.chg`**, et les **41** désignateurs que les deux côtés partagent
énoncent le **même** nom de motif — le refus de `comp.add:VREG-5V` nomme donc enfin l'empreinte
manquante (`SOT230P700X180-4N`) au lieu d'affirmer que la feuille n'en énonce aucune.

**Mesuré sur les fichiers S5M0** (`ECODIFF` entre `S5M0PCBA1.SchDoc` et le `.PcbDoc` importé) :
**46 entrées** — 9 net ajouté, 5 retiré, 22 renommé, 3 changé, 1 composant ajouté, 6 retiré — dont
**26 applicables en l'état** ; les 22 renommages reproduisent exactement les compteurs de
`NETLIST CROSS`. Deux exécutions → mêmes identifiants (sha256 de la liste : `aeb1b82d…`, identique sur
les deux passes). `ECO APPLY ALL` sur une copie : **26 appliquées · 20 refusées**, et `PCBDRC`
avant/après reste à **0 violation** (largeur 400 objets mesurés, clearance 709 → 720 objets,
131 075 → 135 390 paires, 0 violation) : aucune violation introduite.

**Une transaction par entrée** (`TransactionScope` dans `core/pcb/Eco.cpp`) : un `UNDO` défait
l'entrée qu'on vient d'appliquer, pas les autres. `ECO` garde le statut de chaque entrée pour la
session : une entrée déjà appliquée n'est pas réappliquée par `ALL`, une entrée refusée garde sa
raison.

**`comp.add` applique depuis PCB-ECO3 / `t_b2749249`.** La géométrie vient d'une bibliothèque Altium
nommée par la session (`ECODIFF <sch> LIB <f.PcbLib|.IntLib>`), lue une fois ; le point vient de
`AT x,y [ROT deg]` — une feuille n'énonce aucune coordonnée de carte, donc **sans `AT` l'entrée reste
refusée** (le comportement d'avant, « 26 applicables », est préservé à l'identique). Le versement
passe par le **même** code qu'une empreinte de `share/footprints` : `io/altium/PcbLibBlock.cpp` verse
le résultat de lecture du `.PcbLib` dans un `BlockDef` (pastilles par `pcb::padGeometry`, arcs en
polyligne à 16 segments comme `PcbDocIo::addArc`, murs/rectangles/textes = entités du lecteur), puis
`pcb::insertPcbLibFootprint` le pose avec les tags `pcb.comp`/`pcb.pad`/`pcb.net=""` et la ligne
`Components6` — **une seule transaction, un seul UNDO**. Le motif est re-résolu à l'apply (la
bibliothèque peut avoir changé), et les **noms de pastilles** du motif sont comparés aux broches de la
feuille **avant** tout versement : un motif dont les pads ne sont pas les broches placerait une pièce
inconnectable, c'est un refus nommé.

**Mesuré sur la paire S5M0 et le vrai `LDL1117S50R_.IntLib`** (sha256 `7299eeea…c55`) :
`ECODIFF … LIB <intlib> AT 88,78` → **46 entrées · 27 applicables** (26 sans `LIB`/`AT`),
`comp.add:VREG-5V` applicable ; `ECO APPLY comp.add:VREG-5V` → **1 appliquée · 0 refusée**,
**+21 entités** (4 pastilles + 14 traits + 2 arcs + le texte de désignateur), pastilles posées à
(84.985, 80.300), (84.985, 78.000), (84.985, 75.700), (91.015, 78.000) — l'ancre et les offsets de la
bibliothèque, rotation 0 ; `UNDO` restitue le digest (`882dc44fda37dbfa…`, la valeur d'alors : le
perçage n'était pas encore porté, § LIB-12) et la même entrée se
réapplique ensuite (donc la pièce avait bien disparu).

**Limite nommée du DRC, et comment elle a été mesurée.** `PCBDRC` **ne mesure pas** une pastille sans
net (`Drc.cpp` `collectObjects` : `pcb.net` vide ⇒ `continue`), donc « 0 violation avant / 0 après »
est vrai mais ne juge pas le placement. Le placement a donc été jugé séparément, dans un processus
jetable : verser la pièce, **re-diffuser**, appliquer les `net.add`/`net.chg` qui donnent leurs nets à
ses 4 pastilles, puis DRC → **1122 objets mesurés, 266 147 paires, 0 violation** (contre 1110 / 259 066
avant : les 12 objets neufs sont bien mesurés). C'est ce chiffre-là qui dit que la position `(88,78)`
est propre ; le 0/0 de la preuve d'acceptation dit seulement que le versement n'a rien cassé d'autre.

### M9 — les dimensions de pad par couche : `PCBPADSTACK` (PCB-B5)

Le verdict du praticien (2026-11-29) classe M9 en n°5 et le **reformule**, et c'est la
reformulation qui est le mandat : « le cas fréquent n'est pas la forme exotique : c'est **mêmes formes,
dimensions différentes par couche** (antipad, thermal relief surface/plan) ». Donc pas de Crosspad :
le pad annulaire dont le diamètre sur le plan intérieur n'est pas celui de la surface, et dont le
raccordement à ce plan est soit **vidé** (antipad), soit **thermique** (spoke + air gap).

```
PCBPADSTACK <designator>.<pad>                     le pad tel qu'il est DESSINÉ + sa table
PCBPADSTACK <pad> JSON                             le même, pour une machine
PCBPADSTACK <pad> SIZE <couche>=<w>x<h> …          le cuivre sur ces couches (mm)
PCBPADSTACK <pad> ANTIPAD <couche>=<mm>|NONE       le plan vide ce jeu autour du pad
PCBPADSTACK <pad> THERMAL <couche>=<spoke>x<gap>|NONE   …ou le raccorde par un thermique
PCBPADSTACK <pad> RESET [<couche>]                 jette la table (ou une couche)
```

`<couche>` est `TOP`, `BOTTOM`, `MID<n>`, `INNER` (toutes les couches intérieures) ou un numéro
Altium 1..32. **`INNER` est le « mid » d'Altium** : une entrée au lieu de trente identiques, et une
couche exacte la surclasse toujours.

**Le modèle** (`core/pcb/PadStack.h`) : le cuivre d'un pad sur la couche où il est **dessiné** est la
géométrie de l'entité — elle ne bouge jamais, donc un document sans table est exactement le document
qu'il était, digest compris. La table ne porte que les **autres** couches : une taille qui surclasse
celle du dessin, et/ou le style de raccordement au plan. Sur l'entité, c'est **une** clé d'extension
(`pcb.padstack`) : `Entity::toJson` part du sac d'extensions, donc le `.vkd` la persiste déjà, et un
pad sans table n'a simplement pas la clé — la compatibilité de lecture est structurelle, pas
versionnée. `padFrame()` est l'**inverse** de `padGeometry()` (centre, rotation, forme, taille), ce
qui permet de bâtir l'outline d'une autre couche sans stocker une deuxième copie du placement.

**Refus nommés** : une couche qui n'est pas du cuivre ; une couche que la carte ne porte pas ; la
couche où le pad est **dessiné** (son cuivre y EST le dessin — sauf pad traversant, code 74, qui n'a
pas une telle couche) ; une dimension absurde (0, négative, > 25,4 mm) ; un raccordement plan sur une
couche où le pad n'a aucun cuivre ; et `ANTIPAD` **et** `THERMAL` sur la même couche (une couche est
vidée ou raccordée, pas les deux).

**Ce que l'import Altium en fait — mesuré, pas supposé.** `Pads6` sous-record 5 : le mode de pad est à
l'octet 62 (`0` simple, `1` top/middle/bottom, `2` full stack) ; le sous-record 6 porte la table
29 couches (651 octets sur ces cartes ; les 596 octets que lit KiCad 9 `APAD6` sont X 0..115,
Y 116..231, formes 232..260, bloc de perçage depuis 275). Sur **S5M0PCBA1 : 202 pads — 148 simples,
2 top/middle/bottom, 52 avec la table, et AUCUN pad n'énonce une dimension différente par couche**
(idem PCBB1 : 223 pads, 24 tables, 0 différence). Les 5 pads qui diffèrent vraiment (2 sur A1, 3 sur
B1) diffèrent en **forme** (haut rect / milieu cercle / bas rect, tailles égales) : la table de formes
est lue et **comptée**, pas appliquée — le modèle porte des dimensions, et l'écart est nommé dans un
warning (`Pads6: 2 pad(s) state a different SHAPE per layer`). Une table qui répète le dessin n'est pas
écrite : 52 pads d'A1 ont une table et **0** reçoit une entrée.

**Le DRC mesure la couche** (`objOnLayer`, `core/pcb/Drc.cpp`) : chaque objet est mesuré tel qu'il est
**sur la couche considérée**, et le sondeur du routeur (`probeSegment`) comme la liste d'obstacles
(`blockingCopper`) passent par la même géométrie — sinon le routeur validerait un passage que le DRC
refuse ensuite. Deux compteurs rendent la panne visible (`padsWithStack`, `clearancePerLayer`) : une
carte qui porte des tables avec un zéro au second est un chemin mort, pas une carte propre. Le
raccordement au plan est **stocké et rapporté, pas mesuré** : le cuivre d'un plan est un pour, lu
comme une enveloppe.

```
$ vikicad-cli open A.vkd --exec "PCBPADSTACK VREG_5V.02 SIZE TOP=1.6x1.6" \
      --exec "PCBPADSTACK VREG_5V.02 ANTIPAD BOTTOM=0.32" --exec "PCBPADSTACK VREG_5V.02" --exec "PCBDRC"
PCBPADSTACK VREG_5V.02: TOP copper 1.6000 x 1.6000 mm
  1 layer(s) differ from the drawing · document digest 8f5b8213f1a1d2c8
  one UNDO takes this command back (one transaction, one entity)
PCBPADSTACK VREG_5V.02: BOTTOM antipad 0.3200 mm
VREG_5V.02: drawn 1.3700 x 1.3700 mm, circle, on MULTI
  TOP: copper 1.6000 x 1.6000 mm
  BOTTOM: copper = the drawn size · antipad 0.3200 mm (cleared, no connection)
  pad stack  1 pad(s) with a per-layer table; 393 pair(s) measured with the layer's own copper
  closest    0.1016 mm between +3V3_reg / NetPIC24F_12 (track/via pair, layer 1)
  note: 1 pad(s) declare a plane connection (antipad or thermal relief); the plane's own copper is a
        pour, read as an outline, so that connection is stored and reported but NOT measured
```

**Sur la carte de référence, rien ne bouge** : `S5M0PCBA1` garde son digest
`6d3805503dca1e58…` et son `PCBDRC` (largeur 400 objets / 0 violation ; clearance 709 objets,
131 075 paires, 0 violation, plus proche 0.1016 mm) ; `S5M0PCBB1` garde `6f0512e404ab4d2c…`. En
grossissant le cuivre TOP d'un seul pad traversant (`VREG_5V.02`) à 3,0 mm, **6 violations
apparaissent**, toutes sur ce pad et cette couche, avec `(the pad's per-layer copper is what was
measured)` dans le détail ; `RESET` ramène la carte au digest près.

### LIB-1 — la bibliothèque d'empreintes native : `FOOTPRINT` et `FOOTLIB`

Le pendant « carte » de `SYMBOL`/`SYMBLIB` (§2d), et la décision de Lex du 2026-12-01
(« les deux en échange, natif à nous ») : le modèle d'empreinte est le NÔTRE, Altium et KiCad
sont des passerelles qu'on lit et qu'on écrit plus tard.

Une empreinte est **un bloc**, pas un second modèle : un `BlockDef` d'un `.vkd` de
`share/footprints`, dont les pastilles sont exactement les entités que le lecteur `.PcbDoc`
écrit déjà (`pcb.role="pad"`, `pcb.pad`, `pcb.layer`) — construites par `pcb::padGeometry`,
le même constructeur que le DRC et l'importeur, donc une pastille de bibliothèque et une
pastille de carte ne peuvent pas être deux formes différentes. Son contour sérigraphié est
une `PolylineEntity` ordinaire (`pcb.role="track"`, couche 33).

```sh
FOOTPRINT R_0603 100,50              # nom, point d'insertion (rotation 0, pas de miroir)
FOOTPRINT R_0603 100,50 90 X R7      # + rotation (deg), miroir (X|Y|BOTH|NONE), refdes
FOOTLIB                              # racines, empreintes, hauteur, courtyard, lien du trio
FOOTLIB R_0603                       # une empreinte : ses pastilles dans SON repère
FOOTLIB JSON [R_0603]                # jumeau machine (footprints[], trio[])
```

```
$ vikicad-cli new --exec "FOOTPRINT R_0603 100,50" --save-as /tmp/board.vkd
FOOTPRINT R_0603 at (100.000,50.000) rot=0.0 mirror=none designator=R1 pads=2 entities=8
  pad 1 at (99.175,50.000) size=0.800x0.950 shape=rect layer=TOP
  pad 2 at (100.825,50.000) size=0.800x0.950 shape=rect layer=TOP
$ vikicad-cli open /tmp/board.vkd --exec "DESCRIBE"
layer 'PCB_Cu_Top': 2d=5 polyline=5 · layer 'PCB_Overlay_Top': 2d=12 polyline=10 text=2
```

- L'ordre des étages est fixe : **nom, point, rotation, miroir, refdes** ; tout ce qui suit le
  point est optionnel, et le refdes prend le préfixe de la bibliothèque (`R1`, puis `R2`…).
- Une pièce posée est un **ensemble d'entités plates** taguées `pcb.comp` (la définition de M3,
  `pcb/CrossSelect.h`) : `PCBRATSNEST`, `PCBDRC`, `REPOSITION` et l'export la voient comme une
  pièce importée. C'est aussi pourquoi une seule transaction couvre tout le versement — un seul
  `UNDO` reprend les pastilles, la sérigraphie et le texte de refdes.
- **Les métadonnées vivent dans le bloc** (`BlockDef::meta`, objet `footprint`) : nom, hauteur
  (mm), courtyard, couche de référence, préfixe, tags, et les deux noms du **trio**. Le `.vkd`
  est donc la source de vérité ; `share/footprints/index.json` en est DÉRIVÉ et porte le lien
  qui n'existait nulle part : `symbol ↔ footprint ↔ model3d`, par nom canonique.
- **Le courtyard porte sa couche** (`courtyard.layer`, carte LIB-10) : le format Altium n'énonce
  aucun champ courtyard, la couche est donc une convention de vendeur — `MECH15` chez Altium
  lui-même, `MECH16` chez UltraLibrarian, `F.CrtYd`/`B.CrtYd` chez KiCad — et un rapport qui ne la
  nomme pas cache la différence. `courtyard.rejected_layer` nomme la couche qu'un repli n'a pas
  utilisée (voir LIB-6 ci-dessous) ; un bloc antérieur ne les énonce pas.
- La bibliothèque est **générée**, pas écrite à la main :
  `cmake --build build/debug --target footprintc && ./build/debug/tools/footprintc share/footprints`.
  L'outil relit chaque `.vkd` qu'il vient d'écrire pour bâtir l'index — un index qui
  contredirait les documents est impossible à produire.
- Limites nommées, pas devinées : le miroir est **géométrique** (le vocabulaire de `SYMBOL`) et
  ne bascule pas la pièce côté bas (`pcb.layer` reste celle du bloc) ; un `.PcbDoc` peut
  nommer un motif que la bibliothèque ne porte pas encore ; l'insertion ne crée pas de table
  `Components6` sur un document qui n'en a pas, et le dit.

### LIB-3 — le retour : `EXPORTPCBLIB`, une bibliothèque Altium depuis nos blocs

La passerelle dans l'autre sens (`io/altium/PcbLibWriter.{h,cpp}`, carte `t_fef5ce0b`) : une
empreinte NATIVE (bloc de `share/footprints`, celui que `FOOTPRINT` verse) ressort en `.PcbLib`
qu'un autre outil ouvre. Rien n'est dégradé en silence — un champ que l'écrivain ne peut pas
énoncer refuse l'export **entier** en le nommant, et le fichier est relu après écriture avant que
la commande dise qu'elle a réussi.

```sh
EXPORTPCBLIB out.PcbLib              # TOUTES les empreintes de la bibliothèque, dans un fichier
EXPORTPCBLIB out.PcbLib R_0603       # une ou plusieurs, nommées
EXPORTPCBLIB dossier/                # une `<NOM>.PcbLib` par empreinte dans le dossier
```

```
$ vikicad-cli new --exec "EXPORTPCBLIB /tmp/lib"
EXPORTPCBLIB: /tmp/lib/R_0603.PcbLib — 1 footprint(s), 2 pad(s), 5 track(s), … — 4096 byte(s),
              sha256 5249aa0e…a18e
  digest(s): 0f2d34e0fc366a5b00acea5ef3849382d6d04150343b34b95a75c5c37f6e4125
  verified: the file re-reads and writes again to the same bytes (fixed point of the writer)
```

- **L'ordre de la bibliothèque est celui du conteneur** (nom le plus court d'abord, puis le nom en
  majuscules — la règle de recherche du répertoire MS-CFB, exposée en `altium::cfbNameCompare`).
  C'est ce qui rend `write(read(fichier)) == fichier` vrai quel que soit l'ordre demandé, et c'est
  la vérification que la commande imprime : `verified`.
- **Round-trip mesuré** : lire `SOT230P700X180-4N` du vrai `LDL1117S50R_.IntLib`, l'écrire, le
  relire → **même digest** (`a8929543…bf57b`), mêmes 4 pastilles à 1 nm, même hauteur, même
  courtyard, et le corps 3D repris **octet pour octet** (`PcbLibModel::body`). Le digest
  (`pcbLibFootprintDigest`) couvre chaque champ du résultat de lecture à la résolution du format
  (1 nm, 1e-4 degré) ; `pcbLibFootprintDigestLines` dit quel champ a bougé quand deux diffèrent.
- **Longueur des records = ce que le lecteur énonce** : arc 45 octets, piste 33, texte 35, fill 37,
  pad 110 (ou 120 quand il énonce une rotation de trou et une plage de couches), région 22 + anneau,
  modèle 22 + propriétés. Les octets que le lecteur ne décode pas sont **zéro**, jamais inventés.
- **Refus nommés** : nom vide / > 31 caractères / non Latin-1 / en double, pastille sans
  désignateur ou sans taille, texte sans chaîne, région qui énonce des TROUS (le lecteur en compte
  le nombre, pas les anneaux), corps 3D `EMBED` sans octets, `|` dans un champ de propriété, liste
  vide. Un refus n'écrit **aucun** fichier.
- **Limites nommées** (dites dans `named` à chaque écriture) : la pile de couches de `Library/Data`
  (un vrai fichier en porte 91 ko de `V9_MASTERSTACK_*`, que notre lecteur ignore), la table de
  cuivre par couche d'une pastille (sous-record 6), et les champs d'en-tête non décodés.

### LIB-4 — la seconde passerelle : `IMPORTKICADMOD` / `EXPORTKICADMOD` (`.kicad_mod`)

Altium n'est pas le seul chemin d'échange : KiCad est le format **texte**, lisible et éditable à la
main, celui que la communauté produit le plus, et la passerelle de secours quand un `.PcbLib` est
d'une version que notre lecteur ne couvre pas. Les deux sens vivent dans la même famille
`FOOTPRINT`/`FOOTLIB`, donc dans le `CommandProcessor` unique (CLI, IPC, GUI) :

```sh
IMPORTKICADMOD f.kicad_mod              # lire : empreintes, pastilles, graphismes, modèle 3D
IMPORTKICADMOD f.kicad_mod out.vkd      # …et l'écrire en document natif (un bloc, comme share/footprints)
EXPORTKICADMOD out.kicad_mod R_0603     # une empreinte native → un fichier KiCad
EXPORTKICADMOD dossier/                 # une `<NOM>.kicad_mod` par empreinte du dossier
```

```
$ vikicad-cli new --exec "IMPORTKICADMOD ~/computer/kicadmod-ref/SOP65P490X110-8N.kicad_mod /tmp/lib/SOP65.vkd"
IMPORTKICADMOD: … — 'SOP65P490X110-8N', syntax 20221018, layer F.Cu, attr smd — 8 pad(s), 12 graphic(s),
                2 text(s), 1 model(s), height 0.000 mm
  pad 1 smd roundrect 1.470x0.480 @ (-2.150,0.975) rratio 0.060 [F.Cu F.Paste F.Mask]
  …
  block: 8 pad(s), 12 stroke(s), 2 text(s)
  digest: ea7292270b9dd6327d30e9562b49543b0a808702e032f18b17aa6007a8205a7d
IMPORTKICADMOD: wrote /tmp/lib/SOP65.vkd (22 entities, 8 pad(s)); re-read: the same 8 pad(s)

$ vikicad-cli new --exec "EXPORTKICADMOD /tmp/lib"
EXPORTKICADMOD: /tmp/lib/R_0603.kicad_mod — 2 pad(s), 5 graphic(s), 0 text(s), 0 model(s) — 1058 byte(s), …
  digest: 47a4aeec…f3877
  verified: the file re-reads and writes again to the same bytes, with the same digest (fixed point)
```

- **Les deux générations de syntaxe sont lues** : `(module … (layer F.Cu) (tedit …))` (KiCad 5,
  `version = 0`) et `(footprint "…" (version N))` (KiCad 6+). Un `(version N)` inconnu — ou absent
  sur la forme moderne — est un **refus nommé** qui cite les versions connues (20211014, 20221018,
  20240108, 20241229). Un lecteur qui devine la grammaire d'un fichier plus récent perd en silence
  ce qu'il ne comprend pas : c'est exactement ce qu'on refuse.
- **Repère** : KiCad écrit en millimètres **Y vers le bas**, le document dessine **Y vers le haut** —
  un seul retournement, à la frontière (`(x,-y)`), comme pour `.kicad_sch`. Les **angles ne sont pas
  retournés** : mesuré contre le tracé SVG de KiCad 9 lui-même, `(at 0 0 30)` dessine l'axe long à
  30° **anti-horaire à l'écran**, ce que la rotation du document veut dire aussi.
- **Les arcs sont normalisés en trois points** (début, milieu, fin) à la lecture : KiCad 5 les énonce
  `(start CENTRE) (end POINT) (angle SWEEP)`, KiCad 6+ `(start/mid/end)`. Les deux générations
  comparent donc égal, et l'écrivain n'émet qu'une forme.
- **Couches** : une seule table (`kicadLayerTable()`) fait la correspondance nom KiCad ↔ code du
  document, et trois choix y sont écrits : `F.CrtYd`/`B.CrtYd` → mécanique 15 (le courtyard, celui
  d'Altium et le nôtre), `F.Fab`/`B.Fab` → mécanique 13 (le corps, comme la bibliothèque Altium
  mesurée), et les couches utilisateur (`User.Drawings`, `User.Comments`, `User.Eco1/2`, `Margin`)
  → les mécaniques 14/16/1/2 et le keep-out. Une couche sans code n'est **jamais** devinée : elle
  est portée avec le code 0 et son nom KiCad (`pcb.kicad_layer`), que l'écrivain remet tel quel.
- **La hauteur** n'existe pas dans `.kicad_mod` (KiCad la dérive de la boîte du modèle 3D). Nous
  l'écrivons en `(property "Height" "0.5")`, que KiCad 9 **parse et conserve verbatim** (mesuré :
  `kicad-cli fp upgrade --force` la garde), et le lecteur la relit. Absente = 0, jamais devinée.
- **Pont vers le natif** (`io/kicad/KicadModBlock.h`) : les pastilles deviennent les mêmes entités que
  celles d'un `.PcbDoc` (par `pcb::padGeometry`), les traits des `track`, les arcs des polylignes à 16
  segments (`arc`), les rectangles/`fp_poly` remplis des `fill`/`region`, les textes des `text`.
  Ce que le document ne tient pas est **nommé** : une pastille `roundrect` est portée en RECTANGLE
  avec son rayon cité (la règle que `PcbDocIo` applique déjà aux pastilles arrondies d'Altium) — sauf
  si le rayon vaut la demi-largeur, où c'est un stade et l'ovale est exact ; une pastille
  `trapezoid` est REFUSÉE ; le foret n'est pas porté (le document énonce un contour) ; le modèle 3D
  reste une RÉFÉRENCE (la carte LIB-5 porte le champ natif).
- **L'écrivain est l'inverse du lecteur** : le fichier est relu, réécrit, et seuls des octets
  identiques et un digest identique font un `ok` (`verified`) ; un refus n'écrit aucun fichier. Le
  digest (`kicadModFootprintDigest`) ne replie **pas** la génération de syntaxe ni le générateur :
  `(module …)` et `(footprint …)` sont la même empreinte.
- **Juge tiers** : `kicad-cli 9.0.8` de la machine. `kicad-cli fp upgrade <lib.pretty> -o out --force`
  fait **parser** le fichier par KiCad et le ré-émet ; `kicad-cli fp export svg <lib.pretty> -l F.Cu`
  le trace. Sur le vrai `SOP65P490X110-8N` (SnapEDA, sha256 `8a638d02…6832`) la comparaison
  pastille par pastille avec la réémission de KiCad donne **8/8, écart 0,000000000 mm** ; idem pour
  `R_0603` (2/2) et `SOT23` (3/3) écrits par `EXPORTKICADMOD`.

### LIB-4b — la bibliothèque de SYMBOLES : `.SchLib` et `.kicad_sym`, lus ET écrits

Le trou du plan : l'empreinte et le 3D étaient couverts, le **symbole** ne l'était pas — alors qu'un
composant est un trio (symbole + empreinte + modèle 3D) et qu'une archive UltraLibrarian/SnapEDA
livre exactement les deux formats du symbole à côté de ceux de l'empreinte. Quatre verbes, dans le
`CommandProcessor` unique (CLI, IPC, GUI), et le même contrat que les passerelles d'empreinte :

```sh
IMPORTSCHLIB f.SchLib [dossier]     # Altium : lire (et écrire les .vkd natifs, un par symbole)
IMPORTKICADSYM f.kicad_sym [dossier] # KiCad : idem
EXPORTSCHLIB out.SchLib [nom …]     # nos blocs → une bibliothèque Altium (ou un dossier)
EXPORTKICADSYM out.kicad_sym [nom …] # nos blocs → une bibliothèque KiCad (ou un dossier)
```

```
$ vikicad-cli new --exec "IMPORTSCHLIB ~/computer/schlib-ref/STM32H723ZGT6.SchLib /tmp/lib"
Altium symbol library — 1 symbol(s), 159 record(s), version 5.0
  symbol STM32H723ZGT6 — 144 pin(s), 1 shape(s), designator 'B?', footprint 'QFP50P2200X2200X160-144N'
  STM32H723ZGT6: 144 pin(s), 1 shape(s), footprint '…', pins digest 9184502e94d4
    trio: footprint 'QFP50P2200X2200X160-144N' is not yet in the footprint library
  wrote /tmp/lib/STM32H723ZGT6.vkd — 149 entity/ies, 144 pin(s), digest 9184502e94d4 (same before and after the write)

$ vikicad-cli new --exec "EXPORTSCHLIB /tmp/out/STM32.SchLib STM32H723ZGT6"
EXPORTSCHLIB: /tmp/out/STM32.SchLib — 1 symbol(s), 144 pin(s), 2 shape(s), 11264 byte(s),
              read back identical, byte fixed point
```

- **Deux trames dans un même flux.** Un `.SchLib` est le conteneur OLE2 du `.SchDoc`, mais chaque
  record est `u32 en-tête + payload` dont les **24 bits bas sont la longueur** et **l'octet haut le
  format** (0 = texte `|CLÉ=VALEUR|`, 1 = binaire). Lire l'en-tête comme une longueur simple — ce
  que le lecteur `.SchDoc` fait, à juste titre, pour des records texte — transforme la **première
  broche** en record de 16 Mo. Mesuré sur les 52 `.SchLib` du corpus (162 symboles, 2 332 broches) :
  cette trame consomme chaque flux exactement, 0 trame cassée.
- **Une broche est le seul record binaire** : `u8 code = 0x02`, index de propriétaire, id de partie,
  mode d'affichage, quatre codes IEEE, une chaîne Pascal de description, type formel, **type
  électrique 0..7**, conglomérat (orientation 0..3, caché, nom affiché, numéro affiché), longueur et
  position en `i16` (1/100 pouce), couleur, puis cinq chaînes Pascal (nom, désignateur, deux
  identifiants d'échange, valeur par défaut). Le type électrique a **huit** valeurs, pas six :
  `sch.elec` porte donc aussi `open_collector` et `open_emitter` (le corpus en contient 7 et 9) —
  les replier sur `output` rendrait le round-trip menteur.
- **Un `.SchLib` = un stockage par symbole** (`<LIBREFERENCE>/Data`), et l'en-tête est un **index** :
  `COMPCOUNT`, `LIBREF0..`, `COMPDESCR0..`, `PARTCOUNT0..`, plus la table de polices `SIZE1..SIZE7`
  (un texte n'énonce qu'un `FONTID`). Les clés d'en-tête **ne sont pas à casse fixe** d'un writer
  Altium à l'autre (`COMPCOUNT` en 5.0, `CompCount` en 5.3) : toute lecture de propriété se fait en
  majuscules, sinon une bibliothèque parfaitement saine répond « pas de COMPCOUNT ».
- **Refus nommés** : en-tête qui n'est pas une bibliothèque de symboles (un `.SchDoc` est refusé en
  le disant, et renvoyé vers le lecteur de feuilles) ; **version non couverte** (seule la 5.x est
  mesurée — une 6.0 est refusée, pas devinée) ; `COMPCOUNT` absent ; code binaire ≠ 0x02 ; type
  électrique hors 0..7 ; trame qui ne consomme pas son flux ; nom de symbole > 31 caractères (la
  limite d'un nom de stockage MS-CFB).
- **Lus et NON modélisés, nommés** : les flux annexes facultatifs (`PinPackageLength`,
  `PinSymbolLineWidth`, `PinTextData`, `PinFrac`, `PinDesc`, `PinMiscData`, `PinWideText`,
  `PinPropagationDelay`, `PinFunctionData`) sont comptés et listés ; une image (`RECORD=30`) et les
  records de harnais sont sautés par type. Le `.vkd` écrit ne les recrée pas : Altium les dérive.
- **KiCad** : `(kicad_symbol_lib (version N) …)`, un fichier = **plusieurs** symboles, sous-symboles
  `<NOM>_<unité>_<style>` (l'unité 0 est commune). Repère **Y vers le haut**, comme le document :
  rien n'est retourné ici (contrairement à `.kicad_mod`). Version inconnue (connues : 20211014,
  20220914, 20231120, 20241209) = refus nommé ; `(extends "X")` dont la base manque = refus nommé
  (un symbole dérivé lu seul perdrait toutes ses broches).
- **La broche s'énonce à l'envers** : Altium donne l'extrémité **corporelle** et la direction qui
  s'en éloigne, KiCad l'extrémité **électrique** et l'angle qui va **vers** le corps. Le pont
  inverse les deux, et la preuve est un même composant lu par les deux chemins : **144/144 broches,
  mêmes numéros, mêmes noms, mêmes directions, écart de position 0,000000 mm** — et le **même digest
  de table de broches** (`9184502e94d4`).
- **Le trio** : le champ `FOOTPRINT` du symbole (`RECORD=45 MODELTYPE=PCBLIB`, propriété
  `"Footprint"` côté KiCad) atterrit dans l'`ATTDEF FOOTPRINT` du bloc **et** dans `meta.symbol`, donc
  `SYMBLIB` l'affiche et `SYMBLIB JSON` le publie avec `footprintInLibrary` (le nom existe-t-il dans
  la bibliothèque d'empreintes ?). Mesuré : le `.SchLib` et le `.kicad_sym` de la même archive
  annoncent `QFP50P2200X2200X160-144N`, et l'index d'empreintes bâti depuis le `.kicad_mod` de la
  même archive répond `true`.
- **L'écrivain est l'inverse du lecteur** : les octets sont relus avant d'être écrits, chaque symbole
  doit revenir identique (le refus dit **quel champ** a bougé), et réécrire cette lecture redonne les
  mêmes octets (`byte fixed point`). Ce que le FORMAT ne peut pas énoncer est **légalisé puis dit** :
  une taille de texte native de 0,900 mm devient 0,889 mm (un `SIZE_n` est un entier de 1/100
  pouce × 0,875) et le rapport le nomme. Ce que le BLOC ne peut pas porter (rectangle, arc
  elliptique, Bézier, tarte) est porté en géométrie approchée **et nommé** — le round-trip par le
  format reste exact, celui par le bloc ne l'est pas et le dit.
- **Juges tiers** : `altium_monkey` (implémentation Python indépendante) lit le `.SchLib` que nous
  écrivons et y trouve 1 symbole, 144 broches, la broche 1 = `PE2` et l'implémentation
  `QFP50P2200X2200X160-144N` (PCBLIB) ; `kicad-cli 9.0.8` fait `sym upgrade --force` de notre
  `.kicad_sym` (144 broches conservées) et le trace en SVG (618 Ko).
- **Aucun schéma n'est modifié** : les quatre verbes ne prennent **aucun `Document`** — ils lisent un
  fichier et écrivent un fichier nouveau. Le test le vérifie sur la feuille de référence (compteurs
  du document identiques avant/après une passe de lecture de toute la bibliothèque).

### LIB-5 — le corps 3D d'une empreinte : lire la référence, la porter, charger et placer

Le troisième pied du trio (symbole ↔ empreinte ↔ **modèle 3D**), et il manquait : les deux formats
d'empreinte ne portent **jamais** de géométrie, ils portent une **référence** (un chemin) et un
**placement**. Altium : `MODEL.NAME` + `MODELID` + `MODEL.2D.X/Y` + `MODEL.3D.ROTX/Y/Z` + `DZ`, plus
un flux STEP zlib quand le corps voyage avec la bibliothèque. KiCad : `(model "chemin" (offset …)
(scale …) (rotate …))`, corps jamais inclus.

```sh
IMPORTPCBLIB f.IntLib dossier/          # la bibliothèque Altium ENTIÈRE en .vkd, corps 3D compris
IMPORTPCBLIB f.PcbLib                    # sans destination : ce que le fichier ÉNONCE, modèle inclus
FOOTPRINT3D SOT230P700X180-4N            # charge, mesure, place sur la carte ouverte
FOOTPRINT3D SOT230P700X180-4N MEASURE    # idem sans toucher au document
FOOTPRINT3D SOT230P700X180-4N JSON       # le jumeau machine
FOOTPRINT3D nom TOL 0.10                 # la tolérance de hauteur employée par le verdict
```

```
$ vikicad-cli new --exec "IMPORTPCBLIB …/LDL1117S50R_.IntLib /tmp/lib5"
IMPORTPCBLIB: … — 1 footprint(s), 4 pad(s), 1 model(s), 1 inflated stream(s)
  SOT230P700X180-4N: 3D body 'step_temp.STEP' -> 3d/SOT230P700X180-4N_step_temp.STEP (162298 byte(s))
  SOT230P700X180-4N.vkd: 20 entity/ies, 4 pad(s) — re-read identical, 3D reference '3d/…'
$ VIKICAD_FOOTPRINTS=/tmp/lib5 vikicad-cli new --exec "FOOTPRINT3D SOT230P700X180-4N"
FOOTPRINT3D SOT230P700X180-4N: model '3d/SOT230P700X180-4N_step_temp.STEP' (pcblib) — 162298 byte(s), 6 solid(s)
  bbox (footprint frame) x[-3.499,3.499] y[-3.250,3.250] z[-0.000,1.800] = 6.998 x 6.500 x 1.800 mm
  height: declared 1.800 mm, model 1.800 mm, delta 0.000 mm (tolerance 0.250 mm) — within tolerance
```

- **Le champ natif** : `BlockDef::meta["footprint"]["model"]` = `{path, scale[3], offset[3],
  rotation[3], rotation2d, model_type, checksum, source, id, embedded}` (écrit et lu par
  `pcb::footprintModelMeta` / `footprintModelFromMeta` — un seul écrivain, un seul lecteur). Il est
  **distinct** de `model3d`, qui est le NOM canonique du trio : une empreinte peut être liée au trio
  et n'énoncer aucun fichier, et l'inverse. Un bloc sans modèle n'écrit pas la clé : un `.vkd`
  antérieur s'ouvre comme avant.
- **Le placement est une seule composition, écrite une fois** : `M = T(offset) · Rz · Ry · Rx · S`
  (échelle, puis rotation X d'abord, puis offset — l'ordre que le viewer KiCad applique et que
  ROTX/ROTY/ROTZ énonce). Une carte place ensuite `T(origine) · Rz(rotation Components6) · M`. La
  boîte mesurée et le solide placé passent par la MÊME matrice, donc ils ne peuvent pas se
  contredire.
- **La hauteur est confrontée, jamais corrigée** : la hauteur déclarée de l'empreinte (Altium
  `HEIGHT=`) contre l'étendue Z du modèle. Au-delà de `kModelHeightToleranceMm` (0,25 mm par défaut,
  cité dans chaque rapport et réglable par `TOL`) la ligne dit `BEYOND tolerance (signalled)` avec les
  trois nombres (déclaré, mesuré, écart) — le modèle est quand même mesuré et posé.
- **« Pas de modèle » est une réponse** : `stated:false`, une phrase, et l'empreinte reste utilisable
  (`FOOTPRINT` la verse, `FOOTLIB` la liste). C'est le cas majoritaire : `R_0603` et `SOT23` de
  `share/footprints` n'en ont pas.
- **Une référence qui ne résout pas est un REFUS nommé** : fichier absent, ou chemin qui énonce une
  variable (`${KICAD9_3DMODEL_DIR}`) que ce build ne résout pas — le chemin est porté **verbatim** et
  le refus le nomme. Jamais un chemin deviné.
- **Le corps entre dans le `.vkd`, pas dans le bloc** : `IMPORTPCBLIB` gonfle le flux zlib vers
  `dossier/3d/<empreinte>_<modèle>` et le bloc pointe dessus ; une référence externe (UltraLibrarian
  livre le `.STEP` à côté de l'`.IntLib`) est **copiée** au même endroit si elle existe, sinon elle est
  nommée comme non résoluble.
- **Un corps est un `SolidEntity` ordinaire**, tagué `pcb.body3d` (le fichier) + `pcb.comp` (le
  composant), **sans `pcb.role`** — donc invisible aux consommateurs de cuivre (Connectivity, DRC,
  NetIndex, Gerber), qui n'ont pas à connaître un corps 3D. Poser deux fois **remplace** (les corps du
  même composant sont retirés dans la même transaction) : `FOOTPRINT3D` est idempotent et UN `UNDO`
  reprend tout le placement.
- **Limites nommées, jamais devinées** : le miroir d'un composant côté bas n'est **pas** appliqué (la
  convention n'est pas mesurée, et le rapport le dit au lieu de l'inventer) ; `MODEL.2D.ROTATION`
  d'Altium est porté en provenance et **pas** composé dans le placement ; l'export `.PcbLib` écrit le
  modèle en `EMBED=FALSE` (le format énonce un NOM, pas un chemin, et les octets du corps ne sont pas
  dans le bloc) ; l'export `.kicad_mod` écrit le chemin tel quel. Plusieurs modèles sur une empreinte :
  le natif en porte **un** et nomme les autres.
- **Juges** : le vrai `LDL1117S50R_.IntLib` — 162 298 octets de STEP gonflés, 6 solides, boîte
  `6.998 × 6.500 × 1.800` mm dans le repère de l'empreinte, hauteur déclarée 1,800 mm = hauteur
  mesurée (écart 0,000) ; `kicad-cli 9.0.8` n'est pas sollicité ici (il ne lit pas de STEP) mais le
  gateway KiCad fait son fixed point d'octets avec le bloc `model` réémis.

### LIB-6 — `FOOTCHECK` : valider une empreinte avant qu'elle entre dans une carte

Une bibliothèque qui n'applique aucune règle à ses propres empreintes fabrique des cartes fausses en
série : pastilles trop proches, trou plus large que la pastille, courtyard absent, pastille n°1
manquante ou en double, hauteur déclarée que le corps 3D contredit. `FOOTCHECK` est ce **contrôle**,
et il tourne sur une empreinte ou sur toute la bibliothèque.

```sh
FOOTCHECK                              # toute la bibliothèque, une section par empreinte
FOOTCHECK R_0603                       # une empreinte
FOOTCHECK R_0603 CLEARANCE 0.2         # le seuil de clearance, ÉNONCÉ
FOOTCHECK SOT23 MARGIN 0.05            # la marge d'anneau que le contrôle perçage exige
FOOTCHECK U1 TOL 0.10                  # la tolérance de hauteur (vocabulaire de FOOTPRINT3D)
```

```
$ vikicad-cli new --exec "FOOTCHECK R_0603"
FOOTCHECK R_0603 — 2 pad(s), 5 check(s): 3 passed, 0 failed, 2 not judged — ACCEPTED (2 check(s) not judged)
  clearance pass 1 pair(s) measured, smallest 0.850 mm between pads '1/2' >= 0.2540 mm (no Clearance rule in this session: the Altium default 10 mil; tolerance 2.54e-05 mm)
  hole      n/a  no through-hole pad: no drill to compare
  courtyard pass 3.100 x 1.600 mm (assumed centred on the anchor) contains all 2 pad(s); tightest margin 0.325 mm
  pad1      pass pad '1' present exactly once
  height    n/a  no 3D model stated: nothing to compare the declared 0.500 mm with
$ vikicad-cli open S5M0PCBA1.PcbDoc --exec "FOOTCHECK SOT23"
FOOTCHECK SOT23 — 3 pad(s), 5 check(s): 3 passed, 0 failed, 2 not judged — ACCEPTED (2 check(s) not judged)
  clearance pass 3 pair(s) measured, smallest 1.200 mm between pads '1/2' >= 0.1016 mm (by rule 'Clearance' of set 'altium-import' (pad/pad); tolerance 2.54e-05 mm)
  ...
```

Les cinq contrôles, chacun avec SON verdict (`pass`, `FAIL`, `n/a`) — un « OK » global ne masque
jamais un échec partiel :

- **clearance** — chaque paire de pastilles de **nets différents** sur une couche cuivre commune,
  mesurée bord à bord. Une bibliothèque n'énonce aucun net, donc **chaque pastille est son propre
  net** : la lecture la plus exigeante. Le seuil est **LU, jamais adouci** : `CLEARANCE <mm>` s'il est
  énoncé ; sinon le modèle de design de la **carte ouverte** via `pcb::requiredClearance` (la chaîne
  exacte de `PCBDRC` : règle Clearance → priorité de set → matrice), et la règle qui a répondu est
  citée ; sinon le **défaut Altium 10 mil** (0,254 mm), cité *comme un défaut*. La comparaison
  emploie `pcb::kDrcToleranceMm`, la tolérance du DRC du board : un écart que la carte accepterait
  n'est pas refusé par la bibliothèque. Deux pastilles sur des côtés opposés ne se rencontrent pas et
  sont comptées comme non comparées, pas comme propres.
- **hole** — un perçage doit tenir dans son cuivre : échec dès que `trou > diamètre de pastille −
  marge`, le diamètre étant le plus grand cercle contenu dans la pastille dessinée (`min(w,h)`) et la
  marge valant 0 par défaut (`MARGIN <mm>` pour exiger un anneau). Une pastille plus petite que son
  trou est une **erreur**, pas un avertissement. Un trou **non plaqué** (LIB-9, `pcb.plated = "0"`)
  échappe à cette règle : un trou de fixation nu n'a pas d'anneau de cuivre, donc il n'y a rien à
  juger — le contrôle le **nomme** (`2 non-plated hole(s) '11', '12': no annular ring is expected`) et,
  si tous les trous sont nus, rend `n/a`, jamais `pass`. Un trou plaqué reste refusé comme avant.
- **courtyard** — présent (`w > 0` et `h > 0`) et **contenant toutes les pastilles**. **Où** il se
  trouve vient du coin min que le bloc énonce (`x`,`y`,`w`,`h`) quand il le porte — les deux ponts
  d'import l'écrivent depuis LIB-6 ; un bloc qui n'énonce que `w`/`h` (les deux empreintes livrées, et
  tout `.vkd` antérieur) est lu **centré sur l'ancre**, et le rapport dit lequel des deux il a fait.
  Ce n'est pas un détail : le courtyard d'une empreinte KiCad n'est presque jamais centré (l'ancre
  d'un `PinHeader_1x02` est sur la pastille 1 — mesuré), et un contrôle qui suppose le centre refuse
  une bonne empreinte. Tolérance de mesure `kFootcheckToleranceMm` = 1 nm (le courtyard de `SOT23`
  fait *exactement* l'emprise de ses pastilles : marge 0,000).
- **De quelle couche vient le rectangle** (carte LIB-10) : le format Altium n'énonce aucun champ
  courtyard — la couche est une convention de vendeur, donc elle se **lit**, elle ne se suppose
  pas. `Mechanical 15` est retenue quand son rectangle contient les pastilles (la convention
  d'Altium lui-même : le vrai `LDL1117S50R_.IntLib` y met son courtyard, son corps étant sur 69) ;
  sinon `Mechanical 16` quand c'est là que le vendeur l'a dessiné (UltraLibrarian : **corps** sur
  15, **courtyard** sur 16 — 3 paquets réels sur 3, où la 15 est exactement le `F.Fab` du jumeau
  KiCad et la 16 exactement son `F.CrtYd`). Le rapport **nomme la couche retenue**
  (`courtyard pass Mechanical 16, x[…]`) et, quand un repli a eu lieu, celle qu'il n'a **pas**
  utilisée (`read on Mechanical 16 (Mechanical 15 does not contain the pads)`) : un vendeur dont
  la 15 serait réellement trop petite n'est donc pas réduit au silence, et un rectangle qui
  contient les pastilles n'est jamais remplacé. Le nom voyage dans le bloc (`courtyard.layer` /
  `courtyard.rejected_layer`), dans `FOOTLIB` et dans le rapport ; un bloc antérieur à la carte ne
  l'énonce pas et le rapport ne prétend alors rien. Mesuré : `QFP50P2200X2200X160-144N`
  `FAIL 144 of 144` → `pass Mechanical 16` (marge 0,250), `524265E` `FAIL 10 of 12` → `pass
  Mechanical 16` (marge 1,000), `B2BXHAMLFSN` et `SOT230P700X180-4N` restent sur 15 (marges 0,525
  et 0,250).
- **pad1** — la pastille `1` présente **exactement une fois**. Zéro et deux sont deux échecs, nommés
  avec le compte et la liste des désignateurs.
- **height** — la hauteur déclarée contre l'étendue Z du corps 3D, quand l'empreinte énonce un modèle
  qui **résout** (chargé par `pcb/Footprint3d.h`, tolérance de `FOOTPRINT3D` : 0,25 mm, réglable).
  Un modèle **énoncé qui ne résout pas** est `n/a` **avec sa raison** : la hauteur ne peut pas être
  confrontée, et le refus d'une mauvaise référence est le métier de `FOOTPRINT3D` (qui la refuse par
  son nom). En faire un échec refuserait toute bibliothèque KiCad dont les chemins énoncent
  `${KICAD9_3DMODEL_DIR}` — mesuré sur un `PinHeader_1x02`, qui est une bonne empreinte. Pas de
  modèle du tout = `n/a` aussi, avec une phrase.

- **Chaque échec nomme l'empreinte, la pastille, la valeur mesurée et le seuil** :
  `pad '2': hole 0.800 mm > pad 0.500 mm - margin 0.000 mm = 0.500 mm`.
- **Le perçage est porté par le modèle** (il ne l'était pas) : les deux ponts écrivent `pcb.hole`
  (mm) sur l'entité pastille — Altium `pad.holeSize`, KiCad `(drill …)`, l'axe le plus large d'un
  trou ovale — `FootprintPad::holeMm` le relit, et l'export `.PcbLib` le réécrit, sans quoi un
  traversant sortirait en pastille de surface. Rien d'autre ne lit ce tag : le DRC mesure toujours
  des frontières et ne modélise pas les trous.
- **Le plaqué est porté par le modèle** (LIB-9) : tag `pcb.plated` (`"1"`/`"0"`) sur la même entité,
  écrit par les deux ponts depuis leur propre vocabulaire — Altium `plated` (0 sur une pastille de
  surface, et c'est ce que le fichier dit), KiCad `np_thru_hole` (seul type qui énonce « pas
  d'anneau » ; `thru_hole`, `smd` et `connect` sont plaqués). `FootprintPad::plated` le relit,
  **absent = plaqué** (tout `.vkd` antérieur), et `PcbLibWriter` le réécrit — sans quoi un export
  Altium rendrait le trou nu plaqué, donc sans cuivre autour. Mesuré sur deux vraies archives
  UltraLibrarian : `524265-E` pastilles 11/12 (`plated 0`, 0,800 mm de pastille, 1,600 mm de trou),
  `B2B-XH-AM_LF__SN_` `MH1` (`plated 0`, 0,650/1,300 mm).
- **Reproductible par construction** : ordre des contrôles fixe (`clearance`, `hole`, `courtyard`,
  `pad1`, `height`), pastilles dans l'ordre de la bibliothèque (désignateur, numérique d'abord),
  paires en boucle imbriquée, échecs dans l'ordre de mesure. Deux exécutions → mêmes lignes.

### LIB-7 — `IMPORTLIB` : une archive de composant réelle (UltraLibrarian / SnapEDA) entre dans la bibliothèque

C'est le cas d'usage qui justifie tout le chantier LIB. UltraLibrarian et SnapEDA ne livrent pas un
fichier : ils livrent **une archive ZIP multi-format** pour UN composant — Altium (`.PcbLib`,
`.SchLib`), KiCad (`.kicad_mod`, `.kicad_sym`), EAGLE, PADS, CADSTAR, Autodesk — plus un **STEP** et un
**PDF**. Jusqu'ici, un utilisateur qui téléchargeait un composant n'avait aucun chemin pour l'ouvrir.

```sh
IMPORTLIB <archive.zip|dossier>                        # inventaire SEUL : rien n'est écrit
IMPORTLIB <archive.zip|dossier> <bibliothèque>         # inventaire, choix, import, contrôle
IMPORTLIB <archive.zip|dossier> <bibliothèque> TOL 0.02        # tolérance de comparaison (mm)
IMPORTLIB <archive.zip|dossier> <bibliothèque> CLEARANCE 0.15  # seuil de FOOTCHECK (mm)
IMPORTLIB <archive.zip|dossier> <bibliothèque> MARGIN 0.05 HEIGHTTOL 0.1
```

```
$ vikicad-cli new --exec "IMPORTLIB /home/lex/computer/importlib-ref/stm32 /tmp/lib7/stm32 CLEARANCE 0.15"
  source: /home/lex/computer/importlib-ref/stm32 — folder, 6 file(s), 8903836 byte(s)
  formats: pcblib 1 (Altium footprint library (.PcbLib)) · schlib 1 (Altium symbol library (.SchLib)) · kicad_mod 1 (KiCad footprint (.kicad_mod)) · kicad_sym 1 (KiCad symbol library (.kicad_sym)) · step 1 (STEP 3D model (.step/.stp)) · pdf 1 (PDF document (.pdf))
  pcblib: 'Altium/QFP50P2200X2200X160-144N.PcbLib' (148992 byte(s))
  step: '3D/STM32H723ZGT6.stp' (6830674 byte(s))
  priority: Altium .PcbLib/.IntLib first, KiCad .kicad_mod second (…)
  source chosen: Altium footprint library (.PcbLib) — 1 footprint(s), 144 pad(s)
  twin: KiCad footprint (.kicad_mod) — 1 footprint(s); both formats are read and compared
  compare 'QFP50P2200X2200X160-144N' (pcblib) vs 'QFP50P2200X2200X160-144N' (kicad_mod): 144 pad(s) vs 144, 144 designator(s) shared
    max centre delta 0.0000 mm, max size delta 0.0000 mm (tolerance 0.010 mm) — agree
  symbol 'STM32H723ZGT6': 144 pin(s), states footprint 'QFP50P2200X2200X160-144N'
  3D body for 'QFP50P2200X2200X160-144N': 'QFP50P…_STM32H723ZGT6.stp' (6830674 byte(s)) — the archive's only STEP (the footprint states none)
  wrote QFP50P2200X2200X160-144N.vkd — 158 entity/ies, 144 pad(s), 3D reference '../3d/…'
  wrote STM32H723ZGT6.vkd — 149 entity/ies, 144 pin(s), digest 9184502e94d4
  entry 'QFP50P2200X2200X160-144N': footprint yes, symbol yes, 3D model yes, datasheet in the package — complete
  trio: footprint 'QFP50P2200X2200X160-144N' <-> symbol 'STM32H723ZGT6' (…)
  FOOTCHECK … 1 passed, 3 failed … — REFUSED
```

**Les quatre étapes, dans cet ordre, et chacune dit ce qu'elle a trouvé avant que la suivante agisse.**

1. **L'inventaire** — formats présents avec leurs comptes, fichiers retenus avec leur taille, STEP et
   PDF nommés, et ce qui est présent mais NON lu par ce build (`.mod` KiCad 5, EAGLE) **compté et
   nommé**. Un `.zip` est reconnu à sa signature (`PK\x03\x04`), pas à son extension, décompressé
   (stored + deflate, **CRC32 vérifié**), et refusé par son nom s'il est chiffré, multi-disque, ZIP64
   ou si une entrée sort du dossier (`..`, chemin absolu, lettre de lecteur). `.lib` n'est **pas**
   classé : CADSTAR, PADS et KiCad 5 s'en servent tous.
2. **Le choix, par une priorité écrite** — **Altium `.PcbLib` d'abord** (puis `.IntLib`, un conteneur
   qui en tient une), **KiCad `.kicad_mod` ensuite** ; pour les symboles, `.SchLib` puis `.kicad_sym`.
   Quand **les deux** formats d'empreinte sont là, les deux sont lus et **comparés** : nombre de
   pastilles, désignateurs, position et **étendue** de chaque pastille (l'étendue, pas les deux nombres
   bruts : une pastille ovale verticale est portée tournée de 90°, et comparer la paire brute
   fabriquerait un faux écart de 1,25 mm). Désaccord → `DISAGREE`, la pastille la plus divergente est
   nommée avec ses deux tailles, et **l'Altium garde l'entrée** (la priorité est écrite, pas devinée :
   le vendeur génère l'Altium d'abord, le KiCad en est une traduction).
3. **L'entrée native** — `<bibliothèque>/footprints/<NOM>.vkd`, `<bibliothèque>/symbols/<NOM>.vkd`,
   `<bibliothèque>/3d/<fichier>`, et `<bibliothèque>/index.json` (**fusionné**, jamais réécrit à
   l'aveugle : les composants déjà là restent). Chaque `index.json` est **dérivé** des `.vkd` qu'on
   vient d'écrire, et chaque document est **relu** (compte de pastilles, référence 3D, digest de la
   table de broches) avant que la commande dise qu'elle a écrit. Les sous-dossiers sont une nécessité :
   les deux lecteurs de bibliothèque chargent **tous** les `*.vkd` d'une racine, donc à plat chacun
   lirait les blocs de l'autre et avertirait sur eux. La référence 3D est **relative au `.vkd`**, d'où
   `../3d/<fichier>`.
   Le **corps 3D** est lié par une règle nommée : (1) la référence que la source énonce **et** le
   fichier est dans l'archive → lié ; (2) le corps a voyagé DANS la bibliothèque (`.IntLib`) →
   gonflé et écrit ; (3) la source énonce un modèle que l'archive n'a pas, et l'archive ne porte
   **qu'un** STEP → lié par convention, et le rapport dit que le nom ne correspondait pas ; (4) la
   source n'énonce rien et l'archive ne porte qu'un STEP → même convention, dite ; (5) sinon **aucun**
   modèle, avec la raison (plusieurs STEP et rien d'énoncé = on ne choisit pas à la place du vendeur).
   Une entrée que l'archive ne peut pas compléter est **nommée INCOMPLÈTE** (`symbol NO`, `3D model
   NO`), jamais complétée par invention.
4. **Le contrôle** — `FOOTCHECK` tourne sur ce qui vient d'être importé, avec le seuil de clearance
   résolu par la **même chaîne** que la commande `FOOTCHECK` (règle de la carte ouverte → défaut
   Altium 10 mil cité comme un défaut). Un échec est **rapporté**, jamais corrigé d'office.

**Limites nommées, mesurées sur de vraies archives :**

- **Le caractère non-plaqué d'un trou n'est porté par rien.** Sur deux archives réelles
  (`524265-E` et `B2B-XH-AM_LF__SN_`), la pastille de trou de fixation est un **trou nu** : Altium
  l'énonce `0,800 mm` (ou `0,650`) avec un perçage de `1,600` (resp. `1,300`), KiCad l'énonce
  `1,600` avec le même perçage. Le contrôle perçage voit donc « trou plus large que le cuivre » et
  refuse — à juste titre selon le modèle actuel, qui ne distingue pas un trou plaqué d'un trou nu.
  C'est la comparaison des deux formats qui a rendu le fait visible.
- **Une hauteur que le fichier n'énonce pas ne peut pas être confrontée** : un `.kicad_mod` n'a pas de
  champ hauteur (LIB-4), donc une empreinte importée depuis KiCad déclare `0,000 mm` et le contrôle
  `height` refuse dès qu'un STEP est lié. C'est le contrat de LIB-6, pas une correction à faire ici :
  la hauteur mesurée est dans le rapport.
- Le lecteur `.PcbLib` lit les **tailles dessinées** de la pastille (dessus) ; le contrôle perçage
  compare à `min(w,h)`. Sur les trous de fixation ci-dessus, l'écart Altium/KiCad porte sur ce nombre.

### LIB-8 — `PCB3D` : le board en 3D — substrat extrudé + composants placés

`PCB3D` compose le board **tel qu'il est** : le substrat extrudé depuis **son propre contour**, plus
chaque composant placé à sa position/rotation/couche avec le modèle 3D de son empreinte (LIB-5). C'est
une **vue, pas une mutation** : rien n'entre dans le document, et la commande capture le digest avant
et après — si le document a bougé, elle refuse de dire `ok` et le dit (« that is a bug »).

```sh
PCB3D                                   # composer et afficher dans la vue 3D
PCB3D /tmp/board.step                   # composer ET écrire l'assemblage en STEP
PCB3D THICK 1.6                         # épaisseur imposée (l'empilage est cité à côté)
PCB3D CLEAR                             # retirer la vue (le document n'a jamais été touché)
PCB3D JSON                              # le jumeau machine, une ligne
```

**D'où viennent les deux faits qui décident tout** (et que le lecteur ignorait) :

- **Le contour** — le flux `Board6` du `.PcbDoc`, sauté jusqu'ici par le lecteur (« les pours de
  Regions6 délimitent le board »). Un seul record `u32 longueur` + propriétés `|CLÉ=VALEUR|`, dont
  l'objet polygone imbriqué porte `KINDn`/`VXn`/`VYn` (mil) et, pour un coin arrondi,
  `CXn`/`CYn`/`Rn`/`SAn`/`EAn`. Sur S5M0PCBA1 : 13 sommets dont le 13ᵉ referme le 12ᵉ → **12**, tous
  des segments, **90.000 × 50.000 mm**, aire **3756.000 mm²** (le T étagé, pas sa boîte). S5M0PCBB1
  porte **4 arcs** : chacun est aplati en 16 segments (la convention du lecteur pour un arc dessiné)
  *après* vérification que son centre est à `R` de ses deux extrémités et que `SAn`/`EAn` tombent sur
  leurs angles — sinon il est **refusé par son nom**, jamais dessiné d'après une supposition ; la carte
  compose alors en **98.000 × 53.000 mm**, **82 sommets**, épaisseur **1.601440 mm** (un vrai 1.6 mm).
  Le contour est porté par le document comme objet de design (`pcb_board`, journalisé) et **pas** comme
  entités : dessiner un contour ajouterait des objets au board et ferait bouger tous les digests,
  alors qu'un substrat est une vue d'un contour que le fichier possède déjà.
- **L'épaisseur** — l'empilage que le même flux énonce (`V9_STACK_LAYER<n>_COPTHICK/DIELHEIGHT`).
  S5M0PCBA1 : 1.4 mil cuivre + 12.6 mil FR-4 + 1.4 mil cuivre + deux fois 0.4 mil de résine de soudure
  = **16.2 mil = 0.411480 mm**, ventilé couche par couche dans la sortie. Un board sans empilage tombe
  sur **1.600 mm**, nommé comme défaut ; `THICK` l'emporte et l'écart est cité.

**Repère** : `z = 0` est la face **supérieure** (le plan que la vue 2D dessine) — le substrat occupe
`z ∈ [−t, 0]`, un corps de dessus se pose sur `z = 0`, un corps de dessous pend en dessous.

**La face inférieure est un demi-tour, et il est mesuré.** `LED_1655` est posé trois fois sur
S5M0PCBA1 : D7 dessus à 180°, D8 et D9 dessous à 90°. Dé-rotées dans le repère de l'empreinte, les
pastilles du dessous sont celles du dessus avec **Y nié** (pastille 1 : `(−2.45, +1.60)` →
`(−2.45, −1.60)`, idem pour les quatre), c'est-à-dire une rotation de **180° autour de X** : la pièce
est **retournée**, pas réfléchie. Le corps suit : `T(origine) · Rz(rotation) · Rx(180°)` —
`pcb/Placement3d.h`, la **même** composition que `FOOTPRINT3D` emploie désormais (LIB-5 l'annonçait
comme non mesurée ; elle l'est). C'est ce qui se voit dans la capture BOTTOM : seuls D8 et D9
dépassent sous le board.

**Ce qui est compté et nommé**, jamais omis : composants **placés / sans empreinte dans la
bibliothèque / sans modèle 3D / illisibles**, chacun avec sa liste de désignateurs ; les corps qui
**entreraient dans le board** (profondeur en mm) et ceux qui **flottent** (jeu en mm) ; la boîte de
l'assemblage, celle du substrat, l'aire du contour, le volume mesuré par OCCT **et** aire × épaisseur.

**Le cuivre extrudé (pistes, vias, plans) est HORS CARTE**, nommé comme tel : c'est le niveau 2, à
ouvrir en carte fille quand le niveau 1 est mesuré — pas bâclé dans celle-ci.

Sortie réelle (S5M0PCBA1, bibliothèque du harnais : deux empreintes aux noms du board, chacune avec un
STEP fabriqué par le binaire) :

```
PCB3D: board 90.000 x 50.000 mm — outline of 12 vertex/vertices (0 arc) on layer 'TOP', area 3756.000 mm2 — pcb_board (from Board6)
  thickness 0.411480 mm — the board's own stack (5 physical layer(s))
    Top Solder — solder-resist 0.010160 mm (Solder Resist)
    Top Layer — copper 0.035560 mm
    Dielectric 1 — core 0.320040 mm (FR-4)
    Bottom Layer — copper 0.035560 mm
    Bottom Solder — solder-resist 0.010160 mm (Solder Resist)
  substrate: volume 1545.5191 mm3 (area x thickness = 1545.5191 mm3) — z [-0.411480, 0.000000] mm
  components: 49 — 28 placed, 21 without footprint, 0 without 3D model, 0 unreadable; 4 on the bottom side
    no footprint in the library for: VREG_5V, U-A2-Accel, PicKit, …, TOF_AVC
    bottom side (turned over about X, as their pads say): L_AVG, L_AVD, D9, D8
  assembly bbox: x [85.0000, 175.0000] y [10.0000, 60.0000] z [-0.6000, 0.6000] = 90.0000 x 50.0000 x 1.2000 mm
  STEP written: /tmp/pcb3d-release/board.step (519360 byte(s))
  no 3D view in this front end (headless): the composition is measured and exported, not displayed
  document digest 9e7a4b0c75f8c88e4208aac577f05aefb47c6cc40c0934ad4a0f7fb30a0fda37 — unchanged (a view, not a mutation)
  (the value of the day: the import carries the drill since LIB-12 — it was 882dc44f… before, see that section)
```

Le harnais (`scripts/pcb3d-proof.sh`, 35 vérifications, GUI comprise) mesure en plus : la boîte de
l'assemblage **contre deux autres mesures du même board** (contour `90.000 × 50.000`, cuivre
`90.0877 × 50.0254` — écart `+0.0877 / +0.0254 mm`, le cuivre débordant l'arête ; **le chiffre du cuivre
est corrigé en LIB-11** : sur les couches de cuivre la boîte est `90.0254 × 50.0254`, l'ancien `0.0877`
venait d'un **dessin de couche mécanique** pris dans le même balayage), la capture ISO
(**153 432** pixels hors fond), le retournement (capture BOTTOM) et `PCB3D CLEAR` (le board quitte la
vue : **5 094** pixels restants, cube + axes seuls), le tout avec le digest identique **dans la
fenêtre**.


### LIB-11 — `PCB3D … COPPER` : le cuivre extrudé (pistes, pastilles, vias, plans)

LIB-8 avait nommé le cuivre hors carte ; ce niveau le compose. `COPPER` s'ajoute à la grammaire de
`PCB3D`, et sans lui la commande rend **exactement** le modèle de LIB-8 (aucun film, aucun solide en
plus : c'est éprouvé).

```sh
PCB3D COPPER                       # substrat + corps + cuivre, affiché
PCB3D /tmp/board.step COPPER       # idem, écrit en STEP (noms par couche et rôle)
PCB3D COPPER JSON                  # le jumeau machine, une ligne
```

**D'où vient chaque morceau, et où il se pose.** Le cuivre n'est pas un contour inventé : c'est
**chaque objet que le board dessine**, lu par son `pcb.role`.

| rôle | ce qui est extrudé | d'où la géométrie vient |
|---|---|---|
| `track` | la largeur tracée balayée rond (l'ouverture ronde du Gerber) — un **stade** exact par segment, deux lignes + deux demi-cercles, sans booléen pour une piste à 2 sommets | `PolylineEntity::width` + ses sommets |
| `arc` | idem (le lecteur aplatit déjà l'arc en 16 segments) | idem |
| `pad` | sa **vraie forme sur CETTE couche** : rect / octogone / ovale (stade) / cercle, table `pcb.padstack` respectée | `pcb::padGeometry`, **la fonction du DRC** |
| `via` | son barillet sur toute la portée que `pcb.via_layers` énonce | rayon + portée du fichier |
| `fill` | le rectangle fermé du fill | ses 4 sommets |
| `region` | l'îlot du plan **moins les `region_hole` que cet îlot contient** (la règle de containment du writer) | l'anneau de l'îlot + ses évidements |

- **Les films sont POSÉS sur les faces**, décision écrite : le substrat occupe `z ∈ [−t, 0]` (LIB-8) et le
  `.vkd` porte le board comme **une seule épaisseur** (masque compris), sans interface cuivre/masque. Un
  cuivre enterré serait **invisible** — or c'est tout l'objet de la couche. Donc : cuivre de dessus sur
  `z ∈ [0, +t_cu]`, cuivre de dessous sous `z = −t` (`[−t − t_cu, −t]`), et une couche **interne** là où
  l'empilage la place (enterrée, et le rapport le dit). `t_cu` est l'épaisseur de cuivre de l'empilage
  (`V9_STACK_LAYER<n>_COPTHICK`) : **1.4 mil = 0.035560 mm** sur les deux boards de référence ; un board
  qui n'énonce aucun cuivre tombe sur **0.035 mm par son nom**. Les corps ne bougent pas : un corps de
  dessus se pose sur `z = 0`, donc sur le film (1.4 mil), et le rapport le nomme.
- **Traversant = un seul solide.** Une pastille sur le code multi-couche 74 (ou dont la table nomme
  plusieurs couches) et **tout via** sont extrudés de la face externe du film haut à celle du film bas :
  le cuivre passe l'épaisseur. La règle qui décide des couches atteintes est **celle du DRC et du CAM**,
  sortie de `Drc.cpp` vers `pcb/LayerTable.h` (`copperLayersFor`) : un code cuivre = sa couche, le code
  74 = toutes les couches cuivre du board. Sur S5M0PCBA1 cela attrape **12 pistes tracées sur le code
  74** (elles existent donc sur les deux couches) — un détail que la 2D cache et que le 3D montre.
- **Couleur = la palette CAM**, pas une nouvelle : `pcbLayerInfo(couche).rgb`, donc la couche 1 est le
  même rouge qu'au canevas 2D et la 32 le même bleu. Distinct du substrat vert et des corps gris ; le
  nom STEP de chaque solide est `CU_TOP/TRACK`, `CU_BOTTOM/PAD`, `CU_TOP/VIA`, `CU_TOP/REGION`…
- **Les refus sont nommés**, jamais avalés : un objet à rôle cuivre sur une couche **non cuivre** (les 406
  dessins d'écran et de mécanique du board de référence) est compté **par rôle et par couche** et listé ;
  une polyligne ouverte de largeur 0, un anneau qui ne ferme pas, un évidement qu'aucun îlot ne contient,
  une polyligne portant des **arcs `bulge`** (que cet extrudeur ne balaie pas — et il ne les dessine pas
  non plus comme leurs cordes, ce serait une autre forme) : chacun avec son compte et son nom.

**LE PERÇAGE EST PORTÉ DEPUIS LIB-12** : le `.vkd` porte `pcb.drill` (mm) sur les pastilles et les vias,
et `PCB3D COPPER` le **soustrait** (barillet **et** film de chaque couche). Les nombres ci-dessous sont
donc ceux d'un cuivre **percÉ** ; le § « LIB-12 — le perçage dans le modèle » dit ce que ça change, et
pourquoi LIB-11 (qui n'avait pas la donnée) publiait `125.0841 / 123.9347 mm³` et **741 solides**.

**Mesures (S5M0PCBA1, `PCB3D COPPER`)** : **1147** objets à rôle cuivre, **739 extrudés en 739 solides**
(741 objets produisent du cuivre, 2 pastilles NPTH dont le perçage **est** le cuivre n'en produisent
aucun), **0 refusé**, **406** dessins sur couches non cuivre nommés, **274** évidements de plan appliqués,
**182** objets percés.

| couche | pistes | pastilles (traversantes) | vias | percées | plans | évidements | film brut | film (union) | aire |
|---|---|---|---|---|---|---|---|---|---|
| TOP (1) | 239 | 184 (69) | 113 | 182 | 3 | 171 | 124.5603 mm³ | **122.1324 mm³** | 3434.544 mm² |
| BOTTOM (32) | 185 | 87 (69) | 113 | 182 | 11 | 103 | 121.9087 mm³ | **120.8968 mm³** | 3399.797 mm² |

- Le **volume par couche** est celui de l'**union** des profils fusionnés (un booléen par couche) ; la
  somme des objets (124.56 / 121.91) est citée à côté, et l'écart (**2.43 / 1.01 mm³**) est le cuivre
  compté deux fois là où une piste entre dans un plan — nommé, pas additionné.
- Le volume **des solides** (294.0966 mm³) dépasse celui des films : les 69 pastilles traversantes et les
  113 vias **remplissent l'épaisseur** (0.41148 mm) entre les deux films — perçage **ôté** (c'est
  `341.4970 − 47.4003`).
- **Chaque objet** est confronté à sa propre arithmétique (aire × épaisseur, trou déduit) : sur les 739,
  **aucun** ne s'en écarte (sinon la ligne serait nommée) ; et chaque face de plan est confrontée à son
  anneau moins ses évidements avant d'être acceptée.
- **Boîte du cuivre** : `90.0254 × 50.0254 × 0.4826 mm`, `z ∈ [−0.447040, +0.035560]` — le board plus
  **0.0127 mm de chaque côté**, la demi-largeur d'une piste de **1 mil** tracée sur l'arête. Le substrat,
  lui, reste `90.000 × 50.000`. (Le `0.0877` de LIB-8 prenait aussi un dessin de couche mécanique.)
- **Contrôle indépendant** : le Gerber de référence du kit, compté par ses flashes `D03` — **297** dans
  `.GTL`, **200** dans `.GBL` — tombe **exactement** sur les pastilles + vias du modèle par couche
  (184 + 113 = 297 ; 87 + 113 = 200). Deux mesures du même fait, l'une sur le fichier de fabrication,
  l'autre sur le modèle.
- **Second board** (`S5M0PCBB1`, 1.601440 mm, 4 arcs de contour) : 1341 objets, **888 solides** (4
  pastilles NPTH 3.0 mm consommées par leur perçage), 449
  dessins nommés, 4 arcs de cuivre **par couche**, **330** objets percés, films **154.3769 / 148.8471 mm³**
  (157.5724 / 152.0665 avant le perçage), boîte `98.0254 × 53.0254`, `z ∈ [−1.6370, +0.0356]`, STEP de
  45 MB relu.

**Quatre défauts mesurés en l'écrivant** (chacun dit dans le code, pour qu'il ne revienne pas) : les
profils étaient construits à `zMin` **puis** translatés encore (tout solide un `span` trop bas : la
pastille du bas mesurée à `−0.89408` au lieu de `−0.44704`) ; un évidement OCCT **enroulé comme son îlot**
sort en **face supplémentaire** (un îlot 2 × 2 avec un évidement 1 × 1 enserrait 5 mm² au lieu de 3 — le
sens est maintenant forcé et l'aire contrôlée) ; `BRepPrimAPI_MakeCylinder::IsDone()` répond **faux** sur un
cylindre qui se construit (un perçage énoncé était silencieusement gardé — la question posée est
`Shape().IsNull()`) ; et les 12 pistes du code 74 ci-dessus.

Le harnais `scripts/pcb3d-proof.sh` passe de 35 à **97 vérifications** (80 hors fenêtre — dont le `.DRR` du
kit depuis LIB-12 — et la fenêtre) et prouve, en
plus des nombres ci-dessus : le digest **identique** avant/après (hors session et dans la fenêtre), le
STEP relu (**768** solides = 1 substrat + 28 corps + 739 de cuivre) et ses noms, et la **capture TOP** qui
passe du vert du substrat (`R/G/B 78.5/114.8/99.1`) au **rouge de la couche 1** (`140.0/96.2/94.4`, le
perçage compris) — 338 503 pixels hors fond. Suite : **924 cas · 915 verts · 9 sautés · 27 244 assertions · 0 échec**.

### LIB-12 — le perçage dans le modèle (t_f3ee8c9f)

**Où le fichier le dit, et comment les offsets ont été MESURÉS.** Le perçage d'une pastille est dans
Pads6 sous-record 5 à **+45** (i32 × 2.54e-5 mm, entre `botsize` +37 et `topshape` +49) ; celui d'un via
dans Vias6 à **+25** (entre le diamètre +21 et les deux octets de couche +29/+30 — les 4 octets libres que
la taille du record laisse là). Deux recoupements concordants, et c'est ce qui fait la preuve :
* le parseur de KiCad 9 (`altium_parser_pcb.cpp`, `APAD6` : topsize 21, midsize 29, botsize 37,
  **holesize 45**, topshape 49 ; `AVIA6` : position 13, diamètre 21, **holesize 25**, couches 29/30) ;
* le rapport NC du kit — `S5M0PCBA1.DRR` / `S5M0PCBB1.DRR`, écrit par le même outil que le board. Son
  tableau tombe **outil par outil** sur l'histogramme lu aux deux offsets, sur les deux cartes :
  `A1 0.3×64 0.3048×49 0.7×4 0.78×36 0.9×18 1.02×3 2.3×4 2.4×2 (NPTH) 4.5×2 = Totals 182` (= 69
  pastilles + 113 vias) ; `B1 0.3×58 0.3048×220 1.0×4 1.02×30 1.5×6 2.0×4 2.3×4 3.0×4 = Totals 330`
  (= 52 + 278). Le `.TXT` ASCII du même kit ne liste que 176 / 281 lignes — il perd des coups ; c'est le
  `.DRR` qui fait foi, et le harnais le compare.

**Ce que le modèle en fait.** `pcb.drill` (mm) sur la pastille et sur le via — **69 + 113** sur S5M0PCBA1,
**52 + 278** sur S5M0PCBB1 ; une pastille SMD n'énonce rien et ne porte pas la clé (133 / 171). Le writer
patche les **mêmes** octets (Pads6 +45, Vias6 +25) : un aller-retour sans édition ne réécrit **aucun**
record et rend les flux identiques ; un via créé par l'éditeur (bâti par clone d'un donneur) écrit le trou
qu'il **reçoit**, pas celui du donneur ; et un trou que le document perdrait est **nommé**, jamais
silencieux.

**Ce que ça change au cuivre (S5M0PCBA1).** Le perçage est soustrait **deux fois** : le barillet perd le
cylindre sur tout son z-span, et **chaque film perd le disque** — sans le second, l'aire par couche
restait la borne haute que LIB-12 devait terminer (mesuré : les films ne bougeaient pas d'un mm³). À côté
des nombres de LIB-11 : films **125.0841 → 122.1324** (TOP) et **123.9347 → 120.8968** (BOTTOM), solides
**341.4970 → 294.0966**, soit **−47.4003 mm³** = Σ(π r² × 0.4826). L'aire de l'union ne perd pas Σ π r²
(98.2187 mm² par couche) mais **83.0067 / 85.4325 mm²** : le reste des disques tombe là où un autre objet
ferme déjà le cuivre, et c'est la fusion qui tranche, pas l'arithmétique. **2 pastilles** (les NPTH 2.4 mm
de `to_BB1`) ont un perçage aussi large que leur cuivre : aucun solide n'est ajouté, elles sont comptées
et nommées, et leur couche continue de les compter — le Gerber les flashe aussi, donc 297 / 200 tient.

Le **second board** suit : **330** trous, `drillVolume` **193.8000 mm³**, films **157.5724 → 154.3769** et
**152.0665 → 148.8471 mm³**, **888** solides (4 pastilles NPTH 3,0 mm de `U1_ESP32-V1` consommées par leur
perçage) — et son propre Gerber tombe juste : 140 + 278 = **418** flashes `.GTL`, 135 + 278 = **413**
`.GBL`.

**Conséquence assumée : le digest d'import bouge.** `882dc44f…c5d0906` → **`9e7a4b0c…a0fda37`**, par
**tags seulement** : 182 entités gagnent la clé `pcb.drill` ; la géométrie, le nombre d'entités (1519) et
tous les compteurs du DRC sont inchangés. L'épingle `tests/test_pcb_padstack.cpp` est à jour. Les
citations antérieures de `882dc44f…` (mesures ECO / UNDO / DRAG de ce document, entrées datées du DEVLOG)
sont les valeurs **d'alors** : toute mesure rejouée aujourd'hui rend `9e7a4b0c…`.

**Preuves.** `scripts/pcb3d-proof.sh` **97 vérifications TOUT VERT** en release, fenêtre comprise (le
`.DRR` du kit y est comparé : `Totals 182` = `holesKnown`) ; suite debug **927 cas · 918 verts · 9 sautés ·
27 508 assertions · 0 échec** ; `build/debug` et `build/release` rc=0.

**Effet de bord nommé, pas implémenté ici** : FOOTCHECK et le DRC peuvent désormais lire le perçage du
**board** (`pcb.drill`) au lieu de la seule bibliothèque d'empreintes — c'est une carte, pas celle-ci.

### Le journal : une transaction = une commande, un geste = un Ctrl+Z (PCB-B1)

Deux niveaux, et un seul endroit qui décide combien d'étapes existent (`core/doc/Document`) :

- **Transaction** = l'unité d'UNE commande. Toute commande ouvre la sienne (`TransactionScope`), écrit
  ce qu'elle veut — une entité ou mille, un objet de document ou trois — et la referme ; le journal
  reçoit **une** entrée. C'est pour ça qu'un routage de dix segments, un placement de dix composants ou
  une édition de règle se défont d'un seul `UNDO`, et la table mesurée de `tests/test_undo_gesture.cpp`
  (14 commandes d'édition, `PCBROUTE` → `PCBPOLY`) le prouve ligne par ligne plutôt que de le supposer :
  `undo 1 | redo 1` partout.
- **Geste** = l'unité d'UNE action d'utilisateur, qui peut demander plusieurs commandes (coller puis
  placer, router puis glosser, un script). `Document::beginGesture(nom)` / `endGesture()` **fusionnent**
  en une seule entrée de journal toutes les transactions commitées entre les deux ; `abortGesture()`
  applique les inverses en ordre inverse et ne laisse rien. Le nom du geste est celui que `UNDO`
  imprime. Pendant un geste, `UNDO`/`REDO` **refusent** (un demi-geste n'est pas un état passé) et
  `stateId()` bouge quand même — le document est modifié avant la fin du geste, le drapeau « non
  enregistré » ne doit pas mentir. Un geste qui n'a rien écrit n'est **pas** une étape ; l'imbrication
  est permise et le niveau interne remet ses changements au niveau externe.

**Ouvrir un fichier n'est pas une édition** (carte `t_f8ea33cf`, mesuré). Un document rendu par
`openFileAny()` — le dispatch partagé par le CLI `open`, File>Open, le volet compagnon, une feuille
fille — a un journal **vide** et `stateId() == 0` : `Document::markLoaded()` est appelé à l'adoption
(`openFileAny()`, `MainWindow::adoptDocument()`), jamais par un chargeur. Le `Ctrl+Z` qui suit une
ouverture ne fait donc rien du tout (`nothing to undo`) au lieu de défaire l'import : avant ce
correctif, sur `S5M0PCBA1`, `open board.PcbDoc --exec UNDO` répondait `undid Import PcbDoc` et la carte
était **vide** (`entityCount 0`, puis `PCBRATSNEST: … not a board`). Corollaire : `File>Import` reste
**une** étape annulable (`GERBERKIT`, `EXCELLONIMPORT`), parce que c'est une édition d'un document
déjà ouvert, pas une ouverture. Épinglé par `tests/test_open_not_undoable.cpp` (`.vkd`, `.PcbDoc`,
`.SchDoc`, kit Gerber : `undoDepth() == 0`, `UNDO` immédiat → digest identique, puis une vraie édition
= un pas).

Une commande n'a donc jamais à connaître le groupement : elle ouvre une transaction, comme toujours.
Qui veut une action composite d'un seul `Ctrl+Z` l'annonce au document, pas aux commandes.

**Le contrat mesuré sur la carte (PCB-UX3, `tests/test_undo_count.cpp`).** « Un geste utilisateur =
un `UNDO` » se lit sur le journal, pas dans un commentaire. Sur `S5M0PCBA1`, avec le vrai
`CommandProcessor` : un routage = **une** étape (une ligne ou clic par clic, peu importe le nombre
de segments) ; poser un **via** pendant le routage n'ajoute **rien** ; le recalcul de connectivité
n'écrit rien ; un paquet `ACTIVEROUTE` de trois nets = **une** étape ; quatre routages = **quatre**
étapes et **quatre** `REDO` ramènent le digest d'après, net par net. Quatre nets **re-routés** (le
cuivre de la carte existait déjà : `PCBTRACKDEL NET` puis `PCBROUTE`) coûtent **huit** étapes — le
second pas est nommé par le journal, c'est `PCBTRACKDEL`. Les deux exceptions nommées, mesurées :
(a) `PCBGLOSS` en cours de route coûte **deux** pas, volontairement (PCB-C2 : `Échap` doit pouvoir
défaire le seul gloss) ; (b) une re-route non groupée coûte **deux** pas, parce qu'elle est **deux
commandes** — groupée par `beginGesture`, elle en coûte **un** (mesuré : quatre re-routes groupées =
quatre étapes).

### E5 — le lien schéma↔PCB, visible (vue compagne, sélection croisée, net, navigation)

M3 savait dire le lien ; il ne le **montrait** pas. E5 ouvre l'autre côté **à côté** du document édité :
le canevas central est un `QSplitter`, la vue compagne est une seconde `CanvasWidget` en **lecture seule**
sur un second `Document` (pas de second `CommandProcessor`, pas de seconde fenêtre, rien de persistant).
La correspondance reste entièrement dans `core/pcb/CrossSelect` ; l'interface ne recalcule rien.

```
XLINK [<sch.vkd|.SchDoc|.PcbDoc>]   le diagnostic en mots : appariés, feuille-seule, carte-seule,
                                    paires même-part-deux-graphies, nets de même nom, digest courant
XSELECT REFS <ref> … | WHERE <q>   sélection ordonnée construite sur le document OUVERT, miroir des
                                    deux côtés (le même entonnoir que le clic)
XNET <nom>                         allume UN net des deux côtés ; les chiffres sont ceux de NETLIST PCB
XGOTO <ref>                        centre les deux vues sur un composant (aller et retour)
```

**Le geste décide, la règle est en core.** `pcb::linkPick(doc, id)` dit ce qu'un clic signifie : un **pin**,
un désignateur ou une légende désignent leur **composant** (le pin est la seule partie d'un symbole Altium
que l'importeur tague) ; tout autre conducteur — fil, étiquette, port, entrée de feuille, et côté carte
pad/piste/via/fill/région — désigne son **net**. Un pad porte les deux : c'est le net qui gagne, parce que
« cliquer un pad pour allumer le net » est le geste quotidien. Le nom du net s'affiche dans les **deux**
légendes ; le double-clic fait l'inverse (il va au composant de l'autre côté).

**L'écart saute aux yeux, il ne reste pas dans un log.** Les désignateurs qu'un dessin a et que l'autre n'a
pas sont peints en orange dans la légende de **chaque** vue, avec la graphie de l'autre côté quand ce n'est
qu'un tiret contre un souligné :
`⚠ 1 sans empreinte: VREG-5V  (= VREG_5V sur l'autre vue)` côté feuille,
`⚠ 6 sans symbole: C105 C106 R103 R104 …` côté carte.

**Ce que l'IPC ajoute pour prouver tout ça** (un pilote headless rejoue le GESTE, jamais l'état interne) :
`companion <fichier>` ouvre / `companion -` ferme la vue compagne, `pick2d X Y [companion] [shift] [double]`
clique à un point du monde (même hit-test, mêmes règles de sélection, même propagation),
`query pick X Y [companion]` dit ce que ce clic toucherait, `screenshot <png> window` capture la fenêtre
entière (les deux vues et leurs légendes), et `query ui` publie `link{...}` : côtés, fichiers, refs, **deux
digests** (celui de chaque vue, calculé sur les entités qu'elle a réellement sélectionnées), net courant,
écart nommé, caméras des deux vues.

**Deux corrections de racine trouvées en chemin.** (1) `hittest::pick` ne mesurait que la distance au
**contour** : cliquer au centre d'un pad de 1,5 mm ne sélectionnait rien, et un tracé sans net passant
dessous gagnait l'égalité. L'intérieur d'un cuivre fermé (pad/fill/région) vaut désormais distance 0, et un
pad gagne toute égalité — les cercles/rectangles de CAO, eux, restent piqués par leur contour.
(2) Le harnais `gui-smoke.sh` et `gerber-ref-diff.sh` partageaient l'unité systemd `vikicad-gui` : deux runs
sur la même machine se tuaient mutuellement. Une unité par exécution (`vikicad-gui-$$`, exportée par le
harnais à son sous-script) est la règle.

### M7 — gloss / retracing d'une sélection de routes

Altium : Ctrl+Alt+G sur une sélection réduit les coins, raccourcit la route et répare les entrées de
pad ; KiCad 9 n'a pas de gloss. `pcb/Gloss.{h,cpp}` remplace un nœud où deux segments du même net, de la
même couche et de la même largeur se rencontrent par la **corde** entre leurs extrémités lointaines : par
l'inégalité triangulaire la longueur **ne peut pas augmenter**, et un nœud colinéaire perd un faux coin
sans déplacer le cuivre. Tout refus est compté et nommé (voir §6, « gloss », pour le détail des
garde-fous : nœuds ancrés, contact intérieur, pours, clearance, corridor, paires différentielles).

```
PCBGLOSS [MERGE] [DEV <mm>] [WHERE <requête>]    sans argument = la sélection courante
```

`MERGE` ne traite que les jonctions colinéaires (longueur préservée) ; `DEV` est le corridor en mm qu'une
corde ne peut pas quitter (1 mm par défaut, 0 = pas de plafond) ; `WHERE` prend le langage de M4. Une
seule transaction : un seul `UNDO` ramène le document à son digest initial. La sortie publie
l'avant/après (segments, coins, longueur, refus nommés, nœuds d'ancrage, paires différentielles) **et** le
verdict `PCBDRC` des deux côtés. Mesuré sur S5M0PCBA1 : 400 → 274 segments, 247 → 120 coins,
1456,304 → 1439,227 mm, DRC 0 → 0, ancres 126 → 126.

**Le même algorithme, EN DIRECT dans le geste (PCB-C2).** Altium ne glosse pas seulement une
sélection : le geste est un réflexe *pendant* le routage. `Ctrl+Shift+G` pendant un `PCBROUTE`
envoie le mot-clé `GLOSS` au geste en cours ; le scope par défaut est **le cuivre que ce geste a
posé**, `Tab` l'élargit au net sur la couche courante puis à toutes ses couches (et reboucle),
`PROPERTIES` rouvre le panneau pendant que la route tourne. La route n'est pas interrompue : net,
couche, largeur, mode d'angle et point atteint sont inchangés, et le clic suivant pose le segment
suivant. Le journal, lui, est **coupé exprès** : le cuivre posé est validé avant le gloss, donc
**un seul `UNDO` ramène le tracé tel qu'il a été dessiné** (un second enlève la route) ; `Échap`
abandonne la route entière via `Command::onCancel`. Refus nommés : rien de posé, mot de scope
inconnu, route sans net. Détail dans `docs/KEYMAP.md` § « Ctrl+Shift+G — le gloss en direct ».


## 3. Sub-shape addressing: INSPECT indices + the parity commands

Headless agents reference faces and edges by **deterministic index**: the
0-based `TopExp_Explorer` order over the solid's shape. The indices are
stable for a given shape, but **recompute them after every operation that
rebuilds the shape** (hole, fillet, feature edit... — see the worked
example below where they reshuffle twice).

`INSPECT <solidId> [Faces/Edges/All]` (alias `INS`) is the discovery verb.
One message per sub-shape:

```
face 6: cylinder r=5.0 area=314.2 centroid=(20.0,15.0,5.0)
edge 13: circle r=5.0 len=31.4 mid=(15.0,15.0,10.0)
```

Surface types: `plane`, `cylinder r=`, `cone`, `sphere r=`, `torus`,
`freeform`; curve types: `line`, `circle r=`, `ellipse`, `spline`. All
numbers are fixed one-decimal — match faces by type + centroid, edges by
type + midpoint.

The index-addressed commands (numeric size first, then one positional
gulp `solidId index [index...]`):

| Command | Form | Does |
|---|---|---|
| `FEATEDIT` | `FEATEDIT <param> <value> <nodeIndex> <solidId>` — params `diameter depth centerx centery height thickness`; `FEATEDIT LIST <id>` discovers them | edit feature-history parameters (the Properties panel, headless) |
| `PUSHPULL` (PP) | `PUSHPULL <distance> <faceIndex> <solidId>` | move a planar face: +boss / −pocket |
| `SHELLOPEN` | `SHELLOPEN <thickness> <solidId> <faceIndex> [faceIndex...]` | hollow the solid, listed faces removed (open) |
| `SPLITFACE` | `SPLITFACE <toolSolidId> <toolFaceIndex> <targetSolidId>` | cut the target by another solid's face (planar or curved) |
| `FILLETEDGES` (FEDGES) | `FILLETEDGES <radius> <solidId> <edgeIndex> [edgeIndex...]` | round the listed edges |
| `CHAMFEREDGES` (CEDGES) | `CHAMFEREDGES <distance> <solidId> <edgeIndex> [edgeIndex...]` | bevel the listed edges |
| `MATE` | `MATE <movingId> <movingFaceIdx> <fixedId> <fixedFaceIdx>` | snap a planar face flat+centred onto another, normals opposed |
| `DRAFT` | `DRAFT <angleDeg> <solidId> <faceIndex> [faceIndex...]` | tilt faces for mold pull (+Z pull, neutral plane at the solid's zMin) |

### Worked end-to-end example (every line ran, outputs shown are real)

Box → hole → edit the hole's diameter → fillet the top rim → export STEP.

```sh
# 1. A 40 x 30 x 10 box. RECT is entity 1; EXTRUDE consumes it -> solid id 2.
$CLI new --exec "RECT 0,0 40,30" --exec "EXTRUDE 10 1" --save-as part.vkd
#   {"ok":true,"result":{...,"messages":["solid 2 created (height 10)"],...}}

# 2. Discover the geometry. 6 faces / 12 edges; top face is
#    "face 5: plane area=1200.0 centroid=(20.0,15.0,10.0)".
$CLI open part.vkd --exec "INSPECT 2 All"

# 3. An 8 mm through-hole at the centre. NOTE the message: HOLE replaced
#    the box under a NEW id -> "hole (d=8) in solid 3".
$CLI open part.vkd --exec "HOLE 8 T 20,15 2" --save

# 4. Discover the editable feature parameters, then widen the bore.
$CLI open part.vkd --exec "FEATEDIT LIST 3"
#   messages: ["solid 3: 3 editable parameter(s)","hole 1: diameter = 8.0",
#              "hole 1: center x = 20.0","hole 1: center y = 15.0"]
$CLI open part.vkd --exec "FEATEDIT diameter 10 1 3" --save
#   messages: ["solid 3: diameter = 10.0 on node 1"]

# 5. Re-INSPECT — the regeneration RESHUFFLED the indices. The top rim is
#    now the four "line ... mid=(...,10.0)" edges: 3, 6, 9, 12
#    (the circle at z=10 is edge 13 — don't fillet the bore rim here).
$CLI open part.vkd --exec "INSPECT 3 All"

# 6. Fillet the top rim, verify (4 new r=2.0 cylinder faces), export.
$CLI open part.vkd --exec "FILLETEDGES 2 3 3 6 9 12" --save
#   messages: ["filleted 2 mm on 4 edge(s) of solid 3"]
$CLI open part.vkd --exec "INSPECT 3 Faces"        # 11 faces now
$CLI export part.vkd part.step
#   {"ok":true,"result":{"savedTo":"part.step","sidecarNotes":0,"solids":1}}
head -1 part.step                                   # ISO-10303-21;
```

---

## 4. The verification loop

Never trust a mutation you did not observe. After each step:

0. **DESCRIBE / `query describe`** — the "understand the model" view, one
   call, two renderings of the SAME computed data.

   Text (`DESCRIBE`, alias `DESC`; add a solid id to scope to that solid):
   one grep-friendly line per fact — document (units/entity/layer counts),
   each solid (volume mm³, area mm², bbox, centroid) with its feature
   history indented under it, each sketch (plane + entity count), each
   layer (2D entity counts by type). Verified on the §3 part after step 3:

   ```sh
   $CLI open part.vkd --exec "DESCRIBE"
   #   messages: ["document: units=mm entities=1 layers=1",
   #     "solid 3: volume=11497.3 mm3 area=3950.8 mm2 bbox=(0.0,0.0,0.0)-(40.0,30.0,10.0) centroid=(20.0,15.0,5.0)",
   #     "  base 0",
   #     "  hole 1 d=8 through @(20,15)",
   #     "layer '0': 2d=0"]
   ```

   Machine (`query describe`): the same data as structured JSON — numbers
   as numbers, `features[]` carries the param-bearing nodes (extrude/hole/
   shell) with flattened name/value pairs, and **no brep base64 anywhere**
   (unlike `query entities`, which embeds each solid's brep — prefer
   `describe` whenever you only need to understand the model). Both query
   paths serve it: offline `$CLI query part.vkd --describe`, live
   `$CLI connect query describe`. Verified output (offline, same part):

   ```json
   {"ok":true,"result":{"count":1,"describe":{
     "units":"mm","entityCount":1,"layerCount":1,
     "solids":[{"id":3,"component":"",
       "volume":11497.345175425633,"area":3950.7964473723105,
       "bbox":{"min":[-1e-07,-1e-07,-1e-07],
               "max":[40.0000001,30.0000001,10.0000001]},
       "centroid":[20.0,15.0,5.0],
       "features":[{"node":1,"kind":"hole","diameter":8,"through":true,
                    "center":[20,15]}]}],
     "sketches":[],"layers":[{"name":"0","count":0,"counts":{}}]},
   "file":"part.vkd"}}
   ```

   Trust `describe` (the LIVE field) over `query entities` for an
   entity's component name: `query entities` serializes the RAW entity
   JSON including the extra bag, so a script-built file can show a
   top-level `component` there that the entity itself never carried
   (issue #9 — the STEP writer reads the live field, and used to stamp
   `SOLID`/`SHELL`/`COMPOUND` auto-names as a result). Both levels are
   now accepted at load (top-level name adopted only when the canonical
   `geom.component` is empty), so a fresh `describe` after `open` is the
   verdict that matches what an export will write.

   (The 1e-7 bbox fringe is the OCCT `Bnd_Box` gap — the text view rounds
   it away; treat it as exact-zero when matching.)
1. **Counts and bounds** — `$CLI query part.vkd --bounds` offline, or
   `$CLI connect query entities` / `query bounds` live. Entity count and
   bounding box catch "the part vanished" instantly.
2. **LIST / INSPECT** — `LIST <x,y>` (LI) picks the entity at a point and
   dumps it (verified: `LIST 20,0` → `#1  line  layer '0'  bounds 40.00 mm
   x 0.00 mm` + its JSON). On a **solid**, LIST adds the quick-numbers line
   (same shared computation as DESCRIBE — verified on the §3 part after
   the hole):

   ```
   #3  solid  layer '0'  bounds 40.00 mm x 30.00 mm
   volume=11497.3 mm3 area=3950.8 mm2 bbox=(0.0,0.0,0.0)-(40.0,30.0,10.0) features=2
   ```

   (`features=` counts the history nodes — base + hole here; 0 = plain
   brep with no history.) `INSPECT` proves topology: face/edge counts, surface types,
   areas, centroids. A fillet shows up as new `cylinder` faces; a shell as
   a face-count jump (6 → 10 for an open-top-and-bottom box).
3. **Numeric checks** — all verified forms:

   ```sh
   $CLI open pair.vkd --exec "MEASURE3D 2 4"    # "min distance = 15 mm"
   $CLI open pair.vkd --exec "CLASH 2 4"        # "#2 and #4 do not interfere"
   $CLI open pair.vkd --exec "CLASH"            # sweep every solid pair
   $CLI open pair.vkd --exec "SECTION XY 5 2"   # "#2 section area = 400.000 mm²"
   ```

   (`MEASURE3D`/`M3D` min distance between two solids; `CLASH`/`INTERFERE`
   overlap volume; `SECTION XY|XZ|YZ <offset> <id>` cross-section area.)
4. **Screenshot + image diff** (live GUI only) — `connect view3d on`,
   `connect screenshot a.png`, mutate, screenshot again, compare. Use a
   dhash distance for "must be identical" (undo/redo) and a
   changed-pixels percentage for "must differ" (a hole appeared).
   **`scripts/gui-smoke.sh` is the reference implementation** of this
   whole loop — thresholds, PIL one-liners, JSON helpers, the systemd
   start/stop recipe. Extend it when you add an IPC-drivable feature.

---

## 5. Seeing the model

Three ways to LOOK at the part, cheapest first. As everywhere in this
guide, every command below ran verbatim; outputs shown are real (a
40x30x10 box with an 8 mm through-bore, built in §5d).

### 5a. Live eyes — `viewdir` + `screenshot` (GUI over IPC)

`viewdir` aims the 3D camera along a standard view and refits the whole
scene, so the following `screenshot` is always framed. The loop:

```sh
$CLI connect open "$PWD/see.vkd"
$CLI connect view3d on           # viewdir errors while the 2D canvas is up
$CLI connect viewdir FRONT       # {"ok":true,...,"view":"FRONT"}
$CLI connect screenshot front.png
$CLI connect viewdir ISO
$CLI connect screenshot iso.png
```

Verified: the FRONT dump shows the plate edge-on (bore invisible), the ISO
dump shows it in 3/4 with the bore — and `gui-smoke.sh` measures a 308/1024
dhash distance between the ISO and TOP renders (the camera really moved).
Wrong names fail loudly: `viewdir NOPE` → `unknown view: NOPE (try
TOP/BOTTOM/FRONT/BACK/LEFT/RIGHT/ISO)`.

### 5b. Offline eyes — `MAKEVIEW` (HLR): a projection you QUERY, no GUI

`MAKEVIEW <VIEW> <solidId>` runs hidden-line removal and adds every
*visible* projected edge as a 2D LINE entity — a "drawing" made of numbers
instead of pixels:

```sh
$CLI open see.vkd --exec "MAKEVIEW TOP 3" --save-as proj.vkd
#   messages: ["MAKEVIEW TOP: 36 visible edges from solid 3"]
$CLI query proj.vkd --entities   # filter "type":"line" -> 36 segments
```

Those 36 lines are the 4-edge outline plus the bore circle chorded into 32
segments — countable, measurable proof the hole exists, from a shell with
no display at all. Caveats (verified): hidden edges are dropped (v1), and
the lines land in the VIEW's own 2D frame, which can be offset/mirrored
from the model's XY footprint — measure the lines' own bounds, don't
overlay them on the plan.

### 5c. External eyes — export a mesh for outside analysis

```sh
$CLI export see.vkd see.stl   # {"format":"binary","savedTo":...,"solids":1}
$CLI export see.vkd see.obj   # {"faces":120,"savedTo":...,"vertices":130}
```

Feed the STL/OBJ to any external mesh tool (or a few lines of Python) when
you need analysis VikiCAD does not do itself.

### 5d. Worked perception → act → verify loop (all output real)

```sh
# 0. Build the part and PERCEIVE the baseline.
$CLI new --exec "RECT 0,0 40,30" --exec "EXTRUDE 10 1" --save-as see.vkd
$CLI open see.vkd --exec "DESCRIBE"
#   "solid 2: volume=12000.0 mm3 area=3800.0 mm2
#    bbox=(0.0,0.0,0.0)-(40.0,30.0,10.0) centroid=(20.0,15.0,5.0)"

# 1. INSPECT for the actionable indices (top face = the plane at z=10).
$CLI open see.vkd --exec "INSPECT 2 Faces"
#   ... "face 5: plane area=1200.0 centroid=(20.0,15.0,10.0)"

# 2. ACT.
$CLI open see.vkd --exec "HOLE 8 T 20,15 2" --save
#   messages: ["hole (d=8) in solid 3"]   <- NEW id, as always

# 3. VERIFY numerically: describe again and check the DIFF. Volume fell
#    12000.0 -> 11497.3, i.e. by pi*4^2*10 = 502.7 = the bore. Area rose
#    (bore wall added more than the two discs removed). History gained
#    the hole node. LIST at a point agrees (same shared metrics).
$CLI open see.vkd --exec "DESCRIBE 3"
#   "solid 3: volume=11497.3 mm3 area=3950.8 mm2 ..." + "  hole 1 d=8 through @(20,15)"
$CLI open see.vkd --exec "LIST 20,0"
#   "volume=11497.3 mm3 area=3950.8 mm2 bbox=(0.0,0.0,0.0)-(40.0,30.0,10.0) features=2"

# 4. VERIFY visually (GUI running, §1b recipe): look at it.
$CLI connect open "$PWD/see.vkd"
$CLI connect view3d on
$CLI connect viewdir ISO
$CLI connect screenshot iso.png   # bore clearly visible in the dump
```

Rule of thumb: numbers first (steps 0–3 need no GUI and never lie),
pixels last (step 4 catches what numbers cannot — a part rendered black,
an assembly exploded across the scene).

---

## 6. Gotchas

- **`H` is HATCH, not HOLE.** `HO` is the HOLE alias. Verified:
  `H 12 T 20,15 1` fails with `invalid number: T` because HATCH expects a
  pattern/scale, not hole parameters.
- **A negative extrusion is NOT a hole.** `EXTRUDE -10` builds material
  *below* the plane (verified: faces at z=0..−10). Material removal is
  `HOLE` (round bores, feature-tree editable) or `EXTRUDE <h> CUT` with a
  script (§2 rule 5, arbitrary profiles).
- **Mutating ops may replace the entity id.** HOLE turned solid 2 into
  solid 3; SPLITFACE/SPLIT replace the target with new pieces; EXTRUDE
  Cut/Join produce a new id too. Re-run `query entities` (filter
  `"type":"solid"`) or read the command's message instead of caching ids.
- **Sub-shape indices reshuffle** whenever the shape is rebuilt —
  re-INSPECT before every index-addressed call (§3).
- **`ok:true` does not mean the command did something.** A command that
  cancels itself (bad id, refused geometry) still returns
  `{"ok":true,...}` with the explanation only in `messages`
  (e.g. `"that id is not a solid"`). Always check `messages`; in
  `gui-smoke.sh` see how every `gexec` is followed by a state assertion.
  Since issue #12, a command that cancels itself while saying NOTHING is a
  hard error in headless (`--exec`/`--run`) mode instead of a silent
  `ok:true`: the message names the command, the prompt it died at, and the
  cure (`.vks` script). `SWEEP 1 2` — two selection stages fed on one line
  — is the canonical case (§2 rule 5); the interactive GUI stays silent,
  because there a cancellation is the user's own Escape.
- **Building a TUBE (a round bar along a path): SWEEP, not a hand-rolled
  mesh.** `CIRCLE <centre> <radius>` for the section, then a `LINE`/`ARC`/
  `PLINE` for the spine, then a two-line `SWEEP` script (§2 rule 5). This is
  native and exact — no STL, no MESH2SOLID, no third-party mesh library.
  Verified, r=1.4 along a 50 mm line:

  ```sh
  printf 'SWEEP\n1\n2\n' > sw.vks     # 1 = profile (circle), 2 = path (line)
  $CLI new --exec "CIRCLE 0,0 1.4" --exec "LINE 0,0 0,50" \
           --run sw.vks --exec "DESCRIBE" --save-as tube.vkd
  #   "solid 3: volume=307.9 mm3 … bbox=(-1.4,0.0,-1.4)-(1.4,50.0,1.4)"
  #   pi*r^2*L = pi*1.4^2*50 = 307.88 mm3 — the section area times the length.
  ```

  A curved spine works the same way (`ARC cx,cy mx,my ex,ey` or a
  multi-segment `PLINE`), and the spine may sit on a `WORKPLANE`. A profile
  that does not touch the spine start still sweeps (the section is carried
  along the path). `SWEEP` accepts `LINE ARC PLINE` spines only — a `SPLINE`
  or a CLOSED polyline refuses by name ("no path geometry (need
  lines/arcs/polyline)", "path is not a single chain"). Sanity-check the
  result with `DESCRIBE`: for a tube, `volume ≈ pi*r^2*L` and the bbox is
  the spine's plus `r` on each side — a tube that comes back with a tiny
  volume and a huge bbox is a DISC, i.e. the section was read as the wrong
  thing.

  **A spine with SHARP CORNERS is supported, and now really keeps every
  leg** (issue #13). A multi-segment `PLINE` (the reporters' anatomical
  markers) used to come back with roughly HALF its material: before the
  fix, `0,0 → 0,25 → 25,25` with r=1.4 measured `volume=153.9` out of a
  nominal 307.9 (exactly 50 %), a 4-leg staircase 147.8 out of 295.6, and
  the shape was nonetheless reported `ok:true` as a normal success. The
  cause was OCCT's `BRepOffsetAPI_MakePipe`: over a spine whose direction
  breaks it builds a shape `BRepCheck` calls valid and whose shell is
  closed, holding only the FIRST leg. `SWEEP` now splits the spine at every
  direction break, sweeps one tangent-continuous leg at a time and fuses
  them — verified 304.2 (98.8 %) on the 2-leg corner, 284.6 (96.3 %) on a
  4 × 12 mm staircase and 454.5 (98.4 %) on a 3 × 25 mm one, while a
  straight or single-arc spine is untouched (307.9 / 100 %). Faithful sweeps
  of a corner fall a few percent short of `pi*r^2*L` because the elbow is
  trimmed, not filled; what matters is the order of magnitude:

  ```sh
  $CLI new --exec "CIRCLE 0,0 1.4" --exec "PLINE 0,0 0,25 25,25" \
           --run sw.vks --exec "DESCRIBE" --save-as elbow.vkd
  #   "solid 3: volume=304.2 mm3 … bbox=(-1.4,0.0,-1.4)-(26.4,25.0,1.4)"
  #   NOT 153.9 — a 50 % tube means the sweep stopped at the first corner.
  ```

  The old 50 % signature is still the diagnostic to keep in mind: if a
  cornered tube returns almost exactly half of `pi*r^2*L`, check that the
  `PLINE` really is a single chain (a disconnected spine refuses by name)
  and that every segment is `LINE`/`ARC`.
- **If you DO build meshes outside VikiCAD, watch the argument order.**
  The `manifold3d` Python wrapper is
  `Manifold.cylinder(height, radius_low, radius_high=-1, circular_segments=0,
  center=False)` — the FIRST argument is the HEIGHT (the Z extent), the
  second the radius. Writing the visually natural `cylinder(radius, length)`
  builds a huge flat disc instead of a tube: the reporter's r=1.4 × 85 mm
  groove tubes came out as 100 mm discs 1.4 mm thick, i.e. 30-60× oversized
  blobs, and only a numeric check caught it. Same family of trap in
  mesh helpers that take `(radius, height)`. This bites a hand-rolled
  generator, not VikiCAD — and inside VikiCAD the answer is the bullet
  above: SWEEP builds the tube directly, so there is nothing to export to
  Python in the first place.
- **`Manifold.rotate` does NOT align an axis — use `Manifold.transform`
  (issue #13).** The other half of the same mesh-generator story. The
  `manifold3d` wrapper's `rotate(v: Doublex3)` takes **Euler angles in
  degrees**, applied in `x-y-z` order ("*From the global reference frame, a
  model will be rotated in x-y-z order*" — its own docstring), NOT an
  axis-angle rotation. Handing it the natural Rodrigues vector
  `axis × angle_deg` therefore aligns the part only when the rotation
  happens to be a single-axis one; the general case drifts. Measured here
  (fit of the resulting cylinder's own axis, mesh covariance) on a
  `Manifold.cylinder(20, 1.4, 1.4, 32, center=True)`:

  | target direction | error with `rotate(axis*angle)` | error with `transform(3x4)` |
  |---|---|---|
  | pure YZ-plane polar angles (1…179°) | 0.0000° | 0.0000° |
  | `[1,-2,3]` normalized | 1.7801° | 0.0043° |
  | `[0.3,-0.7,0.65]` | 3.9045° | 0.0000° |
  | `[1,1,1]` normalized | 6.0905° | 0.0000° |
  | `[-2,1,1]` normalized | **6.7051°** | 0.0008° |

  A 6.7° misalignment on a 50 mm segment displaces the end disc sideways by
  `50·sin(6.7°) ≈ 5.8 mm` — half a radius and more, hence the "renflements
  aux coudes" (bulges at the elbows) and the ~150 % delivered volume the
  reporter measured. The cure is a manual orthonormal basis in a 3×4
  matrix, exactly as reported:

  ```py
  v = seg / np.linalg.norm(seg)                 # the direction to align onto
  seed = [0,0,1] if abs(v[2]) < 0.9 else [1,0,0]
  u = np.cross(seed, v); u /= np.linalg.norm(u)  # 1st basis vector
  w = np.cross(v, u)                             # 2nd (+Z maps to v)
  m = np.zeros((3, 4))
  m[:, 0], m[:, 1], m[:, 2] = u, w, v            # rotation
  m[:, 3] = midpoint                             # translation
  piece = Manifold.cylinder(dist, r, r, sections, center=True).transform(m)
  ```

  This is a trap in a THIRD-PARTY library, not in VikiCAD — but it is the
  trap that produced issue #13's report, and inside VikiCAD the answer
  stays the SWEEP bullet above. If you must orient one 3D part onto a
  direction (also true of OCCT's own `gp_Trsf::SetRotation(gp_Ax1, angle)`,
  which `ROTATE3D` uses), prefer building the basis and setting a
  `gp_Quaternion`/matrix over composing single-axis rotations.

- **DWG goes both ways, through LibreDWG.** Import: `$CLI import file.dwg
  --save-as out.vkd` (R14–2013 natively, 2018+ via the `dwg2dxf` fallback).
  Export: `$CLI export part.vkd out.dwg` (r2000) shells out to `dxf2dwg` —
  needs GNU LibreDWG on PATH or `~/.local/bin`, budget ~40 s per 5 000
  entities, and expect harmless `Unknown DXF code 21 for HATCH` warnings on
  some imported hatches. The failure verdict is the produced file, not the
  stderr noise. In the GUI, Save As offers DWG (and every other export):
  a non-VKD pick exports WITHOUT rebinding the working file — the open
  document stays the `.vkd`.
- **EAGLE 6+ opens natively, viewing-grade.** `$CLI import old.brd
  --save-as out.vkd` (or `.sch`; same dispatch in File>Open and the IPC
  `open` verb). Boards arrive FLATTENED — packages baked at their element
  positions on layers named and coloured like EAGLE's own table (mirrored
  elements swap to the b-layers), tracks are wide polylines, pads/vias
  drill-pierced solid hatches, pours their outline only (EAGLE never stores
  the computed fill, so neither do we). Schematics resolve gates/symbols,
  substitute `>NAME`/`>VALUE` and lay sheets SIDE BY SIDE with a 25 mm gap.
  There is no EAGLE export and no going back: this is a one-way viewing
  import, connectivity (contactrefs, classes, design rules) is not carried.
  A `.lbr` library opens as a CONTACT SHEET: one grid cell per package and
  symbol, names on a dedicated "Labels" layer, `>NAME`/`>VALUE` literal.
  Two refusals by design, each naming the cure in its message: EAGLE ≤5
  binaries (first byte 0x10 — resave as XML in EAGLE 6+) and `.sch` files
  from other EDA tools (content-sniffed, not extension).
- **Altium Designer schematics (`.SchDoc`) open natively, viewing-grade.**
  `$CLI open S5M0PCBA1.SchDoc --save-as out.vkd` — same dispatch in File>Open
  and the IPC `open` verb. The file is an OLE2 compound document whose
  FileHeader stream holds TEXT property records (`|RECORD=27|X1=180|Y1=650|…`),
  so this is a parse, not a reverse-engineering exercise; both record framings
  seen in the wild are accepted (4-byte length as AD writes it, and the
  documented 2-byte length + type byte). Everything the sheet needs is IN the
  file — symbol primitives included — so no `.SchLib` is consulted.
  Coordinates are integers of 1/100 inch (0.254 mm), origin bottom-left, y up;
  colours are Delphi BGR and are preserved per entity, so a component keeps its
  Altium maroon and a wire its navy whatever the layer colour is.
  The drawing lands on five layers — `Feuille` (page frame), `Composants`
  (symbol strokes, pins, designators, visible parameters), `Fils` (wires, buses,
  junctions, bus entries), `Ports` (ports, power ports, no-ERC, warning signs),
  `Etiquettes` (net labels, text frames) — and the default layer `0` is dropped.
  Filled rectangles/polygons keep their fill; hidden parameters are not drawn.
  Three approximations, all named in the warning list: elliptical arcs and
  Béziers are sampled into polylines, and the title-block text is not drawn
  (the frame is). Images (RECORD=30, zlib payload in the Storage stream) are
  skipped with a warning; libraries (`.SchLib`) are refused BY NAME.
  **Connectivity is carried, not built.** Every record's electrical meaning
  rides in the entity's open JSON bag: `sch.role` (`pin`, `wire`, `bus`,
  `junction`, `netlabel`, `powerport`, `port`, `designator`, `parameter`,
  `text`, `busentry`), and for labels/ports the anchor they hang off
  (`sch.connx`/`sch.conny`; ports also carry `sch.connx2`/`sch.conny2`, the far
  end of the body). A pin stores `sch.tipx`/`sch.tipy` — its ELECTRICAL end,
  which is `LOCATION + direction × PINLENGTH`, not `LOCATION`, plus
  `sch.comp` / `sch.compref` / `sch.compvalue` / `sch.compfp` resolved through
  the record tree (OWNERINDEX). That rule is measured on the sheets themselves:
  122 of PCBA's 172 pin tips land exactly on a wire vertex or a label anchor and
  **zero** land on `LOCATION` (PCBB: 132 of 203, zero). `query entities` / the
  saved `.vkd` carry those keys, so a net builder starts from facts.
- **NETLIST — connectivity and BOM, recomputed on demand (step S2).**
  `$CLI open sheet.vkd --exec "NETLIST"` prints counts, one line per net
  (`net GND kind=power pins=42: PIC24F-19(VSS_2) …`), one per orphan pin and the
  BOM lines; `NETLIST BOM` prints the BOM alone; `NETLIST JSON out.json` writes
  the machine twin (`stats`, `components`, `nets`, `orphan_pins`, `bom`,
  `warnings`), printed line by line when no path is given. Rules, in the order
  the builder applies them: a wire is one conductor; conductors join when one
  has an ENDPOINT on the other (wire vertex or pin tip, 1e-6 mm) — an endpoint
  landing inside another wire joins it (T), two segments crossing with no
  junction do NOT; a junction joins every conductor through its point, interiors
  included; a net label, power port or port names the node at its anchor, and
  names join nodes (labels and ports on the sheet, power ports globally). A pin
  that touches no other conductor and has no name is reported as an orphan, not
  invented as a net. **Buses** are drawn and counted but never expanded into
  members (a bus carries no net by itself); bus entries are counted. The
  document is NOT modified: no transaction, nothing to undo, no stale cache —
  an edited wire changes the next netlist immediately.
  Measured on the two S5M0 sheets: PCBA 172 pins / 43 designators / 36 nets /
  28 orphans / 18 BOM lines; PCBB 203 pins / 36 / 45 nets / 39 orphans / 14 BOM
  lines. A net with three or more pins is ordinary (`net GND kind=power
  pins=42`, `net NetC8 kind=auto pins=3`). Block references that carry typed
  pins (a `SYMBOL` insert, §2d) are **flattened** into that same walk — the
  cloned pins come out transformed by the insert and named from its attributes —
  while a block without typed pins is not a part and is left alone; `stats`
  reports `symbols` and `symbol_pins` when there are any.
- **Altium Designer boards (`.PcbDoc`) open natively, and their connectivity is
  READ, not inferred (step S5).** `$CLI open S5M0PCBA1.PcbDoc --save-as out.vkd`
  — same dispatch in File>Open and the IPC `open` verb, `dispatch:"pcbdoc"`.
  The container is the same OLE2/MS-CFB as a `.SchDoc`, but a `.PcbDoc` keeps one
  STORAGE per record type (`Nets6`, `Components6`, `Pads6`, `Tracks6`, …) and
  every storage holds a stream called `Data`: the reader therefore keys streams
  by full path (`io/altium/Cfb.{h,cpp}`, `Nets6/Data`), because a reader keyed by
  bare name cannot tell them apart.
  Frames: `Nets6` / `Components6` / `Polygons6` are `u32 length` + ASCII
  `|KEY=VALUE|…` records; `Pads6` is a type byte 2 followed by six
  length-prefixed sub-records (1 = pad designator, 5 = size and shape, 6 =
  per-layer sizes); `Tracks6` / `Arcs6` / `Vias6` / `Fills6` / `Regions6` are a
  type byte (4 / 1 / 3 / 6 / 11) plus one length-prefixed sub-record. Every
  stream is walked to its exact size; a stream that does not land on its own
  length is REPORTED (`Nets6: record framing does not land on the stream
  size`), never read past.
  Units: coordinates are int32 in **1/10 000 mil** (region outlines the same unit
  in doubles; component `X`/`Y` are text, `5657.4803mil`, parsed as lengths), y
  up, no flip — the same convention as the `.SchDoc` importer. Proof of the
  unit is physical, not documentary: the copper extents of S5M0PCBA1 come out at
  90,05 × 50,05 mm, exactly the board size KiCad reads from the Edge.Cuts.
  The drawing lands on per-layer layers named `PCB_<kind>_<n>` (`PCB_Cu_Top`,
  `PCB_Cu_Bottom`, `PCB_Cu_Mid<n>`, `PCB_Overlay_Top`, `PCB_Mech13`, …): pads in
  their size and shape, tracks and arcs at their width, vias as discs, region
  outlines AND their holes as closed strokes, and the **whole silkscreen**
  (`Texts6`: designators, comments and free texts) at each record's own absolute
  position, height, rotation and layer.
  Arc angles are **degrees** in this format, and a record whose end equals its
  start (`0 … 360`) is a FULL circle — all 23 arcs of S5M0PCBA1 are of that kind,
  and the plotter draws each of them as a complete round outline.
  Approximations are named in the warnings: arcs are 16-segment polylines, pad
  holes and pad rotation beyond the top shape are not drawn, a mirrored text
  (bottom overlay) keeps position, rotation and height but not the mirroring
  itself (`TextEntity` has no mirror flag — `pcb.mirrored=true` records it),
  fills with a non-zero rotation are drawn axis-aligned.
  **Connectivity rides on tags, like the schematic's.** Every entity carries
  `pcb.role` (`pad`, `track`, `arc`, `via`, `fill`, `region`, `region_hole`,
  `designator`, `comment`, `text`), `pcb.net` (empty = the file's "no net" code
  0xFFFF) and `pcb.layer` (Altium layer number); pads also carry `pcb.comp` /
  `pcb.pad`, and so do the texts that name a component.
  `PCBINFO` prints the raw counters of the open board (or of a path given as an
  argument) — named nets, components, pads, pads without net, tracks/arcs/vias/
  fills/regions with the count that carry a net, copper objects, net-less
  artwork, silk texts (with the mirrored count), copper extents, layers.
  `NETLIST PCB [file.PcbDoc]` prints the board's
  nets with their `designator.pad` members and a copper count per net.
  `NETLIST CROSS <sch.vkd|.SchDoc>` loads a schematic through the same
  `openFileAny()` dispatch and compares it with the open board as **sets of
  pads**, in five named buckets: identical, renamed (same pads, other name),
  board-only, schematic-only, and differing (with the members in excess and
  missing). Two normalisations are part of the contract and are visible in the
  output: pad numbers compare with leading zeros stripped (the board writes
  `01` where the symbol writes `1`) and designators compare upper-cased — but a
  `-`/`_` difference is NOT hidden, it shows up as a divergence.
  Measured on the reference project (KiCad 9.0.8's `ALTIUM_DESIGNER` importer as
  the third-party judge, identical on every counter and on the pad-to-net
  membership, net for net): PCBA1 32 named nets (+1 no-net = 33), 49 components,
  202 pads, 44 without net, 400 copper tracks, 113 vias, 2 pours; PCBB1 39 (+1 =
  40), 36, 223, 65, 361, 278, 2. The 790 `Tracks6` records of PCBA1 are 400
  copper tracks plus 390 net-less lines on mechanical/overlay layers, which is
  why pcbnew reports 400. Cross-check: PCBB1 pairs all 39 board nets with the
  sheet (5 by name, 34 renamed) and leaves ZERO board pad unexplained; the 6
  schematic nets in excess are six single-pin nets the board leaves
  unconnected. PCBA1's 25 unexplained board pads are exactly the accelerometer
  block the sheet does not carry (C105, C106, R103, R104, U-A2-ACCEL) plus
  VREG_5V, which the board spells with an underscore where the sheet writes a
  hyphen.

- **Net classes and design rules are first-class objects (step S6).** An imported
  board carries its `Classes6` and `Rules6` into `core/pcb/NetClass.{h,cpp}` and
  `core/pcb/DesignRules.{h,cpp}`, and they are PERSISTED: the whole model rides
  on the document as the `pcb_design` JSON object, which the `.vkd` keeps in its
  `meta` table (`Document::pcbDesign()`). `$CLI open S5M0PCBB1.PcbDoc
  --save-as board.vkd` then `$CLI open board.vkd --exec PCBRULES` gives the same
  numbers as the import itself (38 rules, 15 classes, 26 761 bytes of JSON).
  **Frames, and the trap:** `Classes6` has the `Nets6` frame (`u32 length` + ASCII
  record), but `Rules6` is a **`u16` record TAG** (`0x00` Clearance, `0x02` Width,
  `0x0f` ShortCircuit, `0x14` PolygonConnect…) **then** a `u32` length. Reading
  `Rules6` as a `u32` length takes `0x0000014AE` = 84 654 798 bytes on the first
  record: the stream looks corrupt and the board reads as having no rules at all,
  with no visible error. Both streams are walked to their exact size (20 577 /
  20 832 bytes on PCBA1 / PCBB1) and a stream that does not land on its own length
  is named.
  The model: a class is `name + KIND` (0 net, 1 component, 2 from-to, 3 pad,
  4 layer, 6 differential pair, 7 polygon; any other code stays `Unknown` with
  its number) plus `SUPERCLASS` / auto-generated flags and its `M0…Mn` members in
  file order. `resolveNet()` returns the single user class that LISTS the net,
  falls back to the built-in `All Nets`, and reports an AMBIGUITY (with the
  candidates) when two user classes claim it — it never takes the first. A rule is
  `(RULEKIND, name, ENABLED, PRIORITY, NETSCOPE, SCOPE1/SCOPE2, layer, parameters)`
  and a parameter is a LENGTH only when the file said so (a `mil`/`mm`/`in`
  suffix); a bare number stays text, so no millimetre is ever invented.
  `resolve(kind, subjectA, subjectB)` ranks by PRIORITY (1 = highest, as in the
  Altium rule editor), returns the lowest number, and reports a TIE as a named
  conflict (`tied`) instead of averaging. Scope functions evaluated: `All`,
  `IsPad/IsVia/IsTrack/IsFill/IsRegion`, `InNet(…)`, `InNetClass(…)`,
  `InComponent(…)`, `InComponentClass(…)`. Everything else (`IsBGA`, `IsSOIC`,
  `IsLCC`, `(CompPinCount < 5)`, `OnLayer(…)`) makes the rule NOT a candidate and
  is listed in `RuleResolution::excluded` with its expression — so "no rule
  applies" can never hide an unread scope. On PCBA1 that is why `FanoutControl`
  resolves to `Fanout_Default` (priority 5) while naming the four unread scopes.
  `PCBRULES` prints the model — blank = summary of the open board, `FILE <board>`
  = summary of a file, `NET <net> [LAYER <n>]` = the class and the winning rules
  for that net, `PAD <designator>.<pad>` = same for a pad, whose net and layer are
  read from the drawing. `PCBINFO` also prints the class and rule counters.
- **A minimal DRC proves the chain net → class → scope → rule → measurement
  (step S6).** `PCBDRC [FILE <board>]` (`core/pcb/Drc.{h,cpp}`) runs two checks:
  WIDTH — every track and arc on copper must sit inside `[MINLIMIT, MAXLIMIT]` of
  the Width rule resolved for its net; CLEARANCE — every pair of copper objects of
  DIFFERENT nets on a common copper layer must respect the `GAP` of the resolved
  Clearance rule. Distances are exact segment-segment / segment-circle, through-
  hole pads are measured on every copper layer, and the tolerance is ONE FILE UNIT
  (`2.54e-5 mm`): a 45-degree route cannot land exactly on a nominal gap. Measured:
  **0 violations on both reference boards**, closest pair exactly `0.1016 mm` =
  4 mil = the rule; 131 075 pairs on PCBA1, 150 702 on PCBB1, 0.5 s. What the check
  does NOT cover is named in the report: the 293 / 270 pour objects (regions) are
  drawn as outlines only and are excluded, and pad holes are not modelled.
  This is also where a real reader bug surfaced: an Altium pad of shape 1 with two
  DIFFERENT sides is an OVAL, and drawing it as a circle of radius max/2 swells it
  by `(max-min)/2` on the short axis — 0.15 mm on R102.2 of PCBA1, six times that
  board's 4 mil rule, and 16 phantom clearance breaches. The importer now draws the
  stadium (capsule) it is, sixteen segments per cap, with both caps bulging
  OUTWARD (a cap folded inward shrinks a 60×40 mil pad to 40 mil long, which the
  S5 fixture caught).

- **Rule sets are reusable objects with a global priority between them (step
  M5a).** `core/pcb/RuleSets.{h,cpp}` puts the Altium "Rule Set" on top of the S6
  model: a `RuleSet` is `name + priority (1 = highest) + applied|staged + source +
  a whole DesignRuleSet`, and a `RuleLibrary` holds them in insertion order.
  **Resolution is two phases, in this order, and the winner is always NAMED:**
  (1) inside each applied set, S6's `DesignRuleSet::resolve` — kind, enabled, both
  scopes, lowest per-rule PRIORITY, a tie inside a set stays a tie; (2) only when
  two sets answer with a rule of the SAME per-rule priority, the set priority
  decides and the displaced rule is printed as `outranked by set priority: X [set]`.
  Equal set priorities on top of equal specificity is reported as an ambiguity on
  BOTH axes (`sets tied: …`) — never file order, never an average. A per-rule
  priority of another set never beats specificity: the set priority is only asked
  when the rule-level question has no answer.
  `RULESET` (CLI, IPC command channel and the GUI command bar all drive the same
  `CommandProcessor`): `LIST` (each set with priority, applied|staged, rule and
  kind counts, rules sha256, and the order resolution actually consults),
  `SHOW <name>` (rule by rule), `EXPORT <name> [<file>]` (JSON text, or to the log
  when no file is given), `IMPORT <file>` (a NEW set lands STAGED so importing
  changes no measurement; a set of the same name is replaced IN PLACE and keeps
  its applied state and priority), `APPLY <name> [PRIORITY <n>]` (brings the set
  into force, optionally at a new global priority; applying into a priority
  another applied set already holds says so immediately, because resolution will
  report the tie). `PCBRULES` gained the set axis: the summary lists the sets and
  the "rules in force" union, and every resolved rule is printed "of set 'X'
  (priority N)"; `PCBDRC` resolves through the library and prints `rule 'Width
  [altium-import]'`.
  **Persistence.** `meta.pcb_design` is version 2: it keeps the flat `rules` array
  of S6 (the union of the sets, in set-priority order, so an S6 binary reads a
  M5a document unchanged — verified: `rules 37 in 32 kind(s)`) and adds
  `ruleSets`. A version-1 object (no `ruleSets`) is read into ONE applied set
  named `board`; nothing is lost or moved. The interchange file is one set:
  `{"format":"vikicad.ruleset","version":1,"name":…,"priority":…,"source":…,
  "rules":[…]}` — indented JSON, no timestamp, and export → import → export is
  byte-identical. `rulesHash(name)` is the sha256 of the canonical rules JSON and
  is what the cross-document proof compares.
  **Measured** on the two reference boards: the 37 / 38 rules land in one applied
  set `altium-import`; exporting PCBA1's set (61 844 bytes) and importing it into a
  document that never saw a board gives the same
  `sha256 01a48c6601eba61bd8621e501f673a1cb69d60d19146238c1c3ceb8e99fc68f4`
  (PCBB1's set hashes `f140fd80453c77ac…`, so the hash discriminates); a hand-made
  `tight` set (Clearance 10 mil, same specificity) is outranked at priority 2 and
  wins at priority 1 — the winner flips with the priority. `PCBDRC` stays at **0
  violation** on both boards through the library (131 075 / 150 702 pairs, closest
  0.1016 mm, 400 / 361 width objects). Not done, and named: no `.PcbDoc` writer, no
  KiCad-side rule-set format (KiCad 9 has none to write to), and the scope-subset
  limitation of S6 is unchanged.

- **The clearance matrix is one table by PAIR of object types, optionally per
  layer, and it is the LAST link of the DRC (step M5b).**
  `core/pcb/ClearanceMatrix.{h,cpp}` is the Altium `Clearance` matrix: one
  distance per pair — `pad/pad`, `pad/track`, `pad/via`, `track/track`,
  `track/via`, `via/via`, plus `fill`. The vocabulary is NOT invented: it is the
  one the S5 reader already writes into `pcb.role`, with `arc` folded into
  `track` exactly as `ScopeSubject::isTrack` already does. An entry may be
  restricted to an exact copper layer (1..32) or to a KIND of layer — `surface`
  is TOP **and** BOTTOM in ONE entry (`clearanceLayerMatches`), `inner` is 2..31,
  `bottom` is BOTTOM only — so a pair whose answer does not depend on the layer is
  written once and one pair can hold two distances on two layers. Specificity is
  exact layer (3) > kind (2) > unrestricted (1); a tie at the winning rung is a
  `conflict` with both entries named and `mm == 0` (never an average), and the
  default is explicit and optional — `Matrix::resolve` on a pair the matrix does
  not name returns `found == false`, so "no answer" stays distinguishable from
  "zero".
  **The chain is unchanged: specificity → rule-set priority → matrix.**
  `runDrc(doc, classes, rules, matrix)` consults the matrix ONLY for a pair no
  `Clearance` rule answered (no rule resolved, or the rule that did declares no
  distance); `runDrc` without a matrix behaves exactly as before, which is why
  the S6/M5a overload still hands back the same numbers. Wiring a matrix onto a
  board that declares its own rule therefore cannot move a measurement —
  measured: a matrix demanding 5 mm (default + pad/track + via/via on
  `surface`) on both reference boards leaves **0 violation**, `131 075` /
  `150 702` pairs, closest `0.1016 mm`, and **not one** pair from the matrix.
  `DrcViolation` carries `pair`, `fromMatrix` and `ruleSet`, so a violation reads
  `clearance pad/track 0.120000 mm < 0.200000 mm required by the clearance matrix:
  U1.1 vs track on layer 1`, and the header names the closest pair's types too:
  `closest 0.1016 mm between +3V3_reg / NetPIC24F_12 (track/via pair, layer 1)`.
  `DrcReport` adds `matrixPairs`, `matrixConflicts` and `minClearancePair`; a run
  that used the matrix says so in a `note:` line, so a matrix that never applies
  is visible as a zero rather than as a silent pass.
  **Persistence and authoring.** `meta.pcb_design` keeps the matrix under its own
  `clearanceMatrix` key, written **only when the matrix is non-empty** — a
  document without one keeps the exact shape written before M5b (`version` stays
  2, the flat S6 `rules` array stays whole), and a write that is not about the
  matrix (`RULESET APPLY`, …) carries it through untouched. `PCBCLEARANCE` on all
  three channels: `SHOW` (entries, default, and the reminder that it only answers
  what no rule answers), `SET pad/track <mm> [LAYER <n>|KIND surface|inner|bottom]`,
  `DEFAULT <mm>`, `CLEAR <pair> [LAYER|KIND]` / `CLEAR ALL`.
  **Measured** (`tests/test_pcb_clearance.cpp`, `[pcb][clearance]`): each of the
  six pairs — and pad/fill — built at `0.12 mm` against a `0.20 mm` entry is
  DETECTED and names its pair, the same geometry at `0.26 mm` is spared, and the
  same violating geometry with no matrix produces nothing at all; the same pair at
  `0.25 mm` gets three verdicts on three layers (`surface` 0.30 → violation on TOP
  and on BOTTOM from one entry, `inner` 0.10 → clean on layer 2, exact layer 1 0.05
  → clean, outranking the kind). Suite after the change: **572 cases · 563 passed
  · 9 skipped · 10 931 assertions · 0 failure** (M5a baseline 566 · 557 · 9 ·
  10 780), no existing assertion touched. Not done, and named: the matrix is a
  last link, not a first one, so it never overrides a rule; the scope subset is
  still S6's; pours are still outlines only *(corrigé depuis : depuis PCB-POURS-B, 2026-11-30, un
  pour EST mesuré, sur sa frontière — voir la section « Pours are copper » plus bas)*.

- **Constraints are stated on the SCHEMATIC and carried by the project document
  (step M5c, the third and last gap R1 named against KiCad 9).**
  `core/pcb/Constraints.{h,cpp}` makes an Altium-style Constraint Manager real on
  the schematic side: a directive is an ordinary `TextEntity` whose `extra()` bag
  carries `sch.constraint` (`width`|`clearance`), `sch.constraint.target`
  (`net`|`class`|`component`), `sch.constraint.name` and `sch.constraint.mm` —
  the same tag-bag discipline as the `sch.role` / `sch.comp` tags the importer
  already writes, and **nothing is ever written into a `.SchDoc`**. The `.vkd` IS
  the project: save/open carries the directive to the board side with no ECO and
  no second copy of the constraint anywhere. Resolution is a ladder with a NAMED
  disagreement at every step: rank 3 = one net (or a pcb rule scoped
  `InNet(...)`), 2 = a net class (`InNetClass(...)`), 1 = a component
  (`InComponent(...)`), 0 = a board-wide rule (`All`); the higher rank wins; at
  equal rank the schematic wins and the reason says it is the project's stated
  intent against the board's implementation; two values that differ are a
  CONFLICT carrying both values, both origins and the winner; two directives at
  the same rank that differ are a TIE — both named, neither applied, and the
  board rule (if any) keeps applying. `runDrc` harvests the directives once per
  run, and when the schematic wins the lower bound comes from the directive:
  `DrcReport` adds `widthFromSchema` and `constraintConflicts`, `DrcViolation`
  adds `fromSchema` + `schemaOrigin`, and a violation reads `too narrow width
  0.299999 mm < 5.0000 mm required by schematic directive on net +3V3_reg (entity
  1471)`. A board with no directive keeps the S6 numbers exactly. Two commands on
  all three channels: `SCHCONSTRAINT ADD <WIDTH|CLEARANCE> <NET|CLASS|COMPONENT>
  <target> <mm>` / `LIST` / `REMOVE <entity id>` / `CLEAR`, and `PCBCONSTRAINT
  SHOW [NET <net> | CLASS <class> | COMPONENT <ref> | ALL] | LIST | CONFLICTS` —
  the headless Constraint Manager, which prints for a subject what is in force
  and WHERE IT COMES FROM. Measured (`tests/test_pcb_constraints.cpp`,
  `[pcb][constraints]`): the same 0.15 mm track passes against the board's 0.10 mm
  rule, is REFUSED once the schematic states 0.30 mm, and a 0.30 mm track passes
  again; 0.30 against a 0.20 mm board rule names the conflict with both origins,
  both values and the winner; an `InNet` board rule outranks a CLASS directive
  (the ladder is not "the schematic always wins"); two disagreeing directives
  pick nobody; and the reference `.SchDoc` is byte-identical after a directive is
  placed on the imported document (sha256 `33e772b9…f2bb`). Suite after the
  change: **579 cases · 570 passed · 9 skipped · 11 075 assertions · 0 failure**
  (M5b baseline 572 · 563 · 9 · 10 931), no existing assertion touched. Not done,
  and named: v1 APPLIES `width` in the DRC; a `clearance` directive is resolved
  and reported but the clearance check still answers pair by pair (S6/M5b); via
  style and plane connect stay outside the directive model; and there is no
  cross-document ECO — the transport is the project document, so a `.PcbDoc`
  opened alone cannot receive a directive from a separate `.vkd`.

- **The rules are EDITABLE and INSPECTABLE from the screen (E4).** Three parts,
  and the separation between them is the point: the kernel does the editing, the
  kernel does the resolving, and the panels only show and route.
  1. **The design model is journaled.** `Document::setPcbDesign` records a
     `Change::Kind::Design` (the whole `pcb_design` blob, before/after) when a
     transaction is open, so a rule value, a set priority or a class membership is
     undone by **one** UNDO — and the proof is the design digest coming back
     identical, not a spot check. The importer and the file loader write outside
     any transaction and stay direct, exactly as before.
  2. **The gestures live in `core/pcb/RuleEdit.h`**: `setRuleParam` (one
     parameter, re-typed through `makeRuleParam` so `12mil` keeps its millimetres),
     `setRuleEnabled`, `setSetPriority`, `setSetApplied`, `add/removeClassMember`,
     and `designHash` (sha256 of the canonical model JSON). Every refusal is
     motivated and names what exists — **a parameter the rule does not carry is
     refused, never invented**; a priority below 1 is refused; a duplicate member
     is refused. `PCBRULE SET|ENABLE|DISABLE|PRIORITY` and `PCBCLASS ADD|REMOVE`
     are the command line's face of the same functions (quote a name with a space:
     `PCBRULE SET "altium-import" "Width" MINLIMIT 5mm`), and `RULESET APPLY`,
     `RULESET IMPORT`, `PCBCLEARANCE SET|DEFAULT|CLEAR` now open a transaction too.
  3. **The inspector is `core/pcb/EffectiveRules.h`**: `effectiveRuleRows` lists
     every rule of a kind that CLAIMS a subject, in the ladder's order (M5c rank
     first, then per-rule priority, then set priority, then file order), each row
     carrying its ORIGIN — `pcb` rule of a named set, `class` when the rule applies
     through `InNetClass(…)`, `schema` for a directive — plus the WINNER named by
     `RuleLibrary::resolve` (M5a) and `resolveConstraint` (M5c), and a conflict as
     a conflict (both origins, the winner or nobody). `DesignRules::verdicts` gives
     one verdict per rule so a row and `resolve()` cannot drift (a test pins
     `Match` ≡ `sets.resolve().candidates`). `PCBRULE INSPECT NET <net> [LAYER <n>]`
     prints exactly those rows and stores the subject in the `CommandContext` —
     the same subject the panel displays, which is why the screen and the command
     line cannot disagree. `PCBRULE DIGEST`, `PCBRULE` (summary) and `PCBRULE LIST
     [<kind>]` complete the set. `PCBRULES` did NOT change its words (the CLI
     contract of M5a/M5c is intact): the inspector is the new surface, and its
     winner is checked against `PCBRULES NET` on the reference board.
  4. **The panels.** `gui/panels/BoardSetupPanel.*` is one dock with five tabs —
     Stack (the paint order), Net classes (family, tag, MEMBERS, add/remove),
     Rule sets (the sets with an editable PRIORITY column and the rules of the
     selected set with their values), Clearance (the matrix as a 4×4 grid of
     object-type pairs, cells edited in place; empty = the matrix names no entry),
     From schema (the directives, in italic: a different document states them) —
     and a header line that prints the counters `PCBRULES` prints.
     `gui/panels/RuleInspectorPanel.*` shows the ordered rows, the winner in bold
     with `◀ wins`, and a conflict in red ink with the word CONFLICT.
     Every gesture goes through the ONE `CommandProcessor` (a panel action is a
     typed command: same messages, same undo), and the subject follows the canvas
     selection when it holds one object with a `pcb.net`.
  5. **IPC, so a harness reads the screen instead of OCR-ing it**:
     `boardsetup state | tab <n> | capture <path> [width height]` and
     `ruleinspector state | capture <path>`. `state` returns the panel's own
     numbers (`rules`, `classes`, `sets`, `matrixEntries`, `designSha256`, the
     matrix grid, the selected set's rules with each parameter's raw text and
     millimetres) — which is what makes "the counters displayed equal `PCBRULES`"
     a comparison and not a claim. `capture` grabs the PANEL (not the canvas) and
     gives it the room a reader needs, because a bare Xvfb session lays docks out
     at 284×246.
  **Measured** (`tests/test_pcb_rules_ui.cpp`, `[pcb][rules-ui]`, 7 cases /
  149 assertions): one undo per gesture restores the exact design digest (rule
  value, set priority, class membership, and a write that changes nothing is not
  a journal step); the refusals above; `verdicts` ≡ `resolve` candidates;
  `PCBRULE INSPECT` == `PCBRULES NET` on the same winner; and on **S5M0PCBA1** the
  panel's counters are the board's own — **37 rules in force, 15 classes, 1
  applied set**, `designSha256 7c0422d9…` — with the inspector's winner for a real
  net equal to the library's. Live on the reference board, `PCBRULE SET
  "altium-import" "Width" MINLIMIT 5mm` moves the digest to `7a41353e…`, turns
  `PCBDRC` from `0 violation` into `400 violation(s)` (every track on the board is
  narrower than 5 mm), and **one UNDO** puts both back — `7c0422d9…` and
  `0 violation(s)`, `narrowest track 0.2000 mm`. A `SCHCONSTRAINT ADD WIDTH NET
  <net> 5.00` makes the inspector show the conflict with both origins and the
  schematic directive as the winner (one net is rank 3, the board rule rank 0).
  Suite: **628 cases · 624 passed · 4 skipped · 12 427 assertions · 0 failure**
  (E1 baseline 621 · 617 · 4 · 12 274; the 7 new cases carry 153 assertions), no
  existing assertion weakened. Not done, and named: the layer-restricted rows of
  the clearance matrix are not editable in the grid (the cell shows `layer` and
  points at `PCBCLEARANCE … LAYER`), a new PARAMETER cannot be added to a rule
  (only existing values edited), and the panel does not yet write a `.PcbDoc` —
  the model lives in the `.vkd`.

- **Gloss / retracing of a route selection, with a guardrail that cannot be talked
  out of (step M7, the last of R1's top five).** `core/pcb/Gloss.{h,cpp}`:
  `pcb::glossBoard(doc, ids, classes, rules, matrix, options)` replaces a node
  where exactly two segments of the SAME net, layer and width meet by the CHORD
  between their far ends. By the triangle inequality `|P1-P2| <= |P1-N|+|N-P2|`
  the total length cannot grow — a property of the operation, not a check — and a
  collinear node (180°) loses a fake corner and a segment while the copper stays
  exactly where it was. Both halves of a gloss come out of the same evaluation;
  `GlossOptions::straightenCorners = false` (the `MERGE` option of the command)
  restricts it to the collinear half. **Every refusal is counted and named**, and
  the reasons are the model, not an afterthought: ANCHORED nodes (a pad, via, arc,
  fill or another track within 1 µm of the node, or of the two segments being
  replaced anywhere but at the chord's ends) — cutting there would detach the
  route, so those nodes ARE the topology and their set is compared before/after;
  POURS (the DRC draws regions as outlines and never measures them, so the gloss
  refuses a chord that crosses a pour of another net itself — otherwise "no new
  DRC violation" would be blind to a plane being cut); CLEARANCE via
  `pcb::probeSegment` (`core/pcb/Drc.h`), which borrows PCBDRC's exact chain
  (Clearance rule → set priority → clearance matrix) and mutates nothing, so a
  refused candidate leaves the document byte-identical; a 1 mm CORRIDOR
  (`DEV <mm>`, 0 = none) because the shortest path between two long segments is a
  diagonal across the board — a re-route, not a gloss; and nets of a DECLARED
  DIFFERENTIAL PAIR (Classes6 KIND=6), left INTACT and named rather than unpaired
  in silence (keeping the coupling is M7b's work). `PCBGLOSS [MERGE] [DEV <mm>]
  [WHERE <query>]` — no argument means the current selection, `WHERE` is M4's
  query language, masked objects are non-editable (M4) and refused by count; the
  whole gloss runs in ONE `TransactionScope`, so a single undo restores the
  document, and the command prints segments / corners / length / refusals /
  anchors / pairs AND the DRC verdict on both sides. **Measured** on S5M0PCBA1
  (`[pcb][m7][board]`): segments 400 → 274, corners 247 → 120 (free 215 → 88),
  length 1456.304 → 1439.227 mm (−17.076 mm), 5 collinear merges + 121 chords in
  5 passes, refusals 168 clearance / 98 pour / 27 interior contact / 137 beyond
  the corridor, **PCBDRC 0 → 0** (closest 0.1016 mm = the 4 mil rule), anchor
  nodes 126 → 126, pads per net identical (32 nets, 202 pads), and one undo
  returns the canonical digest to its import value (`78678575…` → `837424dc…` →
  `78678575…`). On S5M0PCBB1: 361 → 299 segments, 1874.900 → 1863.352 mm,
  DRC 0 → 0, anchors 96 → 96. Suite after the change: **617 cases · 608 passed ·
  9 skipped · 11 622 assertions · 0 failure** (M3 baseline 608 · 599 · 9 · 11 501),
  no existing assertion touched — `Drc.cpp` was refactored (object collection and
  the gap chain extracted as shared functions) and both boards plus the whole
  suite return exactly the numbers they returned before. The undo journal now
  restores a deleted entity to its own draw-order slot (`Change::index`,
  `core/doc/Document.cpp`), which is what makes "one undo restores the document"
  true for commands that DELETE and not only for in-place edits. Not done, and
  named: vias are ANCHORS and are never moved (the card's scope says "tracks and
  vias"; moving a via is a different operation with its own guardrails),
  differential pairs are left intact rather than retraced as a pair, the corridor
  is a single number for the whole run (not per net class), and every measurement
  inherits the DRC's declared limits — (depuis PCB-POURS-B les pours SONT mesurés) pad holes are not
  modelled, arcs are 16-segment polylines.

- **Routing: lay and edit copper, with the board's own rules as the only source of
  numbers (step E3).** `core/pcb/Route.{h,cpp}` is the gesture, `PCBROUTE` its CLI/IPC
  face. Three numbers drive a route and **all three are asked for, by net and by
  layer**, through the same chain `PCBDRC` uses (rule scope → applied set priority →
  rule parameter → clearance matrix): the WIDTH is the Width rule's
  `PREFEREDWIDTH` (Altium's own spelling, one R; per layer with
  `MIDLAYERn_PREFWIDTH` for inner copper, and `MINLIMIT` — named as such — on a board
  that states no preferred width); the CORNER mode is the RoutingCorners rule's
  `CORNERSTYLE`; the VIA is the RoutingVias rule's `WIDTH`/`HOLEWIDTH`, sanity-checked
  against the HoleSize rule. Nothing remembers "the last width used". **Every
  candidate segment is measured before it is written** by `pcb::probeSegment`, so a
  segment that would break clearance is refused with its numbers (distance, required
  gap, the net it came too close to) and **nothing is mutated** — the document digest
  does not move; `FORCE` writes it anyway and the report says the DRC now owns the
  violation, which is how the guardrail is proved instead of asserted. One
  `TransactionScope` around the whole gesture means a route of n segments costs ONE
  undo. The canvas draws the pending segment at the width it will have, and in
  MAGENTA (`0xFF00FF`, a colour no CAM layer uses) when the probe already knows it
  would be refused — the "signalled before validation" half, countable in a capture.
  **`CONFLICT <mode>` (and Altium's `Shift+R`, cycled mid-gesture as the keyword
  `CONFLICT`) decides what happens when the candidate does break clearance**:
  `STOP` (the default, refuse and write nothing), `WALKAROUND` (a lateral dogleg
  around the blocking set — offset run plus two right-angle connectors — with every
  piece measured before the first one is written, nothing existing moved),
  `PUSHSHOVE` (an obstacle straight track is displaced perpendicularly by
  `required − measured`, its two ends re-anchored by shoulders, accepted only if the
  probe then passes, otherwise refused by name with the object and the rule and the
  board left exactly as it was), `CROSS` (the hop goes **through** the obstruction:
  the dogleg is re-tried on both sides at growing offsets — 1×, 1.5×, 2×, 3×, 4× the
  envelope the rules imply, never past 25 mm — and, when no lateral offset is free,
  the hop dives through a via pair and runs on another copper layer of the board,
  which is the gesture a hand makes in Altium; every piece and both barrels are
  measured before the first one is written, so a crossing that cannot be measured
  is refused by name and nothing is left behind) and `IGNORE` (`FORCE` as a mode:
  written, and `PCBDRC` names it). The mode is in the route report (`conflict
  PUSHSHOVE`, then `crossed    1 hop(s) went THROUGH by a layer change, 2 via(s)`)
  and in the gesture prompt, so `query ui` reads it without a screenshot. `CROSS` is
  the answer to the one gesture the practitioner named as blocking (« croisement
  d'obstacle (ACROSS) », 2026-11-30). Named limits, in `pcb/Route.h`: the shove moves
  straight two-vertex tracks only (a pad, a via, a pour or a bend cannot be pushed)
  and an obstacle running ACROSS the candidate is refused rather than faked; the
  detour is a dogleg, capped at 25 mm; a crossing via is a THROUGH via (the document
  has no blind/buried barrel). Measured on `S5M0PCBA1` (2026-11-30): of the hops that
  `STOP` and `WALKAROUND` both refuse, `CROSS` clears 38 by a layer change and 34 by
  a wider detour, and refuses the other 435 by name — the board is dense, and the
  mode says so instead of pretending.
  **`GLOSS` (Altium's `Ctrl+Shift+G`) retraces the copper inside the running
  gesture**, through `pcb/Gloss.h`, without leaving the route: the default scope is
  the copper THIS gesture has laid, and `Tab` — while the gloss is the last thing
  the gesture did — widens it to the whole net on the route's layer, then to its
  other layers, then back round (Altium's gloss-scope Tab; `PROPERTIES` opens the
  properties panel at that moment, so the overload is escapable). The gesture does
  not interrupt: net, layer, width, angle mode, conflict mode and the point reached
  are unchanged and the next click lays the next hop. The JOURNAL is split on
  purpose — the copper laid so far is committed first, the gloss runs in a
  transaction of its own — so ONE undo brings back precisely the copper the hand had
  drawn, and a second undo removes the route; `Escape` still abandons the whole
  route (`Command::onCancel`), proved on the digest. Every refusal is named (nothing
  laid yet, a scope word that is not a scope, a route with no net), and the
  before/after pair plus the DRC verdict are printed around each gloss.

```sh
# a net between two pads of S5M0PCBA1, in one transaction (headless)
$CLI open S5M0PCBA1.PcbDoc --exec "PCBROUTE NET NetD10_1 LAYER 1 137.795,56.2 137.795,54.0 137.3,52.15"
#   net NetD10_1 · layer 1 (TOP) · width 0.2000 mm from PREFEREDWIDTH · rule 'Width' [altium-import]
#   angle 45° (rule 'RoutingCorners' CORNERSTYLE = 45-Degree) · 3 segment(s), 1 corner(s), 4.255 mm
#   ends start pad D10.1 · end pad R114.1     (both on the net: the copper lands ON the pads)
#   closest 0.1016 mm to net GND — 0.1016 mm required by the rules   (a DISTANCE, not a margin)
#   carved 0.7951 mm² of pour fill removed under 2 hop(s) of this route
#   · segment (137.795, 56.200) → (137.795, 54.000) carved: carved 0.6939 mm² out of pour Z1
#     (GND, TOP) by the 0.1016 mm the Clearance rule asks for: 3 island(s), 171 hole(s) …
#     (the pour is copper that STOPS where the new track starts — see below)
$CLI open S5M0PCBA1.PcbDoc --exec "PCBROUTE NET +5V_reg LAYER 1 155.5,20 158.5,20"
#   written 1 segment(s) · closest 0.1016 mm to net GND — 0.1016 mm required by the rules
#   carved 0.6239 mm² of pour fill removed under 1 hop(s) of this route
#   · segment (155.500, 20.000) → (158.500, 20.000) carved: carved 0.6239 mm² out of pour Z1
#     (GND, TOP) by the 0.1016 mm the Clearance rule asks for: 2 orphan(s) kept and named, not deleted
$CLI open S5M0PCBA1.PcbDoc --exec "PCBROUTE CONFLICT CROSS NET NetPIC24F_4 LAYER 1 WIDTH 0.2 ANGLE 90 170.05,43.3 162.375,45.15"
#   conflict CROSS · written 4 segment(s), 1 corner(s), 2 via(s); 9.525 mm of copper
#   crossed 1 hop(s) went THROUGH by a layer change, 2 via(s): 1→32 by 2 vias
#   carved 2.5197 mm² of pour fill removed under 1 hop(s) of this route
#   · segment (170.050, 43.300) → (162.375, 43.300) crossed: via pair 1-32 at
#     (165.902, 43.300) and (164.498, 43.300), the run laid on layer 32
$CLI open S5M0PCBA1.PcbDoc --exec "PCBROUTE NET NetD10_1 LAYER 1 137.795,56.2 137.3,52.15 VIA 32 137.3,53.0"
#   4 segments, 1 via: "via 0.7000 mm (drill 0.3000 mm) joining layers 1-32"
$CLI open S5M0PCBA1.PcbDoc --exec "PCBROUTE NET NetD10_1 WIDTH 0.05 137.795,56.2 137.9,50"
#   error: width 0.0500 mm is narrower than the rule allows (0.1016 mm) — nothing written
$CLI open S5M0PCBA1.PcbDoc --exec "PCBROUTE CONFLICT PUSHSHOVE NET NetD10_1 LAYER 1 40,40 45,40"
#   conflict   PUSHSHOVE · written 1 segment(s) — and, if a track of another net was in
#   the way, "pushed    1 existing track(s) aside — their ends stay anchored"
```

  **A POUR IS NOT A WALL (PCB-POURS-C).** A pour is copper, so the probe measures it;
  but it is copper that STOPS where other copper starts, so a candidate whose only
  blockers are pours of another net is ACCEPTED, and the pour's fill is **carved**
  around the new object by exactly the clearance the board's chain asks for
  (`pcb::carvePoursAround`). Nothing is invented: the pour keeps the copper the file
  states, minus what the new copper costs — the copper a re-pour would leave at that
  spot. Re-deriving the fill was measured and refused as the answer: `computeFill` on
  `Z1`'s own contour took **4 m 50 s** when that was measured and still costs
  **2 m 36 s** after PCB-FILL-SPEED grouped the disjoint clearance tools into lots
  (1 775 booleans → 11), and it does not reproduce the file's fill (3
  islands + 171 holes in the file, 6 + 37 computed — the file carries Altium's thermal
  reliefs). The candidate's check runs FIRST, on every blocker: a pad, a via, a track
  or a bend still refuses it before a single entity is written, and a pour that cannot
  be carved (no outline this document carries) refuses it by name. After the carve the
  guardrail is **re-armed** on the board as the carve leaves it; a candidate that still
  does not fit is taken back together with the carve, and a pour that would vanish
  entirely is left alone — so a refused candidate still writes NOTHING. The carve is
  reported (`carved 0.6239 mm² out of pour Z1 (GND, TOP) by the 0.1016 mm the Clearance
  rule asks for: 3 island(s), 171 hole(s) — 2 orphan(s) kept and named, not deleted`),
  it is one undo with the track, and `scripts/pcb-pours-carve-proof.sh` measures with
  gerbv that the exported board differs from the untouched one inside a 3.37 x 0.51 mm
  window around the segment (203 px, 0.24 % of the layer's ink).

  **A POUR IS NOT A WALL FOR THE NEGOTIATION EITHER (PCB-RT1b).** The conflict modes
  above `placeSegment` (`WALKAROUND`, `PUSHSHOVE`, `CROSS`) negotiate with the board
  the write will leave: a blocker that is a carveable pour is dropped from the blocking
  set **before** any envelope, offset or layer change is computed, because the copper
  that gets written carves it. Measured on `S5M0PCBA1` (card `t_7dc7febb`): with the
  GND fill left in the set, `CROSS` reported a `15.9038 mm` lateral envelope on a hop
  whose real obstruction is one `0.2 mm` track and « the two barrels would not fit
  inside a `7.6750 mm` hop » — the very hop the pour-free fixture crosses with two
  barrels `1.404 mm` apart. The negotiation now answers exactly what the write asks
  (`NegotiationProbe`: capsule for a track, disk for a barrel), so the barrels land in
  the same two millimetres with or without the fill, and the only difference is the
  carve. Two report lines came out of the same measurement: `carved <mm²> …` (the
  carve is named per hop, with the pour and the orphans — `PCBPOLY SHOW` reads the
  same before and after it) and `closest <distance> mm to net <net> — <required> mm
  required by the rules`, which publishes the **distance** `PCBDRC` publishes instead
  of a bare margin (`-0.1016` and `0.1016` had measured the same pair from two
  instruments with two signs).

  With no points on the line the same command IS the interactive gesture — a start
  point, a point per click, `Enter` (or a double-click) to end, `Escape` to abandon,
  `VIA <layer>` to change layer (a via goes down at the point reached) and `BACK` to
  take back the last segment; the whole gesture stays inside ONE open transaction, so
  Escape rolls it all back. A `GLOSS` mid-gesture is the one exception and it is
  deliberate: it validates the copper laid so far as a step of its own, so ONE undo
  brings back that copper as drawn (see the paragraph above and
  `docs/KEYMAP.md`), and `Escape` still abandons everything through `Command::onCancel`.
  The net is **adopted from the copper under the first
  point** when the caller does not name it: clicking a pad IS naming its net. The
  first click also answers the options prompt ("no option, pick points"), so the
  route starts on the click that lands on the pad. Editing is two more commands on
  the same model: `PCBTRACKDEL [NET <name>] [<id>…]` (a segment, or every track, arc
  and via of a net — pads are never deleted) and `PCBTRACKMOVE <from> <to>` (moves one
  track END and drags every segment of the same net and layer that ends at that
  node, so a route bends instead of tearing). `SNAP ON|OFF` was added beside `GRID`
  for the same reason: it is view state, and a measurement of a geometric gesture has
  to be able to say "click the pad's centre, exactly".
  **Measured by real X11 clicks** (`scripts/pcb-route-bench.sh`, private socket,
  xdotool under Xvfb): `SNAP OFF`, eight wheel notches to 37.532 px/mm, then three
  clicks and a double-click in the window → `NET NetD10_1 pads=2 copper=3 (t3 a0 v0)`,
  `PCBDRC` 0 violation with 401 width objects (398 + the 3 new segments), the laid
  track changes 1249 canvas pixels and **one undo restores the capture to 0 changed
  pixels** and the digest to its value before the route, while a pending segment
  aimed through a neighbouring net's pad is painted in magenta (239 magenta pixels in
  the capture) and Escape leaves the digest untouched. Suite after the change:
  **636 cases · 632 passed · 4 skipped · 12 449 assertions · 0 failure**. Not done,
  and named: no push-and-shove, no autorouter, no zones or fills; arcs are not
  generated (a route is straight segments); a via is always a through via spanning the
  two layers it joins; and the pad approximations are the DRC's (top-layer size, holes
  not modelled).

- **PCB-A3 — Le geste qui manquait : glisser un objet à la souris, et le rejouer sans
  souris.** Jusqu'ici un composant ne bougeait qu'en tapant `REPOSITION`, une piste
  qu'en tapant `PCBTRACKMOVE` : l'éditeur ne se dessinait pas à la main. Les trois
  gestes (composant, **segment**, **extrémité**) sont désormais dans
  `core/pcb/Drag.{h,cpp}`, une seule règle que la souris et la commande appellent :

  ```
  plan*       (const) : ce qui est saisi et où ça irait → un PLAN, jamais une mutation ;
  applyDrag           : écrit le plan dans une transaction OUVERTE (un geste = un UNDO) ;
  performDrag         : plan + transaction + PCBDRC AUTOUR du geste (les violations
                        introduites sont nommées, pas découvertes plus tard).
  ```

  L'aperçu peint **le plan** que le relâchement écrira : les deux ne peuvent pas
  diverger, parce que c'est la même liste de sommets. Un clic (presse + relâche sans
  déplacement, seuil 4 px) reste un clic de sélection.

  ```sh
  # ce qu'une presse saisirait, dans les mots de `query ui`
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG PICK 137.795,56.2"
  #   PCBDRAG PICK (137.795, 56.200): component D10, anchor (139.700, 56.200), net NetD10_1, layer 74
  # le geste, sans souris (GRID quantifie le DELTA, comme le toggle de grille)
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG COMPONENT D10 137.795,56.2 140.795,56.2 GRID 0.1"
  #   PCBDRAG COMPONENT D10: … delta (3.000, 0.000); 6 entit(ies) moved — one undo restores the board
  #   PCBDRC: 7 violation(s) after the drag (0 before, + 7) — named: clearance NetD10_1/…
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG SEGMENT 151.9544,43.4 152.4544,43.4"
  #   3 entit(ies) moved, 2 followed — both ends moved by one delta; 2 neighbours of net NetPIC24F_15 followed
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG END 151.3044,44.05 151.7044,44.05"
  #   la règle de PCBTRACKMOVE : 2 entit(ies) moved, 1 followed
  ```

  Ce que chaque geste veut dire, arrêté sur les boards et non inventé : **composant** =
  l'ENSEMBLE des entités `pcb.comp` (pastilles, designator, valeur) translaté d'un
  delta, exactement ce que `REPOSITION` fait ; **segment** = la piste entière (deux
  extrémités) plus les pistes droites du même net et de la même couche qui s'y
  terminent (la route plie au lieu de se déchirer) — et **refus nommé** quand une
  extrémité tombe sur du cuivre du même net qui ne peut pas suivre (pastille, via,
  arc) : « refused: moving this segment would detach net +5V_reg from pad C118.1 at
  (166.250, 46.300) », rien n'est écrit ; **extrémité** = `pcb::moveTrackEnd`, mêmes
  règles de propagation, et le rapport nomme ce qui reste au nœud quitté.

  Côté vue, `query ui` publie l'état du geste — `drag{active, kind, object, ref,
  anchor, from, to, deltaMm, gridSnap, stretch{net,layer,node,atStart},
  preview{ok,entities,followed,error},
  transaction{open,commitsOnRelease,undo}}` — et `lastDrag{entities, followed,
  transactions:1, undo:"PCBDRAG", drc{before,after,named}}`. La transaction est dite,
  pas suggérée : l'aperçu n'est pas une mutation (`open:false`), le relâchement en
  ouvre une seule (`commitsOnRelease:true`). L'IPC `drag2d {x,y,to_x,to_y[,snap]}`
  déroule la même presse → mouvement → relâchement. `GRIDSNAP ON|OFF|TOGGLE` actionne
  le drapeau du bouton GRID (F7) par le `ViewHook` : sans lui, « le geste respecte la
  grille » ne se mesure pas. **Mesuré par de vrais mouvements X11**
  (`scripts/pcb-drag-proof.sh`, socket privé, xdotool sous Xvfb, 50 vérifications) :
  glissement d'une grille (2,54 mm) sur le composant C1 → delta 2,540 lu dans
  `lastDrag` ET sur les pastilles du document, 1519 entités avant/après, `PCBDRC` 0
  violation, **un seul undo ramène le digest `6d380550…`** ; grille OFF → delta brut
  2,406 mm (non multiple de la grille) ; segment → 2 voisins suivis ; extrémité → 1
  voisin ; capture PENDANT le geste : 205 103 octets contre 202 692 pour la même scène
  sans le geste, l'écart en pixels étant l'aperçu peint. Suite : **689 cas · 680
  verts · 9 sautés · 13 208 assertions · 0 échec** (dont 7 cas / 86 assertions
  `tests/test_pcb_drag.cpp`). Non fait, et nommé : un composant glissé n'étire pas les
  pistes qui le touchaient (le DRC le dit) ; les arcs et vias ne suivent pas un
  glissement de segment (ils le refusent) ; pas de push-and-shove.

- **PCB-UX2 — le glisser d'une extrémité étire le cuivre attaché, et refuse par
  nom plutôt que de déchirer un net.** Carte née d'une friction mesurée en main
  (praticien, `t_7336b265`) : « PCBDRAG sans stretch du cuivre ». Trois choses
  changent, et les trois se mesurent.

  **1. Une seule règle de propagation** — `pcb::trackNodeAt(doc, node, net, layer,
  tol, except)` (`core/pcb/Route.h`) : à un nœud, quels cuivres du net SUIVENT
  (pistes droites à deux sommets, même net, même couche) et lesquels ne peuvent
  pas (`followers` / `anchors`). `pcb::moveTrackEnd` (`PCBTRACKMOVE`), le geste
  `END` et le geste `SEGMENT` l'appellent tous les trois ; il y avait trois copies
  à la main avant. Un test de recensement sur `S5M0PCBA1` compare les deux faces
  sur **les 1580 extrémités de piste** : `990` n'étirent que des pistes, `211` ne
  tombent que sur un ancre, `323` ont les deux — et `planEndpointDrag` porte
  exactement les mêmes voisins que `moveTrackEnd` (`1580/1580`).

  **2. Deux tolérances, deux questions** (`pcb::kTrackNodeToleranceMm`). La
  tolérance de CLIC (6 px, soit ~0,7 mm au cadrage ajusté) répond « quelle
  extrémité la presse visait » ; elle ne doit JAMAIS répondre « est-ce le même
  nœud ? ». Le code les confondait, et c'est la déchirure : un nœud voisin à
  0,6 mm était téléporté sur la main. Mesuré : avec la tolérance de clic, le
  balayage des 340 extrémités saisissables en refusait 10 **après les avoir
  étirées de travers** ; avec la tolérance du fichier (un 1/10 000 mil, celle du
  ratsnest et du DRC), `340/340` écrivent et laissent le net d'un seul tenant.

  **3. Un garde de connectivité, mesuré et non devinné** (`performDrag`, les gestes
  END et SEGMENT seulement). L'étirement est écrit DANS la transaction, le
  ratsnest du net est compté, et si le net est dans plus d'îlots qu'avant la
  transaction est ANNULÉE : `refused: stretching this end would tear net X apart
  at (…, …) — pad D10.1 at (…, …) cannot follow … the net measured 1 island(s)
  before, 2 after. Nothing was written`. Un ancre que le cuivre peut se permettre
  de quitter (l'extrémité reste dans le même pour, une autre piste atteint encore
  la pastille) mesure zéro îlot de plus et s'écrit : le refus tombe sur la MESURE.
  Le geste refusé publie `lastDrag{refused:true, transactions:0, error, join{…}}`
  et n'écrit rien ; la barre de commandes dit la même chose. `PCBTRACKMOVE` reste
  la porte de sortie explicite : il écrit et NOMME les ancres qu'il laisse
  (`MoveReport::warnings`).

  **4. La commande saisit ce que la souris saisit.** `PCBDRAG END|SEGMENT` résout
  son objet par `pcb::dragTargetAt` (la règle du canevas), plus par `copperAt`
  (la priorité du ROUTEUR, où une pastille gagne sur une piste) : mesuré,
  `PCBDRAG END 134.100,30.100` répondait « no track under » alors que la même
  presse dans la fenêtre arme une extrémité. Quand la presse tomberait sur une
  pièce (une pastille couvre le cuivre), la commande le disait par son nom :
  « that press grabs component R116 — a pad covers the copper there ». **Depuis
  PCB-20 (issue #20) elle ne s'arrête plus là** : `END` est la phrase « je veux
  l'extrémité », donc il demande `dragTargetAt` avec cette intention et trouve
  l'extrémité sous la pastille (voir l'entrée PCB-20 plus bas).

  ```sh
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG END 134.1,30.1 134.1,30.3"
  #   2 entit(ies) moved, 1 followed · net +3V3_reg: 1 island(s) before, 1 after — still joined
  #   PCBDRC: 0 violation(s) after the drag (0 before) — nothing was introduced
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG SEGMENT 154.4625,38.05 154.4625,38.25"
  #   refused: moving this segment would detach net NetPIC24F_15 from pad PIC24F.15
  #   at (155.875, 38.050) — drag that END instead (PCBDRAG END), or move the anchor
  ```

  `lastDrag` gagne `anchors[]` (les ancres nommées) et `join{ran, net,
  islandsBefore, islandsAfter, edgesBefore, edgesAfter, refused}`. **Mesuré par de
  vrais mouvements X11** (`scripts/pcb-ux2-drag-stretch.sh`, socket privé, xdotool
  sous Xvfb, `39/39` en release) : à 42,9 px/mm, presse sur l'extrémité d'un coude
  de `+3V3_reg` puis 9 px vers le haut → `drag.kind=endpoint`, aperçu
  `entities=2 / followed=1`, `lastDrag{entities:2, followed:1, transactions:1,
  join{1→1, refused:false}, drc{0→0}}`, `PCBRATSNEST NET +3V3_reg` → `edges=0`,
  digest `882dc44f…` → `3e620bed…` puis `UNDO` → `882dc44f…` (valeurs d'alors, § LIB-12 : le
  digest d'import est `9e7a4b0c…` depuis que le perçage est porté). Et le refus, par une
  vraie presse sur un segment dont une extrémité est sur `PIC24F.15` :
  `lastDrag.refused=true, transactions:0`, message nommé, digest inchangé. Le
  balayage `[.proof]` (340 extrémités saisissables) est l'invariant : aucune ne
  déchire un net en silence.

- **PCB-20 — deux prétentions sur un même pixel : le CLIC garde la pastille, SHIFT
  prend l'extrémité (issue #20).** Sur `S5M0PCBA1`, une extrémité de piste se termine
  presque toujours DANS une pastille, et `hittest::pickTopmost` donne la presse à la
  pastille (règle 2 : « une pastille est le terminal qu'un dessinateur clique », ce
  qui est aussi ce qui fait marcher « clique une pastille, allume son net »). Le
  DRAG héritait de cette réponse : la main qui voulait étirer la piste déplaçait la
  PIÈCE et laissait le cuivre séparé. Les deux prétentions sont légitimes et elles
  tombent sur les mêmes pixels ; aucune ne peut donc écraser l'autre en silence.

  L'arbitrage est donc EXPLICITE, et c'est le geste qui parle :

  - `pcb::DragIntent::Select` (défaut, **rien ne change**) : ce que le CLIC aurait
    saisi ;
  - `pcb::DragIntent::StretchEnd` — **`Shift`+glisser** : l'EXTRÉMITÉ de la piste
    droite sous le pointeur, quelle que soit la pastille ou le pour qui la couvre.
    Sans extrémité à portée, la presse retombe sur la réponse du clic : le modificateur
    ne retire jamais rien.

  Quelle que soit la prétention armée, l'autre est **NOMMÉE** sur la cible
  (`DragTarget::stretch{id,net,layer,node,atStart}`), donc le rapport (et la barre)
  peut dire « net MCLR ends here at (164.925, 49.250): Shift+drag stretches it »
  au lieu de laisser la main l'apprendre en déchirant le cuivre.

  **Ce que la mesure a tranché** (les 202 pastilles et les extrémités du board, tol.
  de clic 6 px) :

  | question | chiffre |
  |---|---|
  | pastilles dont le CENTRE est à moins de la tolérance d'une extrémité de net | **94 / 202** |
  | pièces qui perdraient TOUTE pastille saisissable si l'extrémité gagnait partout | **10 / 48** (R101-R104, R110, R112, R114-R116, U-A2-Accel) |
  | extrémités de net distinctes sur le board | **434** |
  | … armables par une presse ORDINAIRE (cadrage 8,7 px/mm, tol. 0,69 mm) | **71** (16 %) |
  | … armables par `Shift` | **434** (100 %), **0** perdue |
  | ce que la presse ordinaire prend à la place | une pastille ou la sérigraphie d'une pièce (259), un autre segment (41), rien (63) |

  La règle 4 du projet (« jamais retirer un feature pour corriger un bug ») et ces
  deux chiffres (94 pastilles, 10 pièces) écartent l'option « l'extrémité gagne
  partout » ; la priorité par distance pure est écartée par la mesure de l'issue
  (un texte de sérigraphie à 0,05 mm d'une piste gagnerait le clic). Le choix livré
  est donc le seul qui **ajoute** sans retirer — le défaut reste au praticien.

  ```sh
  # ce que la presse ordinaire prend, et l'extrémité qu'elle met de côté
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG PICK 164.925,49.25"
  #   PCBDRAG PICK (164.925, 49.250): component R101, anchor (164.925, 48.500),
  #   net MCLR, layer 1 — net MCLR ends here at (164.925, 49.250): Shift+drag
  #   (PICK … STRETCH) stretches it
  # la même presse, avec l'intention « je veux l'extrémité » (le jumeau du Shift)
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG PICK 164.925,49.25 STRETCH"
  #   PCBDRAG PICK (164.925, 49.250): endpoint MCLR on layer 1, anchor (164.925, 49.250),
  #   net MCLR, layer 1
  $CLI open S5M0PCBA1.PcbDoc --exec "PCBDRAG END 164.925,49.25 165.125,49.25"
  #   2 entit(ies) moved, 1 followed · net MCLR: 1 island(s) before, 1 after — still joined
  #   PCBDRC: 0 violation(s) after the drag (0 before) — nothing was introduced
  ```

  `PCBDRAG PICK <x,y> [STRETCH]` est le jumeau headless du modificateur (`SELECT`
  est accepté et redondant). `PCBDRAG END` demande désormais la même intention —
  `END` EST la phrase « je veux l'extrémité » — et réussit donc là où il répondait
  « a pad covers the copper there ». **Mesuré par de vrais mouvements X11**
  (`scripts/pcb-ux3-endpoint-under-pad.sh`, socket privé, xdotool sous Xvfb,
  `43/43`) : au cadrage ajusté, la presse ordinaire arme ce que `PCBDRAG PICK`
  annonce (et l'extrémité est nommée dans `drag.stretch`) ; au cadrage serré
  (35,5 px/mm, tol. 0,169 mm) la presse ordinaire saisit `component R101`, la même
  presse avec `Shift` arme `endpoint MCLR` et écrit `entities=2, followed=1,
  transactions=1, join{1→1}`, `PCBRATSNEST NET MCLR` → `edges=0`, `UNDO` → digest
  `882dc44f…` (valeur d'alors, § LIB-12). Suite : **822 cas · 813 verts · 9 sautés · 24 380 assertions** ;
  `gui-smoke` 513 vérifications vertes.

- **Copper zones: create, edit the contour, rebuild the fill against the clearances
  (step PCB-A4).** `core/pcb/Polygon.{h,cpp}` — a poured zone IS what the .PcbDoc
  importer already writes for `Regions6`: a closed `PolylineEntity` of width 0 tagged
  `pcb.role=region` (plus `region_hole` per cut-out), so hit-testing from the interior,
  `PCBINSPECT NET` (`r14` on GND of S5M0PCBA1), the ratsnest, the connectivity union and
  the painter all treat it as copper without learning anything new. What the entity did
  not carry is the **contour**, and that is where a pour's fill and its outline differ:
  it rides in the entity's own tag bag (`pcb.zone.contour`, an array of `[x,y]`), which
  is journaled with the entity (one UNDO takes contour *and* fill back), persisted in
  the .vkd, and invisible to the Gerber exporter — a contour is not copper.
  `PCBPOLY` is the verb:

  ```sh
  $CLI open board.PcbDoc --exec "PCBPOLY GND 1 165,44 168,44 168,47 165,47"
  #   PCBPOLY created: zone Z1 on net GND (TOP (layer 1)) — 4 contour vertex/vertices
  #   4.0000 mm², fill 4.0000 mm² · 1 island(s), 0 hole(s), 0 orphan(s) — written, one undo
  #   net GND digest 6feed2222386c532 → a888fa0ec03d3b5d
  $CLI open board.PcbDoc --exec "PCBPOLY MOVE Z1 2 169,48"     # one vertex, fill rebuilt
  $CLI open board.PcbDoc --exec "PCBPOLY INSERT Z1 0 165,43"   # -1 = at the end
  $CLI open board.PcbDoc --exec "PCBPOLY REMOVE Z1 1"
  $CLI open board.PcbDoc --exec "PCBPOLY REBUILD [<net>]"      # every zone, or one net
  $CLI open board.PcbDoc --exec "PCBPOLY LIST | SHOW <zone>"
  ```

  `<layer>` is an Altium copper number (1…32) or `TOP` / `BOTTOM`. Without a point,
  `MOVE` / `INSERT` **arm a gesture**: they ask for one and paint the contour being
  edited (`previewAt`, colour `0x00E5FF`) — the same "the edited zone stands out"
  the canvas shows, with no mouse. The FILL is `contour − copper of every other net,
  grown by the clearance the board's own chain states` (`Drc.h requiredClearance`:
  Clearance rule → set priority → clearance matrix; a pair nobody answers is measured
  with 0 mm **and named**). Growing is done by ADDING shapes — a disc becomes a bigger
  disc, a stroke a fatter capsule, a filled ring itself plus a capsule of the clearance
  along each edge — which IS the Minkowski sum with a disc and needs no polygon-offset
  pass that could fold on a concave pour; the subtraction is OCCT (`BRepAlgoAPI_Cut`),
  and every result is quantized to a nanometre and canonically ordered so that the same
  question asked twice answers the same digits. Refusals are NAMES: a layer that is not
  copper, a net the document does not have, a contour that encloses no area or crosses
  itself. A contour that COVERS another net's copper is **carved**, and what it carved
  is named (`the outline covers 3 object(s) of another net: pad C118.1 of net +5V_reg,
  … — carved out, each grown by the clearance the board states`, `FillResult::carvedCopper`)
  — a pour is never quietly corrected, and a refusal is never a wall where subtraction
  will do (PCB-POURS-C: the old refusal made any real pour plane impossible, since a
  GND plane always sits over pads of other nets — the file's own fill of `Z1` carries
  171 holes for exactly that). An island that touches no copper of its own net is named
  as an orphan and **kept**. `REBUILD` is idempotent: a zone already exactly right
  writes nothing at all (no entity ids churn, no undo step). **Imported pours are
  named, outlined and NOT rebuilt** : depuis A4 le lecteur lit leur contour dans le
  record `Polygons6` du fichier (`VX0…VXn` / `VY0…VYn` en mil, `KINDn = 0` = segment
  droit), jette le 13ᵉ sommet qui ne fait que **refermer** le 12ᵉ (un `Ring` ne
  répète pas son premier point) et l'attache au **premier** `region` du pourage
  (`pcb.zone.contour`), le tout sous un nom (`pcb.zone = Z1`, `Z2`, … partagé par
  tous les îlots et trous) plus `pcb.zone.imported = true`. Un record dont un
  `KINDn` est un arc est **refusé par son nom** dans les avertissements de l'import
  (un `Ring` est une suite de points, pas une courbe) : ce pourage reste sans nom et
  sans contour, et son fill reste celui du fichier. `REBUILD` sur S5M0PCBA1 dit
  désormais **2 named imported pour zone(s) kept** (`Z1` TOP, `Z2` BOTTOM, toutes
  deux GND) **et 5 unnamed imported pour(s) kept** (les dessins `Regions6` des
  couches mécaniques, qui n'ont pas de polygone), et les digests des 32 nets sont
  inchangés : rejouer le fill depuis le contour déplacerait du cuivre que la
  référence CAM (gerber-ref-diff) tient déjà pour juste. Conséquence assumée: éditer
  le contour d'un pourage importé (`MOVE`/`INSERT`/`REMOVE`) est **refusé par nom** —
  le sommet bougerait et pas le fill, et un pourage dont le contour et le cuivre se
  contredisent est pire qu'un pourage qu'on ne peut pas étirer. Le contour sert à
  **lire, nommer et mesurer** (`PCBPOLY LIST` / `SHOW`), pas à régénérer.

- **Keyboard: one declarative keymap, aligned on Altium 18, and no combination in a
  widget (step E6).** `core/cmd/Keymap.{h,cpp}` is the ONLY place a chord is written.
  It is seeded on first run to `~/.config/VikiCAD/keymap.json` (or `$VIKICAD_KEYMAP`),
  editable by hand, and read by the command layer, the canvas and the menus — so
  rebinding `pcb.route.width` moves the key, the menu entry and the gesture together,
  with no recompile. Each row carries the Altium page it was read from:

  ```sh
  $CLI open S5M0PCBA1.PcbDoc --exec "KEYS"          # the table, then the load issues
  $CLI open S5M0PCBA1.PcbDoc --exec "KEYS pcb.route.corner"   # one row, with its source
  $CLI open S5M0PCBA1.PcbDoc --exec "KEYS RELOAD"   # re-read the file without restarting
  #   keymap: 32 action(s) · 21 bound · 11 gap(s) · 0 issue(s) · ~/.config/VikiCAD/keymap.json
  ```

  **A collision is refusED by name**: two actions on one chord lose it together and the
  error quotes both (`'Ctrl+L' is claimed by … — refused: …`, because two QActions on
  one combination fire NEITHER, the historic dead Ctrl+Z). A row Altium documents but
  vikiCAD cannot honour is a `gap` with its reason — `KEYS` prints it, the Route menu
  lists it under *Altium has them, vikiCAD does not* — never a key that moves in
  silence. Outside the routing gesture, the only global shortcuts are `Ctrl+W`
  (`PCBROUTE`), `Ctrl+M` (`DIST`) and `Shift+E` (object snapping); **no bare letter is a
  shortcut**, because the command bar owns those (`L` is the LINE alias) and that is
  what keeps typing intact.

  **The routing gesture's keys** are fed to `PCBROUTE` as keywords, so the canvas never
  names a key: `Backspace` → `BACK`, numpad `+`/`*` → `NEXTLAYER`, numpad `-` →
  `PREVLAYER`, `Ctrl+L` → the board's own copper list (a layer change IS a via),
  `Shift+Space` → `ANGLE` (cycles 45/90; arcs are not built), `Shift+W` → `WIDTH`
  (mm, or `MIN`/`PREF`/`MAX`), `3` → the width SOURCE cycle (User → Rule Minimum →
  Rule Preferred → Rule Maximum, measured on the laid track), `Tab` → `PROPS`
  (properties without leaving the route), `Shift+E` → object snapping on/off,
  `Shift+F1` → `HOTKEYS`, the list read from the keymap file. The context menu is the
  keyboard one (Menu key / Shift+F10 — a right CLICK stays Enter) and shows the actions
  valid at the stage you are at, chords included; `query ui` returns `menus`,
  `prompt`, `commandBar` and `log` so a harness reads the menu and the history instead
  of screenshotting them. Measured with real X11 keystrokes
  (`scripts/pcb-keymap-bench.sh`, private socket, Xvfb): `Shift+W` + `0.35` lays a
  **0.3500 mm** track (read from the entity), numpad `+` puts a **1-32 via** and the
  next segment is on layer 32, `Backspace` takes it back, numpad `-` puts the second
  via, `Shift+Space` turns the next hop into **two axis-aligned** segments, `3` moves
  the width source to the rule's **0.1016 mm**, typing `3` OUTSIDE a route lands in the
  command bar, the Route menu shows its chords, `KEYS` reports 0 issue, and ONE undo
  restores the digest — 35 checks, all green.

- **IGES imports as surfaces, on purpose.** `$CLI import model.igs
  --save-as out.vkd` uses the same XCAF pipeline as STEP, but IGES files in
  the wild are trimmed surfaces: a solid-free file arrives as ONE viewable
  entity (view/measure/section fine; booleans need MESH2SOLID-style real
  geometry that IGES rarely carries). No IGES export.
- **Old P-CAD/Protel gerbers are first-class.** Aperture macros with `$n`
  variables/expressions bind at %ADD into concrete private macros
  (`NAME_Dnn`); `D01` with no prior `G01` assumes linear with a warning;
  `.top/.bot/.smt/.smb/.sst/.ssb/.spt/.spb` map to their kit roles. If a
  kit still skips a layer, read the `skipped` array — it names the file
  and the reason.
- **One routing for every open channel (issue #11).** The offline `open`
  verb, the IPC `open` method and the GUI's File>Open all go through the
  SAME dispatch: the file's extension picks the importer, the fallback for
  an unrecognised extension is the native store. Before #11 the CLI `open`
  was native-store-only (`open file.stl` died with *not a VikiCAD file (no
  entities table)* while `import file.stl` and the GUI took the very same
  file), which is a trap when an agent reaches for `open` out of habit.
  So `$CLI open file.stl --save-as out.vkd` and `$CLI import file.stl
  --save-as out.vkd` now produce the SAME document; `import` remains the
  explicit verb, `open` is the "just take this file" one. Read the reply's
  `dispatch` field when you need to know which arm ran. `--save` is
  REFUSED on an imported document (it would overwrite the SOURCE file with
  a `.vkd` payload) — name `--save-as OUT.vkd`.
- **An imported STL is a MESH, not a solid.** It arrives as one face carrying
  a triangulation and no surface — enough to view, measure, place
  (`MOVE3D`/`ROTATE3D`), section and re-export, but booleans, fillets and
  push/pull need real geometry and refuse with a message saying so.
  `MESH2SOLID <id>` sews the triangles into a BREP solid when you truly need
  that; it is capped at 20 000 triangles (`VIKICAD_MESH2SOLID_MAX` overrides)
  because sewing 50 k cost 39 s and 800 MB here, and the result is faceted
  either way. Both dialects are detected by content — a binary STL whose
  80-byte header happens to start with the word `solid` does not fool it.
  The sewn result never carries anti-material: mesh winding is arbitrary (a
  naive union of `trimesh` solids often exports inward-facing triangles), so
  every closed shell is checked and flipped outward when its signed volume
  comes out negative. A mesh may also hold SEVERAL bodies — a concatenated
  union sews into disjoint closed shells sharing no vertex — so the report
  counts them instead of calling the whole thing an "open shell", and one
  shape with 24 shells yields 24 solids:
  `solid 1: 5992 triangles sewn into 5992 faces (24 closed solids)`.
  A mesh with real holes keeps those as shells and still converts the rest
  (nothing is dropped), then the report reads e.g. `(2 closed solids, 1 open
  shell)`. The reply names the flip when one happened:
  `  1 shell(s) had inward-facing normals — reoriented so the volume comes
  out positive` — a positive volume is guaranteed, not silently fudged.
  **STEP export of a mesh loses the geometry silently** (the XCAF writer
  emits an EMPTY `MANIFOLD_SURFACE_SHAPE_REPRESENTATION` for a surface-less
  face) — which is why every STL import now warns: `import` returns a
  `warnings` array, the GUI history and `insertstep` print the same line
  ("...STEP export of a mesh writes no geometry — run MESH2SOLID <id>
  first"). Heed it before shipping a STEP of a downloaded part.
- **The unsaved-changes prompt is a MOUSE-only thing.** The GUI asks
  Save/Discard/Cancel on window close, New, Open and imports when the
  document is dirty — but the IPC `open` verb replaces the document with NO
  prompt (an agent manages its own saves; a modal would hang the socket),
  and stopping the systemd unit sends SIGTERM, which never runs the close
  handler. Save explicitly (`connect save PATH`) before `open` or unit stop
  if the state matters.
- **GUI from a sandbox: systemd unit or nothing.** A GUI launched with
  plain `&`/`nohup` from an agent shell dies with the sandbox. Use the
  `systemd-run` recipe in §1b, poll `connect ping`, and stop the unit when
  done.
- **MATE needs two planar faces**, and **PUSHPULL a planar face** — INSPECT
  shows each face's surface type before you commit.
- **3D screenshots are PPM bytes whatever the extension.** In the 3D view
  the OCCT framebuffer dump ignores the `.png` suffix (verified: the file
  starts `P6`). PIL/`gui-smoke.sh` open it by content and don't care;
  stricter tools do — convert first (`python3 -c "from PIL import Image;
  Image.open('iso.png').save('iso_real.png')"`). The 2D canvas grab is a
  real PNG.

- **A POUR IS COPPER, and `PCBDRC` measures it (PCB-POURS-B, 2026-11-30).** A poured zone is
  the `Regions6` copper the file states: `region` is one island, `region_hole` one cut-out, and
  the ring is the exact place the copper stops — so it is measured **on its boundary**, like any
  other copper object. The report carries three counters and never says "cannot be measured" any
  more:

  ```
  $ vikicad-cli open S5M0PCBA1.PcbDoc --exec "PCBDRC FILE S5M0PCBA1.PcbDoc"
    clearance  1110 object(s), 259066 pair(s) of different nets, 0 violation(s); rule 'Clearance [altium-import]'
    closest    0.1016 mm between +5V_reg / GND (track/fill pair, layer 1)
    pours      288 object(s) measured as copper, 99162 pair(s) with a pour; 5 object(s) not measured
    note: 288 pour object(s) measured as copper on their BOUNDARY (99162 pair(s) involving a pour); an
      object lying entirely INSIDE a pour of another net is not seen — that is a boundary distance's
      blind spot, not a pass
    note: 5 pour object(s) NOT measured: they carry no net, or they sit on no copper layer (Regions6 artwork)
  ```

  What to expect from it:
  * `poursMeasured` / `pourPairs` are the two numbers that separate "measured and clean" from
    "measured nothing" — a board with pours and `pourPairs = 0` is a dead path;
  * a violation against a pour names the pour (`pour Z1`, `pour Z1 hole`) and the pair is
    `pad/fill`, `track/fill`, … — a pour is a FILL in the clearance vocabulary, never a pad;
  * **a new path inside the fill of another net is REFUSED by the routing probe** (`PCBROUTE`,
    `PCBGLOSS`, CROSS, push-and-shove, `ACTIVEROUTE`): an imported pour's fill is the FILE's and
    this build does not re-pour it, so copper inside it is copper inside copper. The refusal names
    it (`0.0000 mm to net GND (track/fill)`, or `is a COPPER POUR, not a track to push`). Card
    `t_608b1b55` is the one that will lift this;
  * the DRC's own tolerance is `kDrcToleranceMm` (`Drc.h`, 2,54e-5 mm = one file unit) and every
    guardrail that predicts this check uses THAT constant — a stricter one refuses copper the
    check accepts.

---

## 7. Gerber kits headless (G1)

Open a fabrication-output directory (or a LONE Gerber/Excellon file — the
content sniff routes it through the same importer) and query it, offline or
against the live GUI. Every line below RAN; outputs are real (trimmed).

Several files at once are ONE kit too — File>Open multi-select,
`open A.GTL B.GBL`, `import A.GTL B.GBL --save-as OUT.vkd`, IPC `open` with
`"paths":[...]`, or a desktop "Open with" on a selection: one layer per file,
paint order and outline election across the whole set, a single undo. A member
that is not fab data is refused BY NAME (`E_ARGS` / IPC error) rather than
silently dropped.

```bash
# Offline batch: directory -> .vkd. One layer per recognized file, whole kit
# in ONE transaction, reports/support files skipped by content sniff.
$CLI import /home/lex/computer/pcb-ref/S5M0PCBA --save-as kitA.vkd
#  {"ok":true,"result":{"entities":2572,"files":14,
#    "layers":["Bottom-Copper","Top-Copper",...,"Mech-15","Outline","Drill",
#              "Drill-NPTH"],   <- paint order: copper first, drills last
#    "skipped":["S5M0PCBA1.GKO: no graphical objects (empty layer skipped)",
#               "Status Report.Txt: not a Gerber/Excellon file (content sniff)",
#               ...],"warnings":[]}}
# PCBA's Outline comes from GM13 (GKO/GM1 are header-only): the outline
# election takes the best of GKO > GM1 > GM13 that LOOKS like a contour
# (has strokes + spans >= 60 % of the board on one axis). On PCBB the GKO
# is a filled antenna keepout: it stays "Keepout" and paints BELOW copper.

$CLI query kitA.vkd --layers   # colors: Top-Copper #e53935, Outline #ff00ff...
$CLI query kitA.vkd --bounds
#  {"ok":true,"result":{"bounds":[-0.0127,-20.0127,90.0749,30.8445],
#    "count":2572,...}}   <- mm, always

# Live GUI (start the unit as in §1b, then):
$CLI connect open /home/lex/computer/pcb-ref/S5M0PCBB   # {"ok":true,...}
$CLI connect query entities   # count: 3075
$CLI connect open /home/lex/computer/pcb-ref/S5M0PCBB/S5M0PCBB1.TXT
$CLI connect query entities   # count: 330 <- lone drill file = 330 circles
$CLI connect screenshot /tmp/drills.png
# UNDO once = the whole kit vanishes; REDO restores it (single transaction).
```

Gotchas: `connect open` REPLACES the document (fresh Document per kit, like
File > Open); entity `extra()` keeps `gpol:"C"` on clear-polarity (LPC)
objects, `dcode:N` on aperture-painted objects, and `plated:true/false` +
`tool:"Tn"` on drill hits (see §7c for the whole inspection kit);
independent ground truths for assertions live next to the kits (.DRR =
hole counts per tool, .REP = used D-codes). Reference render diff:
`scripts/gerber-ref-diff.sh` (SKIPs until gerbv is installed).

### 7a. The layer stack (G2): LAYER + BOARDVIEW

Every layer carries three CAM properties, persisted in `.vkd` and visible
in `query layers` (`alpha`, `rank`, `gerberRole`) and in the GUI LayerPanel
(Alpha / Rank / Role columns, ▲▼ buttons, right-click "Set Gerber role"):

- **alpha** — compositing opacity 0..100 (100 = opaque default). Applied to
  the layer's composite as a whole, so a faded plane fades evenly.
- **rank** — paint order, LOWER paints first. Ties keep document draw
  order, so an all-rank-0 document renders exactly as before. The kit
  importer stamps its paint ranks here (copper 10/20 ... outline 90,
  drills 95/96).
- **gerberRole** — reassignable CAM role (`Copper-Top`, `Copper-Bottom`,
  `Mask`, `Silk`, `Paste`, `Outline`, `Drill`, `Drill-NPTH`, `Mech`;
  empty = none). Assigning a role RECOLORS the layer to the role palette
  and moves it to the role rank — the escape hatch when the outline
  election guessed wrong. `Drill-NPTH` (G3 closure) is how you say "the
  bare circles on this layer are UNPLATED holes": the Excellon writer and
  DRILLREPORT default untagged circles to non-plated there.

Both channels, verified verbatim (offline `--exec` and live `connect exec`):

```sh
$CLI connect exec "LAYER Top-Copper ALPHA 30"   # 0..100, Enter = 100
$CLI connect exec "LAYER Mech-15 ROLE Outline"
#   messages: ["layer 'Mech-15' role = Outline (color #ff00ff, rank 90)"]
$CLI connect exec "LAYER Bottom-Copper UP"      # one slot later in the stack
#   messages: ["layer 'Bottom-Copper' moved up (painted later, on top)"]
$CLI connect exec "LAYER Bottom-Copper RANK 12" # absolute rank, if you prefer
$CLI connect exec "LAYER Bottom-Copper OFF"    # hide it (the "On" checkbox over IPC)
$CLI connect exec "LAYER Nope ALPHA 10"
#   ok:true BUT messages: ["no layer named 'NOPE'"] — check messages!
```

`BOARDVIEW TOP|BOTTOM|ALL` (alias `BV`, GUI: View > Board view) is the CAM
stack preset: TOP dims the bottom-side layers to 25 %, BOTTOM dims the top
side AND mirrors the view left-right (the classic solder-side view — done
at camera level, so picking/snapping still work and bottom-silk text reads
normally), ALL restores everything (verified: the ALL clean capture is
byte-identical to the pre-BOARDVIEW one). Side classification: gerberRole
first (Copper-Top/Copper-Bottom; Outline + Drill never dim), layer-name
prefix (Top-/Bottom-) for sideless roles. The alphas it sets are ordinary
layer alphas (persisted if you save); the mirror is view state only and is
reset when another document is opened. Headless (no view) the mirror step
reports "no view attached" but the alphas still apply.

```sh
$CLI connect exec "BOARDVIEW TOP"
#   ["board view TOP: 5 bottom-side layer(s) dimmed to 25%"]
$CLI connect exec "BOARDVIEW BOTTOM"
#   [...,"view mirrored left-right (solder side)"]
$CLI connect exec "BOARDVIEW"        # bare = ALL (the default)
```

### 7e. The PCB canvas (E1): stack, navigation, object families

A `.PcbDoc` opens in the SAME 2D canvas as everything else (`open`, File>Open,
`connect open`); there is no second renderer. What E1 adds is what makes that
canvas a PCB view rather than a pile of coloured strokes.

**The layer list IS the stack.** The reader now colours and ranks every layer
from the CAM palette of `doc/GerberRole.h` — `PCB_Cu_Top` red (rank 20),
`PCB_Cu_Bottom` blue (10), `PCB_Overlay_Top` silk yellow (40),
`PCB_Overlay_Bottom` a darker gold (11), mask green, drill grey on top (95/96) —
so the same board opened here and as a Gerber kit reads the same way. Inner
copper gets distinct hues between bottom and top; the whole bottom side paints
under the whole top side; the empty constructor layer `0` is dropped and the
top copper becomes current. The Layers dock lists rows by rank DESCENDING
(outermost first) and multi-selects; a tick on a multi-row selection applies
"On"/"Lock" to every selected row. Measured on S5M0PCBB1: 11 rows, no `0`, 0
duplicate swatches.

**Object families (`PCBVIS`).** Five groups over the reader's own `pcb.role`
vocabulary (`core/pcb/ObjectTypes.h`): `tracks` (track + arc), `vias`, `pads`,
`texts` (text/designator/comment), `regions` (fill/region/region_hole). An
unknown role belongs to no family. This is a RENDER filter: nothing is deleted,
no transaction opens, the document digest does not move, the state is not saved
in the `.vkd`, and a hidden family is also unpickable (a hidden object you can
still click is a trap). The five checkboxes under the Layers table drive the
same state.

```sh
$CLI connect exec "PCBVIS"              # report: tracks on . vias on . pads on …
$CLI connect exec "PCBVIS tracks OFF"   # hide routed copper (tracks + arcs)
$CLI connect exec "PCBVIS vias"         # no state = toggle
$CLI connect exec "PCBVIS ALL ON"       # everything back
#   headless CLI (no view): "PCBVIS drives the 2D canvas: no view is attached here"
```

**Navigation.** Wheel zooms at the cursor, middle-button drags pan, Space+drag
pans too while no command runs (a Space tap still repeats the last command),
`ZOOM E` fits, and `ZOOM O` (Object) centres on the selection.

**Grid.** `GRID` reports, `GRID <mm>` sets it (0.001 .. 1000 mm, default 10 mm).
View state: not persisted, not in the digest.

**Measured latency — `query ui` now reports the paint it just did.**

```sh
$CLI connect exec "open" …                         # then:
$CLI connect query ui | python3 -c 'import json,sys; print(json.load(sys.stdin)["result"]["canvas"])'
# {"renderMs":13.1,"objects":1657,"scale":8.54,"gridMm":10,"hiddenTypes":[],"layerCount":11,…}
```

`renderMs` is measured by rebuilding the committed-entity layer at the CURRENT
camera — exactly the work a zoom or a visibility toggle costs — so the number
travels with the camera it was measured at. On S5M0PCBB1 (1657 entities, 639
tracks, 223 pads, 36 components), 5 samples each:

| state | median |
|---|---|
| initial display, fit zoom, all 11 layers | **13.1 ms** (min 13.06, max 13.24) |
| zoom on a quarter of the board | **13.1 ms** (13.05 … 13.24) |
| a layer's visibility toggled (bottom silk off) | **12.2 ms** (12.11 … 12.51) |
| object family off (tracks) — 9.3 ms of it | **9.3 ms** |
| Top Overlay alone (105 of 1657 objects) | **4.4 ms** |

**The ratsnest is LIVE — and `query ui` says what it cost.**

`query ui` publishes `result.ratsnest`:

```sh
$CLI connect query ui | python3 -c 'import json,sys; print(json.load(sys.stdin)["result"]["ratsnest"])'
# {"visible":true,"preview":false,"pending":false,"edges":0,"nets":32,"incomplete":0,
#  "digest":"sha256:e3b0c442…","micros":3178,"collectMicros":2983,"netsRecomputed":0,
#  "netsTotal":32,"objects":685,"rescan":false,"pauseMs":40}
```

`preview:true` means the answer on screen is the **pending placement** (the plan the release
will write), not the committed board; `pending:true` means a plan is in flight. `micros` is the
cost of the last refresh and `collectMicros` the part of it that is only reading the board — the
floor every refresh pays. `netsRecomputed` vs `netsTotal` is the whole point of the cache: a moved
part redraws a handful of nets, not the board.

While the hand drags, the preview is recomputed **on a pause** (`pauseMs`, 40 ms: each pointer move
restarts the timer), never on a pixel. On release (or `UNDO`) the preview is dropped and the
committed answer takes over. `scripts/pcb-ux1-ratsnest-live.sh` proves the whole chain with real
X11 mouse gestures: during the pause the published digest is EXACTLY the one the board publishes
once the plan is written, and `UNDO` brings the original digest back.

Cost on S5M0PCBA1 (32 nets, 685 copper objects, release): full `computeRatsnest` **36 ms**, board
read alone **2.6 ms**, incremental refresh after a drag **5.9 ms** (31.5 ms when the moved part sits
on GND, the big net with the pour). On W0010P_V0 (219 nets, 4773 copper objects): full recompute
**145 ms**, board read alone **13 ms**.

**Fidelity against the plot.** `scripts/pcb-canvas-fidelity.py` compares one
NAMED landmark in the canvas PIXELS with the Gerber's ink corner for the same
text (the Gerber side comes from `scripts/pcb-silk-alignment.py`'s frame fit,
residual ~0.0005 mm on that board):

```sh
python3 scripts/pcb-canvas-fidelity.py S5M0PCBB1.PcbDoc S5M0PCBB1.GTO capture.png BB1
#   Gerber ink corner  (168.000, 114.700) mm
#   canvas ink corner  (168.192, 114.817) mm   -> dx=0.192 dy=0.117 mm (1.6 px at fit)
```

`gui-smoke.sh` carries the whole thing as its `pcb:` block (11 layer rows, no
phantom layer, current top copper, stack order, no duplicate silk ink, digest
immovable under PCBVIS, 105-object silk isolation, GRID, ZOOM Object/Extents,
restored render bit-identical).

### 7f. Selection, inspection et filtre d'une carte (E2)

Une carte se lit et se sélectionne comme dans un outil CAM : **ce que le rendu peint en dernier est ce que le
clic ramasse**. La règle vit une seule fois, dans `render/HitTest.h`, et les trois façades — canevas, dock
Propriétés, commandes — l'appellent.

**Priorité de sélection (le choix, documenté).** L'ordre est celui du peintre, appliqué dans cet ordre :

1. **rang de couche décroissant** — la couche peinte en dernier gagne (drill/contour 95‑96, overlay 40,
   mask 35, paste 30, cuivre haut 20, cuivre bas 10…), donc la soie se clique au‑dessus d'une piste ;
2. **pastille d'abord** — à rang égal, un pad est le terminal qu'on vise : sur une vraie carte une piste
   sans net ou un anneau de plan traverse son centre (mesuré sur S5M0PCBA1, geste E5 « cliquer un pad pour
   allumer son net ») ;
3. **trait avant surface** — un trait à 0,01 mm est une preuve plus précise que « quelque part dans ce
   plan de masse » : sans ce cran, un GND couvrant la carte prenait tous les clics de sa couche ;
4. **distance croissante** — à rang égal, la géométrie la plus proche ;
5. **ordre de dessin décroissant** — à égalité, le dernier dessiné (comportement historique).

**La pile n'existe que sur une carte.** Un schéma a lui aussi des couches rangées (fils au‑dessus des
symboles) et ranger par elles faisait gagner un fil à 1,3 mm contre la broche sous le curseur : sur tout
document sans tag `pcb.*`, les rangs sont forcés égaux et l'ordre retombe sur la distance — la réponse
« au plus proche » que ce programme a toujours donnée. `pick()` garde ce contrat (cibles de TRIM/ERASE,
canevas de schéma) ; `pickTopmost()` est la règle du CLIC.

**Ce qui n'est pas peint n'est pas cliquable** : famille masquée (PCBVIS), couche éteinte (`LAYER … OFF`),
couche verrouillée, objet masqué par M4 — le canevas, `PCBPICK` et `query pick` appliquent la même liste. Un **pad, un fill, une région sont des SURFACES pleines** : un
clic au milieu d'un pad de 1,5 mm le sélectionne (test pair‑impair sur le contour fermé), alors que la
distance aux traits ne trouvait rien. Une polyligne fermée SANS rôle `pcb.*` garde la sémantique de trait :
la règle ne déborde pas du tableau.

**Conséquence pratique** : à l'échelle d'ensemble (6 px de tolérance ≈ 0,7 mm, et ~1,4 mm quand le canevas
est étroit), la soie — textes ET arcs de contour, ces derniers étant tagués `arc` et donc dans la famille
`tracks` — est au‑dessus du cuivre et prend le clic. Pour cliquer un pad ou une piste qu'elle recouvre, on
éteint les deux couches d'overlay (`LAYER PCB_Overlay_Top OFF`), on masque la famille `texts` (`PCBVIS`) ou
on zoome : c'est le geste du harnais `gui-smoke.sh`, pas un contournement.

```
PCBPICK [ADD|TOGGLE] <point>   ramasse au point monde et REMPLACE (ADD étend, TOGGLE bascule)
                              et publie la pile entière : chaque candidat avec son rang,
                              sa distance et son état (masqué / couche verrouillée)
PCBPICK                        puis un clic : même chose, en interactif
```

```sh
$CLI connect exec "PCBPICK 134.0934,47.6043"
# pick at (134.0934, 47.6043) — tolerance 0.1029 mm · 2 candidate(s)
#   #1 ← id 2 designator · PCB_Overlay_Top · no net · C106 · rank 40 · 0.1862mm
#   #2 id 1234 region · PCB_Cu_Top · net GND · rank 20 · 0.0000mm
# selected id 2 — designator · PCB_Overlay_Top · no net · C106 · "designator"
```

Le second candidat est **exactement sous le curseur** et le premier est à 0,19 mm : la règle de pile, pas la
proximité, décide. `query pick X Y` rend la même pile en JSON (c'est le canevas qui répond, avec les mêmes
drapeaux `hidden`/`locked`/`masked`/`reachable`), et `query ui` publie `selection`, `hover`, `filter`, `mask`
(compte + digest), `focusWidget` et le rectangle de l'entrée de filtre.

**Quel mode, et où aller (`mode`).** `query ui` publie aussi le mode de la fenêtre — le même mot que le
**chip de la barre d'état** (avant SNAP), que le **titre** et que la légende du canevas, parce que les trois
lisent `pcb::modeLabel()` (`core/pcb/CrossSelect`), une fonction pure de `sideOf(doc)` et de la pile de vues :

```sh
$CLI connect query ui | python3 -c 'import json,sys; print(json.load(sys.stdin)["result"]["mode"])'
# {"companion":{"open":false,"path":"","side":""},"doc":"pcb","label":"PCB","view":"2d"}
```

`doc` ∈ `drawing|schematic|pcb` (jamais un libellé traduit : `DESSIN`/`SCHÉMA`/`PCB` vivent dans `label`),
`view` ∈ `2d|3d` (lu sur la **pile de vues**, pas sur l'état du bouton), `companion` donne le panneau
compagnon ouvert, son côté et son chemin. `modeChipRect` donne la position écran du chip — un pilote le
**clique** (le menu du chip : `2D`, `3D`, `Ouvrir l'autre côté du lien…`, `Fermer le panneau compagnon`, les
deux noms de fichiers) là où, sous Xvfb sans gestionnaire de fenêtres, aucun raccourci ne se déclenche.
Basculer la vue se fait par le même chemin partout : `connect view3d on|off`, `Ctrl+Alt+3`, le chip, View ▸ 3D.

**Survol.** Le canevas nomme l'objet sous le curseur dans la barre d'état — `pad 1 · PCB_Multi · net GND ·
C101.1` — et le surligne (blanc, distinct de la sélection cyan). Ce que le survol nomme est exactement ce que
le clic prendrait.

**Inspection (`PCBINSPECT`).** Une seule implémentation (`pcb/Inspect`), trois lecteurs : la barre d'état, le
dock Propriétés et la commande.

```
PCBINSPECT                    la sélection : un objet en détail, ou N objets résumés + cumul
PCBINSPECT OBJECT <id>        les champs bruts d'un objet
PCBINSPECT NET <nom>          un net : ses pastilles, ses compteurs cuivre, ses membres
PCBINSPECT COMPONENT <ref>    un designator : empreinte, couche, origine, pastilles, nets
```

```sh
$CLI connect exec "PCBINSPECT NET GND"
# net GND — 47 pad(s) · 63 copper object(s) (t0 a0 v49 f0 r14)
#   pads        C1.1 C101.1 C102.2 … VREG_5V.2
#   objects     110 on the net
#   tagged      384 entit(ies) carry pcb.net=GND (the rest are region holes and
#               silkscreen, not objects ON the net)
```

Les chiffres sont ceux que `NETLIST PCB` imprime (même `pcb::buildConnectivity`), et « objets sur le net »
exclut les anneaux de perçage et la soie comme le fait `InNet` — sinon l'inspecteur et le filtre répondraient
deux choses différentes.

**L'index de connectivité VIF et ses deux faces (`PCBINDEX`, dock Nets, dock DRC).** `pcb/NetIndex` est
l'arbre nets→objets/pastilles/composants et son inverse, construit depuis les mêmes tags que ci-dessus (le
test compare les deux **exhaustivement**, net par net, sur les deux cartes de référence). Il est **vif** :
`Document` tient un journal borné des entités touchées (`revision()` + `entityChangesSince`), donc une
requête après une mutation ne relit que ce qui a bougé ; quand le journal ne peut pas répondre (révision
trop ancienne), l'index se reconstruit **et le dit**.

```
PCBINDEX                      l'index entier : compteurs, digest sha256, coût de la dernière mise à jour
PCBINDEX NET <nom>            un net : compteurs, pastilles, composants, objets (id + rôle + couche)
PCBINDEX COMPONENT <ref>      un designator : pastilles, nets, entités taguées
```

Mesuré sur `S5M0PCBA1` (32 nets, 202 pastilles, 528 objets cuivre) : reconstruction complète **3,7 ms**,
delta après un `PCBROUTE` de 3 segments **19–27 µs sur 5 entités**, et l'index patché a **le même digest**
qu'une reconstruction complète. Il n'y a **aucune commande de reconstruction** : demander est ce qui met à
jour.

Côté fenêtre, deux docks de plus dans la même colonne :

* **Nets** — l'arbre `Nets (N)` / `Components (M)` ; chaque net porte ses objets (`pad D10.1`, `track
  PCB_Cu_Top  id 874`), chaque composant ses nets. La recherche filtre en tapant (`NetD` → 17 lignes sur
  32) et ouvre les branches qui matchent. **Double-clic = cross-probe** : le net est sélectionné et surligné
  des deux côtés du lien (E5), la vue PCB est cadrée sur sa boîte, la ligne reste sélectionnée dans l'arbre ;
  un composant passe par `applyCrossSelection` (le même funnel que le lien schéma) ; un objet sélectionne et
  cadre cet objet. L'autre sens existe aussi : un clic dans le canevas dont tous les objets partagent un net
  sélectionne la ligne de ce net (sans jamais réémettre, donc sans boucle).
* **DRC** — `PCBDRC` publie désormais son rapport dans le contexte de session **avec les `EntityId` de
  chaque violation** (un objet pour une largeur, la paire pour une clearance). Le dock liste
  `Check | Nets | Rule | Mesuré/requis | Objects` ; **double-clic sur une ligne = sélection + cadrage des
  objets fautifs**, net surligné. Le texte de `PCBDRC` est inchangé : les ids sont pour la liste.

Harnais headless (`query ui` publie `nets` et `drc`, et deux verbes pilotent les panneaux comme `anim`
pilote la Timeline) :

```sh
$CLI connect nets show expand                 # lève le dock et ouvre l'arbre
$CLI connect nets filter NetD                 # tape dans l'entrée de recherche
$CLI connect nets activate net NetD10_1       # le slot que le DOUBLE-CLIC appelle
$CLI connect drc show                         # lève le dock DRC
$CLI connect drc row 0                        # clique la première violation
$CLI connect query ui                         # result.nets / result.drc : sélection, filtre, lignes,
                                              # digest, coût de la dernière mise à jour
```

`scripts/pcb-b2-netindex-gui.sh` enchaîne les six preuves (30 vérifications) et produit quatre captures. Le dock Propriétés montre, pour un objet : `pcb rôle`, `pcb couche` (nom, numéro
Altium, rang), `pcb net`, `pcb pastille`, `pcb composant`, puis le cumul du net (`net membres`, `net
pastilles`) et du composant (`composant empreinte`, `composant couche`, `composant pastilles`). **L'empreinte
n'est pas dans les tags** : le lecteur `.PcbDoc` écrit désormais la table `Components6` sur le document (méta
`pcb_components`, `{"designator","pattern","layer","altiumLayer","x","y","rotation"}`), et un document plus
ancien répond « inconnue » plutôt que de deviner une empreinte à partir des pastilles.

**Le ratsnest (`PCBRATSNEST`) — ce que le board rate encore.** Le calcul est dans `pcb/Ratsnest` : par net,
union-find sur le cuivre déjà électriquement connecté (pastilles, pistes, arcs, vias, fills, contours de
polygone), puis **une arête par paire d'îlots à relier** (arbre couvrant minimal). Le canevas peint ces
arêtes en traits fins d'un pixel, une couleur par net (hachage FNV-1a du nom, jamais `qHash` qui est
randomisé par processus) ; elles ne sont **pas des entités**, donc `PCBPICK`, `query pick` et `pickTopmost`
ne peuvent pas les prendre, et elles n'entrent pas dans `contentImage()` (une capture propre reste de la
géométrie seule, ce dont le diff gerber a besoin). Un net surligné (E5) garde ses arêtes et fait disparaître
celles des autres.

```
PCBRATSNEST [NET <nom>] [FILE <board.PcbDoc>]   [vide = le board ouvert]
```

La règle de connexion est celle du DRC (un quantum de fichier, 2,54e-5 mm) mais **la géométrie est traitée
comme une surface quand le lecteur a dessiné une surface** : une pastille rectangulaire est un polygone
PLEIN, donc une piste qui se termine à l'intérieur d'une pastille est connectée (une distance de contour
seule dirait le contraire — c'est la limitation que le DRC nomme pour la clearance, le ratsnest ne doit pas
en hériter). Un via et une pastille multicouche (couche 74) occupent toutes les couches cuivre du board, une
piste seulement la sienne : deux îlots qui ne partagent aucune couche sont **quand même** reliés par une
arête (c'est le via qui manque), avec `layer 0` = traversant.

Un **polygone (pour)** vaut son contourage : ses trous sont dessinés comme des anneaux séparés, mais une
liaison thermique fait partie de la géométrie du pour dans Altium et non d'une piste — honorer les trous
déclarerait donc non routées toutes les pastilles thermiquement reliées. Les trous ne sont pas des
exclusions, le nombre de pastilles qui ne tiennent au net QUE par un pour est compté (`padsThroughPour`) et
la sortie porte l'avertissement : approximation nommée, jamais silencieuse.

L'ordre fait partie du contrat : les objets sont triés par une clé canonique (rôle, libellé, coordonnées —
jamais l'id d'entité), l'arbre départage sur ce même ordre, et le digest hache la liste d'arêtes à six
décimales. Deux demandes successives, ou le même board reconstruit dans un autre ordre, donnent le même
digest.

```sh
$CLI open ~/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc --exec "PCBRATSNEST"
# 32 net(s) · 0 incomplete · 32 island(s) · 0 edge(s) · 685 copper object(s) · 38 multi-layer pad(s)
# digest sha256:e3b0c442…b855
$CLI connect exec "PCBRATSNEST NET NetD10_1"
# NET NetD10_1  objects=2 islands=2 edges=1
#   pad D10.1 (137.794997,56.199987) -> pad R114.1 (137.300002,52.150007)  4.080117 mm  layer 1
```

**Le routage guidé d'un paquet de nets (`ACTIVEROUTE`, M8).** Altium's ActiveRoute, réduit à ce qui se
prouve : un paquet de nets suit un **guide tracé à la main** (la « rivière »), chaque net dans sa voie,
chaque voie sur **sa** largeur de règle et espacée de **la** clearance de règle. Le calcul est dans
`pcb/ActiveRoute`.

```
ACTIVEROUTE NET <nom> NET <nom> … GUIDE <x,y> <x,y> … [LAYER <n>]
            [CHANGE <net|*> <couche> [VIA <mm>] AT <point du guide>] …
            [MODE STOP|WALKAROUND|PUSHSHOVE|IGNORE] [GAP <mm>] [NOGLOSS]
```

| ce que le geste demande | ce qu'il répond |
|---|---|
| quels nets | **au moins un** (`NET <a> NET <b> …`, PCB-M8c). Un `NET` nomme un net, pas une connexion : un net dont le cuivre tient en **N îlots** rate **N−1** connexions et prend **N−1 voies**. Un net **déjà complet** est sauté et compté ; le plancher du paquet est **deux voies**, pas deux nets. Un net déclaré paire différentielle est refusé (le router à moitié est exactement l'échec que R1 décrit) |
| d'où partent les voies | le **ratsnest** (A1) : chaque connexion manquante y est déjà nommée, avec ses deux ancres (centres de pastille) |
| l'ordre des voies | dérivé, jamais tapé : l'ordre des ancres d'entrée sur la normale du **premier** segment du guide — c'est ce qui empêche les entrées et les sorties de se croiser. Une voie entre par l'ancre qui vient en premier **le long** du guide (celle de son îlot), et la chaîne va d'îlot en îlot |
| quelle longueur de guide chaque voie suit | **la tranche entre ses deux ancres**, pas le guide entier : une chaîne dont les liens sont courts ne fait pas l'aller-retour sur toute la rivière |
| à quelle distance du guide | la voie est **semée sur son propre ancrage** puis poussée vers l'extérieur seulement si le pas l'exige (`GAP` ajoute des mm) : un empilement centré ferait traverser la pastille du voisin à chaque entrée |
| le pas entre deux voies | `largeur_i/2 + GAP de la règle + largeur_{i+1}/2`, demandés par `requiredClearance` (la même chaîne que `PCBDRC`). Un pas que personne ne répond est un **refus nommé**, jamais un zéro. Deux liens du **même** net ne sont pas deux voies à espacer : c'est un seul cuivre, pas de pas entre eux |
| la largeur d'une voie | `PREFEREDWIDTH` (ou `MINLIMIT`) de la règle Width, via `resolveRouteStyle` — la même chaîne que `PCBROUTE` |
| quand c'est mesuré | **avant d'écrire** : un passage de mesure sur chaque tronçon de chaque voie avec `probeSegment`. En `STOP`, un tronçon refusé annule **tout le paquet** (aucune écriture, aucun pas de journal) |
| quand ça négocie | en `WALKAROUND`/`PUSHSHOVE`/`IGNORE` le passage de mesure est la référence et l'écriture négocie tronçon par tronçon avec les modes de C1 ; un refus y fait **annuler la transaction** par l'appelant, donc jamais de demi-paquet |
| à l'arrivée | le cuivre écrit est **glossé** (C2) : soudures colinéaires fusionnées, coins remplacés par leur corde si la clearance tient. Compté : mm gagnés, refus par cause |
| la preuve que ça relie | après écriture, le **ratsnest** est recalculé par net : `edges=0` est la seule réponse qui vaut « la voie joint ses deux pastilles » |
| l'annulation | une seule `TransactionScope` : **un** `UNDO` ramène tout le paquet (`journal 1 → 2`) |
| **changer de couche** (PCB-M8v) | `CHANGE <net|*> <couche> AT <point>` : à ce sommet du guide, la voie de ce net passe de `LAYER` à `<couche>` et **un** via traversant joint les deux, **dimensionné par la règle `RoutingVias`** de la carte (`resolveRouteStyle` → `ViaStyle`) — aucun diamètre tapé. `*` désigne toutes les voies ; un nom de net restreint ; une clause plus tardive l'emporte. Point compté **à partir de 1**, comme le rapport l'imprime |
| **la taille du via d'une voie** (issue #16) | `CHANGE <net|*> <couche> VIA <mm> AT <point>` — `VIA <mm>` est **optionnel** : sans lui la règle décide (comportement historique, octet pour octet), avec lui c'est une **taille d'instance**, la seule façon de **reproduire** une carte dont les fûts diffèrent de sa propre règle. La valeur est vérifiée contre les bornes **de la carte**, pas contre une constante : `MINWIDTH`/`MAXWIDTH` de la règle `RoutingVias` et son `HOLEWIDTH` (un fût doit entourer son perçage). Un refus est **nommé** (la règle, le paramètre, sa valeur) et rien n'est écrit. Le **perçage reste celui de la règle** : le modèle ne porte aucun trou sur un via (mesuré : aucun des 113 fûts importés n'en expose un), donc seul le diamètre est un nombre d'instance |
| le pas **au droit d'un changement** | c'est celui du **fût**, pas de la piste : `0,7000` contre `0,2000`, soit 3,5× plus large. Le pas retenu est le plus grand que le couloir exige — piste/piste **et**, à chaque point de changement de la paire, fût/fût ou fût/piste, la clearance de la matrice demandée **sur chaque couche que les deux voies y partagent**. Un paquet qui passait devient illégal exactement là où il plonge : mesuré `0,5516 mm` (0,35 + 0,1016 + 0,10) sur `S5M0PCBA1` |
| la mesure d'un fût | `probeDisk` : le via est un **disque**, mesuré comme tel (pas la capsule d'un micron qui refusait un via posé à la clearance exacte). Les deux couches jointes sont mesurées, avant écriture, par la **même** fonction que celle qui écrit — un fût accepté en mesure est un fût posé |
| le DRC et les fûts | `pcb/Drc` mesure un via sur **chaque** couche cuivre qu'il joint (`pcb.via_layers`) : avant M8v un via 1-32 n'était vu que sur la couche 1, donc une piste du dessous pouvait longer un fût et lire « clean ». Le rapport publie `via barrel N via(s) measured on every copper layer they join` |
| le gloss d'une voie qui plonge | **sauté**, et compté : le gloss fusionne des joints et remplace un coin par sa corde sans savoir qu'un fût est cloué à un nœud — la voie resterait avec un via pendant dans le vide. Le rapport imprime `gloss skip N lane(s) changing layer` |

```sh
$CLI open board.PcbDoc --exec "PCBTRACKDEL NET NetD10_1" --exec "PCBTRACKDEL NET NetD10_2" \
     --exec "ACTIVEROUTE NET NetD10_1 NET NetD10_2 GUIDE 139,55.8 139,52.5 LAYER 1"
# nets        2 requested · 2 routed · 0 skipped (already complete) · 0 refused
# links       2 connection(s) to route · 2 laid
# corridor    3.3000 mm of guide · bundle 4.0100 mm wide · 9 hop(s) measured, 0 refused
# lane 0  NetD10_1       1/1   offset  -1.2050 mm · width 0.2000 mm from PREFEREDWIDTH of Width · 3 segment(s) · connected
# DRC         0 violation(s) before → 0 after
# document    491536dd… → bffdecbe…  (one transaction 'ACTIVEROUTE': a single UNDO …)
```

Un net multi-îlots **n'a plus besoin d'être demandé à part** : `ACTIVEROUTE NET NetD10_3` (3 pastilles,
2 connexions) est une demande légale, et la chaîne sort en `links 2 connection(s) · 2 laid` avec deux
voies `1/2` et `2/2`. Mesuré le 2026-11-30 sur `S5M0PCBA1` : `NetPIC24F_17` coupé en trois îlots (deux
pistes du bas retirées) est **routé entier** par deux voies de 11,1032 et 20,8000 mm, `edges=0`, DRC 0→0,
un pas de journal, un seul `UNDO` ramène le digest de départ. Ce que le geste ne peut pas faire est nommé :
sur le même board, le lien `NetD10_3 → R112.2` n'a **pas de place sur la couche 1** (il passe sous la piste
de `NetD10_4` ; Altium lui-même y a mis un via — le cuivre supprimé le dit : `8 copper object(s) deleted
(1 via(s))`), donc `STOP` refuse ce tronçon **en le nommant** et ne journalise rien. C'est la carte du via
(`t_77a39afb`) qui ouvre ce cas, pas celle-ci.

**Le geste à la souris (`ACTIVEROUTE` interactif, PCB-M8g).** La même commande a **deux faces**. La ligne
ci-dessus est la face scriptable, et sa grammaire n'a pas bougé. Sur une **ligne vide** — ou un clic dans le
canevas, qui vaut « prends les options par défaut » — la commande devient le geste d'Altium :

```
ACTIVEROUTE                      # les nets viennent de la SÉLECTION (SELECT / QUERY SELECT)
   clic                  = un SOMMET du guide (le guide est peint pendant qu'on le trace)
   Entrée                = VALIDE : le paquet est posé, avec les options en vigueur
   Échap                 = ABANDONNE : le guide est jeté, rien n'est écrit
   Retour arrière / BACK = retire le dernier sommet
   OPTIONS [LAYER <n>] [MODE <mode>] [GAP <mm>] [NOGLOSS] [CHANGE …]
                         = change les options SANS quitter le geste (la couche, le mode et
                           l'écart se donnent donc à la validation, pas au premier clic)
```

| ce que le geste demande | ce qu'il répond |
|---|---|
| quels nets, sans les taper | la **sélection** : `SELECT …` ou `QUERY SELECT …` puis le geste. Le canevas n'a pas de pastille à adopter pour un paquet (il n'y a pas de point de départ unique — le guide **est** le geste), donc la sélection est la seule source honnête. Un `NET <nom>` tapé l'emporte : la ligne reste le chemin scriptable |
| où est le guide | les **clics**, un sommet par clic ; `GUIDE <x,y> …` reste la forme tapée, et une ligne qui porte déjà deux points part directement au routage |
| l'aperçu | peint dans le `paintEvent` du canevas par `Command::previewAt` — la rivière tracée, le segment en cours et un petit carré à chaque sommet. Une capture `clean` n'en porte **rien** (elle ne porte que la géométrie validée) ; la preuve se fait sur deux captures **avec décors**, souris immobile, en comptant les pixels qui changent au seuil de 12 niveaux |
| comment on le découvre | une ligne de keymap : `pcb.route.activate` → `ACTIVEROUTE`, **Ctrl+Shift+A**, groupe `Route`. Le menu **Route** est construit depuis cette table, donc l'entrée y apparaît avec son raccourci sans une ligne de plus dans `MainWindow`. Altium n'imprime aucune combinaison pour ActiveRoute sur les deux pages que la table cite : la combinaison est la nôtre et la ligne le dit (`altiumChord` = « — (none printed) ») |
| comment le canevas le reconnaît | un **prédicat**, pas une comparaison de chaîne : `Command::isRoutingGesture()`. `PCBROUTE` et `ACTIVEROUTE` répondent `true` ; les trois sites du canevas (alimentation des touches `KeyScope::Route`, menu contextuel, menu Route pendant le geste) posent cette question. Le prédicat n'est **pas** « ce geste prend des points » : `LINE`, `PLINE`, `RECT` en prennent aussi et recevraient `BACK`/`NEXTLAYER`/`GLOSS`, ce qui serait un mensonge sur ce qu'ils font |
| l'annulation | `Command::onCancel` : `Échap` passe par `CommandProcessor::cancelActive`, qui **ne traverse pas** `onInput`. Aucune transaction n'est ouverte pendant le tracé (elle s'ouvre à la validation, sur le paquet entier), donc rien à dérouler — mais le guide est jeté, sinon son aperçu survivrait à la commande |
| la preuve | `scripts/pcb-m8g-guide-gui.sh` (44 vérifications) : souris **réelle** sous Xvfb, `QUERY SELECT` puis le geste, aperçu compté au pixel (`3 822` pixels changent entre le geste et `Échap` à souris immobile), paquet de 3 nets `connected`, **12,2026 mm** — le chiffre exact du headless —, DRC 0, `journal 4 → 5`, un seul `UNDO` qui rend le digest |


**Le changement de couche d'une voie (PCB-M8v), mesuré sur `S5M0PCBA1`.** Le guide est inversé — il monte des
résistances vers la LED — pour que la voie qui plonge **arrive** sur une pastille traversante de `D10` (du
cuivre qui existe réellement en bas, condition d'un `edges=0` honnête) :

```sh
$CLI open board.PcbDoc --exec "PCBTRACKDEL NET NetD10_1" … \
     --exec "ACTIVEROUTE NET NetD10_1 NET NetD10_2 NET NetD10_4 \
             GUIDE 139,52.4 139,55.0 139,55.8 LAYER 1 CHANGE NetD10_2 32 AT 2"
# vias        1 barrel(s) placed · 1 measured before writing · 0 refused
# lane 1  NetD10_2  1/1  offset 0.1667 mm · 4 segment(s) · via 0.7000 mm (drill 0.3000 mm)
#                       from RoutingVias at guide point 2 · layer 1→32 · connected
# gloss skip  1 lane(s) changing layer
# lane 0 / lane 1: the pitch is the BARREL's, not the track's — 0.5516 mm apart at guide point 2
# DRC         0 violation(s) before → 0 after
# document    491536dd… → 0296578e…  (one transaction: a single UNDO restores the whole bundle)
```

`QUERY SELECT IsVia` passe de **113 à 114**, `IsVia And InNet('NetD10_2')` de 0 à 1, et après
`EXPORTPCBDOC` le board relu porte **114 vias**, celui de `NetD10_2` avec **ses deux couches** (`1-32`),
son lien toujours `edges=0` et un DRC à 0 avec les 114 fûts mesurés sur les deux couches.

**Reproduire les tailles de la carte (issue #16), sur `S5M0PCBA1`.** Le fichier porte trois diamètres
(0,4064 ×49, 0,5000 ×36, 0,6000 ×28) que sa propre règle `RoutingVias` n'exprime pas — une seule valeur,
0,7000, et `MINWIDTH`/`MAXWIDTH` 0,3000/7,0000 : **113/113** des fûts du fichier diffèrent donc de la règle.
`VIA <mm>` nomme le fût d'une voie, la règle restant ce qu'un appelant qui ne nomme rien obtient :

```sh
$CLI open board.PcbDoc --exec "PCBTRACKDEL NET NetD10_1" … \
     --exec "ACTIVEROUTE NET NetD10_1 NET NetD10_2 NET NetD10_4 \
             GUIDE 139,52.4 139,55.0 139,55.8 LAYER 1 CHANGE NetD10_2 32 VIA 0.5000 AT 2"
# vias        1 barrel(s) placed · 1 measured before writing · 0 refused
# lane 1  NetD10_2  1/1  offset 0.1667 mm · 4 segment(s) · via 0.5000 mm (drill 0.3000 mm)
#                       from RoutingVias at guide point 2 · layer 1→32 · via size asked for,
#                       checked against the rule · connected
# lane 0 / lane 1: the pitch is the BARREL's — 0.4516 mm apart at guide point 2
# DRC         0 violation(s) before → 0 after
# journal     4 → 5 step(s)
```

Les trois tailles de la carte passent, chacune mesurée : `0,4064` → pas de fût **0,4048 mm**, `0,5000` →
**0,4516**, `0,6000` → **0,5016** (la moitié du fût + 0,1016 de règle + 0,10 de piste), trois nets
`connected`, DRC 0, `journal 4 → 5`. Après `EXPORTPCBDOC` et relecture, l'histogramme du fichier se
déplace d'**une** unité — `0,4064` ×49, `0,5000` **×37** (36 + le fût demandé), `0,6000` ×28 — donc la
taille demandée est celle qui **relit**. Un fût que la carte interdit est refusé nommément et rien n'est
écrit : `VIA 0.2000` → « it does not exceed the RoutingVias rule's HOLEWIDTH (0.3000 mm), so the barrel
would have no wall », `VIA 8.0` → « it is above the RoutingVias rule's MAXWIDTH (7.0000 mm) »,
`document 491536dd… → 491536dd…`, `journal 4 → 4`.


**Le filtre (F12), dans l'interface.** Une entrée de requête au-dessus du canevas (`Filtre`), trois gestes,
tous routés par le `CommandProcessor` unique :

| geste | commande | effet |
|---|---|---|
| Entrée | `QUERY FILTER <expr>` | les objets trouvés sont **sélectionnés**, tout le reste est atténué **et verrouillé** |
| Ctrl+Entrée | `QUERY SELECT <expr>` | sélection seulement, aucun masque |
| Échap (dans l'entrée) | `QUERY UNMASK` | retour à l'état initial |

`QUERY FILTER` est le geste d'Altium posé sur le moteur M4 sans rien inverser dans M4 (`QUERY MASK` continue
d'atténuer **le résultat**, sémantique que `tests/test_query.cpp` fixe) : il masque le **complément** du
résultat sur la table d'entités entière. Le retour est exact — `QUERY UNMASK` rend le **même** digest de
visibilité — et c'est ce que mesure `gui-smoke.sh` (`pcb2:` bloc : clics réels sur trois objets nommés,
survol, dock, point de priorité, filtre tapé dans l'entrée, digest restauré, captures citées).

Sous Xvfb **sans gestionnaire de fenêtres**, Qt ne devient jamais « actif » : les raccourcis clavier ne
partent pas. Le harnais active la fenêtre (`xdotool windowfocus`) puis **clique** l'entrée (dont `query ui`
publie le rectangle) avant de taper — un clic et une frappe, les gestes qu'une personne fait de toute façon.

### 7g. Écrire un `.PcbDoc` (A2) : `EXPORTPCBDOC`

Le lecteur `.PcbDoc` n'avait pas d'écrivain : tout ce que l'éditeur ajoutait sortait en `.vkd` et nulle part
ailleurs — impossible de rendre le fichier à Altium, de le faire relire par KiCad/gerbv, ou de prouver qu'un
geste d'édition survit au disque. `io/PcbDocWriter` (+ `io/altium/CfbWriter`) referme la boucle en
réécrivant **le fichier**, pas le modèle : le lecteur est lossy par construction (un arc devient une
polyligne à 16 segments, une pastille son contour), donc re-synthétiser un board depuis les entités
produirait un autre board.

```
EXPORTPCBDOC <out.PcbDoc> [FROM <board.PcbDoc>]
```

La source est celle que l'importateur a notée sur le document (méta `pcb_source`, persistée dans le `.vkd`,
jamais la cible d'un `--save`) ; `FROM` en nomme une autre — le cas d'un board rechargé depuis un `.vkd`.
Le contrat a trois étages :

1. **Round trip à l'identique.** Le conteneur est décomposé en streams ; tout stream dont aucun record n'a
   changé est réémis **à l'octet près** dans un conteneur neuf (MS-CFB v3 : FAT, arbre d'annuaire, mini
   stream). Réimporté, le fichier rend le **même digest de document** (entités, ordre de dessin, tags,
   nets, règles, classes, table des composants) et les **mêmes gerbers**.
2. **Les modifications sortent.** Sont réécrits dans leur record : une piste (couche/net/extrémités/
   largeur), un via (net/position/diamètre/couches), une **pastille** (position **et index de net** — c'est
   ce que déplace un `REPOSITION`, et ce qu'assigne un `ECO APPLY net.add:<net>`), un texte
   (position/hauteur/rotation/chaîne), une **règle** (champs + paramètres), l'**origine `Components6`**
   d'une part déplacée (`X`/`Y` en mil, `ROTATION`) et l'**appartenance d'une classe** (`Classes6`, les clés
   `M0…Mn` reconstruites **en place** devant l'ancre `|SELECTED=` que le fichier écrit lui-même — ajouter le
   premier membre d'une classe vide et retirer le dernier passent donc tous les deux). L'écriture est
   chirurgicale : le record garde son ordre de clés et tout ce que le modèle ne nomme pas (`UNIQUEID`,
   table de largeurs par couche, …) survit tel quel. `REPOSITION` déplace l'origine **dans le document**
   (`Document::setPcbComponents` est journalisé : un seul undo remet la géométrie *et* l'origine).
3. **Les records sont créés et supprimés.** Un record et un objet sont appariés **par ce qu'ils
   décrivent**, plus par leur rang dans le fichier : `PCBROUTE` (records ajoutés), `PCBTRACKDEL`
   (records retirés) et `PCBGLOSS` (les deux) passent. Le `Header` du storage suit le compte de records.
   Quand un record et son objet ne se reconnaissent plus (un objet déplacé), les restes se marient **dans
   un même net, dans l'ordre** — un gloss supprime des dizaines de records *et* en réécrit quelques-uns,
   et les apparier dans l'ordre du fichier mélangerait deux nets.
   Un record neuf est **cloné** d'un record du même stream (de la même couche quand il en existe un) et
   seuls les champs documentés par `PcbDocIo.h` sont réécrits : les octets que cet écrivain ne sait pas
   interpréter restent ceux du board, pas des zéros inventés — conséquence dite à voix haute, un objet
   créé n'est possible que dans un stream qui a déjà un record à cloner. Un **renommage de net** se lit
   sur les objets déjà appariés (si tout ce qui était sur le net 7 s'appelle désormais `VCC_3V3`, le
   record `Nets6` 7 prend ce nom et l'index garde son sens) ; deux noms pour un index sont un refus.
4. **La table des nets suit le document (`Nets6`).** Un net n'existe dans le fichier que si `Nets6` a son
   record : tout objet le désigne par **index**. Un net que le document nomme et que le fichier n'a pas —
   ce que laisse `ECO APPLY net.add:<net>` (la feuille nomme 36 nets, la carte 32) — reçoit donc un record
   **AJOUTÉ en fin de table**, jamais inséré : aucun index existant ne bouge et rien n'est renuméroté. Le
   record n'est pas un clone (il copierait l'`UNIQUEID` du donneur et sa table de largeurs manuelles) mais
   le **squelette** du stream — les clés sur lesquelles tous ses records s'accordent, dans l'ordre où il les
   écrit — plus ce net ; l'`UNIQUEID` est **dérivé** de sha256(source + nom + sel) et l'export le dit. Le
   `Header` du storage suit. Sans l'autre moitié, l'ajout serait une perte silencieuse : l'**index de net
   de la pastille** est réécrit lui aussi (sous-record 5, u16 à 3).

**Ce qui n'est pas porté est nommé à chaque export** : les **définitions de zone `Polygons6`** (portées à
l'octet près — le document ne porte aucune définition de polygone : le contour d'un pour importé n'existe
que dans ce record, l'éditeur travaille le cuivre `Regions6` ; leurs index de net sont donc portés, ce qui
reste vrai sous un renommage et sous un net ajouté après eux), et un arc qui n'est jamais *patché* — un arc
édité est refusé (le lecteur n'a qu'une polyligne à 16 segments) mais un arc supprimé suit son net. Et ce
qui ne *peut pas* être porté est un **refus nommé**, pas une perte : une pastille ou un texte
ajouté/supprimé (une empreinte n'est pas une route : seuls les records de cuivre — piste/via/arc/fill — sont
créés et supprimés), une **classe ajoutée ou retirée du modèle** (aucun geste n'en crée, et un record que le
fichier n'a pas n'a pas de squelette à cloner), un net que seul un **arc** ou une **région** porte (ni l'un ni
l'autre ne voit son index réécrit), un redimensionnement de pastille, une chaîne hors Latin-1, un paramètre
de règle absent du record, un membre de classe hors Latin-1, un objet auquel aucun record ne peut être bâti
(une `LineEntity` taguée « track » n'a pas de largeur), et un `FileHeaderSix` qui n'est pas la trame mesurée
« PCB 6.0 Binary File » (une autre version n'est pas devinée). Un export refusé **n'écrit aucun fichier**. La
source est ouverte en lecture seule : un export sur sa propre source est refusé, aucun `.bak`.

**Résolution, nommée.** L'unité du format est 1/10 000 mil = 2,54e-6 mm. Une position hors de cette grille
est écrite à l'unité la plus proche et le réimport la relit telle quelle (1,0 mm devient 1,000000254 mm) ;
un geste **sur** la grille survit exactement. C'est une propriété du format, pas une approximation cachée.

```sh
$CLI open ~/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc --exec "EXPORTPCBDOC /tmp/A1.PcbDoc"
# EXPORTPCBDOC: wrote /tmp/A1.PcbDoc
#   source        /home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc
#   streams       107 (107 carry the source's bytes unchanged)
#   records       0 rewritten from the document
#   bytes         2634240 · sha256 27f47192…
#   named gaps (carried unchanged, not written back):
#     Classes6/Data: 15 record(s) carried unchanged — the class membership already matches…
#     Polygons6/Data: 2 record(s) carried unchanged — the document holds no polygon DEFINITION…
$CLI open /tmp/A1.PcbDoc --save-as /tmp/A1.vkd && $CLI query /tmp/A1.vkd --digest
# le digest du board d'origine : 6d3805503dca1e58a47c96d52379e01e0fad7065a5d3529e8d37ca52e640b8c3

# un vrai geste : trois segments routés deviennent trois records
$CLI open ~/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc \
     --exec "PCBROUTE NET +5V_reg LAYER 1 <p1> <p2> <p3> <p4>" \
     --exec "EXPORTPCBDOC /tmp/A1-routed.PcbDoc"
#   created       3 record(s) · deleted 0 record(s) (the storage Header follows)
```

**Deux digests, deux questions.** `query FILE --digest` répond « est-ce le même état, place par place » :
c'est ce qu'un undo et un round trip fidèle doivent prouver, et il porte les `id` d'entités. `query FILE
--content-digest` hache le **contenu** des entités, trié et **sans les `id`** : c'est le bon instrument dès
qu'un objet est ajouté ou supprimé, parce qu'un record neuf décale légitimement l'`id` de toutes les
entités suivantes au réimport — comparer les `id` là ferait échouer un board identique cuivre pour cuivre
(`io/QueryJson.h`).

**Preuve rejouable : `scripts/pcbdoc-write-proof.sh`.** Sur les deux boards : 7-Zip (juge tiers) extrait les
deux conteneurs et les streams sont comparés un à un (107/107 sur PCBA1, 109/109 sur PCBB1), les gerbers du
fichier réécrit sont comparés fichier par fichier à ceux du board d'origine, un `PCBTRACKMOVE` aligné sur
la grille revient avec le **même digest** que le document édité. Puis, sur PCBA1 : un `PCBROUTE` de trois
segments crée trois records (`PCBDRC` 0 violation), le board réimporté tient les mêmes entités **sur la
grille du fichier** et chaque `Header` dit le compte de ses records ; `PCBTRACKDEL NET NetD10_1` retire
deux records, le réimport a le **même content digest** et le net revient dans `PCBRATSNEST` avec la même
arête ; `PCBGLOSS` réécrit 85 records et en supprime 126 dans le même export, et le board réimporté tient les
mêmes entités ; `REPOSITION` de R104 d'un mil déplace le `X` de `Components6` **dans le fichier** de exactement
1,0000 mil. Depuis PCB-WDOC2 la même passe juge les deux streams que A2 portait : `PCBCLASS ADD "All Nets"
GND` (la classe réseau intégrée est VIDE dans le fichier — le bloc `M` doit être **inséré** devant l'ancre
`|SELECTED=`) donne 106/107 streams intacts, **un** record `Classes6` modifié dont le seul écart est
`|M0=GND`, et le **même design sha256** avant/après le disque ; `ECO APPLY net.add:STOF_AvC net.add:+3V3_esp`
(la feuille a 36 nets, la carte 32) donne **2 records ajoutés** à `Nets6` — `Header` à 34, les 32 records
existants à l'octet près, aucun `*_MRWIDTH` emprunté, `UNIQUEID` neufs — et les pastilles de ces nets portent
leur index **dans le fichier** ; réimporté, le board rend les mêmes pastilles sur les mêmes nets et le **même
content digest**. Les refus (autre version, écriture sur la source) sont exercés. `gerber-ref-diff.sh` est
rejoué dans la même passe.

### 7b. Measuring on gerbers (G2): MINDIST + DIM, CAM semantics

`MINDIST <idA> <idB>` (alias `MD`; also honors a pre-selected pair) is the
CAM clearance measurement: minimum **edge-to-edge** distance with material
semantics — a wide trace counts its round-capped footprint (width/2 off
each side of the centerline), a circle/drill counts its radius, a flashed
pad (insert of a `GBR-*` block) counts the block's REAL aperture footprint
through the insert transform, a region/pour its filled rings. Entities
that cannot be reduced to strokes (text...) fall back to their bounding
box and the output SAYS so (`method` flips from `"exact"` to `"bbox"`,
plus a `"#id measured on its bounding box"` note). Both channels, same
line (offline `--exec` shown; `connect exec` identical — verified).

```sh
$CLI open kitA.vkd --exec "MINDIST 2391 2392"   # two real drill hits
#  messages:
#   ["min edge-to-edge distance #2391 -> #2392 = 7.5104 mm (exact)",
#    "closest points: (24.0076, -8.9503) -> (24.3923, -1.4498) mm",
#    "{\"mindist\":{\"a\":2391,\"b\":2392,\"method\":\"exact\",
#      \"mm\":7.510364123916017,\"overlap\":false,
#      \"pa\":[24.007634...,-8.950267...],\"pb\":[24.392319...,-1.449762...]}}"]
```

Agent contract: the LAST message that starts with `{` is a compact JSON
trailer — `mindist.mm` (mm, full precision), `overlap` (touching or
overlapping material reports `mm: 0, overlap: true`), `method`
(`exact`/`bbox`), `pa`/`pb` (the two closest material-edge points, mm).
Parse that, not the human lines. Verified against the by-hand value
`|c1-c2| - r1 - r2 = 7.510364123916017` from the same drills' `query
entities` data; pads work too (`MINDIST 376 377` → `14.8007 mm (exact)`
between two GBR-D67 flashes). Multi-ring macro footprints (Altium
RoundedRect = overlapping rects + corner disks) are measured as the
UNION of their rings — an entity fully buried inside such a pad reports
`overlap:true, mm:0`, not a distance to an internal seam. Known bias
(PCB_CAM.md debt): round flashes are baked as polygons INSCRIBED in the
circle, so pad-to-pad clearances in oblique directions read up to
~0.002 mm LARGER than physical truth. In the GUI the result also draws a
dashed witness line + end ticks (dark halo under the dashes, readable at
board scale) on the canvas until the next command starts.

Dimensioning pad-to-pad: every insert's flash origin is BOTH an Endpoint
and a **Center** snap (so the Center osnap alone reaches pad centers in
the GUI — note this applies to EVERY block insert, not just `GBR-*`
pads: deliberate, see LESSONS 2026-07-17); headless you pass the centers
straight from `query entities` (`geom.pos` of the inserts). Verified on the real kit:

```sh
$CLI open kitA.vkd \
     --exec "DIMALIGNED 83.134962,21.26996 80.635094,6.26999 85,14" \
     --save-as kitA_dim.vkd
#  entityCount 2572 -> 2573; the new entity is
#  {"type":"dimension","geom":{"kind":1,"a":[83.134962,21.26996],
#   "b":[80.635094,6.26999],"pos":[85,14],...}}  (aligned = 15.207 mm)
```

### 7c. Inspecting gerber objects (G2): APERTURES, DRILLREPORT, SELECT

Every fab-file entity knows WHAT it is. The importers tag the extra JSON of
each entity (`dcode:N` = the aperture that painted it, on traces/arcs/pads;
`tool:"Tn"` + `plated` on drill hits; G36/G37 regions have no aperture so no
dcode) and persist the file-level tables on the LAYER (`camMeta`, saved in
`.vkd`, visible as `cam` in `query layers`):

```sh
$CLI query kitA.vkd --layers
#  ...,"name":"Top-Copper","cam":{"apertures":{
#    "D10":{"desc":"Circle d=0.200","params":[0.199898],"shape":"Circle","usage":126},
#    "D15":{"desc":"RoundedRect 0.600x0.900 r=0.054 rot 270deg",
#           "macro":"ROUNDEDRECTD15","params":[],"shape":"Macro","usage":38},...}}
#  ...,"name":"Drill","cam":{"tools":{
#    "T1":{"dia":0.299974,"plated":true,"usage":64},...}}
```

Shapes: `Circle`/`Rect`/`Obround`/`Polygon`/`Macro`; `params` are mm; a
macro's `desc` uses Altium's `G04:AMPARAMS|...` comment when present (the
designer-level truth: RoundedRect sizes, corner radius, rotation), else
`Macro <name> ~WxH`. `usage` counts painting OPERATIONS (a coalesced
polyline still counts each stroke). Layers with macro apertures also carry
`cam.macros` (`{name: [[code, params...], ...]}`, primitives in mm) — the
%AM bodies the G3 RS-274X writer re-emits verbatim (GerberWriter.h). A kit opened into a virgin document
also DROPS the default layer "0" (pure CAM stack; the current layer becomes
the first kit layer — that is why `query layers` shows no `"0"` above).

**APERTURES [layer]** (alias `APER`; bare = every layer that has a table)
prints the aligned table + the `{`-trailer (same contract as MINDIST):

```sh
$CLI open kitA.vkd --exec "APERTURES Top-Silk"
#  messages: ["apertures on 'Top-Silk' (5 D-code(s), 5 used)  [role Silk]",
#   "  D10  Circle d=0.200  uses 27",
#   "  D11  Circle d=0.127  uses 24", ... ,
#   "  D14  Circle d=0.160  uses 983",
#   "{\"apertures\":{\"Top-Silk\":{\"D10\":{...,\"usage\":27},...}}}"]
```

**DRILLREPORT** (alias `DR`) is the hole table by diameter+plating over the
LIVE drill circles (erase a hole, the count drops). Verified on S5M0PCBA —
the totals ARE the kit's .DRR report (182 = 180 PTH + 2 NPTH), which the
test suite compares tool by tool on both kits. The G3 Excellon writer
(ExcellonWriter.h) regenerates its Tn table from the same live circles
(grouped at 1e-4 mm, plated first) and writes METRIC with explicit decimal
coordinates — export -> re-import reproduces this report exactly:

```sh
$CLI open kitA.vkd --exec "DRILLREPORT"
#  ["drill report: 182 hole(s) — 180 plated, 2 NPTH, 9 diameter group(s)",
#   "  d=0.300 mm  plated  64 hole(s)  T1 on Drill", ...,
#   "  d=2.400 mm  NPTH    2 hole(s)   T9 on Drill-NPTH", ...,
#   "{\"drillreport\":{\"npth\":2,\"plated\":180,\"rows\":[...],\"total\":182}}"]
```

**SELECT [id...]** (alias `SEL`; bare = clear) replaces the selection set
headlessly — it feeds every pickfirst behavior (MINDIST's pre-selected
pair, ERASE...) and, in the GUI, the Properties panel. Selected gerber
entity -> the panel grows a read-only inspector section; `query ui` now
returns the visible rows as `propRows`, so an agent can read the panel.
Executed against the live GUI (pad #773 is a GBR-D15 flash):

```sh
$CLI connect exec "SELECT 773"     # ["1 entity(ies) selected"]
$CLI connect query ui              # propRows (key/value), verbatim:
#   type            | insert
#   id              | 773
#   gerber D-code   | D15
#   gerber aperture | RoundedRect 0.600x0.900 r=0.054 rot 270deg
#   gerber polarity | dark
#   layer role      | Copper-Top (Top-Copper)
#   block           | GBR-D15  (then pos / rotation / scale)
```

Drill hits show `drill tool` (`T3  d=0.700 mm`) and `drill plating`
(`plated (PTH)` / `non-plated (NPTH)`) instead; LPC objects show
`gerber polarity | clear (LPC, erases below)`. All three commands run
through the single CommandProcessor: identical in `--exec`, `connect exec`
and the GUI command line (both channels exercised by gui-smoke).

### 7d. Editing + exporting fab files (G3): the whole CAM loop headless

The point of the chantier: EDIT a fabrication kit and SHIP the files. Every
line below ran verbatim; outputs are real (trimmed).

**CAM editing commands** (same grammar laws as everything else — numeric
parameters BEFORE the greedy entity set):

```sh
$CLI open kitA.vkd --exec "PLWIDTH 0.42 262"     # trace edit (alias PLW)
#   ["width 0.42 mm set on 1 polyline(s)"]  <- the RS-274X writer will
#   regenerate a C,0.42 aperture for it (an UNEDITED trace re-emits its
#   ORIGINAL definition instead, rect apertures included)
$CLI open kitA.vkd --exec "LAYER Drill CURRENT"  # headless LayerPanel click
#   ["layer 'Drill' is now current (new entities land here)"]
# ... then "CIRCLE 45,-10 0.55" = a NEW 1.1 mm plated hole on Drill.
# DRILLREPORT counts it right away ("d=1.100 mm  plated  1 hole(s)  new on
# Drill" — 'new' = drawn here, no source tool yet); plating defaults to the
# layer role (Drill-NPTH => NPTH), exactly like the Excellon writer.
```

**Export — offline CLI.** A DIRECTORY target writes the whole kit
(`<vkd-base>.<EXT>`, extension from each layer's CAM role + Top-/Bottom-
side; every Drill-role layer grouped into ONE .TXT with PLATED/NON_PLATED
sections); a fab extension writes one layer:

```sh
$CLI export kitA.vkd fab/          # kit -> fab/kitA.GTL .GBL .GTS .GBS
#   .GTO .GBO .GTP .GBP .GKO .TXT; result lists per-file {path, layers,
#   entities, drill}, plus skippedLayers (real output:
#   "Top-Pads: no kit extension for role 'none'...", "Mech-15: ...") and
#   the writers' warnings.
$CLI export kitA.vkd top.GTS       # extension resolves the layer (unique)
#   {"files":[{"drill":false,"entities":184,"layers":["Top-Mask"],...}],...}
$CLI export kitA.vkd holes.TXT     # several drill layers -> ONE Excellon
#   {"drill":true,"holes":182,"layers":["Drill","Drill-NPTH"],"tools":9,...}
$CLI export kitA.vkd mech.GBR --layer Mech-15   # .gbr/.ger need --layer
```

**Export — live GUI over IPC** (File > Export > "Gerber kit (directory)..."
/ "Gerber/Excellon layer..." drive the same code; writer warnings land in
the history bar AND in the reply):

```sh
$CLI connect export "$PWD/live"              # directory = whole kit
#   {"message":"Gerber kit: 10 file(s) → /tmp/.../live (board.GBL, ...)"}
#   (base name = the document's file base, "board" for an unsaved kit)
$CLI connect export "$PWD/live-top.GTS"      # layer resolved by extension
$CLI connect export "$PWD/live-mech.GBR" Mech-15   # explicit layer name
```

**PANELIZE cols rows pitchX pitchY** (alias PNL) duplicates the fab content
(every entity on a layer with a CAM role, drills included — clones keep
their dcode/gpol/tool/plated tags) into a grid; cell (0,0) is the original
board, ONE transaction = one undo. v1 is deliberately simple: no rails, no
mousebites, no %SR (PCB_CAM debt); keep the pitch >= the board size or the
cells overlap. Verified end to end — DRILLREPORT x4 and gerbv ink x4.007 on
the exported panel copper:

```sh
$CLI open kitA.vkd --exec "PANELIZE 2 2 95 55" --exec "DRILLREPORT" \
     --save-as panel.vkd
#   ["panelized 2 x 2 at pitch 95 x 55 mm: 2301 fab entity(ies) -> 4
#     copies (6903 new)",
#    "{\"panelize\":{\"cols\":2,\"created\":6903,\"pitchx\":95,...}}",
#    "drill report: 728 hole(s) — 720 plated, 8 NPTH, ..."]  <- 182 x 4
```

**The DXF<->Gerber bridge**, both directions (LA promesse méca-élec):

```sh
# elec -> meca: a kit crosses DXF with nothing lost — traces stay
# LWPOLYLINEs with their CONSTANT width (code 43), pads stay INSERTs,
# drill hits stay CIRCLEs. Verified: the 926 widths, 182 radii and 1171
# flash positions of kit A re-import equal.
$CLI export kitA.vkd kitA.dxf
#   {"ok":true,"result":{"dxfVersion":"2013","exported":2572,"skipped":0,...}}
$CLI import kitA.dxf --save-as back.vkd    # -> imported: 2572

# meca -> elec: a closed 2D polyline on an Outline-role layer IS a board
# contour — export it as a clean .GKO.
$CLI new --exec "PLINE 0,0 80,0 80,50 0,50 C" --exec "PLWIDTH 0.15 1" \
         --exec "LAYER 0 ROLE Outline" --save-as outline.vkd
$CLI export outline.vkd board.GKO
#   board.GKO = %FSLAX46Y46*% %MOMM*% %ADD10C,0.15*% + the 4 D01 strokes
#   + M02 — parses back as one closed 4-vertex 0.15 mm contour.
```

The truth criterion behind all of this (locked by test_cam_export.cpp +
the gui-smoke `camloop:`/`panel:` phases): export -> re-import brings every
edit back (pad moved 2 mm, width 0.42, erased silk stays gone, new hole
with the right diameter and plating), and gerbv renders the exported files
— not our renderer — identically to their re-export (dhash < 30/1024, ink
delta <= 1 pt) and identically to the ORIGINAL kit when nothing was edited
(observed dhash <= 1, ink delta <= 0.003 pt on all 9 kit-A files).
`scripts/gerber-export-diff.sh` replays that last claim on EVERY layer of
BOTH kits (31 rows, ~5 s, SKIP without gerbv/kits) and runs as the final
gui-smoke stage; it pairs files by SOURCE LAYER using the `fileLayers`
array the CLI `import` result now carries.

**A pour imported from a `.PcbDoc` is an AREA in the export** (issue #18).
The reader writes each island of a fill as a closed polyline tagged
`pcb.role=region` and each cut-out as `region_hole` — those leave as
`G36/G37`, never as strokes: dark islands that carry cut-outs, all their
cut-outs in `%LPC`, then the islands that carry none, written BEFORE the
rest of the layer. `scripts/pcb-export-pour-proof.sh` measures exactly that
against the reference kit copper: the same 3 dark + 171 clear `G36` blocks
as `S5M0PCBA1.GTL` (11 + 103 on `.GBL`), the pour alone at dhash 6/1024 and
7/1024 with |ink delta| 0.38 and 0.16 point, `PCBDRC` 0 after the round
trip. At the time of that card the pads and vias of the `.PcbDoc` path still
left as hairlines (`zero-width stroke(s) exported with a zero-size aperture`,
6.6 point of the layer); the next paragraph is their card.

**A pad and a via are AREAS, on every layer they are copper on** (issue #19).
The reader draws a non-round pad as a closed polyline of width 0
(`pcb.role=pad`), a round pad and a via as a `CircleEntity` of the same tag;
`writeFilledArea()` emits them as `G36/G37` and `writeCircle()` emits a
**filled disk** for a round pad or a via — the same image the reference flash
gives them. Two rules the CAM side owed and did not have:

```sh
# One filled contour per pad and per via, so the object counts match the
# reference block for block: 471 = 174 pour areas + 297 flashes on .GTL,
# 314 = 114 + 200 on .GBL.
scripts/pcb-export-pad-proof.sh
#   PASS  GTL whole layer vs the kit: dhash 22/1024, ink 80.78 % vs 80.70 %
#   PASS  GBL whole layer vs the kit: dhash 18/1024, ink 80.33 % vs 80.29 %
```

- **Layer projection.** A through pad is ONE entity drawn on the
  multi-layer code 74, and a via is drawn once, on the layer it starts
  from — both are copper on every copper layer they join. `pcb/Drc.cpp`
  has said so since M8v (`layerSetFor`, `pcb.via_layers`); the export
  applies the same rule (`producesOnThisLayer`) instead of copying the
  entity onto each layer, which would double what the DRC and the ratsnest
  measure. Measured: 63 through pads and 113 vias reached neither copper
  layer before, 4 pt of the layer.
- **Every `G36` contour states its own interpolation mode.** gerbv does not
  carry the modal state INTO a region: of 176 full-circle pad/via regions,
  only the 6 that emitted their own `G03` drew anything, the other 170 came
  out as zero-length straight lines (the layer gained 2.5 pt instead of
  6.6). `forceInterp()` re-emits `G01`/`G03` inside every contour, and a
  unit test pins it.

**The mask openings a pad carries are a PROJECTION of the pad** (PCB-IMPORT-PASTE,
t_20b36d33), not objects of their own. A `.PcbDoc` stores no paste and no
solder-mask object: Altium derives both as `pad size + 2 x expansion`, same shape
and rotation. The reader resolves the expansion — from `Pads6` sub-record 5
(`+86` paste manual, `+90` solder manual, i.e. 1/10 000 mil, and `+101`/`+102` the
modes `0 none / 1 rule / 2 manual`) and from the board's own rules
(`PasteMaskExpansion`, `SolderMaskExpansion` — 0 mil and 4 mil on S5M0PCBA1) — and
writes it on the pad as `pcb.mask.paste` / `pcb.mask.solder` (mm or `none`). The
CAM then writes the opening on `PCB_Paste_Top`/`Bottom` or
`PCB_Solder_Top`/`Bottom`: a pad placed on a side (code 1/32) takes a paste and a
solder opening, a pad on the multi-layer code 74 takes the solder one on **both**
sides and **no** paste, and a manual expansion that cancels the opening draws
nothing. Measured against the kit's own Gerbers, both reference boards:
`S5M0PCBA1` 114 / 18 / 184 / 87 (`GTP`/`GBP`/`GTS`/`GBS`), `S5M0PCBB1`
88 / 83 / 140 / 135. `scripts/pcb-export-mask-proof.sh` reproduces it with gerbv
as the only judge (dhash 25 / 10 / 15 / 7 out of 1024, ink delta 0.26 / 0.10 /
0.11 / 0.06 pt). The openings are not entities on purpose: materializing them left
those of a `REPOSITION`ed part behind, which the write-then-re-read case caught.
Two consequences, named rather than hidden: the **canvas does not paint** them (as
in KiCad, where `F.Paste` holds no item and is rendered from the pads), and a pad
**drawn by hand** (no `pcb.mask.*`) has no opening at CAM time — the behaviour
before this card.

**G3-closure guardrails** (adversarial review of the export stage — every
behavior below is test-locked):

```sh
# NPTH is a real role now: a drawn mounting hole exports NON_PLATED.
$CLI open kitA.vkd --exec "LAYER Drill-NPTH CURRENT" \
     --exec "CIRCLE 50,-20 1.6" --save-as npth.vkd
$CLI export npth.vkd holes.TXT   # d=3.2 lands under ;TYPE=NON_PLATED
# Unknown export extension = hard error (it used to write DXF silently):
$CLI export kitA.vkd gerbers
#   {"error":{"code":"E_FORMAT","message":"unsupported export format..."}}
#   (a kit DIRECTORY must exist or end with '/')
# Role picks the dialect, the EXTENSION gets sanity-checked: exporting a
# Drill layer into thing.GBR (or copper into thing.txt) warns
#   "wrote an EXCELLON drill file, but '.gbr' implies RS-274X..."
# A hard mid-kit error removes the files already written and names them
# ("removed 9 partially written kit file(s): ...") — no partial kit.
# PANELIZE refuses grids over 2M cloned entities (typo guard):
#   "refusing to panelize: 100 x 100 cells x 2301 fab entity(ies) = ..."
```

Exported Gerber headers are silent for old consumers: X2 metadata rides in
Altium's comment form (`G04 #@! TF.GenerationSoftware,...*`), and a
regions-only layer (keepout zone) still defines ONE unused aperture so
pre-X2 sniffers (gerbv) recognize RS-274X instead of warning "RS-274D".

## 8. Animated kinematic chains headless: `anim render`

The animation module (`core/anim/`) drives a GENERIC kinematic chain —
typed joints `ball` / `revolute` (hinge) / `prismatic` (slider) / `fixed` /
`free` (root) — so the same command animates a humanoid, a robot arm or an
exploded assembly. Inputs are three JSON files (GenMov3D v1 schemas):
a *chain* (topology, rest pose, joint stops), a *pose3d* (sparse keyframes
of LOCAL rotations, carried forward when unspecified, slerp between keys,
loop block `pingpong|cycle|hold`, optional ignorable `breath`), and an
*avatar* (how the chain looks; `rigid` = parametric capsules).

```sh
vikicad-cli anim render --pose yog-vrksasana.json \
    --avatar manikin-neutral.json --out out/ \
    [--chain humanoid-12.json] [--fps 30] [--size 512x640] \
    [--formats glb,webp,png] [--camera side|front|three-quarter] \
    [--no-breath]
```

- Outputs in `--out`: `<pose-id>.glb` (Y-up metres, one animation, loop
  metadata in `extras`), `<pose-id>.webp` (transparent looping animation;
  `hold` plays once and freezes) and `<pose-id>-f0000.png`... when `png`
  is requested. Default formats: `glb,webp`.
- The chain file resolves next to the pose file, then `../chains/<chain
  id>.json`, unless `--chain` says otherwise. The avatar's `height_m`
  rescales the whole chain.
- Camera is FIXED for the whole clip (framed over the union of every
  frame, floor z=0 at the bottom); default `side` = eye on +X, the Y-Z
  silhouette. Rendering needs a reachable display (GLX); without one the
  command fails with a clear message — GLB export still works, it never
  renders.
- Joint values beyond the declared stops render AS AUTHORED and come back
  in `result.warnings`; nothing is clamped silently.
- Errors are the usual JSON on stdout AND a plain message on stderr (the
  GenMov3D pipeline flags on stderr).

Every run is deterministic: same inputs, byte-identical GLB and WebP.

The LIVE half is the Timeline dock (View > Timeline): load a pose3d +
avatar, play/scrub in the 3D view, shift a keyframe's time, adjust one
joint's channels at a keyframe, re-export the pose3d. Headless access via
`connect anim ...` (table in section 1b) — gui-smoke's timeline phase is
the reference script. Clips are capped at 300 s.

Avatar extension fields (tolerated by schema v1, proposed for v2 — the
full field list lives in the GenMov3D contract, entry
SCHEMA-AVATAR-V2-DEMANDE):

- `rigid.build`: `"capsule"` (default, historic look) or `"sculpted"` —
  revolved fusiform limbs with hemisphere end caps, elliptic torso loft
  with deltoid caps, pelvis blob, knuckle spheres; parameters under
  `rigid.sculpt` (per-joint `taper`/`flatten` maps, `bulge`, `torso`,
  `pelvis`). Mis-typed extension blocks REFUSE the file, never a silent
  capsule fallback.
- `presentation.ground_shadow` (0..1): translucent contact-shadow blob at
  z=0 under the animation's supports in rendered frames (never in the
  GLB). Adds partial-alpha pixels at the bottom of the frame.
- A chain may declare `accepts_pose_chains: ["<id>"...]`: pose3d files of
  those chains render on it with the extra joints at rest — the warning
  comes back in the CLI JSON and in the `anim load` IPC reply, and a
  re-export from the Timeline declares the chain it was EDITED on.
  `humanoid-14` (hands) accepts `humanoid-12` this way; pass the superset
  chain explicitly (`--chain` / third `anim load` argument).
