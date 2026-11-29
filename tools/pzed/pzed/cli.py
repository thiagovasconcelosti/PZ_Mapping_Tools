"""CLI pzed: controla TileZed/BuildingEd/WorldEd pelo pzbridge.

Exemplos:
  pzed status
  pzed tile.fill layer=0_Floor x=10 y=10 w=5 h=5 tile=floors_exterior_street_01_0
  pzed call view.capture '{"path":"C:/tmp/a.png"}'
  pzed run lote.tilezed.json            # pedido, array de comandos ou batch
  pzed validate D:/.../natal_comandos   # só confere o schema, não precisa do app
  pzed --inbox run lote.json            # grava na pasta inbox (para a nuvem)
  pzed --inbox --work D:/x/work status
"""
import argparse
import base64
import glob
import json
import os
import sys

from . import __version__
from .client import BridgeError, InboxClient, TcpClient, discover, work_dir
from .schema import EDITORS, Schema

SUBCOMMANDS = ("call", "run", "validate", "methods", "describe", "status", "capture", "compare", "events", "mock")


def parse_kv(args):
    """['x=1', 'tile=a_0', '{"y":2}'] -> dict. Valor JSON se possível, senão texto."""
    out = {}
    for a in args:
        a = a.strip()
        if a.startswith("{"):
            out.update(json.loads(a))
            continue
        if "=" not in a:
            raise SystemExit(f"argumento inválido '{a}': use chave=valor ou JSON")
        k, v = a.split("=", 1)
        try:
            out[k] = json.loads(v)
        except ValueError:
            out[k] = v
    return out


def editor_from_filename(path):
    parts = os.path.basename(path).split(".")
    for p in parts[1:-1]:
        if p in EDITORS:
            return p
    return None


def load_request_file(path):
    """Aceita: objeto JSON-RPC, objeto {method, params}, array de comandos. Devolve (method, params)."""
    with open(path, encoding="utf-8-sig") as f:
        data = json.load(f)
    if isinstance(data, list):
        return "batch", {"commands": data}
    if isinstance(data, dict) and "method" in data:
        return data["method"], data.get("params") or {}
    if isinstance(data, dict) and "commands" in data:
        return "batch", data
    raise ValueError("formato desconhecido (esperado pedido JSON-RPC, {commands} ou array)")


def iter_json_files(paths):
    for p in paths:
        if os.path.isdir(p):
            for f in sorted(glob.glob(os.path.join(p, "**", "*.json"), recursive=True)):
                if os.sep + "done" + os.sep not in f:
                    yield f
        else:
            yield p


def _dump(obj, out=None):
    out = out or sys.stdout
    json.dump(obj, out, ensure_ascii=False, indent=1)
    out.write("\n")


def _client(a, editor):
    if a.inbox or os.environ.get("PZED_MODE") == "inbox":
        return InboxClient(editor, root=a.work, timeout=a.timeout)
    return TcpClient(editor, port=a.port, timeout=a.timeout)


def _strip_png(res, save_dir=None):
    """Tira base64 gigante da saída; grava em arquivo se pedido."""
    if isinstance(res, dict):
        for key in ("pngBase64",):
            if key in res:
                b = res.pop(key)
                if save_dir:
                    os.makedirs(save_dir, exist_ok=True)
                    p = os.path.join(save_dir, "capture.png")
                    with open(p, "wb") as f:
                        f.write(base64.b64decode(b))
                    res["savedTo"] = p
                else:
                    res[key] = f"<{len(b)} bytes base64>"
        for v in res.values():
            if isinstance(v, dict):
                _strip_png(v, save_dir)
    return res


def do_call(a, schema, method, params, editor=None):
    editor = editor or a.editor or schema.default_editor(method, params)
    if not a.no_validate:
        errs = schema.validate(editor, method, params)
        if errs:
            print(f"params inválidos para {method} ({editor}):", file=sys.stderr)
            for e in errs[:20]:
                print("  - " + e, file=sys.stderr)
            return 2
    c = _client(a, editor)
    if isinstance(c, InboxClient) and a.no_wait:
        rid = c.submit(method, params)
        print(f"gravado: {os.path.join(c.inbox, rid + '.json')}")
        return 0
    try:
        res = c.call(method, params)
    except BridgeError as e:
        print(f"erro {e.code}: {e.message}", file=sys.stderr)
        if e.data:
            _dump(e.data, sys.stderr)
        return 1
    finally:
        c.close()
    _dump(_strip_png(res))
    return 0


