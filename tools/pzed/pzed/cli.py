"""CLI pzed: controla TileZed/BuildingEd/WorldEd pelo pzbridge.

Exemplos:
  pzed status
  pzed tile.fill layer=0_Floor x=10 y=10 w=5 h=5 tile=floors_exterior_street_01_0
  pzed call view.capture '{"path":"C:/tmp/a.png"}'
  pzed run lote.tilezed.json            # pedido, array de comandos ou batch
  pzed validate D:/.../natal_comandos   # só confere o schema, não precisa do app
  pzed --inbox run lote.json            # grava na pasta inbox (para a nuvem)
  pzed --inbox --work D:/x/work status
  pzed doctor                           # confere pastas, token, portas, protocolo, tilesheets
  pzed run sala.json w=6 h=4 x=10 y=10  # template com {{w}}, {{x + w - 1}}
  pzed run lote.json --capture          # print de cada lote em work/prints/<data>/
  pzed replay work/pzed_log/20261130.ndjson
  pzed queue pause|resume|cancel|step|status|on|off
"""
import argparse
import base64
import glob
import json
import os
import sys

from . import __version__, calllog, lote, templates
from .client import BridgeError, InboxClient, TcpClient, discover, work_dir
from .schema import EDITORS, Schema

SUBCOMMANDS = ("call", "run", "validate", "methods", "describe", "status", "capture", "compare", "events", "mock",
               "doctor", "replay", "queue", "smoke", "reload", "bridge")
BACKUP_OVER = int(os.environ.get("PZED_BACKUP_OVER", "500"))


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


def load_request_file(path, variables=None):
    """Aceita: objeto JSON-RPC, objeto {method, params}, array de comandos. Devolve (method, params).

    Com {{var}} no arquivo (ou "vars" com padrões) aplica o template com as variáveis passadas.
    """
    with open(path, encoding="utf-8-sig") as f:
        data = json.load(f)
    if variables or (isinstance(data, dict) and "vars" in data) or templates.names_used(data):
        data = templates.apply(data, variables or {})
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


def _print_progress(ev):
    print(f"  ... {ev.get('done')}/{ev.get('total')}", file=sys.stderr, flush=True)


def do_call(a, schema, method, params, editor=None, label=None):
    editor = editor or a.editor or schema.default_editor(method, params)
    if not a.no_validate:
        if schema.get(editor, method) is None and not schema.editors_for(method):
            hint = schema.suggest(method)
            print(f"aviso: {method} não está no schema" + (f" (quis dizer: {', '.join(hint)}?)" if hint else "")
                  + "; enviando assim mesmo", file=sys.stderr)
        else:
            errs = schema.validate(editor, method, params)
            if errs:
                print(f"params inválidos para {method} ({editor}):", file=sys.stderr)
                for e in errs[:20]:
                    print("  - " + e, file=sys.stderr)
                return 2
            if schema.tracks_implementation() and not schema.is_implemented(editor, method):
                print(f"aviso: {method} ainda não está implementado no {editor} (o app deve recusar)", file=sys.stderr)
            if method == "batch":
                for c_ in params.get("commands", []):
                    m_ = c_.get("method", "")
                    if schema.tracks_implementation() and schema.get(editor, m_) and not schema.is_implemented(editor, m_):
                        print(f"aviso: {m_} (no lote) ainda não está implementado no {editor}", file=sys.stderr)
    c = _client(a, editor)
    if isinstance(c, InboxClient) and a.no_wait:
        rid = c.submit(method, params)
        print(f"gravado: {os.path.join(c.inbox, rid + '.json')}")
        return 0
    if isinstance(c, TcpClient) and getattr(a, "progress", False) and method == "batch":
        params = dict(params, progress=True)
        c.on_progress = _print_progress
    try:
        over = getattr(a, "backup_over", None)
        over = BACKUP_OVER if over is None else over
        if editor == "tilezed" and over > 0 and not params.get("dryRun"):
            n = lote.count_tiles(method, params)
            if n > over:
                try:
                    dest, how = lote.backup_active(c)
                    print(f"# backup ({n if n < lote.LARGE else 'muitos'} tiles > {over}): "
                          + (f"{dest} [{how}]" if dest else f"pulado: {how}"), file=sys.stderr)
                except (BridgeError, OSError) as e:
                    print(f"# backup falhou: {e}", file=sys.stderr)
        resp = c.call_raw(method, params)
        if "error" in resp:
            e = resp["error"]
            raise BridgeError(e.get("code", -32010), e.get("message", "erro"), e.get("data"))
        res = resp.get("result")
        ms = resp.get("ms")
        tries = f", {c.last_attempts} tentativas" if c.last_attempts > 1 else ""
        if ms is not None or tries:
            print(f"# {method}: {ms if ms is not None else '?'} ms no app{tries}", file=sys.stderr)
        if getattr(a, "capture", False) and editor in ("tilezed", "buildinged", "worlded"):
            md = schema.get(editor, "view.capture")
            props = set((md or {}).get("params", {}).get("properties", {})) or None
            try:
                shot = lote.Prints().save(c, label or params.get("label") or method, method, ms,
                                          resp.get("edited"), props)
                print(f"# print: {shot}", file=sys.stderr)
            except (BridgeError, OSError) as e:
                print(f"# print falhou: {e}", file=sys.stderr)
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


