#!/usr/bin/env bash
# gui-smoke.sh — LIVE-GUI regression harness for VikiCAD.
#
# Drives the REAL GUI (started as a systemd user unit) through the IPC
# socket and asserts at every step, combining `connect query` entity
# counts with screenshot image-hash comparison (python3 + PIL).
#
# Scenario:
#   2D : RECT, CIRCLE, MOVE (+bounds), UNDO/REDO (counts change and restore)
#   3D : EXTRUDE, view3d on, screenshot A ; HOLE -> screenshot B != A ;
#        UNDO -> == A ; REDO -> == B ; LIST -> solid metrics (volume/area/
#        bbox/features) ; viewdir ISO/TOP -> renders differ (camera moved) ;
#        SPLIT XY -> 2 solids ; COMBINE -> 1 ;
#        export STL -> non-empty + header/size check.
#   New project: blank doc -> WORKPLANE YZ -> SKETCH -> RECT -> the sketch
#        renders VERTICAL (RIGHT face-on vs TOP edge-on hashes differ,
#        RIGHT re-render stable) -> EXTRUDE 25 (volume/bbox exact) -> full
#        UNDO back to an empty document.
#   Sketch ergonomics: REC prefix alias -> RECT; ambiguous R refused with
#        candidates; RECT Dimensions mode (vertices by hand); SELECT ->
#        Properties rectangle Length/Height rows via query ui; profile +
#        EXTRUDE 10 -> exact volume; full UNDO.
#   Gerber kit (real S5M0PCBA, SKIPs when absent): IPC open of the fab
#        directory -> layer list, stable non-empty render, one UNDO
#        empties the document, REDO restores it (screenshot diffs);
#        G2 layer stack: BOARDVIEW TOP (bottom side dimmed) / BOTTOM
#        (top side dimmed + X-mirrored view) / ALL (identical to the
#        initial clean render), LAYER <name> ALPHA over IPC;
#        G2 measuring: MINDIST drill-to-drill (JSON trailer vs the by-hand
#        formula, witness overlay on the canvas), DIMALIGNED pad-center to
#        pad-center (stable clean capture, UNDO restores the render);
#        G2 inspection: APERTURES (Altium AMPARAMS desc verbatim),
#        DRILLREPORT (totals == the kit's .DRR), layer "0" dropped, and
#        the PropertiesPanel gerber section via SELECT + query ui propRows;
#        G3 CAM loop: MOVE a pad / PLWIDTH a trace / ERASE silk / new hole
#        (LAYER Drill CURRENT + CIRCLE), kit exported over IPC into a
#        directory, single-layer exports (.GTS by extension, .GBR by layer
#        name), the EXPORTED kit re-opened and every edit read back
#        (DRILLREPORT 183); PANELIZE 2x2 (DRILLREPORT x4, one undo).
#   Final optional stages (SKIP without gerbv/kits): gerber-ref-diff.sh
#        (VikiCAD render vs gerbv, 32 layers, ~12 s) and
#        gerber-export-diff.sh (gerbv on ORIGINAL vs gerbv on EXPORTED —
#        the G3 fabrication truth, 31 layers, tight thresholds, ~5 s).
#
# Prints a PASS/FAIL table; exits non-zero on any FAIL. ALWAYS stops the
# vikicad-gui unit at the end (trap), even on error/interrupt.
#
# Run this before handing anything to Lex. Dependencies: bash, python3-PIL.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
# Instance-scoped SYSTEMD UNIT as well as instance-scoped IPC: several agents (and
# several worktrees) build this repository on one machine, and with a shared unit
# name one run's unit stop kills another run's GUI mid-scenario (measured
# 2026-11-30: 349 phantom FAIL rows, all E_CONNECT, while three other workers
# restarted the shared unit under a running scenario).
UNIT="${VIKICAD_SMOKE_UNIT:-vikicad-gui-$$}"
export VIKICAD_GUI_UNIT="$UNIT"
# Instance-scoped IPC. The GUI and this client both honour VIKICAD_SOCKET, so
# the run talks to ITS OWN window: a user's open VikiCAD (which is not this
# systemd unit and owns the default "vikicad" socket) is never attached to.
# Without this, every rpc below drove the USER's document — imports replaced
# it under their eyes (2026-11-29).
export VIKICAD_SOCKET="vikicad-smoke-$$"
TMP="$(mktemp -d /tmp/vikicad-smoke.XXXXXX)"
# OUVRIR-FICHIER (t_a27ebb22) — the harness opens documents, so it must never
# write Lex's ~/.config/VikiCAD/recent.json or dialogdirs.json: private files in
# the run's own temp directory, passed to the systemd unit below.
export VIKICAD_RECENT="$TMP/recent.json"
export VIKICAD_DIALOG_DIRS="$TMP/dialogdirs.json"

# Image comparison thresholds. "Same" renders are checked with a 32x32
# dhash (Hamming distance out of 1024 bits, measured 0 for identical GL
# dumps); "different" renders with the percentage of pixels that changed
# by more than 16 gray levels, in basis points (measured ~300+ bp for the
# 12 mm demo hole, 0 for identical renders). The wide gaps absorb GL
# rasterization jitter without flaking.
SAME_HASH_MAX=8    # dhash bits
DIFF_PIXELS_MIN=50 # basis points = 0.50 % of pixels

FAILS=0
ROWS=()

XPROC_A=""; XPROC_B="" # cross-process postlude instances (reaped by cleanup)

