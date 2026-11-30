"""Teste rápido pós-build: abre o editor, espera a porta, chama a API, salva print e lista de métodos.

  pzed smoke --editor tilezed --out smoke -- C:/PZTools/bin/TileZed.exe
  pzed smoke --editor worlded --tolerant --out smoke -- PZWorldEd.exe   # só avisa se não abrir

Saída em --out: <editor>.png, <editor>.methods.json (para pzed compare --methods-file) e
<editor>.smoke.json (resumo). Exit 1 se a API não responder (0 com --tolerant).
"""
import base64
import json
import os
import socket
import subprocess
import sys
import time

from .client import BridgeError, TcpClient
from .schema import PORTS

ST = "floors_exterior_street_01_0"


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


def steps_for(editor, tile):
    if editor == "tilezed":
        return [("doc.new", {"width": 32, "height": 32}, True),
                ("tile.fill", {"layer": "0_Floor", "x": 4, "y": 4, "w": 8, "h": 8, "tile": tile}, False),
                ("view.capture", {}, True)]
    if editor == "buildinged":
        return [("building.new", {"width": 8, "height": 6}, False), ("view.capture", {}, False)]
    return [("view.capture", {}, False)]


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
            for method, params, required in steps_for(editor, tile):
                step = {"method": method, "required": required}
                try:
                    res = c.call(method, params)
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
