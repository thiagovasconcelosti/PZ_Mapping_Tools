"""Ajudas para lotes: contar tiles (para backup), backup do .tmx, prints automáticos."""
import base64
import os
import re
import shutil
import time

from .calllog import is_read_only

LARGE = 10 ** 9  # métodos em massa sem tamanho conhecido (lua.exec, terrain.fromBmp...)
_BULK = ("lua.exec", "terrain.fromBmp", "bmp.apply", "automap.run", "blend.cleanup")


def _area(p):
    try:
        return max(1, int(p.get("w", 1))) * max(1, int(p.get("h", 1)))
    except (TypeError, ValueError):
        return 1


def count_tiles(method, params):
    """Estimativa de quantos tiles a chamada muda (para decidir o backup)."""
    params = params or {}
    if params.get("dryRun"):
        return 0
    if method == "batch":
        return sum(count_tiles(c.get("method", ""), c.get("params") or {}) for c in params.get("commands", []))
    if method in _BULK:
        return LARGE
    if is_read_only(method) or method.startswith(("app.", "doc.", "undo.", "view.", "queue.", "action.list")):
        return 0
    if method == "tile.replace" and "w" not in params:
        return LARGE
    for k in ("tiles", "cells", "points"):
        if isinstance(params.get(k), list):
            return len(params[k])
    if isinstance(params.get("rows"), list):
        return sum(len(r) if isinstance(r, (str, list)) else 1 for r in params["rows"])
    if isinstance(params.get("rects"), list):
        n = 0
        for r in params["rects"]:
            if isinstance(r, list) and len(r) >= 4:
                n += max(1, r[2]) * max(1, r[3])
            elif isinstance(r, dict):
                n += _area(r)
        return n
    if "x" in params and "y" in params:
        return _area(params)
    return 1


def backup_dir():
    if os.environ.get("PZED_BACKUP_DIR"):
        return os.environ["PZED_BACKUP_DIR"]
    from .client import work_dir
    return os.path.join(work_dir(), "backups")


def backup_active(client, out_dir=None):
    """Cópia com data do documento ativo. Devolve (caminho, como) ou (None, motivo).

    Documento salvo e acessível: cópia do arquivo (o app nem fica sabendo).
    Com alterações não salvas: doc.save para a cópia e doc.save de volta no caminho original
    (o editor continua com o mesmo arquivo aberto).
    """
    docs = client.call("doc.list").get("docs", [])
    active = next((d for d in docs if d.get("active")), docs[0] if docs else None)
    if not active:
        return None, "nenhum documento aberto"
    path = active.get("path") or ""
    if not path:
        return None, "documento ainda sem arquivo (salve antes para ter backup)"
    out_dir = out_dir or backup_dir()
    os.makedirs(out_dir, exist_ok=True)
    stem, ext = os.path.splitext(os.path.basename(path.replace("\\", "/")))
    dest = os.path.join(out_dir, f"{stem}_{time.strftime('%Y%m%d-%H%M%S')}{ext or '.tmx'}")
    if not active.get("modified") and os.path.isfile(path):
        shutil.copy2(path, dest)
        return dest, "cópia do arquivo"
    client.call("doc.save", {"path": os.path.abspath(dest)})
    client.call("doc.save", {"path": path})
    return dest, "doc.save"


def prints_root():
    if os.environ.get("PZED_PRINTS"):
        return os.environ["PZED_PRINTS"]
    from .client import work_dir
    return os.path.join(work_dir(), "prints")


def slug(text, n=40):
    s = re.sub(r"[^A-Za-z0-9_-]+", "_", text or "").strip("_")
    return (s or "print")[:n]


class Prints:
    """work/prints/<AAAA-MM-DD>/NNN_<label>.png + index.md."""

    def __init__(self, root=None, day=None, margin=2):
        self.dir = os.path.join(root or prints_root(), day or time.strftime("%Y-%m-%d"))
        self.margin = margin

    def next_number(self):
        nums = [int(m.group(1)) for f in (os.listdir(self.dir) if os.path.isdir(self.dir) else [])
                for m in [re.match(r"(\d{3,})_", f)] if m]
        return max(nums, default=0) + 1

    def capture_params(self, edited, editor_schema_props=None):
        if not edited:
            return {}
        m = self.margin
        p = {"x": max(0, edited["x"] - m), "y": max(0, edited["y"] - m),
             "w": edited["w"] + 2 * m, "h": edited["h"] + 2 * m}
        if "level" in edited:
            p["level"] = edited["level"]
        if editor_schema_props is not None:
            p = {k: v for k, v in p.items() if k in editor_schema_props}
        return p

    def save(self, client, label, method="", ms=None, edited=None, editor_schema_props=None):
        """Tira o print (região mudada quando o app informa) e anota no índice. Devolve o caminho."""
        os.makedirs(self.dir, exist_ok=True)
        n = self.next_number()
        name = f"{n:03d}_{slug(label)}.png"
        dest = os.path.join(self.dir, name)
        params = self.capture_params(edited, editor_schema_props)
        res = client.call("view.capture", params)
        if res.get("pngBase64"):
            with open(dest, "wb") as f:
                f.write(base64.b64decode(res["pngBase64"]))
        elif res.get("capturePath") or res.get("path"):
            shutil.copyfile(res.get("capturePath") or res["path"], dest)
        else:
            raise OSError("view.capture não devolveu imagem")
        index = os.path.join(self.dir, "index.md")
        new = not os.path.exists(index)
        region = (f"{edited['x']},{edited['y']} {edited['w']}x{edited['h']}" if edited else "vista atual")
        with open(index, "a", encoding="utf-8", newline="\n") as f:
            if new:
                f.write(f"# Prints {os.path.basename(self.dir)}\n\n| # | Hora | Lote | Método | ms | Região | Arquivo |\n"
                        "| --- | --- | --- | --- | --- | --- | --- |\n")
            f.write(f"| {n:03d} | {time.strftime('%H:%M:%S')} | {label} | {method} | "
                    f"{'' if ms is None else ms} | {region} | ![{name}]({name}) |\n")
        return dest