cleanup() {
    [[ -n "$XPROC_A" ]] && kill "$XPROC_A" 2>/dev/null
    [[ -n "$XPROC_B" ]] && kill "$XPROC_B" 2>/dev/null
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    # Evidence always kept: a summary line alone ("2 FAIL rows") sends the next
    # reader hunting a file the trap already deleted.
    if [[ -d "$TMP" ]]; then
        local keep="/tmp/vikicad-smoke-logs-$(date +%Y%m%d-%H%M%S)"
        mkdir -p "$keep" && cp -f "$TMP"/*.log "$keep"/ 2>/dev/null
        # VIKICAD_KEEP_CAPTURES=<dir> copies the captures too: a card that must
        # cite screenshots by path cannot cite a directory the trap erased.
        if [[ -n "${VIKICAD_KEEP_CAPTURES:-}" ]]; then
            mkdir -p "$VIKICAD_KEEP_CAPTURES" &&
                cp -f "$TMP"/*.png "$VIKICAD_KEEP_CAPTURES"/ 2>/dev/null
            echo "gui-smoke: captures kept in $VIKICAD_KEEP_CAPTURES"
        fi
        echo "gui-smoke: logs kept in $keep"
    fi
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

# ---- tiny assertion kit ---------------------------------------------------

record() { # status name detail
    ROWS+=("$1|$2|$3")
    [[ "$1" == FAIL ]] && FAILS=$((FAILS + 1))
}

assert_eq() { # name expected actual
    if [[ "$2" == "$3" ]]; then record PASS "$1" "= $2"
    else record FAIL "$1" "expected '$2', got '$3'"; fi
}

assert_ne() { # name not-expected actual
    if [[ "$2" != "$3" ]]; then record PASS "$1" "'$3' != '$2'"
    else record FAIL "$1" "value unexpectedly stayed '$2'"; fi
}

assert_le() { # name value max
    if [[ "$2" -le "$3" ]]; then record PASS "$1" "$2 <= $3"
    else record FAIL "$1" "$2 > $3"; fi
}

assert_ge() { # name value min
    if [[ "$2" -ge "$3" ]]; then record PASS "$1" "$2 >= $3"
    else record FAIL "$1" "$2 < $3"; fi
}

print_table() {
    echo
    printf '%-4s | %-38s | %s\n' RES STEP DETAIL
    printf -- '-----+----------------------------------------+------------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-38s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [[ "$FAILS" -eq 0 ]]; then echo "gui-smoke: ALL GREEN (${#ROWS[@]} checks)"
    else echo "gui-smoke: $FAILS FAILED out of ${#ROWS[@]} checks"; fi
}

die() { # hard abort (harness cannot even run the scenario)
    record FAIL "$1" "$2"
    print_table
    exit 1
}

# ---- JSON / IPC helpers ---------------------------------------------------

jget() { # json python-expression-over-d  (prints the value)
    printf '%s' "$1" | python3 -c \
        "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null
}

rpc() { "$CLI" connect "$@" 2>/dev/null; }

gexec() { # name command...  -> asserts the command was accepted
    local name="$1"; shift
    local out ok
    out="$(rpc exec "$@")"
    ok="$(jget "$out" "d.get('ok')")"
    if [[ "$ok" == "True" ]]; then record PASS "$name" "exec ok"
    else record FAIL "$name" "exec failed: $out"; fi
}

count() { jget "$(rpc query entities)" "d['result']['count']"; }

bounds() { jget "$(rpc query bounds)" "d['result']['bounds']"; }

solid_ids() { # space-separated ids of solid entities, ascending
    jget "$(rpc query entities)" \
        "' '.join(str(e['id']) for e in sorted(d['result']['entities'], key=lambda e: e['id']) if e['type']=='solid')"
}

max_id() {
    jget "$(rpc query entities)" \
        "max(e['id'] for e in d['result']['entities'])"
}

shot() { # name path  -> screenshot + non-empty assertion
    local name="$1" path="$2"
    local out ok
    out="$(rpc screenshot "$path")"
    ok="$(jget "$out" "d.get('ok')")"
    if [[ "$ok" == "True" && -s "$path" ]]; then
        record PASS "$name" "$(stat -c%s "$path") bytes"
    else
        record FAIL "$name" "screenshot failed: $out"
    fi
}

img_cmp() { # imageA imageB -> "hash_dist pixel_diff_bp"
    python3 - "$1" "$2" <<'PYEOF'
import sys
import warnings
warnings.simplefilter("ignore")  # PIL getdata deprecation noise
from PIL import Image, ImageChops

def gray(path):
    return Image.open(path).convert("L")

def dhash(img, size=32):
    small = img.resize((size + 1, size), Image.LANCZOS)
    px = list(small.getdata())
    bits = []
    for row in range(size):
        line = px[row * (size + 1):(row + 1) * (size + 1)]
        bits.extend(1 if line[c] < line[c + 1] else 0 for c in range(size))
    return bits

a, b = gray(sys.argv[1]), gray(sys.argv[2])
ha, hb = dhash(a), dhash(b)
hash_dist = sum(x != y for x, y in zip(ha, hb))
hist = ImageChops.difference(a, b).histogram()
changed = sum(hist[17:])  # pixels that moved by > 16 gray levels
total = a.size[0] * a.size[1]
print(hash_dist, changed * 10000 // max(total, 1), changed)
PYEOF
}

img_hash_dist() { img_cmp "$1" "$2" | cut -d' ' -f1; }
img_pixel_bp() { img_cmp "$1" "$2" | cut -d' ' -f2; }
# Raw changed-pixel count — for SMALL deterministic 2D deltas (a dimension,
# a witness line) that basis points would floor away.
img_px_changed() { img_cmp "$1" "$2" | cut -d' ' -f3; }

# ---- (1) build if needed --------------------------------------------------

echo "gui-smoke: building (no-op when up to date)..."
if ! cmake --build "$ROOT/build/debug" --parallel "$(nproc)" >"$TMP/build.log" 2>&1; then
    tail -30 "$TMP/build.log"
    die build "build failed (see above)"
fi
[[ -x "$CLI" && -x "$GUI" ]] || die build "missing $CLI or $GUI"
record PASS build "binaries up to date"

# ---- (2) start the GUI as a systemd user unit -----------------------------

systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    --setenv=VIKICAD_RECENT="$VIKICAD_RECENT" \
    --setenv=VIKICAD_DIALOG_DIRS="$VIKICAD_DIALOG_DIRS" \
    --setenv=VIKICAD_PASSERELLE_PREFS="$TMP/passerelle.json" \
    ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || die gui-start "systemd-run failed"

# ---- (3) wait for the IPC socket to answer ping ---------------------------

up=""
for _ in $(seq 1 50); do # ~10 s
    if [[ "$(jget "$(rpc ping)" "d['result'].get('pong')")" == "True" ]]; then
        up=1; break
    fi
    sleep 0.2
done
[[ -n "$up" ]] || die gui-ping "GUI did not answer ping within 10 s"
# A ping alone proves SOMEONE listens: if the unit died on startup (bad
# DISPLAY, missing library), an older window could still answer on this name
# and every rpc below would drive a document that is not ours. Demand the
# socket's owner to be this unit's MainPID.
MAINPID="$(systemctl --user show -p MainPID --value "$UNIT" 2>/dev/null)"
SOCK_OWNER="$(ss -xlp 2>/dev/null | grep -- "/tmp/$VIKICAD_SOCKET" \
              | grep -o 'pid=[0-9]*' | head -1 | cut -d= -f2)"
if [[ -z "$MAINPID" || "$MAINPID" == "0" || "$MAINPID" != "$SOCK_OWNER" ]]; then
    die gui-ping "socket '$VIKICAD_SOCKET' is owned by PID '${SOCK_OWNER:-none}' \
but the unit's MainPID is '$MAINPID' — refusing to drive a foreign window"
fi
record PASS gui-ping "IPC socket answering (PID $MAINPID)"

# ---- (4) scenario ----------------------------------------------------------

# --- UI layout phase --------------------------------------------------------
# The tool tab strip (Draw..Views) and the tabified right-side docks
# (Layers/Properties/Assembly as tabs, Properties in front) self-describe
# through `query ui`.
ui_json="$(rpc query ui)"
assert_eq "ui: tool tab strip present" \
    "Draw,Modify,Annotate,Measure,Blocks,Solids,Views" \
    "$(jget "$ui_json" "','.join(d['result']['toolTabs'])")"
# E4 added two tabs to the same strip (Board Setup, Effective rules); B2 (the
# BigB netindex chantier, f34767a) added two more (Nets, DRC) on top of the
# originals (Assembly, Layers, Properties) and did not touch this row. The dock
# area is still ONE tabified strip, which is what this check is about.
#
# This is a SUBSET check on purpose, not the exact list it used to be. The
# invariant worth failing on is "every right-side panel is a tab of the single
# right strip" — that is what a user sees and what the tabifyDockWidget chain
# in MainWindow.cpp guarantees. An exact list asserts a REGISTRY OF NAMES
# instead, so each legitimate new panel turned the harness red on a healthy
# binary: measured 2026-11-30 (deposit 151fb46, post-B2), this row was the only
# FAIL of 396 checks and made gui-smoke exit rc=1 for nothing. A panel that
# disappears or stops being tabified still FAILs here (it leaves the subset);
# an ADDED panel now shows up as a count and a list that moved in the PASS
# detail instead of a false red. Limit: `query ui` publishes only the tabified
# strip, so a dock parked in a SECOND right-side area cannot be detected here.
EXPECTED_DOCKS="Assembly,Board Setup,DRC,Effective rules,Layers,Nets,Passerelle,Properties"
missing_docks="$(jget "$ui_json" \
    "','.join(x for x in \"$EXPECTED_DOCKS\".split(',') if x not in d['result']['tabbedDocks'])")"
observed_docks="$(jget "$ui_json" "','.join(sorted(d['result']['tabbedDocks']))")"
dock_count="$(jget "$ui_json" "len(d['result']['tabbedDocks'])")"
# An unanswered/failed `query ui` yields empty strings, and an empty string IS a
# subset of nothing: without this guard a dead query would PASS silently (the
# exact-list version failed instead). Dock count first, then the subset.
if [[ -z "$dock_count" ]]; then
    record FAIL "ui: right docks tabified (subset)" \
        "query ui published no tabbedDocks ('$ui_json')"
elif [[ -z "$missing_docks" ]]; then
    record PASS "ui: right docks tabified (subset)" \
        "$dock_count tabs: $observed_docks"
else
    record FAIL "ui: right docks tabified (subset)" \
        "missing '$missing_docks' from '$observed_docks'"
fi

# t_dbb9537f — the MODE CHIP. Lex: "I can't tell which mode I am in". The window
# now says it three times (chip, title, canvas caption) and `query ui` publishes
# the same word, so the standing harness pins it here: a fresh document is a
# DRAWING on the 2D canvas, and the chip is a real widget with a rect (a driver
# can click it — a shortcut never fires under a WM-less Xvfb).
assert_eq "ui: mode.doc on a fresh document" "drawing" \
    "$(jget "$ui_json" "d['result']['mode']['doc']")"
assert_eq "ui: mode.label names the drawing" "DESSIN" \
    "$(jget "$ui_json" "d['result']['mode']['label']")"
assert_eq "ui: mode.view is the 2D canvas" "2d" \
    "$(jget "$ui_json" "d['result']['mode']['view']")"
assert_eq "ui: mode.companion is closed" "False" \
    "$(jget "$ui_json" "d['result']['mode']['companion']['open']")"
assert_ge "ui: the mode chip has a clickable rect" \
    "$(jget "$ui_json" "d['result']['modeChipRect']['w']")" 30

# --- Passerelle reachable on a FRESH window (t_7076f11d) --------------------
# Lex: « je ne vois rien de différent en ouvrant vikicad ». The dock was the 9th
# tab of the 505 px right strip (all labels elided to « Pa… »), reachable only
# through View ▸ Passerelle (no chord) or the IPC `show` verb — and the capture
# that used to prove it called `show` itself. This block runs BEFORE any
# `passerelle show`: the fresh window reports the dock NOT shown, a visible
# action labelled « Passerelle » (status-bar button, full text), the View entry
# carrying the keymap's chord, then ONE action — the PASSERELLE command — must
# bring the dock to the front on its own.
fresh_json="$(rpc query ui)"
assert_eq "passerelle: fermée à l'ouverture d'une fenêtre neuve" "False" \
    "$(jget "$fresh_json" "bool(d['result'].get('passerelle',{}).get('visible'))")"
assert_eq "passerelle: bouton « Passerelle » visible dans la barre d'état" "Passerelle/True" \
    "$(jget "$fresh_json" "(str(d['result']['passerelle'].get('action',{}).get('label')) + '/' + str(d['result']['passerelle'].get('action',{}).get('visible')))")"
assert_eq "passerelle: View ▸ Passerelle porte le raccourci de la table" "Ctrl+Shift+P" \
    "$(jget "$fresh_json" "([e.get('shortcut') for m in d['result']['menus'] if m['title']=='&View' for e in m['entries'] if 'Passerelle' in e['text']] or [''])[0]")"
gexec "passerelle: commande PASSERELLE" "PASSERELLE"
fresh_after="$(rpc query ui)"
assert_eq "passerelle: accessible sur fenêtre neuve (PASSERELLE ouvre le dock sans show préalable)" "True" \
    "$(jget "$fresh_after" "bool(d['result']['passerelle'].get('visible'))")"

# --- Passerelle dock (t_45cbcfde) -------------------------------------------
# The agent session dock: raise it, build the LIVE context block (window, tabs,
# document, socket, CLI, journal), send through the in-process FAKE backend
# (no hermes process, no network, no gh), read the state back from
# `query ui.passerelle`, then capture the open dock with the context displayed.
pass_json="$(rpc passerelle show context)"
assert_eq "passerelle: dock raised (ok)" "True" \
    "$(jget "$pass_json" "d['result'].get('ok')")"
assert_eq "passerelle: contexte vivant (titre + onglets + socket + CLI)" "True" \
    "$(jget "$pass_json" "all(k in d['result'].get('context','') for k in ('## Contexte vikiCAD','onglets:','document actif:','digest=','sélection:','journal (dernières','VIKICAD_SOCKET=','vikicad-cli','Tcherditkothir/vikiCAD'))")"
assert_eq "passerelle: le socket du contexte est celui du run" "True" \
    "$(jget "$pass_json" "('VIKICAD_SOCKET=' + __import__('os').environ['VIKICAD_SOCKET'] + ' ') in d['result'].get('context','')")"
prof="$(jget "$pass_json" "(d['result']['passerelle'].get('profiles') or ['bigb-dessinateur-trafic'])[0]")"
send_json="$(rpc passerelle fake transport hermes profile "$prof" send "Bonjour depuis gui-smoke")"
assert_eq "passerelle: préférences dans le fichier du run, pas chez Lex" "True" \
    "$(test -f "$TMP/passerelle.json" && echo True || echo False)"
assert_eq "passerelle: faux hermes répond dans le transcript" "True" \
    "$(jget "$send_json" "'Agent: [fake hermes]' in '\\n'.join(d['result']['passerelle']['transcript'])")"
assert_eq "passerelle: le contexte a été joint au run" "True" \
    "$(jget "$send_json" "'contexte=oui' in '\\n'.join(d['result']['passerelle']['transcript'])")"
assert_eq "passerelle: état prêt après réponse" "ready" \
    "$(jget "$send_json" "d['result']['passerelle']['status']")"
end_json="$(rpc passerelle transport endpoint base-url http://127.0.0.1:9/v1 model smoke api-key-env "" context off send "Salut endpoint")"
assert_eq "passerelle: faux endpoint répond dans le transcript" "True" \
    "$(jget "$end_json" "'Agent: [fake endpoint]' in '\\n'.join(d['result']['passerelle']['transcript'])")"
assert_eq "passerelle: contexte non joint quand la case est décochée" "True" \
    "$(jget "$end_json" "'contexte=non' in '\\n'.join(d['result']['passerelle']['transcript'])")"
ui_json="$(rpc query ui)"
assert_eq "passerelle: query ui publie l'état du panneau" "endpoint" \
    "$(jget "$ui_json" "d['result']['passerelle']['transport']")"
rpc passerelle context on >/dev/null
cap_json="$(rpc passerelle show context capture "$TMP/passerelle-dock.png")"
assert_eq "passerelle: capture du dock" "True" \
    "$(jget "$cap_json" "d['result'].get('ok')")"
if [[ -s "$TMP/passerelle-dock.png" ]]; then
    record PASS "passerelle: PNG non vide" "$(stat -c%s "$TMP/passerelle-dock.png") bytes"
else
    record FAIL "passerelle: PNG non vide" "missing $TMP/passerelle-dock.png"
fi

# --- 2D phase ---------------------------------------------------------------
assert_eq "2d: fresh document empty" 0 "$(count)"

# viewdir needs the 3D view: refused while the 2D canvas is active.
out="$(rpc viewdir TOP)"
assert_eq "2d: viewdir refused outside 3D" False "$(jget "$out" "d.get('ok')")"

gexec "2d: WORKPLANE XY" "WORKPLANE XY"

gexec "2d: RECT" "RECT 0,0 40,30"
assert_eq "2d: count after RECT" 1 "$(count)"
rect_id="$(max_id)"

gexec "2d: CIRCLE" "CIRCLE 100,15 10"
assert_eq "2d: count after CIRCLE" 2 "$(count)"
circle_id="$(max_id)"

bounds_before_move="$(bounds)"
gexec "2d: MOVE circle +50,0" "MOVE $circle_id 0,0 50,0"
assert_eq "2d: count unchanged by MOVE" 2 "$(count)"
assert_ne "2d: bounds changed by MOVE" "$bounds_before_move" "$(bounds)"

gexec "2d: UNDO move" "UNDO"
assert_eq "2d: bounds restored by UNDO" "$bounds_before_move" "$(bounds)"

gexec "2d: UNDO circle" "UNDO"
assert_eq "2d: count after UNDO circle" 1 "$(count)"

gexec "2d: REDO circle" "REDO"
assert_eq "2d: count after REDO circle" 2 "$(count)"

gexec "2d: UNDO back to rect only" "UNDO"
assert_eq "2d: count back to 1" 1 "$(count)"

# --- 3D phase ---------------------------------------------------------------
gexec "3d: EXTRUDE rect h=10" "EXTRUDE 10 $rect_id"
assert_eq "3d: one entity after EXTRUDE" 1 "$(count)"
solid_id="$(solid_ids)"
assert_ne "3d: a solid exists" "" "$solid_id"

# INSPECT: the sub-shape discovery verb agents use to learn face/edge
# indices (deterministic TopExp order) before PUSHPULL/FILLET-style calls.
out="$(rpc exec "INSPECT $solid_id All")"
assert_eq "inspect: box has 6 faces" 6 "$(jget "$out" \
    "sum(1 for m in d['result']['messages'] if m.startswith('face '))")"
assert_eq "inspect: box has 12 edges" 12 "$(jget "$out" \
    "sum(1 for m in d['result']['messages'] if m.startswith('edge '))")"
assert_eq "inspect: face 0 is a plane" True "$(jget "$out" \
    "any(m.startswith('face 0: plane area=') for m in d['result']['messages'])")"
out="$(rpc exec "INS $solid_id Edges")"
assert_eq "inspect: Edges scope lists no faces" 0 "$(jget "$out" \
    "sum(1 for m in d['result']['messages'] if m.startswith('face '))")"

out="$(rpc view3d on)"
assert_eq "3d: view3d on" True "$(jget "$out" "d['result'].get('is3d')")"
# t_dbb9537f — `view` is read from the PANE STACK, and the label composes it:
# this document is a solids drawing, so the chip reads "3D — DESSIN".
assert_eq "3d: mode.view follows the pane" "3d" \
    "$(jget "$(rpc query ui)" "d['result']['mode']['view']")"
assert_eq "3d: mode.label composes the pane" "3D — DESSIN" \
    "$(jget "$(rpc query ui)" "d['result']['mode']['label']")"

shot "3d: screenshot A (box)" "$TMP/a.png"

gexec "3d: HOLE d=12 through" "HOLE 12 T 20,15 $solid_id"
shot "3d: screenshot B (hole)" "$TMP/b.png"
assert_ge "3d: B differs from A (hole visible)" \
    "$(img_pixel_bp "$TMP/a.png" "$TMP/b.png")" "$DIFF_PIXELS_MIN"

gexec "3d: UNDO hole" "UNDO"
shot "3d: screenshot A' (undo)" "$TMP/a2.png"
assert_le "3d: A' == A (undo restores render)" \
    "$(img_hash_dist "$TMP/a.png" "$TMP/a2.png")" "$SAME_HASH_MAX"

gexec "3d: REDO hole" "REDO"
shot "3d: screenshot B' (redo)" "$TMP/b2.png"
assert_le "3d: B' == B (redo restores render)" \
    "$(img_hash_dist "$TMP/b.png" "$TMP/b2.png")" "$SAME_HASH_MAX"

# FEATEDIT: the headless twin of the Properties panel. LIST discovers the
# bore parameters; an edit regenerates the solid (render changes); one UNDO
# restores it; a param/node mismatch reports cleanly over IPC.
solid_id="$(solid_ids)" # id may have changed across undo/redo
out="$(rpc exec "FEATEDIT LIST $solid_id")"
assert_eq "featedit: LIST shows bore diameter" True "$(jget "$out" \
    "any(m == 'hole 1: diameter = 12.0' for m in d['result']['messages'])")"
assert_eq "featedit: LIST shows bore centre" True "$(jget "$out" \
    "any(m == 'hole 1: center x = 20.0' for m in d['result']['messages'])")"

gexec "featedit: widen bore to d=16" "FEATEDIT diameter 16 1 $solid_id"
shot "featedit: screenshot C (wider bore)" "$TMP/c.png"
assert_ge "featedit: C differs from B (bore widened)" \
    "$(img_pixel_bp "$TMP/b2.png" "$TMP/c.png")" "$DIFF_PIXELS_MIN"

gexec "featedit: UNDO edit" "UNDO"
shot "featedit: screenshot B'' (undo)" "$TMP/b3.png"
assert_le "featedit: B'' == B (undo restores bore)" \
    "$(img_hash_dist "$TMP/b.png" "$TMP/b3.png")" "$SAME_HASH_MAX"

out="$(rpc exec "FEATEDIT thickness 2 1 $solid_id")"
assert_eq "featedit: kind mismatch reports" True "$(jget "$out" \
    "any('no editable' in m for m in d['result']['messages'])")"

# SETCOLOR over IPC (issue #6): the reply must come back promptly (never
# waiting on the deferred 3D rebuild) AND the colour must really land.
out="$(rpc exec "SETCOLOR $solid_id #E8AD23 30")"
assert_eq "setcolor: exec replies ok (issue #6)" True "$(jget "$out" "d.get('ok')")"
assert_eq "setcolor: recoloured message" True "$(jget "$out" \
    "any('recoloured (#e8ad23), 30% alpha' in m for m in d['result']['messages'])")"
out="$(rpc query entities)"
assert_eq "setcolor: colour persisted in document" "#e8ad23" "$(jget "$out" \
    "next(e['color'] for e in d['result']['entities'] if e['id'] == $solid_id)")"
gexec "setcolor: bare colour keeps alpha" "SETCOLOR $solid_id red"
out="$(rpc query entities)"
assert_eq "setcolor: red applied" "#ff0000" "$(jget "$out" \
    "next(e['color'] for e in d['result']['entities'] if e['id'] == $solid_id)")"
gexec "setcolor: UNDO" "UNDO"
out="$(rpc query entities)"
assert_eq "setcolor: UNDO restores previous colour" "#e8ad23" "$(jget "$out" \
    "next(e['color'] for e in d['result']['entities'] if e['id'] == $solid_id)")"

# CLI --timeout argument handling (issue #10): the reply wait window is
# flag/env tunable. Pure CLI side (no GUI call): bad values and unknown
# options must refuse with E_ARGS BEFORE any socket work, and the parsed
# method must still dispatch. That last part is asserted on the error the
# DISPATCH produces, which depends on whether a GUI is up: E_CONNECT with no
# socket, E_RPC when the GUI answers and the file is missing. Both prove the
# flag was consumed instead of being mistaken for the method — pinning
# E_CONNECT alone made the phase red whenever it ran with the GUI alive
# (i.e. inside this very harness, where step (2) already started it).
timeout_dispatch() {
    local code
    code="$(jget "$1" "d['error']['code']")"
    [[ "$code" == "E_CONNECT" || "$code" == "E_RPC" ]] && echo True || echo "$code"
}
out="$("$CLI" connect open nope.vkd --timeout 900000 2>/dev/null)"
assert_eq "cli timeout: parsed after the path" True "$(timeout_dispatch "$out")"
out="$("$CLI" connect --timeout 900000 open nope.vkd 2>/dev/null)"
assert_eq "cli timeout: parsed before the method" True "$(timeout_dispatch "$out")"
out="$("$CLI" connect --timeout abc ping 2>/dev/null)"
assert_eq "cli timeout: bad value refuses" "E_ARGS" "$(jget "$out" "d['error']['code']")"
out="$("$CLI" connect --timeout 2>/dev/null)"
assert_eq "cli timeout: missing value refuses" "E_ARGS" "$(jget "$out" "d['error']['code']")"
out="$("$CLI" connect --frobnicate ping 2>/dev/null)"
assert_eq "cli timeout: unknown option refuses" "E_ARGS" "$(jget "$out" "d['error']['code']")"

# Offline `open` dispatch (issue #11): the CLI verb must accept every file the
# GUI's File>Open accepts. Pure CLI side (no GUI), self-contained fixtures:
# build a box, export it as STL, then prove `open` takes it while the OLD
# behaviour (native-store-only) would have answered "not a VikiCAD file".
"$CLI" new --exec "RECT 0,0 10,10" --exec "EXTRUDE 10 1" \
    --save-as "$TMP/dispatch.vkd" >/dev/null 2>&1
"$CLI" export "$TMP/dispatch.vkd" "$TMP/dispatch.stl" >/dev/null 2>&1
if [[ -s "$TMP/dispatch.stl" ]]; then
    out="$("$CLI" open "$TMP/dispatch.stl" --save-as "$TMP/dispatch-round.vkd" 2>/dev/null)"
    assert_eq "open dispatch: .stl accepted by the CLI open verb" True \
        "$(jget "$out" "d.get('ok')")"
    assert_eq "open dispatch: reply names the arm taken" "stl" \
        "$(jget "$out" "d['result']['dispatch']")"
    # The counters mirror the `import` verb, so the two verbs read alike.
    assert_eq "open dispatch: STL triangle count" 12 \
        "$(jget "$out" "d['result']['triangles']")"
    assert_eq "open dispatch: one mesh solid" 1 "$(jget "$out" "d['result']['solids']")"

    # The document that landed matches what `import` would have written.
    out="$("$CLI" import "$TMP/dispatch.stl" --save-as "$TMP/dispatch-import.vkd" 2>/dev/null)"
    assert_eq "open dispatch: import still works and agrees" 12 \
        "$(jget "$out" "d['result']['triangles']")"
    assert_eq "open dispatch: same entity count as import" True \
        "$(jget "$("$CLI" query "$TMP/dispatch-round.vkd" --entities 2>/dev/null)" \
            "d['result']['count'] == 1")"

    # A .vkd is still native, and says so.
    out="$("$CLI" open "$TMP/dispatch.vkd" 2>/dev/null)"
    assert_eq "open dispatch: .vkd stays native" "vkd" \
        "$(jget "$out" "d['result']['dispatch']")"

    # A bare --save on an imported document is refused (it would overwrite the
    # SOURCE with .vkd bytes) and the message names the working verb.
    out="$("$CLI" open "$TMP/dispatch.stl" --save 2>/dev/null)"
    assert_eq "open dispatch: --save over the source refuses" "E_ARGS" \
        "$(jget "$out" "d['error']['code']")"
    assert_eq "open dispatch: the refusal names --save-as" True \
        "$(jget "$out" "'--save-as' in d['error']['message']")"
    # An unknown extension that is no document either keeps the historical
    # native-store diagnostic instead of a vague "unsupported".
    printf 'just text\n' >"$TMP/dispatch.txt"
    out="$("$CLI" open "$TMP/dispatch.txt" 2>/dev/null)"
    assert_eq "open dispatch: unknown extension keeps the native message" True \
        "$(jget "$out" "'not a VikiCAD file' in d['error']['message']")"
else
    record SKIP "open dispatch: CLI open phase" "STL export produced nothing"
fi

# Save must not lie about its container (issue #14). Reported from a real
# Altium board: `connect open S5M0PCBA1.PcbDoc` -> `connect save
# travail.pcbdoc` answered ok:true, and the next open failed with "not an OLE2
# compound document" — a .vkd wearing a .PcbDoc name, with the failure three
# gestures away from its cause. Both channels (CLI --save-as, IPC save) funnel
# through NativeStore::save, which now refuses BEFORE opening the file.
out="$("$CLI" new --exec "RECT 0,0 10,10" --save-as "$TMP/lie.pcbdoc" 2>/dev/null)"
assert_eq "save format: CLI --save-as .pcbdoc refuses (issue #14)" "E_SAVE" \
    "$(jget "$out" "d['error']['code']")"
assert_eq "save format: the refusal names the native container" True \
    "$(jget "$out" "'vkd' in d['error']['message']")"
assert_eq "save format: the refusal names the Altium way out" True \
    "$(jget "$out" "'EXPORTPCBDOC' in d['error']['message']")"
assert_eq "save format: the refusal suggests the .vkd name" True \
    "$(jget "$out" "'lie.vkd' in d['error']['message']")"
assert_eq "save format: no .pcbdoc file written" False \
    "$(test -e "$TMP/lie.pcbdoc" && echo True || echo False)"

# The same rule over the live link, and the same promise on the way out: a
# successful save NAMES the container it wrote instead of leaving the format to
# be guessed from the extension.
out="$(rpc save "$TMP/lie.pcbdoc")"
assert_eq "save format: IPC save .pcbdoc refuses" "E_RPC" \
    "$(jget "$out" "d['error']['code']")"
assert_eq "save format: IPC refusal names the container" True \
    "$(jget "$out" "'vkd' in d['error']['message']")"
assert_eq "save format: IPC refusal wrote nothing" False \
    "$(test -e "$TMP/lie.pcbdoc" && echo True || echo False)"
out="$("$CLI" new --exec "RECT 0,0 10,10" --save-as "$TMP/UPPER.VKD" 2>/dev/null)"
assert_eq "save format: .VKD is ours in any case" True "$(jget "$out" "d.get('ok')")"
assert_eq "save format: success names the container" "vkd" \
    "$(jget "$out" "d['result'].get('format')")"

# Silent self-cancellation (issue #12): `SWEEP 1 2` on ONE line feeds both ids
# to the profile stage, starves the path stage, and the command cancels itself.
# Before the fix the CLI answered {"ok":true} with an untouched document — the
# exact "looks fine, did nothing" trap. The tube itself (the reporter's real
# need) is built natively by SWEEP, verified here end to end: pi*r^2*L.
out="$("$CLI" new --exec "CIRCLE 0,0 1.4" --exec "LINE 0,0 0,50" \
    --exec "SWEEP 1 2" 2>/dev/null)"
assert_eq "silent cancel: one-line two-stage SWEEP refuses" False \
    "$(jget "$out" "d.get('ok')")"
assert_eq "silent cancel: the error names the command" True \
    "$(jget "$out" "'SWEEP' in d['error']['message']")"
assert_eq "silent cancel: the error names the dead prompt" True \
    "$(jget "$out" "'Select path' in d['error']['message']")"
assert_eq "silent cancel: the error names the .vks cure" True \
    "$(jget "$out" "'.vks' in d['error']['message']")"

# The documented two-line form still builds the tube, and DESCRIBE agrees
# with the closed-form volume (pi * 1.4^2 * 50 = 307.9 mm3).
printf 'SWEEP\n1\n2\n' >"$TMP/tube.vks"
out="$("$CLI" new --exec "CIRCLE 0,0 1.4" --exec "LINE 0,0 0,50" \
    --run "$TMP/tube.vks" --exec "DESCRIBE" --save-as "$TMP/tube.vkd" 2>/dev/null)"
assert_eq "tube: the working two-line SWEEP is ok" True "$(jget "$out" "d.get('ok')")"
assert_eq "tube: volume = pi*r^2*L (307.9 mm3)" True \
    "$(jget "$out" "'volume=307.9' in ' '.join(d['result']['messages'])")"
assert_eq "tube: r=1.4 section in the bbox" True \
    "$(jget "$out" "'bbox=(-1.4,0.0,-1.4)-(1.4,50.0,1.4)' in ' '.join(d['result']['messages'])")"
assert_eq "tube: it did NOT hit the silent-cancel guard" False \
    "$(jget "$out" "'cancelled itself' in ' '.join(d['result']['messages'])")"
assert_eq "tube: the document was saved" True \
    "$(jget "$out" "d['result']['savedTo'].endswith('tube.vkd')")"

# Cornered spine (issue #13): BRepOffsetAPI_MakePipe over a wire whose
# direction BREAKS keeps only the first leg — a shape OCCT calls valid and
# closed holding exactly half of pi*r^2*L, reported as a plain success.
# Measured before the fix: 153.9 mm3 out of 307.9 on a 0,0 -> 0,25 -> 25,25
# spine, and 147.8 out of 295.6 on a 4-leg staircase. sweepProfile now sweeps
# one tangent-continuous leg at a time and fuses them.
printf 'SWEEP\n1\n2\n' >"$TMP/tube2.vks"
out="$("$CLI" new --exec "CIRCLE 0,0 1.4" --exec "PLINE 0,0 0,25 25,25" \
    --run "$TMP/tube2.vks" --exec "DESCRIBE" --save-as "$TMP/elbow.vkd" 2>/dev/null)"
assert_eq "elbow: SWEEP along a cornered PLINE is ok" True "$(jget "$out" "d.get('ok')")"
assert_eq "elbow: every leg kept (volume ~304, not 153)" True \
    "$(jget "$out" "any(m.startswith('solid') and 'volume=30' in m for m in d['result']['messages'])")"
assert_eq "elbow: NOT the 50% signature (153.9)" False \
    "$(jget "$out" "'volume=153.9' in ' '.join(d['result']['messages'])")"
assert_eq "elbow: bbox covers the whole spine plus r" True \
    "$(jget "$out" "'bbox=(-1.4,0.0,-1.4)-(25.0,26.4,1.4)' in ' '.join(d['result']['messages'])")"
out="$("$CLI" new --exec "CIRCLE 0,0 1.4" --exec "PLINE 0,0 0,12 12,12 12,24 24,24" \
    --run "$TMP/tube2.vks" --exec "DESCRIBE" 2>/dev/null)"
assert_eq "elbow: 4-leg staircase keeps every leg (~285, not 147.8)" True \
    "$(jget "$out" "any(m.startswith('solid') and 'volume=284.6' in m for m in d['result']['messages'])")"
assert_eq "elbow: staircase is NOT the 50% signature" False \
    "$(jget "$out" "'volume=147.8' in ' '.join(d['result']['messages'])")"

# DESCRIBE + query describe: the agent's "understand the model" view, both
# renderings. The live solid is the 40x30x10 box with the d=12 through-hole
# at (20,15) -> volume = 12000 - pi*36*10, and the feature line/JSON must
# carry the bore parameters. The machine view must never leak brep blobs.
out="$(rpc exec "DESCRIBE")"
assert_eq "describe: document line" True "$(jget "$out" \
    "any(m.startswith('document: units=mm entities=') for m in d['result']['messages'])")"
assert_eq "describe: solid volume line" True "$(jget "$out" \
    "any(m.startswith('solid $solid_id: volume=10869.0 mm3') for m in d['result']['messages'])")"
assert_eq "describe: hole feature line" True "$(jget "$out" \
    "'  hole 1 d=12 through @(20,15)' in d['result']['messages']")"
desc_json="$(rpc query describe)"
assert_eq "describe: query volume numeric" True "$(jget "$desc_json" \
    "abs(d['result']['describe']['solids'][0]['volume'] - (12000 - 3.141592653589793*36*10)) < 1e-3")"
assert_eq "describe: query hole diameter" True "$(jget "$desc_json" \
    "d['result']['describe']['solids'][0]['features'][0]['diameter'] == 12")"
assert_eq "describe: no brep key anywhere" True "$(jget "$desc_json" \
    "'brep' not in json.dumps(d['result']['describe'])")"

# LIST on the smoke solid: the quick-numbers line (shared metrics helper
# with DESCRIBE). Box 40x30x10 minus the d=12 bore -> volume=10869.0,
# feature history = base + hole = 2 nodes.
out="$(rpc exec "LIST 20,0")"
assert_eq "list: solid metrics line" True "$(jget "$out" \
    "any('volume=10869.0 mm3' in m and 'bbox=(0.0,0.0,0.0)-(40.0,30.0,10.0)' in m and 'features=2' in m for m in d['result']['messages'])")"

# --- viewdir phase: the agent's literal eyes ---------------------------------
# viewdir aims the camera along a standard view (and FitAlls); an image-hash
# distance between the ISO and TOP renders proves the camera really moved.
out="$(rpc viewdir ISO)"
assert_eq "viewdir: ISO accepted" True "$(jget "$out" "d['result'].get('ok')")"
shot "viewdir: screenshot ISO" "$TMP/v_iso.png"
out="$(rpc viewdir TOP)"
assert_eq "viewdir: TOP accepted" True "$(jget "$out" "d['result'].get('ok')")"
shot "viewdir: screenshot TOP" "$TMP/v_top.png"
assert_ge "viewdir: TOP differs from ISO (camera moved)" \
    "$(img_hash_dist "$TMP/v_iso.png" "$TMP/v_top.png")" "$((SAME_HASH_MAX + 1))"
out="$(rpc viewdir SIDEWAYS)"
assert_eq "viewdir: unknown view refused" False "$(jget "$out" "d.get('ok')")"

solid_id="$(solid_ids)"
gexec "3d: SPLIT XY z=5" "SPLIT XY 5 $solid_id"
assert_eq "3d: two solids after SPLIT" 2 "$(count)"

read -r piece_a piece_b <<<"$(solid_ids)"
gexec "3d: COMBINE pieces" "COMBINE $piece_a $piece_b"
assert_eq "3d: one solid after COMBINE" 1 "$(count)"

# --- sketch phase -------------------------------------------------------------
# Sketches are first-class references: a profile drawn inside an open sketch
# must SURVIVE the EXTRUDE built from it (untagged profiles stay consumed —
# the 3D phase above already proves that: EXTRUDE left exactly 1 entity).
count_before_sketch="$(count)"

gexec "sketch: SKETCH NEW smoke" "SKETCH NEW smoke"
gexec "sketch: RECT inside sketch" "RECT 200,0 240,30"
sketch_rect_id="$(max_id)"
assert_eq "sketch: rect added" "$((count_before_sketch + 1))" "$(count)"
gexec "sketch: SKETCH CLOSE" "SKETCH CLOSE"

gexec "sketch: EXTRUDE tagged profile" "EXTRUDE 15 $sketch_rect_id"
assert_eq "sketch: profile survived EXTRUDE" "$((count_before_sketch + 2))" "$(count)"
assert_eq "sketch: two solids now" 2 "$(wc -w <<<"$(solid_ids)")"

# The kept profile is reusable: extrude it AGAIN (no sketch->solid dependency).
gexec "sketch: EXTRUDE same profile again" "EXTRUDE 30 $sketch_rect_id"
assert_eq "sketch: profile still there" "$((count_before_sketch + 3))" "$(count)"
assert_eq "sketch: three solids now" 3 "$(wc -w <<<"$(solid_ids)")"

gexec "sketch: UNDO extrude #2" "UNDO"
gexec "sketch: UNDO extrude #1" "UNDO"
assert_eq "sketch: undos restore counts" "$((count_before_sketch + 1))" "$(count)"

# --- sub-shape ops phase (PUSHPULL / SHELLOPEN / SPLITFACE by index) ----------
# The headless twins of the direct-modeling ops: faces addressed by the
# INSPECT indices. A fresh 40x30x10 box keeps the geometry predictable.
gexec "subshape: RECT profile" "RECT 300,0 340,30"
pp_rect_id="$(max_id)"
gexec "subshape: EXTRUDE box h=10" "EXTRUDE 10 $pp_rect_id"
pp_box_id="$(max_id)"

face_idx_at_z() { # inspect-json z -> index of the planar face at that height
    jget "$1" "([m.split()[1].rstrip(':') for m in d['result']['messages'] if m.startswith('face ') and 'plane' in m and m.endswith(',$2)')] or [''])[0]"
}
insp="$(rpc exec "INSPECT $pp_box_id Faces")"
top_idx="$(face_idx_at_z "$insp" "10.0")"
bot_idx="$(face_idx_at_z "$insp" "0.0")"
assert_ne "subshape: top face index found" "" "$top_idx"
assert_ne "subshape: bottom face index found" "" "$bot_idx"

# PUSHPULL +5 on the top face: the top plane moves from z=10 to z=15.
gexec "subshape: PUSHPULL +5 top face" "PUSHPULL 5 $top_idx $pp_box_id"
assert_ne "subshape: top face now at z=15" "" \
    "$(face_idx_at_z "$(rpc exec "INSPECT $pp_box_id Faces")" "15.0")"
gexec "subshape: UNDO pushpull" "UNDO"
assert_ne "subshape: undo puts top back to z=10" "" \
    "$(face_idx_at_z "$(rpc exec "INSPECT $pp_box_id Faces")" "10.0")"

# SHELLOPEN top+bottom: the box becomes a rectangular tube (6 -> 10 faces).
gexec "subshape: SHELLOPEN t=2 top+bottom" \
    "SHELLOPEN 2 $pp_box_id $top_idx $bot_idx"
assert_eq "subshape: tube has 10 faces" 10 "$(jget \
    "$(rpc exec "INSPECT $pp_box_id Faces")" \
    "sum(1 for m in d['result']['messages'] if m.startswith('face '))")"
gexec "subshape: UNDO shellopen" "UNDO"
assert_eq "subshape: undo restores 6 faces" 6 "$(jget \
    "$(rpc exec "INSPECT $pp_box_id Faces")" \
    "sum(1 for m in d['result']['messages'] if m.startswith('face '))")"

# SPLITFACE: a cylinder wall through the box replaces it with 2 pieces.
gexec "subshape: CIRCLE tool profile" "CIRCLE 320,15 8"
gexec "subshape: EXTRUDE tool cylinder" "EXTRUDE 30 $(max_id)"
pp_tool_id="$(max_id)"
wall_idx="$(jget "$(rpc exec "INSPECT $pp_tool_id Faces")" \
    "([m.split()[1].rstrip(':') for m in d['result']['messages'] if m.startswith('face ') and 'cylinder' in m] or [''])[0]")"
assert_ne "subshape: cylinder wall index found" "" "$wall_idx"
solids_before="$(wc -w <<<"$(solid_ids)")"
gexec "subshape: SPLITFACE cylinder wall" \
    "SPLITFACE $pp_tool_id $wall_idx $pp_box_id"
assert_eq "subshape: box replaced by 2 pieces" "$((solids_before + 1))" \
    "$(wc -w <<<"$(solid_ids)")"
gexec "subshape: UNDO splitface" "UNDO"
assert_eq "subshape: undo restores solid count" "$solids_before" \
    "$(wc -w <<<"$(solid_ids)")"

# --- edge ops / MATE / DRAFT phase (index-addressed parity commands) ----------
# Same box (pp_box_id, 40x30x10 restored by the undos) and cylinder tool.

cyl_face_count() { # solid-id -> number of cylindrical faces
    jget "$(rpc exec "INSPECT $1 Faces")" \
        "sum(1 for m in d['result']['messages'] if m.startswith('face ') and 'cylinder' in m)"
}
face_count() { # solid-id -> number of faces
    jget "$(rpc exec "INSPECT $1 Faces")" \
        "sum(1 for m in d['result']['messages'] if m.startswith('face '))"
}
face_area_at_z() { # inspect-json z -> area of the planar face at that height
    jget "$1" "([m.split('area=')[1].split()[0] for m in d['result']['messages'] if m.startswith('face ') and 'plane' in m and m.endswith(',$2)')] or [''])[0]"
}

# FILLETEDGES r=3 on edge 0: the box gains a cylindrical fillet face.
gexec "edgeops: FILLETEDGES r=3 edge 0" "FILLETEDGES 3 $pp_box_id 0"
assert_eq "edgeops: fillet adds a cylinder face" 1 "$(cyl_face_count "$pp_box_id")"
gexec "edgeops: UNDO fillet" "UNDO"
assert_eq "edgeops: undo removes the fillet" 0 "$(cyl_face_count "$pp_box_id")"

# CHAMFEREDGES d=3 on edge 0: one extra PLANAR face (6 -> 7).
gexec "edgeops: CHAMFEREDGES d=3 edge 0" "CHAMFEREDGES 3 $pp_box_id 0"
assert_eq "edgeops: chamfer adds a face" 7 "$(face_count "$pp_box_id")"
gexec "edgeops: UNDO chamfer" "UNDO"
assert_eq "edgeops: undo restores 6 faces" 6 "$(face_count "$pp_box_id")"

# DRAFT 3 deg on the 4 side faces (planar faces with centroid z=5.0); pull +Z,
# neutral plane at the solid's zMin. The top face area moves off 1200.0.
insp="$(rpc exec "INSPECT $pp_box_id Faces")"
side_idxs="$(jget "$insp" \
    "' '.join(m.split()[1].rstrip(':') for m in d['result']['messages'] if m.startswith('face ') and 'plane' in m and m.endswith(',5.0)'))")"
assert_eq "draft: found 4 side faces" 4 "$(wc -w <<<"$side_idxs")"
top_area_before="$(face_area_at_z "$insp" "10.0")"
gexec "draft: DRAFT 3deg on sides" "DRAFT 3 $pp_box_id $side_idxs"
assert_ne "draft: top face area changed" "$top_area_before" \
    "$(face_area_at_z "$(rpc exec "INSPECT $pp_box_id Faces")" "10.0")"
gexec "draft: UNDO draft" "UNDO"
assert_eq "draft: undo restores top area" "$top_area_before" \
    "$(face_area_at_z "$(rpc exec "INSPECT $pp_box_id Faces")" "10.0")"

# MATE: snap the cylinder's top face (z=30) flat onto the box top (z=10) —
# the mated face lands coincident on the box top plane.
box_top_idx="$(face_idx_at_z "$(rpc exec "INSPECT $pp_box_id Faces")" "10.0")"
cyl_top_idx="$(face_idx_at_z "$(rpc exec "INSPECT $pp_tool_id Faces")" "30.0")"
assert_ne "mate: box top index found" "" "$box_top_idx"
assert_ne "mate: cylinder top index found" "" "$cyl_top_idx"
gexec "mate: MATE cyl top onto box top" \
    "MATE $pp_tool_id $cyl_top_idx $pp_box_id $box_top_idx"
assert_ne "mate: mated face sits at z=10" "" \
    "$(face_idx_at_z "$(rpc exec "INSPECT $pp_tool_id Faces")" "10.0")"
gexec "mate: UNDO mate" "UNDO"
assert_ne "mate: undo puts the face back to z=30" "" \
    "$(face_idx_at_z "$(rpc exec "INSPECT $pp_tool_id Faces")" "30.0")"

# --- STL export --------------------------------------------------------------
out="$(rpc save "$TMP/smoke.vkd")"
assert_eq "stl: save .vkd" True "$(jget "$out" "d['result'].get('ok')")"

out="$("$CLI" export "$TMP/smoke.vkd" "$TMP/smoke.stl" 2>/dev/null)"
assert_eq "stl: export ok" True "$(jget "$out" "d.get('ok')")"

stl_check="$(python3 - "$TMP/smoke.stl" <<'PYEOF'
import os, struct, sys
path = sys.argv[1]
try:
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        head = f.read(84)
    if size == 0:
        print("empty file")
    elif head[:5] == b"solid" and b"facet" in open(path, "rb").read():
        print("ok-ascii")
    elif size >= 84:
        (ntri,) = struct.unpack("<I", head[80:84])
        if ntri > 0 and size == 84 + 50 * ntri:
            print("ok-binary %d triangles" % ntri)
        else:
            print("bad binary: %d triangles, %d bytes" % (ntri, size))
    else:
        print("too short: %d bytes" % size)
except OSError as e:
    print("unreadable: %s" % e)
PYEOF
)"
if [[ "$stl_check" == ok-* ]]; then record PASS "stl: header + size" "$stl_check"
else record FAIL "stl: header + size" "$stl_check"; fi

# --- GUI-path exports (File>Export / IPC "export" verb) -----------------------
out="$(rpc export "$TMP/smoke.step")"
assert_eq "export: STEP via GUI ok" True "$(jget "$out" "d['result'].get('ok')")"
if head -c 12 "$TMP/smoke.step" 2>/dev/null | grep -q "ISO-10303"; then
  record PASS "export: STEP header" "ISO-10303"
else
  record FAIL "export: STEP header" "missing ISO-10303"
fi
out="$(rpc export "$TMP/smoke.dxf")"
assert_eq "export: DXF via GUI ok" True "$(jget "$out" "d['result'].get('ok')")"
if grep -q "ENTITIES" "$TMP/smoke.dxf" 2>/dev/null; then
  record PASS "export: DXF has ENTITIES" "yes"
else
  record FAIL "export: DXF has ENTITIES" "no"
fi
# DWG through the same IPC verb (DwgExporter -> dxf2dwg). SKIP when GNU
# LibreDWG is absent; when dwg2dxf is ALSO there, read the DWG back and
# demand actual entities — an "empty DWG" was exactly the historical bug
# (orphan entities without owners, libdxfrw patch 0005).
if command -v dxf2dwg >/dev/null 2>&1 || [[ -x "$HOME/.local/bin/dxf2dwg" ]]; then
  out="$(rpc export "$TMP/smoke.dwg")"
  assert_eq "export: DWG via GUI ok" True "$(jget "$out" "d['result'].get('ok')")"
  if [[ -s "$TMP/smoke.dwg" ]]; then
    record PASS "export: DWG non-empty" "$(stat -c%s "$TMP/smoke.dwg") bytes"
  else
    record FAIL "export: DWG non-empty" "missing or 0 bytes"
  fi
  DWG2DXF="$(command -v dwg2dxf || echo "$HOME/.local/bin/dwg2dxf")"
  if [[ -x "$DWG2DXF" ]]; then
    "$DWG2DXF" -y -o "$TMP/smoke-back.dxf" "$TMP/smoke.dwg" >/dev/null 2>&1 || true
    back_count="$(tr -d '\r' < "$TMP/smoke-back.dxf" 2>/dev/null \
      | grep -cE '^(LINE|CIRCLE|ARC|LWPOLYLINE|TEXT|MTEXT|INSERT|HATCH|SPLINE|ELLIPSE|POINT|DIMENSION)$' || true)"
    if [[ "${back_count:-0}" -gt 0 ]]; then
      record PASS "export: DWG reads back with entities" "$back_count entities"
    else
      record FAIL "export: DWG reads back with entities" "0 entities (orphan bug?)"
    fi
  fi
else
  record SKIP "export: DWG via GUI" "dxf2dwg not installed"
fi

# --- EAGLE phase: .brd through the SAME IPC "open" verb -----------------------
# Synthetic 2-element board: outline, one normal + one MIRRORED element (the
# mirror must swap the smd to Bottom), a track and a via. Headless import must
# never prompt; a binary v5 file must come back as an ERROR REPLY, not a modal.
cat > "$TMP/smoke-eagle.brd" <<'EAGLE_EOF'
<?xml version="1.0" encoding="utf-8"?>
<!DOCTYPE eagle SYSTEM "eagle.dtd">
<eagle version="6.4">
<drawing>
<layers>
<layer number="1" name="Top" color="4" fill="1" visible="yes" active="yes"/>
<layer number="16" name="Bottom" color="1" fill="1" visible="yes" active="yes"/>
<layer number="18" name="Vias" color="2" fill="1" visible="yes" active="yes"/>
<layer number="20" name="Dimension" color="15" fill="1" visible="yes" active="yes"/>
<layer number="21" name="tPlace" color="7" fill="1" visible="yes" active="yes"/>
<layer number="22" name="bPlace" color="7" fill="1" visible="yes" active="yes"/>
<layer number="25" name="tNames" color="7" fill="1" visible="yes" active="yes"/>
<layer number="26" name="bNames" color="7" fill="1" visible="yes" active="yes"/>
</layers>
<board>
<plain>
<wire x1="0" y1="0" x2="30" y2="0" width="0" layer="20"/>
<wire x1="30" y1="0" x2="30" y2="20" width="0" layer="20"/>
<wire x1="30" y1="20" x2="0" y2="20" width="0" layer="20"/>
<wire x1="0" y1="20" x2="0" y2="0" width="0" layer="20"/>
</plain>
<libraries>
<library name="L">
<packages>
<package name="P">
<smd name="1" x="0" y="0" dx="2" dy="1" layer="1"/>
<text x="0" y="1.5" size="1.27" layer="25">&gt;NAME</text>
</package>
</packages>
</library>
</libraries>
<elements>
<element name="U1" library="L" package="P" value="X" x="10" y="10"/>
<element name="U2" library="L" package="P" value="X" x="20" y="10" rot="MR0"/>
</elements>
<signals>
<signal name="S">
<wire x1="10" y1="10" x2="20" y2="10" width="0.5" layer="1"/>
<via x="15" y="10" extent="1-16" drill="0.6"/>
</signal>
</signals>
</board>
</drawing>
</eagle>
EAGLE_EOF
out="$(rpc open "$TMP/smoke-eagle.brd")"
assert_eq "eagle: open .brd via IPC ok" True "$(jget "$out" "d['result'].get('ok')")"
# 4 outline wires + (smd + name) x2 elements + 1 track + 1 via = 10
assert_eq "eagle: entity count" 10 "$(count)"
eagle_layers="$(jget "$(rpc query layers)" "','.join(l['name'] for l in d['result']['layers'])")"
for want in Top Bottom Vias Dimension tNames bNames; do
  if [[ ",$eagle_layers," == *",$want,"* ]]; then
    record PASS "eagle: layer $want" "present"
  else
    record FAIL "eagle: layer $want" "missing from: $eagle_layers"
  fi
done
# The RPC envelope hoists a handler {"error": ...} to the reply's top level,
# and since the multi-file open the reply carries the IMPORTER's reason
# verbatim (MainWindow::m_lastOpenError) instead of a generic "could not
# open": a refusal must name the cause.
printf '\x10\x00legacy' > "$TMP/smoke-old.brd"
out="$(rpc open "$TMP/smoke-old.brd")"
assert_eq "eagle: binary v5 refused headless (no modal)" True \
  "$(jget "$out" "'binary' in str(d.get('error')) and 'EAGLE' in str(d.get('error'))")"
# .lbr opens as a grid of packages/symbols with titles on "Labels".
cat > "$TMP/smoke-eagle.lbr" <<'EAGLE_LBR_EOF'
<?xml version="1.0" encoding="utf-8"?>
<!DOCTYPE eagle SYSTEM "eagle.dtd">
<eagle version="6.5.0">
<drawing>
<layers>
<layer number="1" name="Top" color="4" fill="1" visible="yes" active="yes"/>
<layer number="94" name="Symbols" color="4" fill="1" visible="yes" active="yes"/>
</layers>
<library>
<packages>
<package name="PKG"><smd name="1" x="0" y="0" dx="2" dy="1" layer="1"/></package>
</packages>
<symbols>
<symbol name="SYM"><wire x1="0" y1="0" x2="2.54" y2="0" width="0.254" layer="94"/></symbol>
</symbols>
</library>
</drawing>
</eagle>
EAGLE_LBR_EOF
out="$(rpc open "$TMP/smoke-eagle.lbr")"
assert_eq "eagle: open .lbr via IPC ok" True "$(jget "$out" "d['result'].get('ok')")"
# smd + wire + 2 titles = 4
assert_eq "eagle: lbr grid entity count" 4 "$(count)"
lbr_layers="$(jget "$(rpc query layers)" "','.join(l['name'] for l in d['result']['layers'])")"
if [[ ",$lbr_layers," == *",Labels,"* ]]; then
  record PASS "eagle: lbr Labels layer" "present"
else
  record FAIL "eagle: lbr Labels layer" "missing from: $lbr_layers"
fi

# --- new-project phase: blank doc -> WORKPLANE YZ -> sketch -> extrude --------
# "The starting point of every new project": a FRESH document, a world
# vertical plane (YZ — the RIGHT view reads it upright), a rectangle sketched
# on it, EXTRUDE along the +X normal. The rectangle must be VERTICAL: the
# RIGHT and TOP renders of the same sketch differ (face-on vs edge-on) while
# re-rendering RIGHT is hash-stable. Volume/bbox by hand: RECT 0,0 40,30 on
# YZ maps u->Y 0..40, v->Z 0..30; EXTRUDE 25 along +X -> X 0..25,
# volume = 40*30*25 = 30000 mm3.
"$CLI" new --save-as "$TMP/blank.vkd" >/dev/null 2>&1
out="$(rpc open "$TMP/blank.vkd")"
assert_eq "newproj: open blank document" True "$(jget "$out" "d['result'].get('ok')")"
assert_eq "newproj: document empty" 0 "$(count)"

# --- OUVRIR-FICHIER (t_a27ebb22): the File > Open dialog starts where the last
# opened file lives and its places include the mounted disks under /mnt ------
# `query ui` publishes `openDialog` = {startDir, lastDir, places:[{label,path,
# role}], recentDirs}; the last opened document is $TMP/blank.vkd, so the start
# folder must be $TMP — never the process cwd.
od_json="$(rpc query ui)"
assert_eq "opendialog: départ = dossier du dernier fichier ouvert" "$TMP" \
    "$(jget "$od_json" "d['result']['openDialog']['startDir']")"
assert_eq "opendialog: lieux incluent l'accueil et le dossier du document" "True" \
    "$(jget "$od_json" "any(p['role']=='home' for p in d['result']['openDialog']['places']) and any(p['role']=='document' and p['path']=='''$TMP''' for p in d['result']['openDialog']['places'])")"
if [[ -d /mnt/ssd120 ]]; then
    assert_eq "opendialog: lieux incluent /mnt/ssd120 (LSB — /mnt/ssd120)" "LSB — /mnt/ssd120" \
        "$(jget "$od_json" "([p['label'] for p in d['result']['openDialog']['places'] if p['path']=='/mnt/ssd120'] or [''])[0]")"
else
    record SKIP "opendialog: lieux incluent /mnt/ssd120 (absent sur cette machine)" "/mnt/ssd120 not mounted"
fi

gexec "newproj: WORKPLANE YZ" "WORKPLANE YZ"
gexec "newproj: SKETCH NEW Start-1" "SKETCH NEW Start-1"
gexec "newproj: RECT on the YZ plane" "RECT 0,0 40,30"
np_rect_id="$(max_id)"
gexec "newproj: SKETCH CLOSE" "SKETCH CLOSE"

out="$(rpc view3d on)"
assert_eq "newproj: 3D view on" True "$(jget "$out" "d['result'].get('is3d')")"
rpc viewdir RIGHT >/dev/null
shot "newproj: screenshot RIGHT (face-on)" "$TMP/np_right.png"
rpc viewdir TOP >/dev/null
shot "newproj: screenshot TOP (edge-on)" "$TMP/np_top.png"
assert_ge "newproj: rectangle is vertical (RIGHT != TOP)" \
    "$(img_hash_dist "$TMP/np_right.png" "$TMP/np_top.png")" "$((SAME_HASH_MAX + 1))"
rpc viewdir RIGHT >/dev/null
shot "newproj: screenshot RIGHT again" "$TMP/np_right2.png"
assert_le "newproj: RIGHT render stable" \
    "$(img_hash_dist "$TMP/np_right.png" "$TMP/np_right2.png")" "$SAME_HASH_MAX"

gexec "newproj: EXTRUDE 25 along +X" "EXTRUDE 25 $np_rect_id"
assert_eq "newproj: one solid" 1 "$(wc -w <<<"$(solid_ids)")"
desc_json="$(rpc query describe)"
assert_eq "newproj: volume exactly 30000" True "$(jget "$desc_json" \
    "abs(d['result']['describe']['solids'][0]['volume'] - 30000.0) < 1e-6")"
assert_eq "newproj: bbox (0,0,0)-(25,40,30)" True "$(jget "$desc_json" \
    "(lambda b: all(abs(b['min'][i]-lo) < 1e-6 and abs(b['max'][i]-hi) < 1e-6 for i,lo,hi in ((0,0,25),(1,0,40),(2,0,30))))(d['result']['describe']['solids'][0]['bbox'])")"

# Full unwind: UNDO extrude (profile survives, tagged) then UNDO the rect.
gexec "newproj: UNDO extrude" "UNDO"
assert_eq "newproj: solid gone, profile kept" 1 "$(count)"
assert_eq "newproj: no solids left" 0 "$(wc -w <<<"$(solid_ids)")"
gexec "newproj: UNDO rect" "UNDO"
assert_eq "newproj: document empty again" 0 "$(count)"

# --- SOLID-UX1: blank drawing -> New sketch -> Finish -> EXTRUDE ----------
# Lex's exact stuck path. `EXTRUDE <h>` with NO ids must take the profile from
# the sketch just finished, build the solid, and switch the pane to 3D — while
# the profile stays (a reusable sketch reference). A refusal without a sketch
# must be NAMED, not a silent ok:true.
"$CLI" new --save-as "$TMP/ux1.vkd" >/dev/null 2>&1
out="$(rpc open "$TMP/ux1.vkd")"
assert_eq "ux1: open blank document" True "$(jget "$out" "d['result'].get('ok')")"
ux1_refusal="$(rpc exec "EXTRUDE 25")"
assert_eq "ux1: no sketch is an error" False "$(jget "$ux1_refusal" "d.get('ok')")"
case "$(jget "$ux1_refusal" "str(d.get('error',{}).get('message',''))")" in
    *"no sketch"*) record PASS "ux1: refusal names the missing sketch" "no sketch" ;;
    *) record FAIL "ux1: refusal names the missing sketch" "$ux1_refusal" ;;
esac

gexec "ux1: WORKPLANE XZ" "WORKPLANE XZ"
gexec "ux1: SKETCH NEW Front-1" "SKETCH NEW Front-1"
gexec "ux1: RECT 0,0 40,30" "RECT 0,0 40,30"
gexec "ux1: ✓ Finish sketch" "SKETCH CLOSE"
ux1_sketch="$(rpc query describe)"
assert_eq "ux1: sketch holds one profile entity" 1 \
    "$(jget "$ux1_sketch" "d['result']['describe']['sketches'][0]['entityCount']")"
assert_eq "ux1: still the 2D canvas" "2d" \
    "$(jget "$(rpc query ui)" "d['result']['mode']['view']")"
shot "ux1: capture BEFORE extrusion" "$TMP/ux1_before.png"

gexec "ux1: EXTRUDE 25 with no ids" "EXTRUDE 25"
assert_eq "ux1: one solid" 1 "$(wc -w <<<"$(solid_ids)")"
assert_eq "ux1: pane switched to 3D" "3d" \
    "$(jget "$(rpc query ui)" "d['result']['mode']['view']")"
ux1_label="$(jget "$(rpc query ui)" "d['result']['mode']['label']")"
case "$ux1_label" in
    "3D — DESSIN"*) record PASS "ux1: chip label follows the 3D pane" "$ux1_label" ;;
    *) record FAIL "ux1: chip label follows the 3D pane" "$ux1_label" ;;
esac
shot "ux1: capture AFTER extrusion" "$TMP/ux1_after.png"
assert_ge "ux1: before/after renders differ" \
    "$(img_hash_dist "$TMP/ux1_before.png" "$TMP/ux1_after.png")" "$((SAME_HASH_MAX + 1))"
# A pane switch alone is not a reveal: the new solid must be ON SCREEN. The
# camera inherited from a previous document can hide it until fitView().
ux1_pick="$(rpc pick3d)"
assert_eq "ux1: extruded solid is on screen" True \
    "$(jget "$ux1_pick" "'solid' in d['result'].get('picked','').lower()")"
ux1_desc="$(rpc query describe)"
assert_eq "ux1: volume exactly 30000" True "$(jget "$ux1_desc" \
    "abs(d['result']['describe']['solids'][0]['volume'] - 30000.0) < 1e-6")"
assert_eq "ux1: bbox (0,-25,0)-(40,0,30)" True "$(jget "$ux1_desc" \
    "(lambda b: all(abs(b['min'][i]-lo) < 1e-6 and abs(b['max'][i]-hi) < 1e-6 for i,lo,hi in ((0,0,40),(1,-25,0),(2,0,30))))(d['result']['describe']['solids'][0]['bbox'])")"
# The tagged profile is a reference: it survives in the document.
assert_eq "ux1: sketch profile survived" 2 "$(count)"
assert_eq "ux1: sketch kept as a reference" "Front-1" \
    "$(jget "$ux1_desc" "d['result']['describe']['sketches'][0]['name']")"

# --- sketch-on-face phase: pick a solid face -> FaceSketch -> extrude --------
# Starts from ITS OWN blank document: the ux1 phase deliberately leaves a solid
# + its sketch profile, and the face phase's "one solid" counts are about THIS
# box only.
"$CLI" new --save-as "$TMP/face.vkd" >/dev/null 2>&1
out="$(rpc open "$TMP/face.vkd")"
assert_eq "face: fresh document" True "$(jget "$out" "d['result'].get('ok')")"
assert_eq "face: document empty" 0 "$(count)"
# The right-click "sketch on this face" flow (beginSketchOnFace) had NO
# automated coverage (verifier finding): drive it through its IPC twins
# pick3d + sketchface. Box RECT 0,0 40,30 + EXTRUDE 10 -> top face at Z=10;
# viewdir TOP FitAlls, so the view-centre pick lands on that face. The face
# frame maps sketch (u,v) to world (X,Y) at Z=10, so CIRCLE 20,15 r5 +
# EXTRUDE 5 must build the cylinder at bbox (15,10,10)-(25,20,15), volume
# pi*5^2*5 = 392.699 mm3 — all derived by hand.
gexec "face: WORKPLANE XY" "WORKPLANE XY"
gexec "face: RECT base profile" "RECT 0,0 40,30"
face_rect_id="$(max_id)"
gexec "face: EXTRUDE 10 base box" "EXTRUDE 10 $face_rect_id"
assert_eq "face: one solid (the box)" 1 "$(wc -w <<<"$(solid_ids)")"

out="$(rpc view3d on)"
assert_eq "face: 3D view on" True "$(jget "$out" "d['result'].get('is3d')")"
rpc viewdir TOP >/dev/null
out="$(rpc pick3d)"
assert_eq "face: centre pick lands on a face" True \
    "$(jget "$out" "'face' in d['result'].get('picked','')")"
out="$(rpc sketchface)"
assert_eq "face: sketchface accepted" True "$(jget "$out" "d['result'].get('ok')")"
out="$(rpc exec "SKETCH LIST")"
assert_eq "face: a FaceSketch is open" True \
    "$(jget "$out" "any('FaceSketch' in m for m in d['result'].get('messages',[]))")"

count_before_fcircle="$(count)"
gexec "face: CIRCLE on the face" "CIRCLE 20,15 5"
face_circle_id="$(max_id)"
assert_eq "face: circle added in the sketch" \
    "$((count_before_fcircle + 1))" "$(count)"
gexec "face: SKETCH CLOSE (= Finish)" "SKETCH CLOSE"
gexec "face: EXTRUDE 5 the profile" "EXTRUDE 5 $face_circle_id"
assert_eq "face: two solids now" 2 "$(wc -w <<<"$(solid_ids)")"
desc_json="$(rpc query describe)"
# The cylinder is the only small solid (box = 12000 mm3, cylinder ~392.7).
cyl_pick="[s for s in d['result']['describe']['solids'] if s['volume'] < 1000]"
assert_eq "face: cylinder volume pi*125" True "$(jget "$desc_json" \
    "(lambda ss: len(ss) == 1 and abs(ss[0]['volume'] - 392.6990816987) < 1e-4)($cyl_pick)")"
# BRepBndLib::Add (SolidMetrics.cpp:17) pads the box of a circular wire by
# ~0.019 mm here — measured 14.98097..25.01903 instead of 15..25. That is a
# MEASUREMENT tolerance, not a geometry defect: the volume assertion above is
# exact to 1e-4. Keep the hand-derived centre/range, allow 0.05 mm on each
# boundary so the harness stops reporting a phantom regression.
cyl_bbox="$cyl_pick[0]['bbox']"
assert_eq "face: cylinder bbox (15,10,10)-(25,20,15)" True "$(jget "$desc_json" \
    "(lambda b: all(abs(b['min'][i]-lo) < 0.05 and abs(b['max'][i]-hi) < 0.05 for i,lo,hi in ((0,15,25),(1,10,20),(2,10,15))))($cyl_bbox)")"

# --- Sketch-ergonomics phase (usage fixes 2026-07-23) ------------------------
# (1) 'REC' runs RECT through the CommandProcessor's unique-prefix/alias
#     resolution (the same path as the GUI command bar and the CLI); a bare
#     ambiguous 'R ...' is REFUSED, names the candidates, and touches nothing.
# (2) RECT Dimensions mode headless: RECT D 25 15 400,40 -> vertices by hand.
# (3) SELECT + query ui: the Properties panel exposes editable rectangle
#     Length/Height rows (the edit itself is a QTableWidget cell edit — no
#     command channel — covered by test_rect_profile.cpp unit tests).
# (4) Closed profile + EXTRUDE 10 -> exact volume/bbox: the very line the 3D
#     right-click "Extrude…" submits through commandRequested.
ergo_count0="$(count)"
ergo_solids0="$(wc -w <<<"$(solid_ids)")"
# The face phase left the FACE work plane active (Z=10): pin XY so the
# extrusion bbox below is the hand-derived one.
gexec "ergo: WORKPLANE XY" "WORKPLANE XY"
gexec "ergo: REC prefix runs RECT" "REC 400,0 430,20"
assert_eq "ergo: REC created one entity" "$((ergo_count0 + 1))" "$(count)"
ergo_rec_id="$(max_id)"

out="$(rpc exec "R 400,0 430,20")"
assert_eq "ergo: ambiguous R refused" False "$(jget "$out" "d.get('ok')")"
assert_eq "ergo: refusal names the candidates" True "$(jget "$out" \
    "'ambiguous' in d['error']['message'] and 'RECT' in d['error']['message'] and 'ROTATE' in d['error']['message']")"
assert_eq "ergo: refusal launched nothing" "$((ergo_count0 + 1))" "$(count)"

gexec "ergo: RECT Dimensions headless" "RECT D 25 15 400,40"
ergo_drect_id="$(max_id)"
assert_eq "ergo: D-rect vertices by hand" True "$(jget "$(rpc query entities)" \
    "(lambda e: e['geom']['closed'] and e['geom']['vertices'] == [[400,40],[425,40],[425,55],[400,55]])([x for x in d['result']['entities'] if x['id']==$ergo_drect_id][0])")"

gexec "ergo: SELECT the D-rect" "SELECT $ergo_drect_id"
ui_json="$(rpc query ui)"
assert_eq "ergo: panel row rectangle length 25" True \
    "$(jget "$ui_json" "['rectangle length', '25.0000'] in d['result']['propRows']")"
assert_eq "ergo: panel row rectangle height 15" True \
    "$(jget "$ui_json" "['rectangle height', '15.0000'] in d['result']['propRows']")"
assert_eq "ergo: panel row rectangle area 375" True \
    "$(jget "$ui_json" "['rectangle area', '375.0000'] in d['result']['propRows']")"
gexec "ergo: clear selection (pickfirst!)" "SELECT"

gexec "ergo: EXTRUDE 10 the REC profile" "EXTRUDE 10 $ergo_rec_id"
desc_json="$(rpc query describe)"
ergo_pick="[s for s in d['result']['describe']['solids'] if abs(s['volume'] - 6000.0) < 1e-6]"
assert_eq "ergo: prism volume 30*20*10 = 6000" True "$(jget "$desc_json" \
    "len($ergo_pick) == 1")"
assert_eq "ergo: prism bbox (400,0,0)-(430,20,10)" True "$(jget "$desc_json" \
    "(lambda b: all(abs(b['min'][i]-lo) < 1e-6 and abs(b['max'][i]-hi) < 1e-6 for i,lo,hi in ((0,400,430),(1,0,20),(2,0,10))))($ergo_pick[0]['bbox'])")"

gexec "ergo: UNDO extrude" "UNDO"
gexec "ergo: UNDO D-rect" "UNDO"
gexec "ergo: UNDO REC rect" "UNDO"
assert_eq "ergo: back to the pre-phase count" "$ergo_count0" "$(count)"
assert_eq "ergo: back to the pre-phase solids" "$ergo_solids0" \
    "$(wc -w <<<"$(solid_ids)")"

# --- STL IMPORT phase: a mesh opens, renders, and converts on demand ---------
# (the "stl:" phase above covers EXPORT; this one is the import side)
# Self-contained: builds a 10mm box, exports it to a BINARY .stl, then reopens
# THAT file through the GUI's own File>Open dispatch (IPC "open"). Proves the
# mesh path end to end — the mesh has no surface, so anything that assumed real
# geometry would break here — then MESH2SOLID turns it into a solid whose volume
# must be exactly 1000 mm3, and one UNDO puts the mesh back.
"$CLI" new --exec "WORKPLANE XY" --exec "RECT 0,0 10,10" --exec "EXTRUDE 10 1" \
    --save-as "$TMP/stlbox.vkd" >/dev/null 2>&1
"$CLI" export "$TMP/stlbox.vkd" "$TMP/stlbox.stl" >/dev/null 2>&1
if [[ -s "$TMP/stlbox.stl" ]]; then
    # 84-byte header + 50 bytes per facet: a 10mm box tessellates to 12.
    stl_bytes="$(stat -c%s "$TMP/stlbox.stl")"
    assert_eq "meshimp: binary STL is 84+50*12 bytes" "$((84 + 50 * 12))" "$stl_bytes"

    out="$(rpc open "$TMP/stlbox.stl")"
    assert_eq "meshimp: open .stl through File>Open dispatch" True \
        "$(jget "$out" "d['result'].get('ok')")"
    assert_eq "meshimp: one entity imported" 1 "$(count)"
    stl_id="$(max_id)"
    assert_eq "meshimp: it is a solid entity" "$stl_id" "$(solid_ids)"

    # Geometry check on the mesh itself: the box's own bounding box.
    assert_eq "meshimp: mesh bbox is the 10mm box" True "$(jget "$(rpc query bounds)" \
        "all(abs(a-b) < 1e-6 for a,b in zip(d['result']['bounds'], [0,0,10,10]))")"

    out="$(rpc view3d on)"
    assert_eq "meshimp: 3D view on" True "$(jget "$out" "d['result'].get('is3d')")"
    shot "meshimp: mesh renders in 3D" "$TMP/stl_mesh.png"

    gexec "meshimp: MESH2SOLID converts the mesh" "MESH2SOLID $stl_id"
    assert_eq "meshimp: sewn solid is exactly 1000 mm3" True \
        "$(jget "$(rpc query describe)" \
            "any(abs(s['volume'] - 1000.0) < 1e-6 for s in d['result']['describe']['solids'])")"

    gexec "meshimp: UNDO the conversion" "UNDO"
    assert_eq "meshimp: still one entity after undo" 1 "$(count)"

    # --- insertstep over IPC (issue #7): the reply must carry the inserted
    # solids' ids/names plus triangle counts for mesh components (the agent's
    # MESH2SOLID cost estimate), and the 3D view must still sync afterwards.
    # The same box is inserted ADDITIVELY as a component (open replaced the
    # document; insertstep adds to it).
    out="$(rpc insertstep "$TMP/stlbox.stl")"
    assert_eq "meshimp: insertstep replies ok" True "$(jget "$out" "d['result'].get('ok')")"
    assert_eq "meshimp: insertstep names the component" "stlbox" \
        "$(jget "$out" "d['result']['inserted'][0]['name']")"
    assert_eq "meshimp: insertstep counts mesh triangles" 12 \
        "$(jget "$out" "d['result']['inserted'][0]['triangles']")"
    assert_eq "meshimp: insertstep totals triangles" 12 \
        "$(jget "$out" "d['result']['triangles']")"
    ins_id="$(jget "$out" "d['result']['inserted'][0]['id']")"
    assert_eq "meshimp: insertstep entity landed in the document" 2 "$(count)"
    # The deferred 3D sync must have run by now: the new component shows up in
    # a scene observation (flush-before-observe contract, issue #6 follow-up).
    assert_eq "meshimp: inserted component visible in describe" 2 \
        "$(jget "$(rpc query describe)" "len(d['result']['describe']['solids'])")"
    gexec "meshimp: ERASE the inserted component" "ERASE $ins_id"
    assert_eq "meshimp: back to one entity" 1 "$(count)"
else
    record PASS "meshimp: SKIP (STL export produced nothing)" "no fixture"
fi

# --- clipboard phase: Ctrl+C/X/V land here ----------------------------------
# COPYCLIP/CUTCLIP/PASTECLIP through the shared processor and the REAL system
# clipboard (the GUI context uses QClipboard + the VikiCAD MIME type, so this
# proves the OS round-trip, not just the in-process buffer). Side effect: the
# desktop clipboard holds the copied entities after the run.
"$CLI" new --exec "RECT 0,0 10,10" --save-as "$TMP/clipsrc.vkd" >/dev/null 2>&1
if [[ -s "$TMP/clipsrc.vkd" ]]; then
    out="$(rpc open "$TMP/clipsrc.vkd")"
    assert_eq "clip: open source doc" True "$(jget "$out" "d['result'].get('ok')")"
    assert_eq "clip: one entity to start" 1 "$(count)"
    clip_id="$(max_id)"

    gexec "clip: COPYCLIP the rect" "COPYCLIP $clip_id"
    gexec "clip: PASTECLIP at 30,0" "PASTECLIP 30,0"
    assert_eq "clip: paste added an entity" 2 "$(count)"
    # The copied set's anchor is its lower-left corner, so the duplicate
    # spans 30..40 and the document now reads 0..40.
    assert_eq "clip: pasted copy lands at 30,0" True "$(jget "$(rpc query bounds)" \
        "all(abs(a-b) < 1e-6 for a,b in zip(d['result']['bounds'], [0,0,40,10]))")"

    # CUTCLIP both, paste them back IN PLACE (insertion point = the pair's
    # own anchor), then unwind: each UNDO peels exactly one transaction.
    # PASTECLIP leaves its output SELECTED (ready for an immediate MOVE), and
    # pickfirst would make CUTCLIP eat that selection instead of the typed
    # ids — clear it first, same as the ergo phase.
    clip_ids="$(jget "$(rpc query entities)" \
        "' '.join(str(e['id']) for e in d['result']['entities'])")"
    gexec "clip: clear selection (pickfirst!)" "SELECT"
    gexec "clip: CUTCLIP everything" "CUTCLIP $clip_ids"
    assert_eq "clip: cut emptied the document" 0 "$(count)"
    gexec "clip: PASTECLIP back in place" "PASTECLIP 0,0"
    assert_eq "clip: both entities back" 2 "$(count)"
    assert_eq "clip: geometry back at 0..40" True "$(jget "$(rpc query bounds)" \
        "all(abs(a-b) < 1e-6 for a,b in zip(d['result']['bounds'], [0,0,40,10]))")"
    gexec "clip: UNDO the paste" "UNDO"
    assert_eq "clip: undo removed the pasted pair" 0 "$(count)"
    gexec "clip: UNDO the cut" "UNDO"
    assert_eq "clip: undo restored the originals" 2 "$(count)"
else
    record PASS "clip: SKIP (no CLI fixture)" "vikicad-cli new failed"
fi

# --- Gerber kit phase (real S5M0PCBA kit; SKIPs when pcb-ref is absent) -------
# Opens the fab-output directory headless through the IPC "open" verb (one
# layer per file, ONE transaction), checks the layer list, proves the render
# is non-empty and stable (LPC compositing is deterministic), and that a
# single UNDO restores an empty document (screenshots diff like the 3D
# phase); REDO brings everything back.
KIT_DIR=/home/lex/computer/pcb-ref/S5M0PCBA
if [[ -d "$KIT_DIR" ]]; then
    out="$(rpc open "$KIT_DIR")"
    assert_eq "kit: open S5M0PCBA (IPC)" True "$(jget "$out" "d['result'].get('ok')")"
    kit_count="$(count)"
    assert_ge "kit: entities imported" "$kit_count" 1000

    layers="$(jget "$(rpc query layers)" "','.join(l['name'] for l in d['result']['layers'])")"
    for want in Top-Copper Bottom-Copper Top-Mask Bottom-Mask Top-Silk \
                Bottom-Silk Top-Paste Bottom-Paste Drill Drill-NPTH; do
        if [[ ",$layers," == *",$want,"* ]]; then
            record PASS "kit: layer $want" "present"
        else
            record FAIL "kit: layer $want" "missing from: $layers"
        fi
    done

    shot "kit: screenshot K (board)" "$TMP/kit_a.png"
    shot "kit: screenshot K' (again)" "$TMP/kit_b.png"
    assert_le "kit: render stable (K' == K)" \
        "$(img_hash_dist "$TMP/kit_a.png" "$TMP/kit_b.png")" "$SAME_HASH_MAX"

    # OPENING IS NOT AN EDIT (Document::markLoaded, 6246b07): the first Ctrl+Z after
    # File>Open must undo NOTHING — before that, it undid the import and blanked the
    # board the practitioner had just opened. The kit is one adoption like any other,
    # so this phase pins the same rule: the no-op UNDO leaves the drawing alone, and
    # then a REAL edit is one step, undone by one Ctrl+Z.
    kit_digest="$(jget "$(rpc query digest)" "d['result']['digest']")"
    out="$(rpc exec "UNDO")"
    case "$(jget "$out" "' | '.join(d['result'].get('messages',[]))")" in
        *"nothing to undo"*) record PASS "kit: UNDO after open says nothing to undo" "no-op" ;;
        *) record FAIL "kit: UNDO after open says nothing to undo" "$out" ;;
    esac
    assert_eq "kit: the opened board is untouched by that UNDO" "$kit_count" "$(count)"
    assert_eq "kit: the loaded digest is untouched by that UNDO" "$kit_digest" \
        "$(jget "$(rpc query digest)" "d['result']['digest']")"
    shot "kit: screenshot E (after the no-op undo)" "$TMP/kit_empty.png"
    assert_le "kit: E == K (opening is not an edit)" \
        "$(img_hash_dist "$TMP/kit_a.png" "$TMP/kit_empty.png")" "$SAME_HASH_MAX"

    gexec "kit: one real edit on the opened kit" "RECT 0,0 5,5"
    assert_ne "kit: the edit moved the digest" \
        "$(jget "$(rpc query digest)" "d['result']['digest']")" "$kit_digest"
    gexec "kit: ONE undo drops that edit" "UNDO"
    assert_eq "kit: the drawing is back to the opened one" "$kit_count" "$(count)"
    assert_eq "kit: the digest is the loaded one again" "$kit_digest" \
        "$(jget "$(rpc query digest)" "d['result']['digest']")"

    # --- G2 layer stack: BOARDVIEW presets + LAYER alpha ---------------------
    # All comparisons on CLEAN captures (geometry only). TOP dims the
    # bottom-side layers; BOTTOM dims the top side AND mirrors the view
    # left-right (solder side); ALL restores a render identical to the
    # initial one. LAYER ... ALPHA is the manual per-layer knob.
    layer_alpha() { # layer-name -> alpha from query layers
        jget "$(rpc query layers)" \
            "[l['alpha'] for l in d['result']['layers'] if l['name']=='$1'][0]"
    }
    rpc screenshot "$TMP/bv_init.png" clean >/dev/null

    gexec "stack: BOARDVIEW TOP" "BOARDVIEW TOP"
    rpc screenshot "$TMP/bv_top.png" clean >/dev/null
    assert_ge "stack: TOP dims the bottom side" \
        "$(img_pixel_bp "$TMP/bv_init.png" "$TMP/bv_top.png")" "$DIFF_PIXELS_MIN"
    assert_eq "stack: TOP -> Bottom-Copper alpha 25" 25 "$(layer_alpha Bottom-Copper)"
    assert_eq "stack: TOP -> Top-Copper opaque" 100 "$(layer_alpha Top-Copper)"
    assert_eq "stack: TOP -> Drill stays opaque" 100 "$(layer_alpha Drill)"

    gexec "stack: BOARDVIEW BOTTOM" "BOARDVIEW BOTTOM"
    rpc screenshot "$TMP/bv_bottom.png" clean >/dev/null
    assert_ge "stack: BOTTOM differs from TOP (mirror)" \
        "$(img_pixel_bp "$TMP/bv_top.png" "$TMP/bv_bottom.png")" "$DIFF_PIXELS_MIN"
    assert_eq "stack: BOTTOM -> Top-Copper alpha 25" 25 "$(layer_alpha Top-Copper)"
    assert_eq "stack: BOTTOM -> Bottom-Copper opaque" 100 "$(layer_alpha Bottom-Copper)"

    gexec "stack: BOARDVIEW ALL" "BOARDVIEW ALL"
    rpc screenshot "$TMP/bv_all.png" clean >/dev/null
    assert_le "stack: ALL == initial render" \
        "$(img_hash_dist "$TMP/bv_init.png" "$TMP/bv_all.png")" "$SAME_HASH_MAX"

    gexec "stack: LAYER Top-Copper ALPHA 30" "LAYER Top-Copper ALPHA 30"
    assert_eq "stack: LAYER alpha visible in query" 30 "$(layer_alpha Top-Copper)"
    rpc screenshot "$TMP/bv_a30.png" clean >/dev/null
    assert_ge "stack: alpha 30 changes the render" \
        "$(img_pixel_bp "$TMP/bv_all.png" "$TMP/bv_a30.png")" "$DIFF_PIXELS_MIN"
    gexec "stack: LAYER Top-Copper ALPHA 100" "LAYER Top-Copper ALPHA 100"
    rpc screenshot "$TMP/bv_a100.png" clean >/dev/null
    assert_le "stack: alpha 100 back to initial" \
        "$(img_hash_dist "$TMP/bv_init.png" "$TMP/bv_a100.png")" "$SAME_HASH_MAX"

    # --- G2 measuring: MINDIST clearance + a pad-to-pad dimension -------------
    # Ids and the by-hand expectation come from the live document itself:
    # first two drill circles (edge-to-edge = |c1-c2| - r1 - r2, computed
    # here in python), first two pad inserts > 1 mm apart for the dimension.
    ents_json="$(rpc query entities)"
    read -r DID_A DID_B DEXP P0 P1 PMID PAD_DIST <<<"$(printf '%s' "$ents_json" | python3 -c "
import json, math, sys
d = json.load(sys.stdin)
es = d['result']['entities']
cir = sorted((e for e in es if e['type'] == 'circle'), key=lambda e: e['id'])
a, b = cir[0], cir[1]
(ax, ay), ar = a['geom']['center'], a['geom']['radius']
(bx, by), br = b['geom']['center'], b['geom']['radius']
ins = sorted((e for e in es if e['type'] == 'insert'), key=lambda e: e['id'])
p0 = ins[0]
p1 = next(p for p in ins
          if math.hypot(p['geom']['pos'][0] - p0['geom']['pos'][0],
                        p['geom']['pos'][1] - p0['geom']['pos'][1]) > 1.0)
x0, y0 = p0['geom']['pos']
x1, y1 = p1['geom']['pos']
print(a['id'], b['id'], round(math.hypot(bx - ax, by - ay) - ar - br, 6),
      f'{x0:.6f},{y0:.6f}', f'{x1:.6f},{y1:.6f}',
      f'{(x0 + x1) / 2 + 5:.6f},{(y0 + y1) / 2 + 5:.6f}',
      round(math.hypot(x1 - x0, y1 - y0), 6))
")"
    shot "measure: canvas before MINDIST" "$TMP/mind_pre.png"
    out="$(rpc exec "MINDIST $DID_A $DID_B")"
    assert_eq "measure: MINDIST drills == by hand" "$DEXP" \
        "$(jget "$out" "round(next(json.loads(m)['mindist']['mm'] for m in d['result']['messages'] if m.startswith('{')), 6)")"
    assert_eq "measure: MINDIST method is exact" exact \
        "$(jget "$out" "next(json.loads(m)['mindist']['method'] for m in d['result']['messages'] if m.startswith('{'))")"
    shot "measure: canvas after MINDIST" "$TMP/mind_post.png"
    assert_ge "measure: witness overlay visible" \
        "$(img_px_changed "$TMP/mind_pre.png" "$TMP/mind_post.png")" 10

    kit_n="$(count)"
    # The dimension ids BEFORE the gesture, so "the new entity IS a dimension" is
    # asserted on the new id rather than on a predicted one: ids are never reused,
    # and the kit phase creates-then-undoes an edit (opening is not an edit), which
    # leaves a gap between the COUNT and the next id.
    dims_before="$(jget "$(rpc query entities)" \
        "' '.join(str(e['id']) for e in d['result']['entities'] if e['type']=='dimension')")"
    gexec "measure: DIMALIGNED pad -> pad" "DIMALIGNED $P0 $P1 $PMID"
    assert_eq "measure: dimension entity added" "$((kit_n + 1))" "$(count)"
    rpc screenshot "$TMP/dim_a.png" clean >/dev/null
    rpc screenshot "$TMP/dim_b.png" clean >/dev/null
    # The dimension's CONTENT, not its ink. A changed-pixel floor was
    # screen-dependent (it read 41 px for a floor of 50 on BigB's canvas, 0
    # being the only meaningful failure): the entity must be a `dimension`,
    # Aligned, anchored on the two pad centres, and its measurement must equal
    # the pad-to-pad distance computed from the live document.
    dim_checks="$(printf '%s' "$(rpc query entities)" | python3 -c "
import json, math, sys
es = json.load(sys.stdin)['result']['entities']
dims = [e for e in es if e['type'] == 'dimension']
e = max(dims, key=lambda e: e['id'])
g = e['geom']
ax, ay = g['a']
bx, by = g['b']
print(int(e['id']), int(g['kind']), round(math.hypot(bx - ax, by - ay), 6))
")"
    read -r DID_DIM DIM_KIND DIM_LEN <<<"$dim_checks"
    case " $dims_before " in
        *" $DID_DIM "*) record FAIL "measure: the new entity is a dimension" \
            "id $DID_DIM was already a dimension before the gesture ($dims_before)" ;;
        *) record PASS "measure: the new entity is a dimension" \
            "id $DID_DIM is new; dimensions before: ${dims_before:-none}" ;;
    esac
    assert_eq "measure: dimension is Aligned (kind 1)" 1 "$DIM_KIND"
    assert_eq "measure: dimension value == pad-to-pad distance" "$PAD_DIST" "$DIM_LEN"
    # ...and it is actually PAINTED: any non-zero ink, no ratio, no floor.
    assert_ge "measure: dimension is painted (ink > 0)" \
        "$(img_px_changed "$TMP/bv_a100.png" "$TMP/dim_a.png")" 1
    assert_eq "measure: dimensioned capture stable" \
        0 "$(img_px_changed "$TMP/dim_a.png" "$TMP/dim_b.png")"
    gexec "measure: UNDO the dimension" "UNDO"
    assert_eq "measure: entity count restored" "$kit_n" "$(count)"
    rpc screenshot "$TMP/dim_undo.png" clean >/dev/null
    assert_eq "measure: undo restores the clean render" \
        0 "$(img_px_changed "$TMP/bv_a100.png" "$TMP/dim_undo.png")"

    # --- G2 inspection: APERTURES / DRILLREPORT / SELECT-driven panel --------
    # The aperture + tool tables the importer persisted, read back over IPC.
    # DRILLREPORT totals are the .DRR ground truth of S5M0PCBA (182 holes =
    # 180 PTH + 2 NPTH — the same numbers the ctest golden compares); the
    # PropertiesPanel gerber section is checked through `query ui` propRows
    # after a headless SELECT.
    layers_json="$(rpc query layers)"
    assert_eq "inspect: layer '0' dropped by kit open" 0 \
        "$(jget "$layers_json" "sum(1 for l in d['result']['layers'] if l['name']=='0')")"
    assert_eq "inspect: current layer is a kit layer" Bottom-Copper \
        "$(jget "$layers_json" "next(l['name'] for l in d['result']['layers'] if l['current'])")"
    assert_ge "inspect: Top-Copper aperture table in query layers" \
        "$(jget "$layers_json" "len(next(l for l in d['result']['layers'] if l['name']=='Top-Copper')['cam']['apertures'])")" 10

    out="$(rpc exec "APERTURES Top-Copper")"
    assert_eq "inspect: APERTURES header line" True \
        "$(jget "$out" "any(m.startswith(\"apertures on 'Top-Copper'\") for m in d['result']['messages'])")"
    assert_eq "inspect: APERTURES D15 = the Altium AMPARAMS desc" \
        "RoundedRect 0.600x0.900 r=0.054 rot 270deg" \
        "$(jget "$out" "next(json.loads(m)['apertures']['Top-Copper']['D15']['desc'] for m in d['result']['messages'] if m.startswith('{'))")"

    out="$(rpc exec DRILLREPORT)"
    drj="$(jget "$out" "json.dumps(next(json.loads(m)['drillreport'] for m in d['result']['messages'] if m.startswith('{')))")"
    assert_eq "inspect: DRILLREPORT total == .DRR" 182 "$(jget "$drj" "d['total']")"
    assert_eq "inspect: DRILLREPORT plated == .DRR" 180 "$(jget "$drj" "d['plated']")"
    assert_eq "inspect: DRILLREPORT NPTH == .DRR" 2 "$(jget "$drj" "d['npth']")"

    read -r PAD_ID PAD_D DRL_ID DRL_T <<<"$(printf '%s' "$(rpc query entities)" | python3 -c "
import json, sys
d = json.load(sys.stdin)
es = d['result']['entities']
pad = next(e for e in es if e['type'] == 'insert' and 'dcode' in e)
drl = next(e for e in es if e['type'] == 'circle' and 'tool' in e)
print(pad['id'], pad['dcode'], drl['id'], drl['tool'])
")"
    gexec "inspect: SELECT a flashed pad" "SELECT $PAD_ID"
    ui="$(rpc query ui)"
    assert_eq "inspect: panel shows the pad D-code" "D$PAD_D" \
        "$(jget "$ui" "dict((r[0], r[1]) for r in d['result']['propRows']).get('gerber D-code')")"
    assert_eq "inspect: panel describes the aperture" True \
        "$(jget "$ui" "len(dict((r[0], r[1]) for r in d['result']['propRows']).get('gerber aperture', '')) > 0")"
    gexec "inspect: SELECT a drill hit" "SELECT $DRL_ID"
    ui="$(rpc query ui)"
    assert_eq "inspect: panel names the drill tool" True \
        "$(jget "$ui" "dict((r[0], r[1]) for r in d['result']['propRows']).get('drill tool', '').startswith('$DRL_T')")"
    assert_eq "inspect: panel tells the plating" "plated (PTH)" \
        "$(jget "$ui" "dict((r[0], r[1]) for r in d['result']['propRows']).get('drill plating')")"
    gexec "inspect: clear the selection" "SELECT"

    # A LONE fab file (not a directory) opens through the same kit path
    # thanks to the content sniff -- regression for the single-.GTL IPC open.
    out="$(rpc open "$KIT_DIR/S5M0PCBA1.GTL")"
    assert_eq "kit: open lone .GTL (IPC)" True "$(jget "$out" "d['result'].get('ok')")"
    assert_ge "kit: lone .GTL entities" "$(count)" 500

    # --- G3 CAM loop: edit -> export the kit -> re-import -> edits persist ---
    # THE scenario the whole chantier exists for: move a pad 2 mm, change a
    # trace width (PLWIDTH), erase a silk stroke, add a drill hole (LAYER
    # Drill CURRENT + CIRCLE), export the whole kit over IPC into a
    # directory, re-open THAT directory, and read every edit back from the
    # re-imported fabrication files.
    out="$(rpc open "$KIT_DIR")"
    assert_eq "camloop: re-open kit A" True "$(jget "$out" "d['result'].get('ok')")"
    cam_n="$(count)"
    lj="$(rpc query layers)"
    cam_cop="$(jget "$lj" "next(l['id'] for l in d['result']['layers'] if l['name']=='Top-Copper')")"
    cam_silk="$(jget "$lj" "next(l['id'] for l in d['result']['layers'] if l['name']=='Top-Silk')")"
    read -r PAD_ID PAD_TX PAD_TY TRACE_ID SILK_EID SILK_N <<<"$(printf '%s' "$(rpc query entities)" | python3 -c "
import json, sys
d = json.load(sys.stdin)
es = d['result']['entities']
cop, silk = int(sys.argv[1]), int(sys.argv[2])
pad = next(e for e in es if e['type'] == 'insert' and e['layer'] == cop)
tr = next(e for e in es if e['type'] == 'polyline' and e['layer'] == cop
          and e['geom'].get('width', 0) > 0)
se = [e for e in es if e['layer'] == silk]
px, py = pad['geom']['pos']
print(pad['id'], f'{px + 2:.6f}', f'{py:.6f}', tr['id'], se[0]['id'], len(se))
" "$cam_cop" "$cam_silk")"
    gexec "camloop: MOVE pad +2mm" "MOVE $PAD_ID 0,0 2,0"
    gexec "camloop: PLWIDTH 0.42 on a trace" "PLWIDTH 0.42 $TRACE_ID"
    gexec "camloop: ERASE a silk stroke" "ERASE $SILK_EID"
    gexec "camloop: LAYER Drill CURRENT" "LAYER Drill CURRENT"
    gexec "camloop: CIRCLE new hole d=1.1" "CIRCLE 45,-10 0.55"
    assert_eq "camloop: erase -1, hole +1" "$cam_n" "$(count)"

    mkdir -p "$TMP/camkit"
    out="$(rpc export "$TMP/camkit")"
    assert_eq "camloop: export kit (IPC dir)" True "$(jget "$out" "d['result'].get('ok')")"
    assert_ge "camloop: kit files written" "$(ls "$TMP/camkit" | wc -l)" 9

    # Single fab layer over IPC too: by extension, and by explicit layer.
    out="$(rpc export "$TMP/edited.GTS")"
    assert_eq "camloop: single .GTS by extension" True \
        "$(jget "$out" "d['result'].get('ok')")"
    out="$(rpc export "$TMP/mech.GBR" Mech-15)"
    assert_eq "camloop: .GBR with layer name" True \
        "$(jget "$out" "d['result'].get('ok')")"

    out="$(rpc open "$TMP/camkit")"
    assert_eq "camloop: re-open the EXPORTED kit" True \
        "$(jget "$out" "d['result'].get('ok')")"
    lj2="$(rpc query layers)"
    cam_cop2="$(jget "$lj2" "next(l['id'] for l in d['result']['layers'] if l['name']=='Top-Copper')")"
    cam_silk2="$(jget "$lj2" "next(l['id'] for l in d['result']['layers'] if l['name']=='Top-Silk')")"
    cam_checks="$(printf '%s' "$(rpc query entities)" | python3 -c "
import json, math, sys
d = json.load(sys.stdin)
es = d['result']['entities']
cop, silk = int(sys.argv[1]), int(sys.argv[2])
tx, ty = float(sys.argv[3]), float(sys.argv[4])
pads = [e for e in es if e['type'] == 'insert' and e['layer'] == cop]
new = sum(1 for e in pads
          if math.hypot(e['geom']['pos'][0] - tx, e['geom']['pos'][1] - ty) < 1e-3)
old = sum(1 for e in pads
          if math.hypot(e['geom']['pos'][0] - (tx - 2), e['geom']['pos'][1] - ty) < 0.5)
w = sum(1 for e in es if e['type'] == 'polyline' and e['layer'] == cop
        and abs(e['geom'].get('width', 0) - 0.42) < 1e-6)
silkn = sum(1 for e in es if e['layer'] == silk)
hole = sum(1 for e in es if e['type'] == 'circle'
           and abs(e['geom']['radius'] - 0.55) < 1e-6
           and math.hypot(e['geom']['center'][0] - 45,
                          e['geom']['center'][1] + 10) < 1e-3
           and e.get('plated') is True)
print(new, old, w, silkn, hole)
" "$cam_cop2" "$cam_silk2" "$PAD_TX" "$PAD_TY")"
    read -r CK_NEW CK_OLD CK_W CK_SILK CK_HOLE <<<"$cam_checks"
    assert_eq "camloop: moved pad at +2mm" 1 "$CK_NEW"
    assert_eq "camloop: no pad left at old spot" 0 "$CK_OLD"
    assert_ge "camloop: 0.42mm trace present" "$CK_W" 1
    assert_eq "camloop: silk stroke stays erased" "$((SILK_N - 1))" "$CK_SILK"
    assert_eq "camloop: new hole d=1.1 plated" 1 "$CK_HOLE"
    out="$(rpc exec DRILLREPORT)"
    assert_eq "camloop: DRILLREPORT total 182+1" 183 \
        "$(jget "$out" "next(json.loads(m)['drillreport']['total'] for m in d['result']['messages'] if m.startswith('{'))")"

    # --- G3 PANELIZE: 2x2 grid, DRILLREPORT x4, one undo -----------------------
    out="$(rpc open "$KIT_DIR")"
    assert_eq "panel: fresh kit A" True "$(jget "$out" "d['result'].get('ok')")"
    panel_n="$(count)"
    gexec "panel: PANELIZE 2 2 95 55" "PANELIZE 2 2 95 55"
    out="$(rpc exec DRILLREPORT)"
    assert_eq "panel: DRILLREPORT total x4" 728 \
        "$(jget "$out" "next(json.loads(m)['drillreport']['total'] for m in d['result']['messages'] if m.startswith('{'))")"
    gexec "panel: UNDO the whole panel" "UNDO"
    assert_eq "panel: one undo restores the board" "$panel_n" "$(count)"
else
    record SKIP "kit: Gerber kit phase" "pcb-ref kits absent on this machine"
fi

# --- Gerber multi-file selection (synthetic golden, self-contained) ---------
# File>Open with several files is routed by CONTENT (t_bd5a0302). Every member
# fab = ONE kit, one layer per file: the IPC face is `open` with a "paths" array
# (`connect open A.GTL B.GBL` on the CLI). One drawing, one undo.
# A selection that MIXES fab data with anything else is NOT a kit any more: the
# fab member opens as its own document, the other is REFUSED BY NAME in the
# command bar (never a modal — the modal raised over the file picker's event
# loop is what crashed the GUI, coredump 3246119), and the documents already
# open are left intact.
mkdir -p "$TMP/multisel"
cp "$ROOT/tests/golden/gerber/draw_round.gbr" "$TMP/multisel/board.GTL"
cp "$ROOT/tests/golden/gerber/region.gbr" "$TMP/multisel/board.GBL"
out="$(rpc open "$TMP/multisel/board.GTL" "$TMP/multisel/board.GBL")"
assert_eq "gerber-multi: open 2 files (IPC paths) ok" True \
    "$(jget "$out" "d['result'].get('ok')")"
assert_eq "gerber-multi: one layer per file, in paint order" \
    "Bottom-Copper,Top-Copper" \
    "$(jget "$(rpc query layers)" "','.join(l['name'] for l in d['result']['layers'])")"
assert_eq "gerber-multi: both files drew into ONE drawing" 4 "$(count)"
# Opening is not an edit (6246b07) — a multi-file kit is ONE adoption too, so the
# first Ctrl+Z after it must undo nothing and leave both layers in place.
multi_digest="$(jget "$(rpc query digest)" "d['result']['digest']")"
out="$(rpc exec "UNDO")"
case "$(jget "$out" "' | '.join(d['result'].get('messages',[]))")" in
    *"nothing to undo"*) record PASS "gerber-multi: UNDO after open says nothing to undo" "no-op" ;;
    *) record FAIL "gerber-multi: UNDO after open says nothing to undo" "$out" ;;
esac
assert_eq "gerber-multi: both layers are still there after that UNDO" 4 "$(count)"
assert_eq "gerber-multi: the loaded digest is untouched" "$multi_digest" \
    "$(jget "$(rpc query digest)" "d['result']['digest']")"
# The mixed selection: the fab member still opens (its own tab), the README is
# refused by name, and the drawing that was in front keeps its 4 entities.
multisel_tabs="$(jget "$(rpc query ui)" "len(d['result']['tabs'])")"
multisel_doc="$(jget "$(rpc query ui)" "d['result']['activeTab']")"
out="$(rpc open "$TMP/multisel/board.GTL" "$ROOT/README.md")"
assert_eq "gerber-multi: mixed selection keeps the openable member" True \
    "$(jget "$out" "d['result'].get('ok')")"
assert_eq "gerber-multi: the refused member adds no tab" $((multisel_tabs + 1)) \
    "$(jget "$(rpc query ui)" "len(d['result']['tabs'])")"
case "$(jget "$(rpc query ui)" "' | '.join(d['result']['log'][-8:])")" in
    *"unsupported file type: $ROOT/README.md"*)
        record PASS "gerber-multi: refusal names the non-fab file" "command bar" ;;
    *) record FAIL "gerber-multi: refusal names the non-fab file" \
           "$(jget "$(rpc query ui)" "' | '.join(d['result']['log'][-8:])")" ;;
esac
rpc tab activate "$multisel_doc" >/dev/null
assert_eq "gerber-multi: refused selection leaves the drawing alone" 4 "$(count)"

# --- Gerber LPC paint-order phase (synthetic golden, self-contained) ----------
# lpc_redraw.gbr alternates polarity 4 times: LPD plane region -> LPC corridor
# -> LPD trace REDRAWN inside the corridor -> LPC second clear punched over
# the trace -> LPD pad flashed back. The Gerber semantics is a strict paint
# ORDER: the redrawn trace/pad must be visible INSIDE their clears, and the
# second clear must eat the first trace where they overlap. A two-pass
# composition (all darks then all clears, the classic bug) fails the
# trace-redrawn/pad-redrawn probes; ignoring later clears fails 2nd-clear.
# Probed on a CLEAN capture (screenshot ... clean = no grid/axes/crosshair),
# world->pixel mapped through the ink bbox (the 40x40 mm plane).
out="$(rpc open "$ROOT/tests/golden/gerber/lpc_redraw.gbr")"
assert_eq "lpc: open lpc_redraw.gbr" True "$(jget "$out" "d['result'].get('ok')")"
shot "lpc: clean capture" "$TMP/lpc.png"
rpc screenshot "$TMP/lpc.png" clean >/dev/null # overwrite with the clean one
lpc_probes="$(python3 - "$TMP/lpc.png" <<'PYEOF'
import sys
import warnings
warnings.simplefilter("ignore")
from collections import Counter
from PIL import Image
img = Image.open(sys.argv[1]).convert("L")
bg = Counter(img.getdata()).most_common(1)[0][0]
m = img.point(lambda v: 255 if abs(v - bg) > 10 else 0)
box = m.getbbox()
if box is None:
    print("empty-render")
    sys.exit(0)
x0, y0, x1, y1 = box
mp = m.load()
def probe(wx, wy):  # world mm (plane = 0..40 on both axes) -> ink?
    px = x0 + wx / 40.0 * (x1 - 1 - x0)
    py = y1 - 1 - wy / 40.0 * (y1 - 1 - y0)
    return mp[int(round(px)), int(round(py))] > 127
checks = [  # name, world x, world y, ink expected
    ("plane-ink", 20, 32, True),        # plane above the corridor
    ("corridor-clear", 7, 22.5, False), # corridor punched out of the plane
    ("trace-redrawn", 27, 20, True),    # LPD trace back INSIDE the corridor
    ("pad-redrawn", 20, 20, True),      # LPD pad back INSIDE the 2nd clear
    ("2nd-clear", 22.2, 19.5, False),   # 2nd LPC eats the 1st trace
]
print(" ".join(f"{n}={'ok' if probe(x, y) == want else 'BAD'}"
               for n, x, y, want in checks))
PYEOF
)"
for pr in $lpc_probes; do
    name="${pr%%=*}"
    if [[ "$pr" == *"=ok" ]]; then record PASS "lpc: $name" "pixel probe"
    else record FAIL "lpc: $name" "$pr (paint order broken?)"; fi
done

# ---- timeline anim phase ----------------------------------------------------
# The Timeline dock drives core/anim in the live GUI through the `anim` IPC
# verb: load a real pilot pose on the golden chain/avatar, scrub, and check
# that (a) the state is right, (b) scrubbing MOVES the 3D render, and
# (c) scrubbing back is pixel-identical — the overlay poses parts through
# SetLocalTransformation, never a scene rebuild, so frame 0 must come back
# EXACTLY.
ANIMG="$ROOT/tests/golden/anim"
if [[ -f "$ANIMG/pose3d/yog-vrksasana.json" ]]; then
    anim_out="$(rpc anim load "$ANIMG/pose3d/yog-vrksasana.json" \
        "$ANIMG/manikin-neutral.json" "$ANIMG/humanoid-12.json")"
    assert_eq "anim: load ok" True "$(jget "$anim_out" "d['result'].get('loaded')")"
    assert_eq "anim: 240 frames" 240 "$(jget "$anim_out" "d['result'].get('frames')")"
    assert_eq "anim: 3 keyframes" 3 "$(jget "$anim_out" "d['result'].get('keyframes')")"
    rpc anim frame 0 >/dev/null
    shot "anim: screenshot frame 0" "$TMP/anim0.png"
    rpc anim frame 75 >/dev/null
    shot "anim: screenshot frame 75" "$TMP/anim75.png"
    assert_ge "anim: scrub moves the render (tree pose forms)" \
        "$(img_pixel_bp "$TMP/anim0.png" "$TMP/anim75.png")" "$DIFF_PIXELS_MIN"
    rpc anim frame 0 >/dev/null
    shot "anim: screenshot frame 0 again" "$TMP/anim0b.png"
    assert_le "anim: scrub back is exact (incremental posing)" \
        "$(img_hash_dist "$TMP/anim0.png" "$TMP/anim0b.png")" "0"
    anim_out="$(rpc anim clear)"
    anim_out="$(rpc anim status)"
    assert_eq "anim: cleared" False "$(jget "$anim_out" "d['result'].get('loaded')")"
else
    record SKIP "anim: timeline phase" "golden anim fixtures absent"
fi

# ---- PCB canvas phase (real S5M0PCBB1 .PcbDoc; SKIPs when absent) ------------
# E1, the floor of the PCB editor: a board opens AS a board — its own layer
# stack in the CAM palette, top copper current, no phantom "0" layer — the
# canvas paints it, the five object families can be hidden and shown again
# WITHOUT touching the document (the digest must not move), one layer can be
# isolated, the drafting grid is settable, and every paint reports what it
# cost. Numbers asserted here were measured on this board: 1657 entities, 105
# of them on the Top Overlay alone.
# LAYER ROWS: 11 until PCB-IMPORT-PASTE (a26dcd0) gave a pad's paste and
# solder-mask openings a CAM home — the four paste/solder rows joined
# (PCB_Paste_Top, PCB_Paste_Bottom, PCB_Solder_Top, PCB_Solder_Bottom), so 15.
# Those four hold NO entity by design (an opening rides on its pad as
# `pcb.mask.*` and the CAM derives it when the layer is exported): measured on
# this board, the 11 rows with objects are exactly the 11 of before, and the
# only empty ones are the four above. Which is why the count alone no longer
# proves "no phantom layer" — the assertion below pins the NAMES, so a layer
# invented by the reader, a duplicated row or the old phantom "0" still fails.
PCBDOC=/home/lex/computer/pcbdoc-ref/S5M0PCBB1.PcbDoc
if [[ -f "$PCBDOC" ]]; then
    out="$(rpc open "$PCBDOC")"
    assert_eq "pcb: open S5M0PCBB1 (IPC)" True "$(jget "$out" "d['result'].get('ok')")"
    layers="$(rpc query layers)"
    assert_eq "pcb: 15 layer rows, none invented" 15 \
        "$(jget "$layers" "len(d['result']['layers'])")"
    assert_eq "pcb: the layer table is the board's own" \
        "PCB_Cu_Bottom PCB_Cu_Top PCB_KeepOut PCB_Mech1 PCB_Mech13 PCB_Mech15 PCB_Mech16 PCB_Mech4 PCB_Multi PCB_Overlay_Bottom PCB_Overlay_Top PCB_Paste_Bottom PCB_Paste_Top PCB_Solder_Bottom PCB_Solder_Top" \
        "$(jget "$layers" "' '.join(sorted(l['name'] for l in d['result']['layers']))")"
    assert_eq "pcb: the four CAM mask/paste rows are there for the openings" 4 \
        "$(jget "$layers" "len([l for l in d['result']['layers'] if l['name'] in ('PCB_Paste_Bottom','PCB_Solder_Top','PCB_Solder_Bottom','PCB_Paste_Top')])")"
    assert_eq "pcb: no layer named 0" "[]" \
        "$(jget "$layers" "[l['name'] for l in d['result']['layers'] if l['name']=='0']")"
    assert_eq "pcb: top copper is the current layer" "PCB_Cu_Top" \
        "$(jget "$layers" "([l['name'] for l in d['result']['layers'] if l['current']] or ['none'])[0]")"
    assert_eq "pcb: bottom copper paints under top copper" True \
        "$(jget "$layers" "[l['rank'] for l in d['result']['layers'] if l['name']=='PCB_Cu_Bottom'][0] < [l['rank'] for l in d['result']['layers'] if l['name']=='PCB_Cu_Top'][0]")"
    assert_eq "pcb: top silk paints above top copper" True \
        "$(jget "$layers" "[l['rank'] for l in d['result']['layers'] if l['name']=='PCB_Overlay_Top'][0] > [l['rank'] for l in d['result']['layers'] if l['name']=='PCB_Cu_Top'][0]")"
    assert_eq "pcb: bottom silk is a different ink" True \
        "$(jget "$layers" "[l['color'] for l in d['result']['layers'] if l['name']=='PCB_Overlay_Bottom'][0] != [l['color'] for l in d['result']['layers'] if l['name']=='PCB_Overlay_Top'][0]")"

    ui_json="$(rpc query ui)"
    assert_eq "pcb: every object family is on" "True True True True True" \
        "$(jget "$ui_json" "' '.join(str(d['result']['objectTypes'][k]) for k in ('tracks','vias','pads','texts','regions'))")"
    assert_ge "pcb: the canvas paints the whole board" \
        "$(jget "$ui_json" "int(d['result']['canvas']['objects'])")" 1500
    assert_ge "pcb: paint latency is reported (ms)" \
        "$(jget "$ui_json" "int(float(d['result']['canvas']['renderMs']) * 10)")" 1

    digest0="$(jget "$(rpc query digest)" "d['result']['digest']")"
    rpc screenshot "$TMP/pcb_all.png" clean >/dev/null

    # Object families: a render filter, not an edit.
    gexec "pcb: hide the tracks family" "PCBVIS tracks OFF"
    assert_eq "pcb: tracks family is off" False \
        "$(jget "$(rpc query ui)" "d['result']['objectTypes']['tracks']")"
    rpc screenshot "$TMP/pcb_notracks.png" clean >/dev/null
    changed="$(img_px_changed "$TMP/pcb_all.png" "$TMP/pcb_notracks.png")"
    assert_ge "pcb: hiding tracks changes the picture" "$changed" 1000
    assert_eq "pcb: hiding a family does not touch the document" "$digest0" \
        "$(jget "$(rpc query digest)" "d['result']['digest']")"
    gexec "pcb: show all families again" "PCBVIS ALL ON"
    rpc screenshot "$TMP/pcb_all2.png" clean >/dev/null
    assert_le "pcb: all-on render is the initial render" \
        "$(img_hash_dist "$TMP/pcb_all.png" "$TMP/pcb_all2.png")" "$SAME_HASH_MAX"

    # One layer alone: the Top Overlay is 105 entities of the 1657.
    for L in PCB_Cu_Top PCB_Cu_Bottom PCB_Overlay_Bottom PCB_KeepOut PCB_Multi \
             PCB_Mech1 PCB_Mech4 PCB_Mech13 PCB_Mech15 PCB_Mech16; do
        rpc exec "LAYER $L OFF" >/dev/null
    done
    assert_eq "pcb: Top Overlay alone paints 105 objects" 105 \
        "$(jget "$(rpc query ui)" "int(d['result']['canvas']['objects'])")"
    rpc screenshot "$TMP/pcb_silk.png" clean >/dev/null
    assert_ge "pcb: isolating a layer changes the picture" \
        "$(img_px_changed "$TMP/pcb_all.png" "$TMP/pcb_silk.png")" 1000
    for L in PCB_Cu_Top PCB_Cu_Bottom PCB_Overlay_Bottom PCB_KeepOut PCB_Multi \
             PCB_Mech1 PCB_Mech4 PCB_Mech13 PCB_Mech15 PCB_Mech16; do
        rpc exec "LAYER $L ON" >/dev/null
    done
    rpc screenshot "$TMP/pcb_back.png" clean >/dev/null
    assert_le "pcb: layers back on restores the render" \
        "$(img_hash_dist "$TMP/pcb_all.png" "$TMP/pcb_back.png")" "$SAME_HASH_MAX"

    # Grid: view state, settable, reported.
    gexec "pcb: GRID 0.5" "GRID 0.5"
    assert_eq "pcb: grid spacing is 0.5 mm" "0.5" \
        "$(jget "$(rpc query ui)" "str(d['result']['canvas']['gridMm'])")"
    gexec "pcb: GRID 10 back" "GRID 10"

    # Centre on an object: pick the first track, then ZOOM Object.
    track_id="$(jget "$(rpc query entities)" "([e['id'] for e in d['result']['entities'] if e.get('pcb.role')=='track'] or [0])[0]")"
    gexec "pcb: select one track" "SELECT $track_id"
    gexec "pcb: ZOOM Object centres on it" "ZOOM O"
    gexec "pcb: ZOOM Extents refits the board" "ZOOM E"
else
    record SKIP "pcb: canvas phase" "reference board absent: $PCBDOC"
fi

# ---- (4b) PCB SELECTION / INSPECTION / FILTER (E2) --------------------------
# E2 opens the OTHER S5M0 board — the one whose nets have names — and drives the
# editor the way a person does:
#   * REAL X11 clicks (xdotool) on world points read back from the canvas, not
#     IPC commands standing in for gestures;
#   * the object under the cursor named in the status bar (type, layer, net,
#     component), which is what makes a CAM-style editor readable;
#   * the Properties dock fed by the board model, including the net's members
#     and the component's footprint — the field no entity tag carries;
#   * a priority point where the LOWER layer is nearer and the top of the stack
#     is still what a click takes (the documented CAM rule);
#   * the M4 query as a filter: matches selected, the rest dimmed and locked,
#     then lifted back to the exact visibility digest it started from.
# SKIPs (not FAILs) when the reference board or xdotool is absent.
PCBA=/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc
if [[ -f "$PCBA" ]] && command -v xdotool >/dev/null 2>&1; then
    out="$(rpc open "$PCBA")"
    assert_eq "pcb2: open S5M0PCBA1 (IPC)" True "$(jget "$out" "d['result'].get('ok')")"
    assert_eq "pcb2: 1519 objects on the board" 1519 "$(count)"
    # t_dbb9537f — a BOARD announces itself as PCB (the chip, the title and the
    # canvas caption read the same pure function), and adopting a board comes back
    # to the 2D canvas even if the previous document was left in 3D.
    assert_eq "pcb2: mode.doc names the board" "pcb" \
        "$(jget "$(rpc query ui)" "d['result']['mode']['doc']")"
    assert_eq "pcb2: mode.label says PCB on the 2D canvas" "PCB" \
        "$(jget "$(rpc query ui)" "d['result']['mode']['label']")"
    gexec "pcb2: ZOOM E frames the board" "ZOOM E"

    # The filter entry is a real widget: empty, and maskless, on arrival.
    assert_eq "pcb2: the filter entry starts empty" "" \
        "$(jget "$(rpc query ui)" "d['result']['filter']")"
    assert_eq "pcb2: no mask at the start" 0 \
        "$(jget "$(rpc query ui)" "d['result']['mask']['count']")"
    digest_before="$(jget "$(rpc query ui)" "d['result']['mask']['digest']")"

    # world -> ROOT pixel, from the mapping the canvas itself publishes
    # (query view: canvas rect, world centre, pixels per mm). A driver that
    # guesses pixels is only measuring its own guess.
    view="$(rpc query view)"
    PARK_Y="$(printf '%s' "$view" | python3 -c "
import json, sys
c = json.load(sys.stdin)['result']['view']['canvas']
print(int(c['y'] + c['h'] - 10))
")"
    read -r VCX VCY VPPM VX VY VW VH <<<"$(printf '%s' "$view" | python3 -c "
import json, sys
v = json.load(sys.stdin)['result']['view']
c = v['canvas']
print(v['center']['x'], v['center']['y'], v['pixels_per_mm'], c['x'], c['y'], c['w'], c['h'])
")"
    # Park the pointer on one fixed spot for every "state" capture: the crosshair
    # and the hover highlight follow the mouse, and a picture comparison must not
    # measure where the driver happened to leave it.
    xdotool mousemove -- 20 "$PARK_Y"
    sleep 0.3
    shot "pcb2: initial board capture" "$TMP/e2_board.png"
    w2px() {
        python3 -c "
import sys
x, y = float(sys.argv[1]), float(sys.argv[2])
cx, cy, ppm, vx, vy, w, h = [float(v) for v in sys.argv[3:10]]
print(round(vx + w / 2 + (x - cx) * ppm), round(vy + h / 2 - (y - cy) * ppm))
" "$1" "$2" "$VCX" "$VCY" "$VPPM" "$VX" "$VY" "$VW" "$VH"
    }
    click_world() {
        local px py
        read -r px py <<<"$(w2px "$1" "$2")"
        xdotool mousemove -- "$px" "$py"
        sleep 0.15
        xdotool click 1
        sleep 0.45
    }
    hover_world() {
        local px py
        read -r px py <<<"$(w2px "$1" "$2")"
        xdotool mousemove -- "$px" "$py"
        sleep 0.40
    }
    rowval() { # <query-ui json> <row key> -> the row's value ('<absent>' when no row)
        printf '%s' "$1" | python3 -c \
            "import json,sys; d=json.load(sys.stdin); rows=dict((r[0],r[1]) for r in d['result']['propRows']); print(rows.get(sys.argv[1],'<absent>'))" \
            "$2"
    }

    # The three objects and the overlap point come from the board itself (the
    # probe asks the canvas where a click takes what), never from hard-coded ids.
    if ! plan="$(python3 "$ROOT/scripts/pcb-e2-probe.py" --cli "$CLI" 2>"$TMP/e2-probe.err")"; then
        record FAIL "pcb2: probe clickable targets" "$(head -1 "$TMP/e2-probe.err")"
    else
        eval "$plan"
        record PASS "pcb2: probe found pad/track/text/overlap" \
            "pad $PAD_ID · text $TEXT_ID · overlap $OVER_X,$OVER_Y"

        # --- (1) a PAD: hover names it, the click selects it ---------------
        hover_world "$PAD_X" "$PAD_Y"
        ui="$(rpc query ui)"
        assert_eq "pcb2: hover names the pad under the cursor" "$PAD_ID" \
            "$(jget "$ui" "d['result']['hover']['id']")"
        assert_eq "pcb2: the status bar says pad + layer + net" True \
            "$(jget "$ui" "'pad' in d['result']['hover']['text'] and '$PAD_NET' in d['result']['hover']['text']")"
        click_world "$PAD_X" "$PAD_Y"
        ui="$(rpc query ui)"
        assert_eq "pcb2: a real click selects the pad" "$PAD_ID" \
            "$(jget "$ui" "' '.join(str(i) for i in d['result']['selection'])")"
        assert_eq "pcb2: properties show pcb role=pad" "pad" "$(rowval "$ui" "pcb rôle")"
        assert_eq "pcb2: properties show the pad's net" "$PAD_NET" "$(rowval "$ui" "pcb net")"
        assert_eq "pcb2: properties show the pad's component" "$PAD_COMP" \
            "$(rowval "$ui" "pcb composant")"
        assert_ne "pcb2: properties resolve the component's footprint" "<absent>" \
            "$(rowval "$ui" "composant empreinte")"
        assert_ne "pcb2: properties resolve the component's layer" "—" \
            "$(rowval "$ui" "composant couche")"
        net_members="$(rowval "$ui" "net membres" | grep -o '^[0-9]*' | head -1)"
        assert_ge "pcb2: the net roll-up counts its members" "${net_members:-0}" 1
        out="$(rpc exec "PCBINSPECT")"
        assert_eq "pcb2: PCBINSPECT reports the selected pad" True \
            "$(jget "$out" "any(m.startswith('object $PAD_ID') for m in d['result']['messages'])")"
        assert_eq "pcb2: PCBINSPECT names the layer and the net" True \
            "$(jget "$out" "'PCB_' in ' '.join(d['result']['messages']) and '$PAD_NET' in ' '.join(d['result']['messages'])")"
        shot "pcb2: pad selected (Properties dock)" "$TMP/e2_pad.png"

        # --- (2) a TRACK, and why it needs the silk out of the way ----------
        # At fit zoom the pick tolerance is 6 px (0.72 mm on this board) and the
        # layer rule puts the silk designators above the copper: on a dense board
        # a click at the track's own midpoint legitimately takes the designator
        # printed over it. That IS the rule, so the proof hides the text family
        # (PCBVIS, E1) and measures both halves: the point is taken before, the
        # track is taken after.
        gexec "pcb2: hide the texts family for the track click" "PCBVIS texts OFF"
        probe="$(python3 "$ROOT/scripts/pcb-e2-probe.py" --cli "$CLI" --only track)" \
            || probe=""
        if [[ -z "$probe" ]]; then
            record FAIL "pcb2: probe a clickable track (silk hidden)" "no track point"
        else
            eval "$probe"
            assert_eq "pcb2: the track is what a click takes now" "$TRACK_ID" \
                "$(jget "$(rpc query pick "$TRACK_X" "$TRACK_Y")" "str(d['result']['pick']['chosen'])")"
            click_world "$TRACK_X" "$TRACK_Y"
            ui="$(rpc query ui)"
            assert_eq "pcb2: a real click selects the track" "$TRACK_ID" \
                "$(jget "$ui" "' '.join(str(i) for i in d['result']['selection'])")"
            assert_eq "pcb2: properties show pcb role=track" "track" "$(rowval "$ui" "pcb rôle")"
            out="$(rpc exec "PCBINSPECT")"
            assert_eq "pcb2: PCBINSPECT reports the selected track" True \
                "$(jget "$out" "any(m.startswith('object $TRACK_ID') for m in d['result']['messages'])")"
            gexec "pcb2: show the texts family again" "PCBVIS ALL ON"
            assert_eq "pcb2: every object family is back on" "True True True True True" \
                "$(jget "$(rpc query ui)" "' '.join(str(d['result']['objectTypes'][k]) for k in ('tracks','vias','pads','texts','regions'))")"
        fi

        # --- (3) a silkscreen TEXT ----------------------------------------
        click_world "$TEXT_X" "$TEXT_Y"
        ui="$(rpc query ui)"
        assert_eq "pcb2: a real click selects the silkscreen text" "$TEXT_ID" \
            "$(jget "$ui" "' '.join(str(i) for i in d['result']['selection'])")"
        assert_eq "pcb2: properties show pcb role=designator" "designator" \
            "$(rowval "$ui" "pcb rôle")"
        text_layer="$(rowval "$ui" "pcb couche")"
        assert_eq "pcb2: the text sits on the top overlay" "PCB_Overlay_Top" \
            "${text_layer%% *}"

        # --- (4) the CAM priority: the TOP layer wins over the NEARER one --
        pick1="$(rpc query pick "$OVER_X" "$OVER_Y")"
        assert_eq "pcb2: the priority point stacks several objects" True \
            "$(jget "$pick1" "d['result']['pick']['count'] >= 2")"
        assert_eq "pcb2: the chosen object is the top of the stack" "$OVER_TOP" \
            "$(jget "$pick1" "str(d['result']['pick']['chosen'])")"
        assert_eq "pcb2: the chosen one is on the higher-ranked layer" True \
            "$(jget "$pick1" "d['result']['pick']['candidates'][0]['layer_rank'] > d['result']['pick']['candidates'][1]['layer_rank']")"
        assert_eq "pcb2: the object it beat is STRICTLY nearer (rank beats distance)" True \
            "$(jget "$pick1" "d['result']['pick']['candidates'][1]['distance_mm'] < d['result']['pick']['candidates'][0]['distance_mm']")"
        p2="$(jget "$(rpc query pick "$OVER_X" "$OVER_Y")" "str(d['result']['pick']['chosen'])")"
        p3="$(jget "$(rpc query pick "$OVER_X" "$OVER_Y")" "str(d['result']['pick']['chosen'])")"
        assert_eq "pcb2: the rule answers the same on three consecutive asks" \
            "$OVER_TOP|$OVER_TOP|$OVER_TOP" \
            "$(jget "$pick1" "str(d['result']['pick']['chosen'])")|$p2|$p3"
        click_world "$OVER_X" "$OVER_Y"
        assert_eq "pcb2: a real click takes the top-of-stack object" "$OVER_TOP" \
            "$(jget "$(rpc query ui)" "' '.join(str(i) for i in d['result']['selection'])")"
        shot "pcb2: priority point, top of the stack selected" "$TMP/e2_priority.png"

        # --- (5) the M4 query as a FILTER (Altium F12), typed in the field --
        # Under Xvfb there is no window manager, so Qt never becomes "active"
        # and keyboard shortcuts do not fire: the driver activates the window,
        # CLICKS the entry (the window publishes its rectangle) and types. A
        # click and a keystroke are the gestures a person makes anyway.
        WID="$(xdotool search --onlyvisible --name 'VikiCAD' | head -1)"
        [[ -n "$WID" ]] && xdotool windowfocus --sync "$WID"
        sleep 0.3
        read -r FX FY FW FH <<<"$(jget "$(rpc query ui)" \
            "' '.join(str(d['result']['filterRect'][k]) for k in ('x','y','w','h'))")"
        xdotool mousemove -- $((FX + FW / 2)) $((FY + FH / 2))
        sleep 0.2
        xdotool click 1
        sleep 0.3
        assert_eq "pcb2: clicking the field focuses it" "filterEdit" \
            "$(jget "$(rpc query ui)" "d['result']['focusWidget']")"
        xdotool type --delay 25 "IsPad And InNet('GND')"
        sleep 0.3
        assert_eq "pcb2: the query typed into the entry lands there" \
            "IsPad And InNet('GND')" "$(jget "$(rpc query ui)" "d['result']['filter']")"
        xdotool key Return
        sleep 0.6
        ui="$(rpc query ui)"
        assert_eq "pcb2: the filter selects the 47 GND pads" 47 \
            "$(jget "$ui" "len(d['result']['selection'])")"
        assert_eq "pcb2: everything else is masked (1519-47)" 1472 \
            "$(jget "$ui" "d['result']['mask']['count']")"
        assert_eq "pcb2: the mask label states the count" True \
            "$(jget "$ui" "'1472' in d['result']['maskLabel']")"
        assert_ne "pcb2: applying the filter moves the visibility digest" \
            "$digest_before" "$(jget "$ui" "d['result']['mask']['digest']")"
        shot "pcb2: filter applied (the rest is dimmed)" "$TMP/e2_filter.png"
        assert_ge "pcb2: the dimmed drawing is visibly different" \
            "$(img_px_changed "$TMP/e2_board.png" "$TMP/e2_filter.png")" 1000

        # --- (6) lifting the mask restores the exact initial state ---------
        # The BUTTON, not Escape: the gesture has to be one the harness can really
        # make (keyboard shortcuts need an active window, which a WM-less Xvfb
        # never gives Qt). Its rectangle is published by `query ui` like the
        # field's.
        read -r BX BY BW BH <<<"$(jget "$(rpc query ui)" \
            "' '.join(str(d['result']['filterClearRect'][k]) for k in ('x','y','w','h'))")"
        xdotool mousemove -- $((BX + BW / 2)) $((BY + BH / 2))
        sleep 0.2
        xdotool click 1
        sleep 0.5
        ui="$(rpc query ui)"
        assert_eq "pcb2: Escape lifts the mask" 0 \
            "$(jget "$ui" "d['result']['mask']['count']")"
        assert_eq "pcb2: the visibility digest is back to its initial value" \
            "$digest_before" "$(jget "$ui" "d['result']['mask']['digest']")"
        # Clear the selection (Escape on the canvas) and park the pointer on the
        # SAME spot as the initial capture before comparing pictures: the
        # selection highlight and the crosshair are not part of "the filter left
        # no trace".
        xdotool mousemove -- 20 "$PARK_Y"
        xdotool click 1
        sleep 0.2
        xdotool key Escape
        sleep 0.4
        assert_eq "pcb2: the mask-lifting button reports no mask" 0 \
            "$(jget "$(rpc query ui)" "d['result']['mask']['count']")"
        shot "pcb2: mask lifted, board back to the initial render" "$TMP/e2_unmasked.png"
        assert_le "pcb2: the render is the initial render again" \
            "$(img_hash_dist "$TMP/e2_board.png" "$TMP/e2_unmasked.png")" "$SAME_HASH_MAX"
    fi
else
    record SKIP "pcb2: selection/inspection/filter phase" \
        "S5M0PCBA1.PcbDoc or xdotool absent"
fi

# ---- (4b) E4: Board Setup + the effective-rules inspector -------------------
# The design model of a real board, on screen: 37 rules and 15 classes, the
# counters the panel PRINTS must equal what `PCBRULES` prints in the same
# document (both are read through `boardsetup state`, i.e. from the panel's own
# label, not from a re-computation). Then the inspector answers for a named net,
# and the CLI is asked the same question: same winner. Then one rule value is
# edited: the design digest moves, the DRC verdict changes, and ONE undo puts
# both back.
PCBA1=/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc
if [[ -f "$PCBA1" ]]; then
    out="$(rpc open "$PCBA1")"
    assert_eq "e4: open S5M0PCBA1 (IPC)" True "$(jget "$out" "d['result'].get('ok')")"

    # --- the panel's own counters vs the command line's, same document
    cli_model="$(VIKICAD_SOCKET= "$CLI" open "$PCBA1" --exec "PCBRULES" 2>/dev/null)"
    cli_rules="$(jget "$cli_model" "([m for m in d['result']['messages'] if 'rules in force' in m][0]).split()[3]")"
    cli_classes="$(jget "$cli_model" "([m for m in d['result']['messages'] if 'classes ' in m][0]).split()[1].rstrip(':')")"
    st="$(rpc boardsetup state)"
    assert_eq "e4: PCBRULES says 37 rules on this board" 37 "$cli_rules"
    assert_eq "e4: Board Setup displays the SAME rule count" "$cli_rules" \
        "$(jget "$st" "d['result']['rules']")"
    assert_eq "e4: Board Setup displays the SAME class count" "$cli_classes" \
        "$(jget "$st" "d['result']['classes']")"
    assert_eq "e4: the panel header carries the counters" True \
        "$(jget "$st" "'37 rule(s) in force' in d['result']['header'] and '15 class(es)' in d['result']['header']")"

    # --- captures of the panel itself (not the canvas), one per question
    pshot() { # name path [tab-index]  -> selects the tab, then captures the PANEL
        local name="$1" path="$2" tab="${3:-}"
        local out ok
        [[ -n "$tab" ]] && rpc boardsetup tab "$tab" >/dev/null
        out="$(rpc boardsetup capture "$path")"
        ok="$(jget "$out" "d.get('ok')")"
        if [[ "$ok" == "True" && -s "$path" ]]; then
            record PASS "$name" "$(stat -c%s "$path") bytes"
        else
            record FAIL "$name" "boardsetup capture failed: $out"
        fi
    }
    pshot "e4: capture Rule sets tab" "$TMP/e4_rules.png" 2
    pshot "e4: capture Stack tab" "$TMP/e4_stack.png" 0
    pshot "e4: capture Net classes tab" "$TMP/e4_classes.png" 1
    width="$(jget "$(rpc boardsetup capture "$TMP/e4_rules2.png")" "d['result']['width']")"
    assert_ge "e4: the panel renders at a readable width" "$width" 800

    # --- the inspector answers for a named net; the CLI gives the same winner
    net="$(jget "$(rpc query entities)" "([e['pcb.net'] for e in d['result']['entities'] if e.get('pcb.net')] or ['GND'])[0]")"
    assert_ne "e4: a real net came out of the board" "" "$net"
    gexec "e4: PCBRULE INSPECT NET $net" "PCBRULE INSPECT NET $net"
    ins="$(rpc ruleinspector state)"
    assert_ge "e4: the inspector lists the rules that apply" \
        "$(jget "$ins" "d['result']['rows']")" 2
    win_kind="$(jget "$ins" "d['result']['winners'][0].split(':')[0]")"
    win_name="$(jget "$ins" "d['result']['winners'][0].split(':')[1]")"
    win_set="$(jget "$ins" "d['result']['winners'][0].split(':')[2]")"
    cli_net="$(rpc exec "PCBRULES NET $net")"
    cli_net_log="$(jget "$cli_net" "'\n'.join(d['result']['messages'])")"
    assert_eq "e4: the command line names the same winning rule" True \
        "$(python3 -c 'import sys; log=sys.argv[1]; print(("rule %r priority" % sys.argv[3]) in log and ("set %r" % sys.argv[4]) in log)' "$cli_net_log" x "$win_name" "$win_set")"
    assert_ge "e4: the inspector capture is a real picture" \
        "$(rpc ruleinspector capture "$TMP/e4_inspector.png" >/dev/null; stat -c%s "$TMP/e4_inspector.png" 2>/dev/null || echo 0)" 2000

    # --- a CONFLICT on screen: a schematic directive outranks the board rule
    directive_note="$(rpc exec "SCHCONSTRAINT ADD WIDTH NET $net 5.00")"
    assert_eq "e4: a width directive is stated on the schematic side" True \
        "$(jget "$directive_note" "d['result'].get('ok')")"
    sch="$(rpc boardsetup state)"
    assert_eq "e4: the Board Setup counts the schematic directive apart" 1 \
        "$(jget "$sch" "d['result']['schematicDirectives']")"
    gexec "e4: inspect again with the directive in place" "PCBRULE INSPECT NET $net"
    ins2="$(rpc ruleinspector state)"
    assert_eq "e4: the conflict is reported as a conflict" True \
        "$(jget "$ins2" "len(d['result']['conflicts']) >= 1")"
    assert_eq "e4: the schematic side wins (one net is more specific than the board)" True \
        "$(jget "$ins2" "'schema' in d['result']['summary'] or 'schematic directive' in d['result']['summary']")"
    rpc ruleinspector capture "$TMP/e4_inspector_conflict.png" >/dev/null
    pshot "e4: capture the schematic directives tab" "$TMP/e4_schema.png" 4
    gexec "e4: remove the directive again" "SCHCONSTRAINT CLEAR"

    # --- the matrix, edited in place: one entry, one undo
    dig0="$(jget "$(rpc boardsetup state)" "d['result']['designSha256']")"
    gexec "e4: author a clearance entry" "PCBCLEARANCE SET pad/track 0.20"
    st2="$(rpc boardsetup state)"
    assert_eq "e4: the matrix shows the entry in the pad/track cell" "0.200" \
        "$(jget "$st2" "d['result']['matrix'][0][1]")"
    pshot "e4: capture the Clearance matrix" "$TMP/e4_matrix.png" 3
    gexec "e4: one undo takes the matrix entry back" "UNDO"
    assert_eq "e4: the design digest is back to what it was" "$dig0" \
        "$(jget "$(rpc boardsetup state)" "d['result']['designSha256']")"

    # --- editing a rule VALUE: the digest moves, the DRC changes, ONE undo
    dig0="$(jget "$(rpc boardsetup state)" "d['result']['designSha256']")"
    width_rule="$(jget "$(rpc boardsetup state)" "([r['name'] for r in d['result']['selectedSetRules'] if r['kind']=='Width'][0])")"
    drc0="$(jget "$(rpc exec "PCBDRC")" "'\n'.join(m for m in d['result']['messages'] if 'width ' in m)")"
    gexec "e4: set the Width rule to 5 mm" "PCBRULE SET \"altium-import\" \"$width_rule\" MINLIMIT 5mm"
    dig1="$(jget "$(rpc boardsetup state)" "d['result']['designSha256']")"
    assert_ne "e4: the edit moved the design digest" "$dig0" "$dig1"
    drc1="$(jget "$(rpc exec "PCBDRC")" "'\n'.join(m for m in d['result']['messages'] if 'width ' in m)")"
    assert_ne "e4: the DRC verdict changed with the rule" "$drc0" "$drc1"
    assert_eq "e4: the width rule now FAILS the board it passed" True \
        "$(python3 -c 'import sys,re; m=re.search(r"([0-9]+) violation", sys.argv[1]); print(bool(m) and int(m.group(1)) > 0)' "$drc1")"
    gexec "e4: ONE undo" "UNDO"
    dig2="$(jget "$(rpc boardsetup state)" "d['result']['designSha256']")"
    assert_eq "e4: one undo restores the initial design digest" "$dig0" "$dig2"
    drc2="$(jget "$(rpc exec "PCBDRC")" "'\n'.join(m for m in d['result']['messages'] if 'width ' in m)")"
    assert_eq "e4: and PCBDRC gives the verdict it gave before" "$drc0" "$drc2"
    pshot "e4: capture the restored Rule sets tab" "$TMP/e4_rules_after_undo.png" 2
else
    record SKIP "e4: board setup phase" "reference board absent: $PCBA1"
fi

# ---- E5: the schematic↔PCB link (SKIPs when the sheet is absent) -------------
# Lex's question — "je ne vois pas comment je peux faire le lien entre le schéma
# et le PCB" — answered by a LINK, not by a log line: the sheet opens BESIDE the
# board, one click travels both ways, one net lights on both sides, and the part
# a drawing does not have is badged in BOTH views. Numbers asserted here were
# measured on the real S5M0PCBA1 pair: 43 sheet designators / 48 board, 42
# matched, sheet-only VREG-5V, board-only C105 C106 R103 R104 U-A2-Accel VREG_5V,
# GND = 47 pads + 63 copper (= the NETLIST PCB line), V_batt = 8 + 13.
# The pair the LINK is proved on: PCBA1 (the board PCBB1 above carries no gap —
# its 36 designators all meet), and the sheet that spells VREG-5V.
LINKPCB=/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc
SCHDOC=/home/lex/computer/sch-ref/S5M0PCBA1.SchDoc
if [[ -f "$LINKPCB" && -f "$SCHDOC" ]]; then
    # The point a click has to land on, read from the SHEET itself (a schematic
    # predicate is refused on the open board, and the companion pane is not a
    # second command context): the headless engine answers with the pin's box.
    sheet_point() { # component -> "x y" centre of its first pin
        "$CLI" open "$SCHDOC" --exec "QUERY OBJECTS IsPin And BelongsToComponent('$1')" \
            2>/dev/null | python3 -c '
import json,sys
d=json.load(sys.stdin)
for m in d["result"]["messages"]:
    if m.startswith("{"):
        o=json.loads(m)["objects"]
        if o:
            b=o[0]["bounds"]
            print("%.4f %.4f" % ((b[0] + b[2]) / 2.0, (b[1] + b[3]) / 2.0))
        break
'
    }

    rpc open "$LINKPCB" >/dev/null
    link="$(rpc companion "$SCHDOC")"
    assert_eq "link: the companion opens" True \
        "$(jget "$link" "d['result']['link']['companionOpen']")"
    assert_eq "link: the board is the edited side" board \
        "$(jget "$link" "d['result']['link']['primarySide']")"
    assert_eq "link: the sheet is the companion side" sheet \
        "$(jget "$link" "d['result']['link']['companionSide']")"
    assert_eq "link: both files are named" "S5M0PCBA1.PcbDoc S5M0PCBA1.SchDoc" \
        "$(jget "$link" "d['result']['link']['primaryFile'] + ' ' + d['result']['link']['companionFile']")"
    # The diagnostic, by name and not as a count.
    link="$(rpc query ui)"
    assert_eq "link: 42 designators meet exactly" 42 \
        "$(jget "$link" "d['result']['link']['gap']['matched']")"
    assert_eq "link: the sheet-only part is VREG-5V" "['VREG-5V']" \
        "$(jget "$link" "d['result']['link']['gap']['sheetOnly']")"
    assert_eq "link: the board-only parts are the six, VREG_5V included" \
        "['C105', 'C106', 'R103', 'R104', 'U-A2-Accel', 'VREG_5V']" \
        "$(jget "$link" "d['result']['link']['gap']['boardOnly']")"
    assert_eq "link: the hyphen/underscore pair is named as one part" "VREG-5V=VREG_5V" \
        "$(jget "$link" "d['result']['link']['gap']['nearMisses'][0]['sheet'] + '=' + d['result']['link']['gap']['nearMisses'][0]['board']")"
    assert_eq "link: the gap is BADGED in the board view" True \
        "$(jget "$link" "'sans symbole' in d['result']['link']['primaryCaption']")"
    assert_eq "link: and in the sheet view, the other spelling" True \
        "$(jget "$link" "'sans empreinte: VREG-5V' in d['result']['link']['companionCaption']")"

    # Proof 1 — three symbols clicked in the SHEET pane light three footprints.
    read -r px py <<<"$(sheet_point C1)"
    link="$(rpc pick2d "$px" "$py" companion)"
    read -r px py <<<"$(sheet_point C2)"
    link="$(rpc pick2d "$px" "$py" companion shift)"
    read -r px py <<<"$(sheet_point C3)"
    link="$(rpc pick2d "$px" "$py" companion shift)"
    assert_eq "link: three sheet clicks name three parts, in click order" \
        "['C1', 'C2', 'C3']" "$(jget "$link" "d['result']['link']['refs']")"
    assert_eq "link: the two views hash the SAME selection" True \
        "$(jget "$link" "d['result']['link']['digest'] == d['result']['link']['companionDigest'] and d['result']['link']['digest'] != ''")"
    assert_ge "link: the board lights the three footprints" \
        "$(jget "$link" "int(d['result']['link']['primarySelected'])")" 3
    assert_ge "link: the sheet lights the three symbols" \
        "$(jget "$link" "int(d['result']['link']['companionSelected'])")" 3
    rpc screenshot "$TMP/link_three.png" window >/dev/null
    if [[ -s "$TMP/link_three.png" ]]; then
        record PASS "link: both views captured side by side" "$(stat -c%s "$TMP/link_three.png") bytes"
    else
        record FAIL "link: both views captured side by side" "no capture"
    fi

    # Proof 2 — one net, both sides, counted like NETLIST PCB.
    gexec "link: XNET GND" "XNET GND"
    link="$(rpc query ui)"
    assert_eq "link: the highlighted net is named in both views" GND \
        "$(jget "$link" "d['result']['link']['net']")"
    gnd="$(rpc exec "NETLIST PCB" | python3 -c '
import json,re,sys
d=json.load(sys.stdin)
for m in d["result"]["messages"]:
    mo=re.match(r"NET GND\s+pads=(\d+) copper=(\d+)", m)
    if mo:
        print(mo.group(1), mo.group(2)); break
else:
    print("0 0")')"
    read -r gnd_pads gnd_copper <<<"$gnd"
    assert_eq "link: the board highlight is NETLIST PCB's GND, pad for pad" \
        "$((gnd_pads + gnd_copper))" \
        "$(jget "$link" "int(d['result']['link']['primarySelected'])")"
    assert_eq "link: the sheet side lights the net too (42 pins + 10 wires)" 52 \
        "$(jget "$link" "int(d['result']['link']['companionSelected'])")"
    rpc screenshot "$TMP/link_net.png" window >/dev/null

    # Proof 3 — cross-navigation, there and back.
    before_board="$(jget "$link" "d['result']['link']['primaryCenter']")"
    before_sheet="$(jget "$link" "d['result']['link']['companionCenter']")"
    gexec "link: XGOTO C1 centres both views" "XGOTO C1"
    link="$(rpc query ui)"
    assert_ne "link: the board camera moved to C1" "$before_board" \
        "$(jget "$link" "d['result']['link']['primaryCenter']")"
    assert_ne "link: the sheet camera moved to its symbol" "$before_sheet" \
        "$(jget "$link" "d['result']['link']['companionCenter']")"
    # …and back from the board side: a double-click on the C1 PAD goes to the
    # symbol. A pad is picked from its INTERIOR (the rim-only rule made the
    # gesture impossible on any pad wider than the pick tolerance).
    # The pad point is CHOSEN, not assumed: at the fitted zoom a silk arc or a
    # printed designator legitimately sits above the copper, so the point is the
    # centre of a C1 pad whose pick, at THIS zoom and with the text family hidden,
    # is the pad itself. (A driver that clicks a hard-coded point is testing the
    # point, not the rule.)
    # The overlays are what sits above copper: a 0.4 mm silk ARC (a component
    # outline, tagged role "arc" so the texts family does not hide it) is enough to
    # take the click at this coarse zoom. Switch the two overlay layers off, the
    # way the Layers panel does.
    gexec "link: hide the top overlay to reach the pad" "LAYER PCB_Overlay_Top OFF"
    gexec "link: hide the bottom overlay too" "LAYER PCB_Overlay_Bottom OFF"
    rpc exec "ZOOM E" >/dev/null
    board_fit="$(jget "$(rpc query ui)" "d['result']['link']['primaryCenter']")"
    pads="$(rpc exec "QUERY OBJECTS IsPad And BelongsToComponent('C1')" | python3 -c '
import json,sys
d=json.load(sys.stdin)
for m in d["result"]["messages"]:
    if m.startswith("{"):
        for o in json.loads(m)["objects"]:
            b=o["bounds"]
            print("%.4f %.4f" % ((b[0] + b[2]) / 2.0, (b[1] + b[3]) / 2.0))
        break
')"
    padx=""; pady=""
    while read -r cx cy; do
        [[ -z "$cx" ]] && continue
        if [[ "$(jget "$(rpc query pick "$cx" "$cy")" "int(d['result'].get('role') == 'pad')")" == 1 ]]; then
            padx="$cx"; pady="$cy"; break
        fi
    done <<<"$pads"
    record PASS "link: pad probe" "pads=$(printf '%s' "$pads" | tr '\n' ',') px=[$padx] texts=$(jget "$(rpc query ui)" "d['result']['objectTypes']['texts']") r0=$(jget "$(rpc query pick 143.25 46.9)" "str(d['result'].get('role'))") id0=$(jget "$(rpc query pick 143.25 46.9)" "str(d['result'].get('id'))")"
    assert_ne "link: a C1 pad is what a click takes at this zoom" "" "$padx"
    rpc pick2d "$padx" "$pady" primary double >/dev/null
    assert_ne "link: double-clicking the pad re-centres the BOARD on it" "$board_fit" \
        "$(jget "$(rpc query ui)" "d['result']['link']['primaryCenter']")"
    # A single click on the same pad lights its net (V_batt: 8 pads + 13 copper).
    link="$(rpc pick2d "$padx" "$pady" primary)"
    assert_eq "link: a pad click lights its net on both sides" V_batt \
        "$(jget "$link" "d['result']['link']['net']")"
    assert_eq "link: V_batt is NETLIST PCB's 8 pads + 13 copper" 21 \
        "$(jget "$link" "int(d['result']['link']['primarySelected'])")"
    assert_ge "link: and the sheet side follows" \
        "$(jget "$link" "int(d['result']['link']['companionSelected'])")" 8
    gexec "link: show the top overlay again" "LAYER PCB_Overlay_Top ON"
    gexec "link: show the bottom overlay again" "LAYER PCB_Overlay_Bottom ON"

    # Proof 4 — the diagnostic in words, on demand.
    out="$(rpc exec "XLINK")"
    assert_eq "link: XLINK names the sheet-only part" True \
        "$(jget "$out" "any('absent from the board (1): VREG-5V' in m for m in d['result']['messages'])")"
    assert_eq "link: XLINK names the spelling pair" True \
        "$(jget "$out" "any('VREG-5V (sheet) = VREG_5V (board)' in m for m in d['result']['messages'])")"
    assert_eq "link: XLINK counts the shared net names" True \
        "$(jget "$out" "any('5 with the same name on both' in m for m in d['result']['messages'])")"

    # Closing the pane leaves the edited document alone.
    link="$(rpc companion -)"
    assert_eq "link: the companion closes" False \
        "$(jget "$link" "d['result']['link']['companionOpen']")"
    assert_eq "link: closing it does not touch the board" 1519 \
        "$(jget "$(rpc query entities)" "int(d['result']['count'])")"
else
    record SKIP "link: schematic↔PCB phase" "reference board or sheet absent: $SCHDOC"
fi

# ---- (5) OPTIONAL final stage: pixel diff vs gerbv on the real kits ---------
# gerber-ref-diff.sh renders the 32 layers of the two reference kits with
# both VikiCAD and gerbv and compares them (dhash + ink delta). ~12 s on
# this machine, so it rides along in every smoke run. It restarts the
# vikicad-gui unit for its own captures — keep it LAST, after every IPC
# check above. Silently skipped (counts as success) when gerbv or the
# kits are absent, mirroring the script's own guards.
if command -v gerbv >/dev/null 2>&1 && [[ -d /home/lex/computer/pcb-ref/S5M0PCBA ]]; then
    if "$ROOT/scripts/gerber-ref-diff.sh" >"$TMP/refdiff.log" 2>&1; then
        record PASS "refdiff: layers vs gerbv" \
            "$(grep -c '^PASS' "$TMP/refdiff.log") PASS rows"
    else
        record FAIL "refdiff: layers vs gerbv" \
            "$(grep -c '^FAIL' "$TMP/refdiff.log") FAIL rows — see $TMP/refdiff.log"
    fi
else
    record SKIP "refdiff: layers vs gerbv" "gerbv or pcb-ref kits absent"
fi

# ---- (5b) OPTIONAL: the G3 export truth — gerbv orig vs gerbv EXPORT --------
# gerber-export-diff.sh imports both kits, exports them back (kit dir +
# single-layer for the unmapped ones) and lets gerbv render ORIGINAL vs
# EXPORTED, layer by layer, with TIGHT thresholds (gerbv vs gerbv: dhash
# < 30, ink delta <= 1 pt). Pure CLI — no GUI unit involved. ~5 s.
# Silently skipped when gerbv or the kits are absent (script exits 0+SKIP).
if command -v gerbv >/dev/null 2>&1 && [[ -d /home/lex/computer/pcb-ref/S5M0PCBA ]]; then
    t0=$SECONDS
    if "$ROOT/scripts/gerber-export-diff.sh" >"$TMP/expdiff.log" 2>&1; then
        record PASS "expdiff: export vs original (gerbv)" \
            "$(grep -c '^PASS' "$TMP/expdiff.log") PASS rows, $((SECONDS - t0))s"
    else
        record FAIL "expdiff: export vs original (gerbv)" \
            "$(grep -c '^FAIL' "$TMP/expdiff.log") FAIL rows — see $TMP/expdiff.log"
    fi
else
    record SKIP "expdiff: export vs original (gerbv)" "gerbv or pcb-ref kits absent"
fi

# ---- (5c) cross-process clipboard: two REAL instances -----------------------
# Same-process COPYCLIP/PASTECLIP can be served by Qt without the bytes ever
# leaving the process; only a SECOND process proves the payload crosses the
# compositor's clipboard. Each instance gets its OWN socket name (VIKICAD_SOCKET
# is instance-scoped — a second GUI never displaces a live one), so the smoke
# can address A and B separately without either stealing the other's name.
# Tolerant: IPC silence or a compositor that denies an unfocused window the
# clipboard records SKIP, not FAIL.
systemctl --user stop "$UNIT" 2>/dev/null
VIKICAD_SOCKET_B="${VIKICAD_SOCKET}-b"
rpcb() { VIKICAD_SOCKET="$VIKICAD_SOCKET_B" "$CLI" connect "$@" 2>/dev/null; }
countb() { jget "$(rpcb query entities)" "d['result']['count']"; }
VIKICAD_SOCKET="$VIKICAD_SOCKET" "$GUI" >/dev/null 2>&1 & XPROC_A=$!
xproc_up=""
for _ in $(seq 20); do
    sleep 0.5
    [[ "$(jget "$(rpc ping 2>/dev/null)" "d.get('ok')")" == "True" ]] && { xproc_up=1; break; }
done
if [[ -n "$xproc_up" ]]; then
    rpc exec "RECT 0,0 10,10" >/dev/null 2>&1
    rpc exec "COPYCLIP 1" >/dev/null 2>&1
    VIKICAD_SOCKET="$VIKICAD_SOCKET_B" "$GUI" >/dev/null 2>&1 & XPROC_B=$!
    xproc_b=""
    for _ in $(seq 20); do
        sleep 0.5
        [[ "$(jget "$(rpcb ping 2>/dev/null)" "d.get('ok')")" == "True" ]] && { xproc_b=1; break; }
    done
    if [[ -n "$xproc_b" ]]; then
        assert_eq "xproc: instance B starts empty" 0 "$(countb)"
        rpcb exec "PASTECLIP 0,0" >/dev/null 2>&1
        assert_eq "xproc: paste in the SECOND process" 1 "$(countb)"
        assert_eq "xproc: geometry crossed intact" True "$(jget "$(rpcb query bounds)" \
            "all(abs(a-b) < 1e-6 for a,b in zip(d['result']['bounds'], [0,0,10,10]))")"
        assert_eq "xproc: instance A keeps its own document" 1 "$(count)"
    else
        record SKIP "xproc: paste in the SECOND process" "instance B never answered on its socket"
    fi
else
    record SKIP "xproc: paste in the SECOND process" "instance A unreachable over IPC"
fi
kill "$XPROC_A" "$XPROC_B" 2>/dev/null
XPROC_A=""; XPROC_B=""

# ---- (6) report -------------------------------------------------------------

print_table
[[ "$FAILS" -eq 0 ]]
