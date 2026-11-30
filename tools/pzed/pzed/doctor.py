"""pzed doctor: confere o ambiente em 1 comando e diz o que fazer em cada problema."""
import configparser
import glob
import json
import os
import socket
import sys

from . import PROTOCOL
from .client import BridgeError, TcpClient, bridge_home, discover, read_token, work_dir
from .schema import EDITORS, PORTS

OK, WARN, ERR, INFO = "ok", "aviso", "ERRO", "info"
CATALOGS = ("Tilesets.txt", "TMXConfig.txt", "BuildingTiles.txt", "BuildingFurniture.txt", "BuildingTemplates.txt")
APP_NAMES = {"tilezed": "TileZed", "buildinged": "BuildingEd", "worlded": "PZWorldEd"}


class Row:
    def __init__(self, check, status, detail, fix=""):
        self.check, self.status, self.detail, self.fix = check, status, detail, fix

    def to_dict(self):
        return {"check": self.check, "status": self.status, "detail": self.detail, "fix": self.fix}


def port_open(port, host="127.0.0.1", timeout=0.5):
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def tiles_layout(path):
    """(válido, detalhe). A pasta Tiles precisa de 2x/ ou 1x/ com PNGs (PNG solto é lido na escala errada)."""
    if not path:
        return False, "não definida"
    if not os.path.isdir(path):
        return None, f"{path} (não acessível daqui)"
    for scale in ("2x", "1x"):
        d = os.path.join(path, scale)
        if os.path.isdir(d):
            n = len(glob.glob(os.path.join(d, "*.png")))
            if n:
                return True, f"{path} ({scale}: {n} PNG)"
    loose = len(glob.glob(os.path.join(path, "*.png")))
    if loose:
        return False, f"{path} tem {loose} PNG soltos mas nenhuma subpasta 2x/ ou 1x/"
    return False, f"{path} sem PNG em 2x/ nem 1x/"


def config_layout(path):
    if not path:
        return False, "não definida"
    if not os.path.isdir(path):
        return None, f"{path} (não acessível daqui)"
    for cand in (path, os.path.join(path, "config")):
        missing = [c for c in CATALOGS if not os.path.isfile(os.path.join(cand, c))]
        if not missing:
            return True, cand
    return False, f"{path}: faltam {', '.join(missing)}"


def game_layout(path):
    if not path:
        return None, "não definida (opcional)"
    if not os.path.isdir(path):
        return None, f"{path} (não acessível daqui)"
    base = path[:-6] if os.path.basename(path.rstrip("/\\")).lower() == "media" else path
    media = os.path.join(base, "media")
    if os.path.isdir(media) and any(os.path.exists(os.path.join(media, x))
                                    for x in ("lua", "texturepacks", "newtiledefinitions.tiles")):
        return True, base
    return False, f"{path}: sem media/lua, media/texturepacks"


def find_ini(explicit=None):
    cands = [explicit, os.environ.get("PZTOOLS_INI"),
             os.path.join(work_dir(), "PZTools-portable", "settings", "PZTools.ini")]
    for c in cands:
        if c and os.path.isfile(c):
            return c
    return None


def read_ini_paths(ini):
    cp = configparser.ConfigParser(interpolation=None, strict=False)
    try:
        with open(ini, encoding="utf-8-sig", errors="replace") as f:
            cp.read_file(f)
    except (OSError, configparser.Error):
        return {}
    sec = cp["Paths"] if cp.has_section("Paths") else {}
    return {"tiles": sec.get("TilesDirectory", ""), "config": sec.get("ConfigDirectory", ""),
            "game": sec.get("ProjectZomboidDirectory", "")}


def _protocol_ok(theirs):
    return str(theirs or "").split(".")[:2] == PROTOCOL.split(".")[:2]