def cmd_validate(a, schema):
    total_files = bad_files = total_cmds = 0
    for f in iter_json_files(a.paths):
        total_files += 1
        try:
            method, params = load_request_file(f)
        except ValueError as e:
            if "formato desconhecido" in str(e):
                if not a.quiet:
                    print(f"pula  {f}: não é pedido")
                total_files -= 1
                continue
            print(f"ERRO  {f}: {e}")
            bad_files += 1
            continue
        except OSError as e:
            print(f"ERRO  {f}: {e}")
            bad_files += 1
            continue
        editor = a.editor or editor_from_filename(f) or schema.default_editor(method, params)
        n = len(params.get("commands", [])) if method == "batch" else 1
        total_cmds += n
        errs = schema.validate(editor, method, params)
        if errs:
            bad_files += 1
            print(f"ERRO  {f} [{editor}] {len(errs)} problema(s):")
            for e in errs[: a.max_errors]:
                print("   - " + e)
            if len(errs) > a.max_errors:
                print(f"   ... +{len(errs) - a.max_errors}")
        elif not a.quiet:
            print(f"ok    {f} [{editor}] {n} comando(s)")
    print(f"\n{total_files} arquivo(s), {total_cmds} comando(s), {bad_files} com erro")
    return 1 if bad_files else 0


def cmd_methods(a, schema):
    rows = [m for m in schema.methods
            if (not a.editor or a.editor in m["editors"]) and (a.phase is None or m["phase"] == a.phase)]
    seen = set()
    for m in rows:
        key = m["name"] + "|" + ",".join(m["editors"])
        if key in seen:
            continue
        seen.add(key)
        eds = "todos" if len(m["editors"]) == 3 else ",".join(m["editors"])
        print(f"{m['name']:<22} {eds:<11} f{m['phase']} {'*' if m['mutates'] else ' '} {m['description']}")
    print("\n* = altera o documento (aceita label, dryRun, capture)")
    return 0


def cmd_describe(a, schema):
    eds = [a.editor] if a.editor else schema.editors_for(a.method)
    if not eds:
        print(f"método desconhecido: {a.method}", file=sys.stderr)
        return 2
    for e in eds:
        m = schema.get(e, a.method)
        if m:
            _dump({"editor": e, **m})
    return 0


def cmd_status(a, schema):
    print(f"{'editor':<11} {'porta':<6} {'estado':<10} info")
    rc = 1
    for e in EDITORS:
        c = TcpClient(e, port=a.port if a.editor == e else None, timeout=3)
        try:
            info = c.call("app.info")
            rc = 0
            docs = info.get("activeDoc") or "-"
            print(f"{e:<11} {c.port:<6} {'aberto':<10} v{info.get('version')} protocolo {info.get('protocol')} doc {docs}")
        except BridgeError as ex:
            d = discover(e)
            st = "sem token" if ex.code == -32000 else "fechado"
            print(f"{e:<11} {c.port:<6} {st:<10} {'(descoberta: ' + json.dumps(d) + ')' if d else ''}")
        finally:
            c.close()
    box = os.path.join(a.work or work_dir(), "pzed_inbox")
    print(f"\ninbox: {box} {'(existe)' if os.path.isdir(box) else '(não existe)'}")
    return rc


def cmd_capture(a, schema):
    p = {}
    if a.region:
        x, y, w, h = (int(v) for v in a.region.split(","))
        p["region"] = {"x": x, "y": y, "w": w, "h": h}
    if a.level is not None:
        p["level"] = a.level
    if a.scale:
        p["scale"] = a.scale
    editor = a.editor or "tilezed"
    c = _client(a, editor)
    try:
        res = c.call("view.capture", p)  # base64, salvo aqui (o app pode estar noutro disco)
    except BridgeError as e:
        print(f"erro {e.code}: {e.message}", file=sys.stderr)
        return 1
    finally:
        c.close()
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    if "pngBase64" in res:
        with open(a.out, "wb") as f:
            f.write(base64.b64decode(res["pngBase64"]))
    elif res.get("capturePath") or res.get("path"):
        import shutil
        shutil.copyfile(res.get("capturePath") or res["path"], a.out)
    print(f"{a.out} ({res.get('width')}x{res.get('height')})")
    return 0


def cmd_compare(a, schema):
    """Compara app.methods do app aberto com o schema (nomes e campos dos params)."""
    rc = 0
    for e in ([a.editor] if a.editor else EDITORS):
        c = _client(a, e)
        try:
            live = {m["name"]: m for m in c.call("app.methods")["methods"]}
        except BridgeError as ex:
            print(f"{e}: {ex.message}")
            continue
        finally:
            c.close()
        ours = {n: schema.get(e, n) for n in schema.names(e)}
        print(f"== {e}: app {len(live)} métodos, schema {len(ours)}")
        extra = sorted(set(live) - set(ours) - {"auth"})
        if extra:
            rc = 1
            print("  só no app: " + ", ".join(extra))
        common = {"label", "dryRun", "capture", "doc"}
        for n in sorted(set(live) & set(ours)):
            lp = set((live[n].get("params") or {}).get("properties", {})) - common
            op = set(ours[n]["params"].get("properties", {})) - common
            if lp != op:
                rc = 1
                print(f"  {n}: só no app {sorted(lp - op)} · só no schema {sorted(op - lp)}")
        if a.missing:
            print("  ainda não implementados: " + ", ".join(sorted(set(ours) - set(live))))
    return rc