def _live_methods(a, e):
    """app.methods de um editor: do arquivo (--methods-file/--methods-dir) ou do app aberto."""
    files = []
    if a.methods_file:
        files.append(a.methods_file)
    if a.methods_dir:
        files.append(os.path.join(a.methods_dir, f"{e}.methods.json"))
    for f in files:
        if os.path.exists(f) and (a.methods_file != f or a.editor in (None, e)):
            with open(f, encoding="utf-8") as fh:
                data = json.load(fh)
            return data.get("methods", data if isinstance(data, list) else []), f
    if a.methods_file or a.methods_dir:
        return None, "sem arquivo"
    c = _client(a, e)
    try:
        return c.call("app.methods")["methods"], "app"
    finally:
        c.close()


def cmd_compare(a, schema):
    """Compara app.methods (app aberto ou arquivo) com o schema (nomes e campos dos params)."""
    rc = 0
    for e in ([a.editor] if a.editor else EDITORS):
        try:
            methods, src = _live_methods(a, e)
        except BridgeError as ex:
            print(f"{e}: {ex.message}")
            continue
        if methods is None:
            print(f"{e}: {src}")
            continue
        live = {m["name"]: m for m in methods}
        if a.save:
            d = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "schema", "app")
            os.makedirs(d, exist_ok=True)
            with open(os.path.join(d, f"{e}.methods.json"), "w", encoding="utf-8", newline="\n") as fh:
                json.dump({"methods": methods}, fh, ensure_ascii=False, indent=1)
                fh.write("\n")
            print(f"{e}: lista salva em schema/app/{e}.methods.json (rode schema/build_schema.py)")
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
        marked = {n for n in ours if schema.is_implemented(e, n)}
        if schema.tracks_implementation():
            wrong = sorted((marked - set(live)) - {"auth", "events.subscribe"})
            if wrong:
                rc = 1
                print("  marcados implemented mas ausentes no app: " + ", ".join(wrong))
        if a.missing:
            print("  ainda não implementados: " + ", ".join(sorted(set(ours) - set(live))))
    return 0 if a.warn_only else rc


def cmd_doctor(a, schema):
    from . import doctor
    rows = doctor.run(schema, ini=a.ini, tiles=a.tiles, timeout=min(a.timeout, 5))
    if a.json:
        _dump([r.to_dict() for r in rows])
        return 1 if any(r.status == doctor.ERR for r in rows) else 0
    return doctor.print_table(rows)


def cmd_replay(a, schema):
    """Reenvia as chamadas de um log ndjson (só as que deram certo; leitura pulada salvo --all)."""
    entries = calllog.read(a.file)
    rc = sent = skipped = 0
    for i, e in enumerate(entries):
        if a.start is not None and i < a.start or a.end is not None and i > a.end:
            continue
        method = e.get("method", "")
        if not e.get("ok", False) and not a.include_errors:
            skipped += 1
            continue
        if not a.all and calllog.is_read_only(method):
            skipped += 1
            continue
        if a.editor and e.get("editor") != a.editor:
            skipped += 1
            continue
        params = dict(e.get("params") or {})
        if a.dry_run:
            params["dryRun"] = True
        print(f"# [{i}] {e.get('editor')} {method}", file=sys.stderr)
        sent += 1
        r = do_call(a, schema, method, params, e.get("editor"))
        if r:
            rc = r
            if not a.keep_going:
                break
    print(f"{sent} reenviada(s), {skipped} pulada(s)", file=sys.stderr)
    return rc


QUEUE_ACTIONS = {"status": ("queue.status", {}), "pause": ("queue.pause", {}), "resume": ("queue.resume", {}),
                 "cancel": ("queue.cancel", {}), "step": ("queue.step", {}),
                 "on": ("view.stepMode", {"enabled": True}), "off": ("view.stepMode", {"enabled": False})}


def cmd_queue(a, schema):
    method, params = QUEUE_ACTIONS[a.action]
    return do_call(a, schema, method, dict(params), a.editor or "tilezed")


def cmd_reload(a, schema):
    """Relê folhas novas/alteradas e .tiles sem reiniciar o editor."""
    params = {}
    if a.all:
        params["all"] = True
    if a.names:
        params["names"] = a.names
    return do_call(a, schema, "tiles.reload", params, a.editor or "tilezed")