def run(schema=None, ini=None, tiles=None, timeout=3.0):
    rows = []
    v = sys.version_info
    rows.append(Row("python", OK if v >= (3, 9) else ERR, f"{v.major}.{v.minor}.{v.micro}",
                    "" if v >= (3, 9) else "instale Python 3.9+ (setup\\instalar.bat)"))

    home = bridge_home()
    rows.append(Row("pasta pzbridge", OK if os.path.isdir(home) else WARN, home,
                    "" if os.path.isdir(home) else "abra um editor uma vez: ele cria a pasta e o token"))
    token = read_token()
    src = "PZBRIDGE_TOKEN" if os.environ.get("PZBRIDGE_TOKEN") else os.path.join(home, "token")
    rows.append(Row("token", OK if token else ERR, src if token else "não encontrado",
                    "" if token else f"abra o TileZed (gera {os.path.join(home, 'token')}) ou defina PZBRIDGE_TOKEN"))

    cfg = os.path.join(home, "config.json")
    if os.path.exists(cfg):
        try:
            with open(cfg, encoding="utf-8") as f:
                data = json.load(f)
            inbox = data.get("inboxRoot")
            if inbox and not os.path.isdir(inbox):
                rows.append(Row("config.json", WARN, f"inboxRoot {inbox} não existe",
                                f"crie a pasta ou corrija inboxRoot em {cfg}"))
            else:
                rows.append(Row("config.json", OK, f"inboxRoot {inbox}" if inbox else "sem inboxRoot (inbox desligada)"))
        except (OSError, ValueError) as e:
            rows.append(Row("config.json", ERR, f"inválido: {e}", f"corrija ou apague {cfg}"))
    else:
        rows.append(Row("config.json", INFO, "não existe (só precisa para a pasta inbox)",
                        f'opcional: {cfg} com {{"inboxRoot": "{os.path.join(work_dir(), "pzed_inbox")}"}}'))

    live = {}
    for e in EDITORS:
        disc = discover(e)
        port = (disc or {}).get("port") or PORTS[e]
        if not port_open(port):
            st = WARN if e != "worlded" else INFO
            stale = f" (descoberta antiga: pid {disc.get('pid')})" if disc else ""
            rows.append(Row(f"porta {port} {e}", st, "fechada" + stale,
                            f"abra o {APP_NAMES[e]}" + (" (WorldEd ainda pode não ter servidor)" if e == "worlded" else "")))
            continue
        c = TcpClient(e, port=port, timeout=timeout)
        c.log = False
        try:
            info = c.call("app.info")
        except BridgeError as ex:
            fix = "token diferente do app: apague o token e reabra o app" if ex.code == -32000 else "veja o log do app"
            rows.append(Row(f"porta {port} {e}", ERR, f"aberta, mas: {ex.message}", fix))
            c.close()
            continue
        proto = info.get("protocol")
        rows.append(Row(f"porta {port} {e}", OK, f"{info.get('editor')} v{info.get('version')}"
                        + (" (mock)" if info.get("mock") else "")))
        rows.append(Row(f"protocolo {e}", OK if _protocol_ok(proto) else ERR,
                        f"app {proto}, pzed {PROTOCOL}",
                        "" if _protocol_ok(proto) else "atualize o pzed (git pull) ou baixe o build novo (setup\\baixar-build.ps1)"))
        live[e] = c

    paths = None
    for e in ("tilezed", "buildinged"):
        c = live.get(e)
        if not c:
            continue
        try:
            paths = c.call("app.paths")
            paths["_from"] = f"app.paths ({e})"
            break
        except BridgeError:
            continue
    if paths is None:
        ini_path = find_ini(ini)
        paths = read_ini_paths(ini_path) if ini_path else {}
        paths["_from"] = ini_path or "variáveis PZTOOLS_*"
    if tiles:
        paths["tiles"] = tiles
    paths.setdefault("tiles", os.environ.get("PZTOOLS_TILES_DIR", ""))
    paths.setdefault("config", os.environ.get("PZTOOLS_CONFIG_DIR", ""))
    if not paths.get("tiles"):
        paths["tiles"] = os.environ.get("PZTOOLS_TILES_DIR", "")

    ok_, det = tiles_layout(paths.get("tiles"))
    if ok_ is None and paths.get("tilesValid") is not None:
        ok_ = bool(paths.get("tilesValid"))
        det += f"; o app diz {'válida' if ok_ else 'inválida'}"
    rows.append(Row("pasta Tiles", OK if ok_ else (WARN if ok_ is None else ERR), f"{det} [{paths['_from']}]",
                    "" if ok_ else 'aponte para a pasta que contém 2x/ (pzed call app.setPaths tiles="..." e app.restart, '
                                   'ou setup\\compilar.bat -Tiles "...")'))
    ok_, det = config_layout(paths.get("config"))
    if ok_ is None and paths.get("configValid") is not None:
        ok_ = bool(paths.get("configValid"))
    rows.append(Row("pasta config", OK if ok_ else (WARN if ok_ is None else ERR), det,
                    "" if ok_ else "aponte para a pasta com Tilesets.txt, TMXConfig.txt e BuildingTiles.txt (app.setPaths config=...)"))
    ok_, det = game_layout(paths.get("game"))
    if ok_ is None and paths.get("gameValid"):
        ok_ = True
    rows.append(Row("pasta do jogo", OK if ok_ else (INFO if ok_ is None else WARN), det,
                    "" if ok_ else "opcional: app.setPaths game=\"...\\ProjectZomboid\""))

    tz = live.get("tilezed")
    if tz:
        try:
            miss = tz.call("tiles.missing")
            items = miss.get("missing") or miss.get("tilesets") or []
            n = miss.get("count", len(items))
            names = ", ".join((i.get("name") if isinstance(i, dict) else str(i)) for i in items[:5])
            rows.append(Row("tiles.missing", OK if not n else ERR, f"{n} folha(s) faltando" + (f": {names}" if n else ""),
                            "" if not n else "copie as folhas para <Tiles>\\2x (caminho esperado em cada item) e rode app.restart"))
        except BridgeError as ex:
            rows.append(Row("tiles.missing", INFO if ex.code == -32601 else WARN, ex.message,
                            "o app ainda não tem tiles.missing (build antigo)" if ex.code == -32601 else ""))

    if schema is not None:
        for e, c in live.items():
            try:
                names = {m["name"] for m in c.call("app.methods")["methods"]}
            except BridgeError:
                continue
            ours = set(schema.names(e))
            only_app = sorted(names - ours - {"auth"})
            rows.append(Row(f"schema {e}", OK if not only_app else WARN,
                            f"app {len(names)} métodos, schema {len(ours)}"
                            + (f"; só no app: {', '.join(only_app[:6])}" if only_app else ""),
                            "" if not only_app else "rode python schema/build_schema.py (ou pzed compare --save)"))
    for c in live.values():
        c.close()
    return rows


def print_table(rows, out=None):
    out = out or sys.stdout
    w1 = max(len(r.check) for r in rows)
    w2 = max(len(r.status) for r in rows)
    for r in rows:
        out.write(f"{r.check:<{w1}}  {r.status:<{w2}}  {r.detail}\n")
        if r.fix and r.status in (ERR, WARN, INFO):
            out.write(f"{'':<{w1}}  {'':<{w2}}  -> {r.fix}\n")
    bad = sum(r.status == ERR for r in rows)
    warn = sum(r.status == WARN for r in rows)
    out.write(f"\n{bad} erro(s), {warn} aviso(s)\n")
    return 1 if bad else 0