def cmd_events(a, schema):
    c = TcpClient(a.editor or "tilezed", port=a.port)
    try:
        c.call("events.subscribe", {"types": a.types} if a.types else {})
        print("ouvindo eventos (Ctrl+C sai)", file=sys.stderr)
        while True:
            ev = c.wait_event()
            if ev is not None:
                print(json.dumps(ev, ensure_ascii=False), flush=True)
    except KeyboardInterrupt:
        return 0
    except BridgeError as e:
        print(f"erro {e.code}: {e.message}", file=sys.stderr)
        return 1
    finally:
        c.close()


def build_parser():
    ap = argparse.ArgumentParser(prog="pzed", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", action="version", version=f"pzed {__version__}")
    ap.add_argument("-e", "--editor", choices=EDITORS, help="alvo (padrão: deduzido do método)")
    ap.add_argument("--port", type=int, help="porta TCP (padrão: descoberta ou 47801/2/3)")
    ap.add_argument("--inbox", action="store_true", help="usa a pasta inbox em vez de TCP")
    ap.add_argument("--work", help=f"raiz de pzed_inbox/ e pzed_outbox/ (padrão {work_dir()}, env PZED_WORK)")
    ap.add_argument("--no-wait", action="store_true", help="inbox: só grava o pedido, não espera resposta")
    ap.add_argument("--timeout", type=float, default=120.0)
    ap.add_argument("--no-validate", action="store_true", help="não confere params antes de enviar")
    ap.add_argument("--schema", help="schema alternativo (padrão: tools/pzed/schema/pzbridge.schema.json)")
    sp = ap.add_subparsers(dest="cmd")

    p = sp.add_parser("call", help="chama um método: pzed call tile.set layer=0_Floor x=1 y=1 tile=a_0")
    p.add_argument("method")
    p.add_argument("args", nargs="*")
    p = sp.add_parser("run", help="envia arquivo(s) JSON (pedido, batch ou array)")
    p.add_argument("files", nargs="+")
    p.add_argument("--dry-run", action="store_true", help="manda com dryRun:true")
    p = sp.add_parser("validate", help="confere arquivo(s)/pasta(s) contra o schema, sem o app")
    p.add_argument("paths", nargs="+")
    p.add_argument("-q", "--quiet", action="store_true", help="só mostra erros")
    p.add_argument("--max-errors", type=int, default=10)
    p = sp.add_parser("methods", help="lista os métodos")
    p.add_argument("--phase", type=int)
    p = sp.add_parser("describe", help="mostra o schema de um método")
    p.add_argument("method")
    sp.add_parser("status", help="quais editores estão abertos")
    p = sp.add_parser("capture", help="print da vista para PNG")
    p.add_argument("out")
    p.add_argument("--region", help="x,y,w,h")
    p.add_argument("--level", type=int)
    p.add_argument("--scale", type=float)
    p = sp.add_parser("compare", help="compara app.methods do app aberto com o schema")
    p.add_argument("--missing", action="store_true", help="lista também os ainda não implementados")
    p = sp.add_parser("events", help="mostra eventos ao vivo")
    p.add_argument("types", nargs="*")
    p = sp.add_parser("mock", help="sobe o servidor falso (python -m pzed.mock --help)")
    p.add_argument("rest", nargs=argparse.REMAINDER)
    return ap


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv[:1] == ["mock"]:
        from .mock import main as mock_main
        return mock_main(argv[1:])
    # atalho: "pzed tile.fill k=v ..." == "pzed call tile.fill k=v ..."
    skip = False
    for i, x in enumerate(argv):
        if skip:
            skip = False
            continue
        if x in ("-e", "--editor", "--port", "--timeout", "--schema", "--work"):
            skip = True
            continue
        if x.startswith("-"):
            continue
        if x not in SUBCOMMANDS and (("." in x and not x.endswith(".json")) or x == "batch"):
            argv.insert(i, "call")
        break
    ap = build_parser()
    a = ap.parse_args(argv)
    if not a.cmd:
        ap.print_help()
        return 0
    if a.cmd == "mock":
        from .mock import main as mock_main
        return mock_main(a.rest)
    if sys.platform == "win32":
        try:
            sys.stdout.reconfigure(encoding="utf-8")
        except (AttributeError, ValueError):
            pass
    schema = Schema.load(a.schema)
    if a.cmd == "call":
        return do_call(a, schema, a.method, parse_kv(a.args))
    if a.cmd == "run":
        rc = 0
        for f in a.files:
            method, params = load_request_file(f)
            if a.dry_run:
                params = dict(params, dryRun=True)
            print(f"# {f}", file=sys.stderr)
            rc = do_call(a, schema, method, params, a.editor or editor_from_filename(f)) or rc
            if rc:
                break
        return rc
    return {"validate": cmd_validate, "methods": cmd_methods, "describe": cmd_describe,
            "status": cmd_status, "capture": cmd_capture, "compare": cmd_compare, "events": cmd_events}[a.cmd](a, schema)


if __name__ == "__main__":
    sys.exit(main())
