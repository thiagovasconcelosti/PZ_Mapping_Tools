"""Log de toda chamada em <work>/pzed_log/<AAAAMMDD>.ndjson (1 JSON por linha) e leitura para replay.

Desligar: PZED_LOG=0. Outra pasta: PZED_LOG_DIR.
"""
import json
import os
import threading
import time

_lock = threading.Lock()
_BIG = 2000  # strings maiores que isto (base64 de print) não vão para o log


def log_dir():
    if os.environ.get("PZED_LOG_DIR"):
        return os.environ["PZED_LOG_DIR"]
    from .client import work_dir
    return os.path.join(work_dir(), "pzed_log")


def enabled():
    return os.environ.get("PZED_LOG", "1").lower() not in ("0", "false", "no", "off")


def _shrink(v):
    if isinstance(v, str) and len(v) > _BIG:
        return f"<{len(v)} caracteres omitidos>"
    if isinstance(v, dict):
        return {k: _shrink(x) for k, x in v.items()}
    if isinstance(v, list):
        return [_shrink(x) for x in v]
    return v


def current_file():
    return os.path.join(log_dir(), time.strftime("%Y%m%d") + ".ndjson")


def record(editor, transport, method, params, response=None, error=None, client_ms=None, attempts=1):
    """Grava 1 linha. Nunca levanta exceção (log não pode quebrar a chamada)."""
    if not enabled() or method == "auth":
        return None
    entry = {"t": time.strftime("%Y-%m-%dT%H:%M:%S"), "editor": editor, "transport": transport,
             "method": method, "params": _shrink(params or {})}
    if error is not None:
        entry["ok"] = False
        entry["error"] = _shrink(error)
    else:
        entry["ok"] = True
        if isinstance(response, dict):
            entry["result"] = _shrink(response.get("result"))
            for k in ("ms", "edited"):
                if k in response:
                    entry[k] = response[k]
    if client_ms is not None:
        entry["clientMs"] = client_ms
    if attempts > 1:
        entry["attempts"] = attempts
    try:
        path = current_file()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        line = json.dumps(entry, ensure_ascii=False)
        with _lock, open(path, "a", encoding="utf-8", newline="\n") as f:
            f.write(line + "\n")
        return path
    except OSError:
        return None


def read(path):
    """Linhas do log (ignora linhas quebradas)."""
    out = []
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line:
                continue
            try:
                e = json.loads(line)
            except ValueError:
                continue
            e.setdefault("line", n)
            out.append(e)
    return out


READ_ONLY = ("app.ping", "app.info", "app.methods", "app.paths", "doc.list", "undo.history", "layer.list",
             "tile.get", "selection.get", "view.capture", "view.get", "action.list", "queue.status",
             "tiles.missing", "events.subscribe")


def is_read_only(method, schema=None, editor=None):
    if method in READ_ONLY or method.endswith((".list", ".get", ".info", ".search", ".status", ".query",
                                               ".lint", ".categories")):
        return True
    return False
