"""Teste rápido pós-build: abre o editor, espera a porta, chama a API, salva print e lista de métodos.

  pzed smoke --editor tilezed --out smoke -- C:/PZTools/bin/TileZed.exe
  pzed smoke --editor worlded --tolerant --out smoke -- PZWorldEd.exe   # só avisa se não abrir

Saída em --out: <editor>.png, <editor>.methods.json (para pzed compare --methods-file) e
<editor>.smoke.json (resumo). Exit 1 se a API não responder (0 com --tolerant).
"""
import base64
import json
import os
import shutil
import socket
import subprocess
import sys
import time

from .client import BridgeError, TcpClient
from .schema import PORTS

ST = "floors_exterior_street_01_0"
RELOAD_SHEET = "pzed_smoke_reload_01"


def add_reload_sheet(log=print):
    """Copia uma folha da pasta Tiles com nome novo (depois do app aberto), para tiles.reload achar."""
    tiles = os.environ.get("PZTOOLS_TILES_DIR")
    if not tiles:
        return None
    for sub in ("2x", ""):
        folder = os.path.join(tiles, sub) if sub else tiles
        if not os.path.isdir(folder):
            continue
        for name in sorted(os.listdir(folder)):
            if name.lower().endswith(".png") and not name.startswith(RELOAD_SHEET):
                dest = os.path.join(folder, RELOAD_SHEET + ".png")
                shutil.copyfile(os.path.join(folder, name), dest)
                log(f"  folha nova para tiles.reload: {dest}")
                return dest
    return None


def wait_port(port, timeout, proc=None):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc is not None and proc.poll() is not None:
            return False
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                return True
        except OSError:
            time.sleep(0.5)
    return False


def steps_for(editor, tile, out="."):
    if editor == "tilezed":
        return [("doc.new", {"width": 32, "height": 32}, True),
                ("tile.fill", {"layer": "0_Floor", "x": 4, "y": 4, "w": 8, "h": 8, "tile": tile}, False),
                ("app.bridge", {}, True),
                ("tiles.reload", {}, True),
                ("tile.fill", {"layer": "0_Floor", "x": 14, "y": 4, "w": 4, "h": 4,
                               "tile": RELOAD_SHEET + "_0"}, False),
                ("view.capture", {}, True)]
    if editor == "buildinged":
        return [("building.new", {"width": 8, "height": 6}, False),
                ("room.create", {"name": "Smoke", "internalName": "bedroom"}, False),
                ("room.paint", {"room": "bedroom", "x": 1, "y": 1, "w": 4, "h": 3}, False),
                ("door.add", {"x": 2, "y": 4, "dir": "N"}, False),
                ("tiles.categories", {}, False),
                ("view.capture", {}, False)]
    work = os.path.abspath(os.path.join(out, "worlded_work"))
    return [("world.new", {"path": os.path.join(work, "smoke.pzw"), "width": 2, "height": 2,
                           "gridFormat": "native-256", "overwrite": True}, False),
            ("bmp.add", {"path": os.path.join(work, "smoke_bmp.png"), "x": 0, "y": 0,
                         "create": True, "w": 1, "h": 1}, False),
            ("spawn.add", {"cell": [0, 0], "x": 10, "y": 10}, False),
            ("zone.add", {"cell": [0, 0], "type": "TownZone", "x": 0, "y": 0, "w": 64, "h": 64}, False),
            ("world.luaFiles", {"spawnPoints": os.path.join(work, "spawnpoints.lua"),
                                "objects": os.path.join(work, "objects.lua")}, False),
            ("lua.write", {"kind": "spawnPoints"}, False),
            ("lua.write", {"kind": "objects"}, False),
            ("spawnmap.paint", {"cell": [0, 0], "value": 128,
                                "path": os.path.join(work, "spawnmap.png")}, False),
            ("world.save", {}, False),
            ("view.capture", {}, False)]