def cmd_bridge(a, schema):
    """Mostra ou grava token fixo/inbox de todo início (app.bridge / app.setBridge)."""
    params = {}
    if a.token_file is not None:
        params["tokenFile"] = a.token_file
    if a.inbox_dir is not None:
        params["inbox"] = a.inbox_dir
    method = "app.setBridge" if params else "app.bridge"
    return do_call(a, schema, method, params, a.editor or "tilezed")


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
    p.add_argument("--capture", action="store_true", help="print depois da chamada (work/prints/<data>/)")
    p.add_argument("--backup-over", type=int, default=None)
    p.add_argument("--progress", action="store_true")
    p = sp.add_parser("run", help="envia arquivo(s) JSON (pedido, batch ou array); chave=valor = variáveis do template")
    p.add_argument("files", nargs="+")
    p.add_argument("--dry-run", action="store_true", help="manda com dryRun:true")
    p.add_argument("--capture", action="store_true", help="print de cada lote em work/prints/<data>/NNN_<label>.png")
    p.add_argument("--backup-over", type=int, default=None,
                   help=f"backup do .tmx antes de lote com mais de N tiles (padrão {BACKUP_OVER}, 0 desliga)")
    p.add_argument("--progress", action="store_true", help="mostra o progresso do batch")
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
    p = sp.add_parser("compare", help="compara app.methods do app aberto (ou de arquivo) com o schema")
    p.add_argument("--missing", action="store_true", help="lista também os ainda não implementados")
    p.add_argument("--methods-file", help="result de app.methods salvo (ex.: artefato do CI)")
    p.add_argument("--methods-dir", help="pasta com <editor>.methods.json")
    p.add_argument("--save", action="store_true", help="grava a lista em schema/app/<editor>.methods.json")
    p.add_argument("--warn-only", action="store_true", help="só mostra; exit 0 mesmo com diferenças")
    p = sp.add_parser("doctor", help="confere pastas, token, portas, protocolo e tilesheets")
    p.add_argument("--ini", help="PZTools.ini (padrão: work/PZTools-portable/settings/PZTools.ini)")
    p.add_argument("--tiles", help="pasta Tiles a conferir")
    p.add_argument("--json", action="store_true")
    p = sp.add_parser("replay", help="reenvia as chamadas de um log pzed_log/*.ndjson")
    p.add_argument("file")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--all", action="store_true", help="reenvia também as chamadas só de leitura")
    p.add_argument("--include-errors", action="store_true", help="reenvia também as que deram erro")
    p.add_argument("--keep-going", action="store_true", help="não para no primeiro erro")
    p.add_argument("--start", type=int, help="1ª linha (índice, 0 = primeira)")
    p.add_argument("--end", type=int, help="última linha (índice)")
    p = sp.add_parser("queue", help="fila do app: pause, resume, cancel, step, status; on/off = passo a passo")
    p.add_argument("action", choices=sorted(QUEUE_ACTIONS))
    p = sp.add_parser("reload", help="relê folhas (PNG) novas/alteradas e .tiles sem reiniciar o editor")
    p.add_argument("names", nargs="*", help="folhas a recarregar mesmo sem mudança de data")
    p.add_argument("--all", action="store_true", help="recarrega todas as folhas")
    p = sp.add_parser("bridge", help="mostra a origem do token/inbox; com opções grava o que vale em todo início")
    p.add_argument("--token-file", help='arquivo do token fixo ("" esquece)')
    p.add_argument("--inbox-dir", help='pasta da inbox, ex.: <work>\\pzed_inbox ("" desliga)')
    p = sp.add_parser("smoke", help="teste pós-build (python -m pzed.smoke --help)")
    p.add_argument("rest", nargs=argparse.REMAINDER)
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
    if argv[:1] == ["smoke"]:
        from .smoke import main as smoke_main
        return smoke_main(argv[1:])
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
        files = [f for f in a.files if "=" not in f or os.path.exists(f)]
        variables = parse_kv([f for f in a.files if f not in files])
        for f in files:
            try:
                method, params = load_request_file(f, variables)
            except templates.TemplateError as e:
                print(f"{f}: {e}", file=sys.stderr)
                return 2
            if a.dry_run:
                params = dict(params, dryRun=True)
            print(f"# {f}", file=sys.stderr)
            label = params.get("label") or os.path.splitext(os.path.basename(f))[0]
            rc = do_call(a, schema, method, params, a.editor or editor_from_filename(f), label) or rc
            if rc:
                break
        return rc
    return {"validate": cmd_validate, "methods": cmd_methods, "describe": cmd_describe,
            "status": cmd_status, "capture": cmd_capture, "compare": cmd_compare, "events": cmd_events,
            "doctor": cmd_doctor, "replay": cmd_replay, "queue": cmd_queue,
            "reload": cmd_reload, "bridge": cmd_bridge}[a.cmd](a, schema)


if __name__ == "__main__":
    sys.exit(main())
