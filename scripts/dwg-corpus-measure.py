#!/usr/bin/env python3
"""Mesure rejouable d'un dwg2dxf sur un corpus DWG.

Pour chaque fichier : code de retour, temps, RSS, taille du DXF produit,
presence du `0/EOF` final, nombre d'entites dans ENTITIES et dans BLOCKS,
et le premier message d'erreur. Une ligne JSON par fichier sur stdout.

Sert a comparer deux binaires (systeme vs build dedie) sur le MEME corpus,
avec les memes colonnes — c'est la preuve attendue par la carte DWG-B1.

Usage:
  scripts/dwg-corpus-measure.py --binary BIN --outdir DIR [--timeout S] [FICHIER.dwg ...]

Sans FICHIER, prend les DWG du corpus du coffre (FOND DE PLAN MTL) s'il existe.
Le DXF produit est supprime apres mesure (les .stderr sont conserves) : un
corpus de plans peut peser plusieurs Go.
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys
import time

CORPUS_DIR = ("/mnt/ssd120/ConceptsVariables/Concepts Variables/11-TPlants/DATA/"
              "exemples/Autocad_donnees/base de donnee/Fond de plan MTL")


def dxf_stats(path):
    """(eof_final, nb_entites_ENTITIES, nb_entites_BLOCKS, derniere_ligne_non_vide)."""
    if not os.path.exists(path):
        return (None, None, None, None)
    section = None
    ent_entities = 0
    ent_blocks = 0
    pending_code = None
    last_nonempty = ""
    eof = False
    with open(path, "r", errors="replace") as fh:
        for raw in fh:
            line = raw.rstrip("\n").rstrip("\r")
            if line.strip():
                last_nonempty = line.strip()
            if pending_code is None:
                pending_code = line.strip()
                continue
            code, val = pending_code, line.strip()
            pending_code = None
            if code == "0":
                if val == "SECTION":
                    section = "?"
                elif val == "ENDSEC":
                    section = None
                elif val == "EOF":
                    eof = True
                elif section == "ENTITIES":
                    ent_entities += 1
                elif section == "BLOCKS":
                    ent_blocks += 1
            elif code == "2" and section == "?":
                section = val
    return (eof, ent_entities, ent_blocks, last_nonempty)


def run(binary, dwg, outdir, timeout_s):
    base = os.path.basename(dwg).replace(".dwg", "")
    out = os.path.join(outdir, base + ".dxf")
    errfile = os.path.join(outdir, base + ".stderr")
    if os.path.exists(out):
        os.unlink(out)
    t0 = time.time()
    with open(errfile, "w") as err:
        try:
            proc = subprocess.run(
                ["/usr/bin/time", "-f", "RSSKB=%M", binary, "-y", "-o", out, dwg],
                stdout=subprocess.DEVNULL, stderr=err, timeout=timeout_s,
            )
            rc = proc.returncode
        except subprocess.TimeoutExpired:
            rc = "TIMEOUT"
    dt = time.time() - t0
    txt = open(errfile, errors="replace").read()
    m = re.search(r"RSSKB=(\d+)", txt)
    outsize = os.path.getsize(out) if os.path.exists(out) else 0
    eof, ne, nb, last = dxf_stats(out)
    firsterr = ""
    for line in txt.splitlines():
        if line.strip() and not line.startswith("RSSKB="):
            firsterr = line.strip()[:160]
            break
    rec = dict(dwg=os.path.basename(dwg), dwgsize=os.path.getsize(dwg), rc=rc,
               wall=round(dt, 2), rss_mb=round(int(m.group(1)) / 1024, 1) if m else None,
               outsize=outsize, eof=eof, n_ent=ne, n_block_ent=nb,
               last=last, err=firsterr)
    if os.path.exists(out):
        os.unlink(out)
    return rec


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", required=True)
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--timeout", type=int, default=900)
    ap.add_argument("files", nargs="*")
    a = ap.parse_args()
    files = a.files
    if not files:
        files = sorted(glob.glob(os.path.join(CORPUS_DIR, "*.dwg")))
        files += sorted(glob.glob(os.path.join(CORPUS_DIR, "FICHIER INSTALLATION CAD", "*.dwg")))
    if not files:
        sys.exit("aucun DWG : donner des chemins ou monter le corpus du coffre")
    os.makedirs(a.outdir, exist_ok=True)
    for dwg in files:
        print(json.dumps(run(a.binary, dwg, a.outdir, a.timeout)), flush=True)


if __name__ == "__main__":
    main()