def run(editor, command, out, port=None, wait=120.0, tolerant=False, tile=ST, env=None, log=print):
    port = port or PORTS[editor]
    os.makedirs(out, exist_ok=True)
    summary = {"editor": editor, "port": port, "command": command, "steps": [], "ok": False}
    proc = None
    if command:
        e = dict(os.environ)
        e.setdefault("QT_QPA_PLATFORM", "offscreen")
        e.setdefault("PZTOOLS_NO_SETUP_DIALOG", "1")
        e.update(env or {})
        proc = subprocess.Popen(command, env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    rc = 0
    try:
        if not wait_port(port, wait, proc):
            why = "o processo terminou" if proc is not None and proc.poll() is not None else f"{wait:.0f}s sem abrir"
            log(f"{'AVISO' if tolerant else 'ERRO'}: {editor} não abriu a porta {port} ({why})")
            summary["error"] = why
            return 0 if tolerant else 1
        c = TcpClient(editor, port=port, timeout=60)
        try:
            t0 = time.time()
            info = None
            while time.time() - t0 < 30:
                try:
                    info = c.call("app.info")
                    break
                except BridgeError as ex:
                    if ex.code == -32000:
                        raise
                    c.close()
                    time.sleep(1)
            if info is None:
                raise BridgeError(-32010, "app.info não respondeu")
            summary["info"] = info
            log(f"{editor}: {info.get('editor')} v{info.get('version')} protocolo {info.get('protocol')}")
            methods = c.call("app.methods")
            with open(os.path.join(out, f"{editor}.methods.json"), "w", encoding="utf-8") as f:
                json.dump(methods, f, ensure_ascii=False, indent=1)
            log(f"{editor}: {len(methods.get('methods', []))} métodos")
            names = {m.get("name") for m in methods.get("methods", [])}
            for method, params, required in steps_for(editor, tile, out):
                step = {"method": method, "required": required}
                uses_reload = str(params.get("tile", "")).startswith(RELOAD_SHEET)
                if method not in names or (uses_reload and "tiles.reload" not in names):
                    log(f"  pulado {method} (este build não tem)")
                    continue
                try:
                    if method == "tiles.reload":
                        step["sheet"] = add_reload_sheet(log)
                    res = c.call(method, params)
                    if method == "tiles.reload":
                        step["result"] = res
                        log(f"  tiles.reload: +{res.get('addedCount')} novas, "
                            f"{res.get('reloadedCount')} recarregadas, {res.get('missingCount')} faltando")
                        if step["sheet"] and RELOAD_SHEET not in res.get("added", []):
                            raise BridgeError(-32010, f"tiles.reload não achou {RELOAD_SHEET}", res)
                    step["ok"], step["ms"] = True, c.last_ms
                    if method == "view.capture" and res.get("pngBase64"):
                        png = os.path.join(out, f"{editor}.png")
                        with open(png, "wb") as f:
                            f.write(base64.b64decode(res["pngBase64"]))
                        step["png"] = png
                    log(f"  ok    {method} ({c.last_ms} ms)")
                except BridgeError as ex:
                    step["ok"], step["error"] = False, ex.to_dict()
                    log(f"  {'ERRO ' if required else 'aviso'} {method}: {ex.message}")
                    if required and not tolerant:
                        rc = 1
                summary["steps"].append(step)
            # Fecha pelo caminho normal (app.quit) e confere que o processo sai sozinho.
            if proc is not None and "app.quit" in names and not info.get("mock"):
                step = {"method": "app.quit", "required": False}
                try:
                    c.call("app.quit", {"force": True})
                    proc.wait(30)
                    step["ok"], step["exitCode"] = True, proc.returncode
                    log(f"  ok    app.quit (saiu com {proc.returncode})")
                except (BridgeError, subprocess.TimeoutExpired) as ex:
                    step["ok"], step["error"] = False, str(ex)
                    log(f"  aviso app.quit: {ex}")
                summary["steps"].append(step)
        except BridgeError as ex:
            log(f"{'AVISO' if tolerant else 'ERRO'}: API do {editor} não respondeu: {ex.message}")
            summary["error"] = ex.message
            return 0 if tolerant else 1
        finally:
            c.close()
        summary["ok"] = rc == 0
        return rc
    finally:
        with open(os.path.join(out, f"{editor}.smoke.json"), "w", encoding="utf-8") as f:
            json.dump(summary, f, ensure_ascii=False, indent=1)
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                proc.kill()


def main(argv):
    import argparse
    ap = argparse.ArgumentParser(prog="pzed smoke", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--editor", default="tilezed", choices=list(PORTS))
    ap.add_argument("--port", type=int)
    ap.add_argument("--out", default="smoke")
    ap.add_argument("--wait", type=float, default=120.0, help="segundos esperando a porta abrir")
    ap.add_argument("--tolerant", action="store_true", help="só avisa se não abrir ou não responder")
    ap.add_argument("--tile", default=ST)
    ap.add_argument("command", nargs=argparse.REMAINDER, help="-- comando que abre o editor (vazio = já aberto)")
    a = ap.parse_args(argv)
    cmd = a.command[1:] if a.command[:1] == ["--"] else a.command
    return run(a.editor, cmd, a.out, a.port, a.wait, a.tolerant, a.tile)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
