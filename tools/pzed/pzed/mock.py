"""Servidor falso que imita o pzbridge (TCP NDJSON + inbox) para testar sem o app.

  python -m pzed.mock                     # os 3 editores, portas 47801-47803
  python -m pzed.mock --editor tilezed --port 0 --inbox work

TileZed tem modelo real (camadas, tiles, undo, print PNG). BuildingEd/WorldEd
guardam cada comando válido como objeto, com ids, para testar lotes.
"""
import argparse
import base64
import copy
import json
import os
import secrets
import socketserver
import struct
import sys
import threading
import time
import zlib

from . import PROTOCOL, __version__
from .client import bridge_home, work_dir
from .schema import EDITORS, PORTS, Schema

TZ_LAYERS = ["Floor", "FloorOverlay", "FloorOverlay2", "FloorOverlay3", "FloorOverlay4",
             "FloorOverlay5", "FloorOverlay6", "Curbs", "Walls", "Walls2", "Furniture",
             "Furniture2", "Furniture3", "Furniture4", "Vegetation"]  # WorldEd/MapBaseXML.txt


class RpcError(Exception):
    def __init__(self, code, message, data=None):
        super().__init__(message)
        self.code, self.message, self.data = code, message, data


def E(name, msg, data=None):
    codes = {"invalid_params": -32602, "method_not_found": -32601, "unauthorized": -32000,
             "no_document": -32001, "not_found": -32002, "out_of_bounds": -32003, "busy": -32004,
             "script_error": -32005, "paused": -32006, "cancelled": -32007, "internal": -32010}
    return RpcError(codes[name], msg, data)


# ---------- PNG mínimo ----------

def png_bytes(w, h, rows):
    """rows: lista de bytes RGB por linha."""
    raw = b"".join(b"\x00" + r for r in rows)

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def tile_color(name):
    h = zlib.crc32(name.rsplit("_", 1)[0].encode())
    return bytes((((h >> 16) & 0xFF) | 0x30, ((h >> 8) & 0xFF) | 0x30, (h & 0xFF) | 0x30))


# ---------- Documento ----------

class Doc:
    def __init__(self, editor, path, **kw):
        self.editor, self.path = editor, path
        self.modified = False
        self.state = {"objects": [], "next": 0}
        if editor == "tilezed":
            w, h, lv = kw.get("width", 300), kw.get("height", 300), kw.get("levels", 1)
            self.state.update(width=w, height=h, layers=[])
            for z in range(lv):
                for n in TZ_LAYERS:
                    self.state["layers"].append({"name": f"{z}_{n}", "type": "tile", "level": z,
                                                 "visible": True, "tiles": {}})
                self.state["layers"].append({"name": f"{z}_Lots", "type": "object", "level": z,
                                             "visible": True, "tiles": {}})
            self.state.update(roomdefs=[])
        else:
            self.state.update(kw)
        self.undo = []   # [(label, snapshot_antes)]
        self.redo = []
        self.macro = None  # [label, snapshot, depth]

    # undo por snapshot (simples e correto)
    def begin(self, label):
        if self.macro:
            self.macro[2] += 1
        else:
            self.macro = [label, copy.deepcopy(self.state), 1]

    def end(self, record=True):
        if not self.macro:
            raise E("invalid_params", "undo.end sem undo.begin")
        self.macro[2] -= 1
        if self.macro[2] == 0:
            label, snap, _ = self.macro
            self.macro = None
            if record and snap != self.state:
                self.undo.append((label, snap))
                self.redo.clear()
                self.modified = True

    def layer(self, name):
        for L in self.state.get("layers", []):
            if L["name"] == name:
                return L
        raise E("not_found", f"camada '{name}' não existe", {"layers": [L["name"] for L in self.state["layers"]]})

    def bounds(self, x, y, w=1, h=1):
        W, H = self.state["width"], self.state["height"]
        if x < 0 or y < 0 or x + w > W or y + h > H:
            raise E("out_of_bounds", f"({x},{y},{w},{h}) fora do mapa {W}x{H}")


# ---------- Editor falso ----------

COMMON_PARAMS = {"label", "dryRun", "capture", "doc", "editor", "progress", "progressEvery"}


def infer_rect(params, result=None):
    """Mesma regra do servidor: área mudada a partir dos params (x/y/w/h, rects, points...)."""
    res = result if isinstance(result, dict) else {}

    def rect_of(v):
        if isinstance(v, dict) and isinstance(v.get("x"), (int, float)) and isinstance(v.get("y"), (int, float)):
            return [int(v["x"]), int(v["y"]), max(1, int(v.get("w", v.get("width", 1)))),
                    max(1, int(v.get("h", v.get("height", 1))))]
        if isinstance(v, list) and len(v) >= 2 and all(isinstance(a, (int, float)) for a in v[:2]):
            if len(v) >= 4 and all(isinstance(a, (int, float)) for a in v[2:4]):
                return [int(v[0]), int(v[1]), max(1, int(v[2])), max(1, int(v[3]))]
            return [int(v[0]), int(v[1]), 1, 1]
        return None

    def unite(rs):
        rs = [r for r in rs if r]
        if not rs:
            return None
        x0, y0 = min(r[0] for r in rs), min(r[1] for r in rs)
        x1, y1 = max(r[0] + r[2] for r in rs), max(r[1] + r[3] for r in rs)
        return [x0, y0, x1 - x0, y1 - y0]

    for k in ("changed", "bounds"):
        r = rect_of(res.get(k))
        if r:
            return r
    if all(isinstance(params.get(k), (int, float)) for k in ("x1", "y1", "x2", "y2")):
        x0, x1 = sorted((params["x1"], params["x2"]))
        y0, y1 = sorted((params["y1"], params["y2"]))
        return [x0, y0, x1 - x0 + 1, y1 - y0 + 1]
    if isinstance(params.get("x"), (int, float)) and isinstance(params.get("y"), (int, float)):
        return [params["x"], params["y"], max(1, params.get("w", 1)), max(1, params.get("h", 1))]
    for k in ("rect", "region"):
        r = rect_of(params.get(k))
        if r:
            return r
    for k in ("rects", "points", "path", "cells", "polygon", "tiles"):
        if isinstance(params.get(k), list):
            r = unite([rect_of(v) for v in params[k]])
            if r:
                return r
    return None


def infer_level(params):
    if isinstance(params.get("level"), int):
        return params["level"]
    layer = params.get("layer")
    if isinstance(layer, str) and "_" in layer and layer.split("_", 1)[0].lstrip("-").isdigit():
        return int(layer.split("_", 1)[0])
    return 0


class MockEditor:
    def __init__(self, editor, schema, delay=0.0, all_methods=False):
        self.editor, self.schema, self.delay = editor, schema, delay
        self.all_methods = all_methods
        self.docs, self.active = {}, None
        self.lock = threading.RLock()
        self.subscribers = []  # (handler, types)
        self.log = []          # (method, params) aceitos
        self.busy_next = 0     # testes: as próximas N chamadas respondem busy (retryable)
        self.paused = False
        self.step_mode = False
        self.last_edited = None
        self._edit = None
        self.conn = None

    def has(self, method):
        md = self.schema.get(self.editor, method)
        return md is not None and (self.all_methods or self.schema.is_implemented(self.editor, method))

    def not_found(self, method):
        others = self.schema.editors_for(method)
        hint = [n for n in self.schema.suggest(method, self.editor) if self.has(n)]
        md = self.schema.get(self.editor, method)
        if md is not None:
            msg = f"{method} ainda não está implementado no {self.editor} (o mock aceita com --all)"
        else:
            msg = f"{method} não existe no {self.editor}" + (f" (use {', '.join(others)})" if others else "")
        if hint:
            msg += f" (quis dizer '{hint[0]}'?)"
        return E("method_not_found", msg, {"didYouMean": hint})

    # ----- infra -----
    def doc(self, params):
        p = params.get("doc") or self.active
        if p is None or p not in self.docs:
            raise E("no_document", "nenhum documento aberto" if p is None else f"documento não aberto: {p}")
        return self.docs[p]

    def emit(self, etype, **data):
        msg = {"type": etype, **data}
        for h, types in list(self.subscribers):
            if not types or etype in types:
                h.notify(msg)

    def handle(self, method, params, conn=None):
        """Executa 1 pedido (já autenticado). Retorna result ou levanta RpcError."""
        with self.lock:
            self._edit = None
            self.conn = conn
            if self.delay:
                time.sleep(self.delay)
            if self.busy_next > 0 and method not in ("app.ping",) and not method.startswith("queue."):
                self.busy_next -= 1
                raise E("busy", "o editor está com uma janela aberta; tente de novo",
                        {"retryable": True, "reason": "dialog"})
            if not self.has(method):
                raise self.not_found(method)
            md = self.schema.get(self.editor, method)
            if method == "batch" and params.get("dryRun"):
                self.doc(params)
                return self.batch_dry_run(params)
            errs = self.schema.validate(self.editor, method, params)
            if errs:
                raise E("invalid_params", errs[0], {"errors": errs})
            if md["mutates"] and params.get("dryRun"):
                self.doc(params)
                return {"dryRun": True, "would": method}
            fn = getattr(self, "m_" + method.replace(".", "_"), None)
            if md["mutates"]:
                d = self.doc(params)
                snap = copy.deepcopy(d.state)
                d.begin(params.get("label") or f"IA: {method}")
                try:
                    res = fn(params) if fn else self.generic(md, params)
                except Exception:
                    d.state = snap  # comando falhou: nada muda
                    d.end(record=False)
                    raise
                d.end()
                self.log.append((method, params))
                self._note_edit(params, res)
                if self._edit:
                    x, y, w, h, lv = self._edit
                    self.last_edited = {"x": x, "y": y, "w": w, "h": h, "level": lv}
                    self.emit("edited", rect={"x": x, "y": y, "w": w, "h": h}, level=lv, method=method)
                self.emit("doc.changed", source="bridge", doc=d.path, undoIndex=len(d.undo))
                cap = params.get("capture")
                if cap:
                    res = dict(res or {})
                    res["capture"] = self.m_view_capture(cap if isinstance(cap, dict) else {})
                return res
            res = fn(params) if fn else self.generic(md, params)
            self.log.append((method, params))
            return res

    def _note_edit(self, params, result):
        r = infer_rect(params, result)
        if not r:
            return
        lv = infer_level(params)
        if self._edit:
            x0, y0 = min(self._edit[0], r[0]), min(self._edit[1], r[1])
            x1 = max(self._edit[0] + self._edit[2], r[0] + r[2])
            y1 = max(self._edit[1] + self._edit[3], r[1] + r[3])
            self._edit = (x0, y0, x1 - x0, y1 - y0, lv)
        else:
            self._edit = (r[0], r[1], r[2], r[3], lv)

    def batch_dry_run(self, p):
        """Valida cada item como o app: método existe, params obrigatórios e tipos; com "quis dizer"."""
        problems, warnings, results = [], [], []
        for i, c in enumerate(p.get("commands", [])):
            m = c.get("method", "") if isinstance(c, dict) else ""
            cp = dict(c.get("params") or {}) if isinstance(c, dict) else {}
            if m == "batch" or m.startswith("undo."):
                problems.append({"index": i, "method": m, "code": -32602,
                                 "message": f"'{m}' não é permitido dentro de batch"})
                results.append({"error": problems[-1]})
                continue
            if not self.has(m):
                e = self.not_found(m)
                problems.append({"index": i, "method": m, "code": e.code, "message": e.message,
                                 "didYouMean": e.data["didYouMean"]})
                results.append({"error": problems[-1]})
                continue
            md = self.schema.get(self.editor, m)
            props = md["params"].get("properties", {})
            for k in cp:
                if k not in props and k not in COMMON_PARAMS:
                    near = [q for q in props if _near(k, q)]
                    warnings.append({"index": i, "method": m, "param": k, "didYouMean": near,
                                     "message": f"{m}: parâmetro desconhecido '{k}'"
                                     + (f" (quis dizer '{near[0]}'?)" if near else "")})
            cp = {k: v for k, v in cp.items() if k in props or k in COMMON_PARAMS}
            errs = self.schema.validate(self.editor, m, cp)
            if errs:
                for e in errs:
                    problems.append({"index": i, "method": m, "code": -32602, "message": e})
                results.append({"error": problems[-1]})
                continue
            results.append({"dryRun": True, "would": m})
        out = {"dryRun": True, "ok": not problems, "count": len(p.get("commands", [])),
               "results": results, "problems": problems}
        if warnings:
            out["warnings"] = warnings
        return out

    def generic(self, md, params):
        """BuildingEd/WorldEd: guarda o comando como objeto e devolve id se o result pedir."""
        res = {}
        props = md["result"].get("properties", {})
        if md["mutates"]:
            d = self.doc(params)
            oid = d.state["next"]
            d.state["next"] += 1
            clean = {k: v for k, v in params.items() if k not in ("label", "dryRun", "capture", "doc")}
            d.state["objects"].append({"id": oid, "method": md["name"], **clean})
            for k in ("object", "room", "lot", "road", "zone", "index"):
                if k in props:
                    res[k] = oid
        for k, s in props.items():
            if k not in res:
                res[k] = {"array": [], "boolean": True, "integer": 0, "string": ""}.get(
                    s.get("type") if isinstance(s.get("type"), str) else "", None)
        if "ok" in props:
            res["ok"] = True
        return res

    # ----- núcleo -----
    def m_app_ping(self, p):
        return {"pong": True, "t": int(time.time() * 1000)}

    def m_app_info(self, p):
        r = {"editor": self.editor, "version": f"mock {__version__}", "protocol": PROTOCOL,
             "docs": list(self.docs), "activeDoc": self.active, "mock": True,
             "paused": self.paused, "stepMode": self.step_mode, "queued": 0}
        if self.last_edited:
            r["lastEdited"] = self.last_edited
        return r

    def m_app_methods(self, p):
        return {"methods": [m for m in self.schema.methods if self.editor in m["editors"] and self.has(m["name"])]}

    def _queue(self):
        return {"paused": self.paused, "stepMode": self.step_mode, "waitingStep": False, "queued": 0,
                "executing": False}

    def m_queue_status(self, p):
        return self._queue()

    def m_queue_pause(self, p):
        self.paused = not p.get("dryRun") or self.paused
        return self._queue()

    def m_queue_resume(self, p):
        self.paused = self.paused and bool(p.get("dryRun"))
        return self._queue()

    def m_queue_cancel(self, p):
        return {"running": False, "dropped": 0}

    def m_queue_step(self, p):
        return {"approved": False}

    def m_view_stepMode(self, p):
        if "enabled" in p and not p.get("dryRun"):
            self.step_mode = bool(p["enabled"])
        return {"enabled": self.step_mode}

    def m_view_get(self, p):
        docs = [{"path": k, "x": 0, "y": 0, "scale": 1.0, "level": 0, "active": k == self.active} for k in self.docs]
        r = dict(next((d for d in docs if d["active"]), {}))
        r["docs"] = docs
        return r

    def m_doc_list(self, p):
        return {"docs": [{"path": k, "type": self.editor, "modified": d.modified, "active": k == self.active}
                         for k, d in self.docs.items()]}

    def _add_doc(self, path, **kw):
        d = Doc(self.editor, path, **kw)
        self.docs[path] = d
        self.active = path
        self.emit("doc.opened", source="bridge", doc=path)
        return {"doc": path}

    def m_doc_open(self, p):
        path = p["path"]
        if path in self.docs:
            self.active = path
            return {"doc": path}
        if path.endswith(".mockjson") and os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                st = json.load(f)
            r = self._add_doc(path)
            self.docs[path].state = _unpack(st)
            return r
        return self._add_doc(path, width=300, height=300, levels=1)

    def _new_name(self, ext):
        return f"untitled-{len(self.docs) + 1}.{ext}"

    def m_doc_new(self, p):
        r = self._add_doc(p.get("path") or self._new_name("tmx"), width=p.get("width", 256),
                          height=p.get("height", 256), levels=1)
        if p.get("layers"):
            self.docs[r["doc"]].state["layers"] = [
                {"name": n, "type": "tile", "level": int(n.split("_", 1)[0]) if n.split("_", 1)[0].lstrip("-").isdigit()
                 else 0, "visible": True, "tiles": {}} for n in p["layers"]]
        return r

    def m_building_new(self, p):
        return self._add_doc(p.get("path") or self._new_name("tbx"), width=p["width"], height=p["height"],
                             floors=p.get("floors", 1))

    def m_world_new(self, p):
        return self._add_doc(p.get("path") or self._new_name("pzw"), width=p["width"], height=p["height"])

    def m_world_open(self, p):
        return self.m_doc_open(p)

    def m_doc_save(self, p):
        d = self.doc(p)
        path = p.get("path") or d.path
        if path != d.path:  # como o app: salvar com outro caminho muda o arquivo do documento
            self.docs.pop(d.path, None)
            if self.active == d.path:
                self.active = path
            d.path = path
            self.docs[path] = d
        if p.get("path"):
            os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
            with open(path, "w", encoding="utf-8") as f:
                json.dump(_pack(d.state), f)
        d.modified = False
        self.emit("doc.saved", source="bridge", doc=path)
        return {"path": path}

    def m_doc_close(self, p):
        d = self.doc(p)
        if d.modified and not p.get("force"):
            raise E("busy", "documento modificado; use force:true")
        del self.docs[d.path]
        self.active = next(iter(self.docs), None)
        return {"ok": True}

    def m_doc_activate(self, p):
        if p["path"] not in self.docs:
            raise E("not_found", f"documento não aberto: {p['path']}")
        self.active = p["path"]
        return {"ok": True}

    def m_undo_undo(self, p):
        d = self.doc(p)
        for _ in range(p.get("steps", 1)):
            if not d.undo:
                break
            label, snap = d.undo.pop()
            d.redo.append((label, d.state))
            d.state = snap
        self.emit("doc.changed", source="bridge", doc=d.path, undoIndex=len(d.undo))
        return {"index": len(d.undo)}

    def m_undo_redo(self, p):
        d = self.doc(p)
        for _ in range(p.get("steps", 1)):
            if not d.redo:
                break
            label, st = d.redo.pop()
            d.undo.append((label, d.state))
            d.state = st
        self.emit("doc.changed", source="bridge", doc=d.path, undoIndex=len(d.undo))
        return {"index": len(d.undo)}

    def m_undo_history(self, p):
        d = self.doc(p)
        return {"index": len(d.undo), "entries": [{"text": t} for t, _ in d.undo]
                + [{"text": t, "undone": True} for t, _ in reversed(d.redo)]}

    def m_undo_begin(self, p):
        self.doc(p).begin(p["label"])
        return {"ok": True}

    def m_undo_end(self, p):
        self.doc(p).end()
        return {"ok": True}

    def m_batch(self, p):
        results = []
        stop = p.get("stopOnError", True)
        failed = None
        for i, c in enumerate(p["commands"]):
            cp = dict(c.get("params", {}))
            if p.get("doc") and "doc" not in cp:
                cp["doc"] = p["doc"]
            if not self.has(c["method"]):
                e = self.not_found(c["method"])
                raise RpcError(e.code, f"batch parou no comando {i} ({c['method']}): {e.message}",
                               {"failedAt": i, "results": results})
            md = self.schema.get(self.editor, c["method"])
            fn = getattr(self, "m_" + c["method"].replace(".", "_"), None)
            try:
                res = fn(cp) if fn else self.generic(md, cp)
                results.append(res)
                if md["mutates"]:
                    self._note_edit(cp, res)
            except RpcError as e:
                results.append({"error": {"code": e.code, "message": e.message}})
                if failed is None:
                    failed = i
                if stop:
                    raise RpcError(e.code, f"batch parou no comando {i} ({c['method']}): {e.message}",
                                   {"failedAt": i, "results": results})
            done, total = i + 1, len(p["commands"])
            every = p.get("progressEvery", 50)
            if total > every and (done % every == 0 or done == total):
                self.progress(done, total, p.get("progress"))
        out = {"results": results}
        if failed is not None:
            out["failedAt"] = failed
        return out

    def progress(self, done, total, to_requester):
        msg = {"type": "progress", "id": getattr(self.conn, "current_id", None), "done": done, "total": total}
        sent = set()
        for h, types in list(self.subscribers):
            if not types or "progress" in types:
                h.notify(msg)
                sent.add(id(h))
        if to_requester and self.conn is not None and id(self.conn) not in sent:
            self.conn.notify(msg)

    def m_action_list(self, p):
        return {"actions": [{"name": n, "text": n[6:], "checkable": False, "checked": False,
                             "enabled": True, "shortcut": ""} for n in ("actionSave", "actionUndo", "actionRedo")]}

    def m_action_trigger(self, p):
        if p["name"] not in ("actionSave", "actionUndo", "actionRedo"):
            raise E("not_found", f"ação '{p['name']}' não existe")
        return {"ok": True}

    def _ok(self, p):
        return {"ok": True}

    m_view_center = m_view_zoom = m_view_level = m_view_follow = _ok

    def m_events_subscribe(self, p):
        raise RuntimeError("tratado na conexão")

    def m_view_capture(self, p):
        d = self.doc(p)
        st = d.state
        if self.editor == "tilezed":
            r = p.get("region")
            if not isinstance(r, dict) and "x" in p and "y" in p:
                r = {"x": p["x"], "y": p["y"], "w": p.get("w", 1), "h": p.get("h", 1)}
            if not isinstance(r, dict):
                r = {"x": 0, "y": 0, "w": st["width"], "h": st["height"]}
            r = {"x": max(0, r["x"]), "y": max(0, r["y"]),
                 "w": max(1, min(r["w"], st["width"] - max(0, r["x"]))),
                 "h": max(1, min(r["h"], st["height"] - max(0, r["y"])))}
            lv = p.get("level", 0)
            s = max(1, int(p.get("scale", 4)))
            layers = [L for L in st["layers"] if L["level"] == lv and L["type"] == "tile" and L["visible"]]
            rows = []
            for ty in range(r["y"], r["y"] + r["h"]):
                row = bytearray()
                for tx in range(r["x"], r["x"] + r["w"]):
                    c = b"\x20\x20\x20"
                    for L in layers:
                        t = L["tiles"].get((tx, ty))
                        if t:
                            c = tile_color(t)
                    row += c * s
                rows += [bytes(row)] * s
            w, h = r["w"] * s, r["h"] * s
        else:
            w = h = 64
            rows = [b"\x40\x60\x80" * w] * h
        data = png_bytes(w, h, rows)
        if p.get("path"):
            os.makedirs(os.path.dirname(os.path.abspath(p["path"])), exist_ok=True)
            with open(p["path"], "wb") as f:
                f.write(data)
            return {"path": p["path"], "width": w, "height": h}
        return {"pngBase64": base64.b64encode(data).decode(), "width": w, "height": h}

    # ----- TileZed -----
    def m_layer_list(self, p):
        return {"layers": [{k: L[k] for k in ("name", "type", "level", "visible")}
                           for L in self.doc(p).state["layers"]]}

    def m_layer_add(self, p):
        d = self.doc(p)
        if any(L["name"] == p["name"] for L in d.state["layers"]):
            raise E("invalid_params", f"camada '{p['name']}' já existe")
        lv = p.get("level")
        if lv is None:
            pre = p["name"].split("_", 1)[0]
            lv = int(pre) if pre.lstrip("-").isdigit() else 0
        d.state["layers"].append({"name": p["name"], "type": p.get("type", "tile"), "level": lv,
                                  "visible": True, "tiles": {}})
        return {"ok": True}

    def m_layer_remove(self, p):
        d = self.doc(p)
        d.state["layers"].remove(d.layer(p["name"]))
        return {"ok": True}

    def m_layer_rename(self, p):
        self.doc(p).layer(p["name"])["name"] = p["newName"]
        return {"ok": True}

    def m_layer_visible(self, p):
        self.doc(p).layer(p["name"])["visible"] = p["visible"]
        return {"ok": True}

    def _tile_layer(self, d, name):
        L = d.layer(name)
        if L["type"] != "tile":
            raise E("invalid_params", f"camada '{name}' não é de tiles")
        return L

    @staticmethod
    def _check_tile(t):
        if t and ("_" not in t or not t.rsplit("_", 1)[1].isdigit()):
            raise E("not_found", f"tile '{t}' inválido (use <tileset>_<index>)")

    def _put(self, L, x, y, t):
        if t:
            L["tiles"][(x, y)] = t
        else:
            L["tiles"].pop((x, y), None)

    def m_tile_set(self, p):
        d = self.doc(p)
        L = self._tile_layer(d, p["layer"])
        d.bounds(p["x"], p["y"])
        self._check_tile(p["tile"])
        self._put(L, p["x"], p["y"], p["tile"])
        return {"ok": True}

    def m_tile_get(self, p):
        d = self.doc(p)
        L = self._tile_layer(d, p["layer"])
        d.bounds(p["x"], p["y"])
        return {"tile": L["tiles"].get((p["x"], p["y"]), "")}

    def m_tile_fill(self, p):
        d = self.doc(p)
        L = self._tile_layer(d, p["layer"])
        d.bounds(p["x"], p["y"], p["w"], p["h"])
        self._check_tile(p["tile"])
        for y in range(p["y"], p["y"] + p["h"]):
            for x in range(p["x"], p["x"] + p["w"]):
                self._put(L, x, y, p["tile"])
        return {"count": p["w"] * p["h"]}

    def m_tile_erase(self, p):
        return self.m_tile_fill(dict(p, tile=""))

    def _cells_line(self, pts, width):
        cells = set()
        for (x0, y0), (x1, y1) in zip(pts, pts[1:] or pts):
            n = max(abs(x1 - x0), abs(y1 - y0), 1)
            for i in range(n + 1):
                cx, cy = round(x0 + (x1 - x0) * i / n), round(y0 + (y1 - y0) * i / n)
                for a in range(width):
                    for b in range(width):
                        cells.add((cx + a - width // 2, cy + b - width // 2))
        return cells

    @staticmethod
    def _cells_poly(pts):
        xs, ys = [q[0] for q in pts], [q[1] for q in pts]
        cells = set()
        for y in range(min(ys), max(ys) + 1):
            for x in range(min(xs), max(xs) + 1):
                px, py, inside = x + 0.5, y + 0.5, False
                for (ax, ay), (bx, by) in zip(pts, pts[1:] + pts[:1]):
                    if (ay > py) != (by > py) and px < ax + (py - ay) * (bx - ax) / (by - ay):
                        inside = not inside
                if inside:
                    cells.add((x, y))
        return cells

    def _paint_cells(self, p, cells):
        d = self.doc(p)
        L = self._tile_layer(d, p["layer"])
        self._check_tile(p["tile"])
        W, H = d.state["width"], d.state["height"]
        n = 0
        for x, y in cells:
            if 0 <= x < W and 0 <= y < H:
                self._put(L, x, y, p["tile"])
                n += 1
        return {"count": n}

    def m_tile_line(self, p):
        pts = p.get("points") or [p["from"], p["to"]]
        return self._paint_cells(p, self._cells_line(pts, p.get("width", 1)))

    def m_tile_polygon(self, p):
        return self._paint_cells(p, self._cells_poly(p["points"]))

    def m_tile_replace(self, p):
        d = self.doc(p)
        L = self._tile_layer(d, p["layer"])
        x, y = p.get("x", 0), p.get("y", 0)
        w, h = p.get("w", d.state["width"] - x), p.get("h", d.state["height"] - y)
        d.bounds(x, y, w, h)
        n = 0
        for k, t in list(L["tiles"].items()):
            if t == p["from"] and x <= k[0] < x + w and y <= k[1] < y + h:
                self._put(L, k[0], k[1], p["to"])
                n += 1
        return {"replaced": n}

    def m_tile_search(self, p):
        used = sorted({t for L in self.doc(p).state["layers"] for t in L["tiles"].values()}) if self.active else []
        q = p["query"].lower()
        return {"tiles": [t for t in used if q in t.lower()][: p.get("limit", 50)]}

    def m_roomdef_add(self, p):
        self.doc(p).state["roomdefs"].append({k: p[k] for k in ("name", "level", "rects")})
        return {"ok": True}

    def m_roomdef_list(self, p):
        rs = self.doc(p).state["roomdefs"]
        return {"rooms": [r for r in rs if "level" not in p or r["level"] == p["level"]]}

    def m_lua_exec(self, p):
        if not p["code"].strip():
            raise E("script_error", "script vazio", {"output": ""})
        return {"output": ["(mock) Lua não é executado no servidor falso"]}


def _near(a, b):
    from .schema import edit_distance
    return edit_distance(a.lower(), b.lower()) <= max(1, len(a) // 3)


def _pack(st):
    st = copy.deepcopy(st)
    for L in st.get("layers", []):
        L["tiles"] = [[x, y, t] for (x, y), t in L["tiles"].items()]
    return st


def _unpack(st):
    for L in st.get("layers", []):
        L["tiles"] = {(x, y): t for x, y, t in L["tiles"]}
    return st


# ---------- transporte TCP ----------

class _Handler(socketserver.StreamRequestHandler):
    def setup(self):
        super().setup()
        self.authed = False
        self.wlock = threading.Lock()

    def write(self, obj):
        with self.wlock:
            try:
                self.wfile.write(json.dumps(obj, ensure_ascii=False).encode() + b"\n")
                self.wfile.flush()
            except OSError:
                pass

    def notify(self, params):
        self.write({"jsonrpc": "2.0", "method": "event", "params": params})

    def handle(self):
        ed = self.server.editor
        try:
            for raw in self.rfile:
                if not raw.strip():
                    continue
                try:
                    req = json.loads(raw.decode("utf-8"))
                except ValueError as e:
                    self.write({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": str(e)}})
                    continue
                resp = respond(ed, req, self)
                if resp is not None:
                    self.write(resp)
        finally:
            ed.subscribers = [s for s in ed.subscribers if s[0] is not self]


def respond(ed, req, conn=None):
    """Monta a resposta JSON-RPC. conn=None => inbox (sem auth)."""
    rid = req.get("id") if isinstance(req, dict) else None
    if not isinstance(req, dict) or req.get("jsonrpc") != "2.0" or not isinstance(req.get("method"), str):
        return {"jsonrpc": "2.0", "id": rid, "error": {"code": -32600, "message": "pedido JSON-RPC inválido"}}
    method, params = req["method"], req.get("params") or {}
    t0 = time.perf_counter()
    if conn is not None:
        conn.current_id = rid
    extra = {}
    try:
        if method == "auth":
            if conn is None:
                return {"jsonrpc": "2.0", "id": rid, "result": {"ok": True}}
            if params.get("token") != conn.server.token:
                raise E("unauthorized", "token inválido")
            conn.authed = True
            result = {"ok": True}
        elif conn is not None and not conn.authed:
            raise E("unauthorized", "envie auth {token} primeiro")
        elif method == "events.subscribe":
            errs = ed.schema.validate(ed.editor, method, params)
            if errs:
                raise E("invalid_params", errs[0], {"errors": errs})
            if conn is None:
                raise E("invalid_params", "events.subscribe só funciona por TCP")
            ed.subscribers.append((conn, set(params.get("types") or [])))
            result = {"ok": True}
        else:
            result = ed.handle(method, params, conn)
            if ed._edit and not params.get("dryRun"):
                x, y, w, h, lv = ed._edit
                extra["edited"] = {"x": x, "y": y, "w": w, "h": h, "level": lv}
    except RpcError as e:
        err = {"code": e.code, "message": e.message}
        if e.data is not None:
            err["data"] = e.data
        ms = int((time.perf_counter() - t0) * 1000)
        return {"jsonrpc": "2.0", "id": rid, "error": err, "ms": ms} if "id" in req else None
    except Exception as e:  # bug do mock
        return {"jsonrpc": "2.0", "id": rid, "error": {"code": -32010, "message": f"{type(e).__name__}: {e}"},
                "ms": int((time.perf_counter() - t0) * 1000)}
    ms = int((time.perf_counter() - t0) * 1000)
    return {"jsonrpc": "2.0", "id": rid, "result": result, "ms": ms, **extra} if "id" in req else None


class _Server(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True


# ---------- inbox ----------

class InboxWatcher(threading.Thread):
    """Lê <root>/pzed_inbox/<editor>/*.json, grava pzed_outbox/<editor>/<id>.json, move para done/."""

    def __init__(self, ed, root, poll=0.2):
        super().__init__(daemon=True)
        self.ed, self.root, self.poll = ed, root, poll
        self.inbox = os.path.join(root, "pzed_inbox", ed.editor)
        self.outbox = os.path.join(root, "pzed_outbox", ed.editor)
        self.done = os.path.join(self.inbox, "done")
        self._stop = threading.Event()

    def stop(self):
        self._stop.set()

    def process_once(self):
        os.makedirs(self.done, exist_ok=True)
        os.makedirs(self.outbox, exist_ok=True)
        n = 0
        for name in sorted(os.listdir(self.inbox)):
            if not name.endswith(".json"):
                continue
            src = os.path.join(self.inbox, name)
            try:
                with open(src, encoding="utf-8") as f:
                    req = json.load(f)
            except ValueError:
                if time.time() - os.path.getmtime(src) < 5:
                    continue  # pode estar sendo gravado
                req = None
            except OSError:
                continue
            rid = name[:-5]
            if isinstance(req, list):  # array = batch
                req = {"jsonrpc": "2.0", "id": rid, "method": "batch", "params": {"commands": req}}
            if req is None:
                resp = {"jsonrpc": "2.0", "id": rid, "error": {"code": -32700, "message": "JSON inválido"}}
            else:
                req.setdefault("id", rid)
                cap = (req.get("params") or {}).get("capture")
                if cap:
                    c = dict(cap) if isinstance(cap, dict) else {}
                    c.setdefault("path", os.path.join(self.outbox, f"{rid}.png"))
                    req["params"]["capture"] = c
                resp = respond(self.ed, req) or {"jsonrpc": "2.0", "id": rid, "result": None}
            tmp = os.path.join(self.outbox, f"{rid}.json.tmp")
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(resp, f, ensure_ascii=False, indent=1)
            os.replace(tmp, os.path.join(self.outbox, f"{rid}.json"))
            os.replace(src, os.path.join(self.done, name))
            n += 1
        return n

    def run(self):
        while not self._stop.is_set():
            try:
                self.process_once()
            except OSError:
                pass
            self._stop.wait(self.poll)


# ---------- arranque ----------

def ensure_token(home):
    os.makedirs(home, exist_ok=True)
    p = os.path.join(home, "token")
    if os.environ.get("PZBRIDGE_TOKEN"):
        return os.environ["PZBRIDGE_TOKEN"]
    if not os.path.exists(p):
        with open(p, "w") as f:
            f.write(secrets.token_hex(16))
    with open(p) as f:
        return f.read().strip()


class MockBridge:
    """Sobe 1 editor falso (TCP + inbox opcional). Use em testes: with MockBridge(...) as mb: ..."""

    def __init__(self, editor="tilezed", port=None, home=None, inbox_root=None, schema=None,
                 write_discovery=True, delay=0.0, all_methods=False):
        self.home = home or bridge_home()
        self.token = ensure_token(self.home)
        self.ed = MockEditor(editor, schema or Schema.load(), delay, all_methods)
        self.server = _Server(("127.0.0.1", PORTS[editor] if port is None else port), _Handler)
        self.server.editor, self.server.token = self.ed, self.token
        self.port = self.server.server_address[1]
        self.write_discovery = write_discovery
        self.watcher = InboxWatcher(self.ed, inbox_root) if inbox_root else None
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    @property
    def discovery_path(self):
        return os.path.join(self.home, f"{self.ed.editor}.json")

    def start(self):
        self._thread.start()
        if self.watcher:
            self.watcher.start()
        if self.write_discovery:
            with open(self.discovery_path, "w") as f:
                json.dump({"port": self.port, "pid": os.getpid(), "protocol": PROTOCOL,
                           "editor": self.ed.editor, "mock": True}, f)
        return self

    def stop(self):
        self.server.shutdown()
        self.server.server_close()
        if self.watcher:
            self.watcher.stop()
        if self.write_discovery and os.path.exists(self.discovery_path):
            os.remove(self.discovery_path)

    def __enter__(self):
        return self.start()

    def __exit__(self, *a):
        self.stop()


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m pzed.mock", description="pzbridge falso para testes")
    ap.add_argument("--editor", choices=EDITORS + ("all",), default="all")
    ap.add_argument("--port", type=int, help="porta (0 = livre). Padrão 47801/2/3")
    ap.add_argument("--inbox", nargs="?", const=work_dir(), help="liga a inbox (raiz com pzed_inbox/)")
    ap.add_argument("--delay", type=float, default=0.0, help="atraso por comando (s), simula o app")
    ap.add_argument("--all", action="store_true",
                    help="aceita todos os métodos do schema (padrão: só os que o app já implementa)")
    a = ap.parse_args(argv)
    eds = EDITORS if a.editor == "all" else (a.editor,)
    bridges = [MockBridge(e, port=a.port, inbox_root=a.inbox, delay=a.delay, all_methods=a.all).start() for e in eds]
    for b in bridges:
        print(f"mock {b.ed.editor}: 127.0.0.1:{b.port}" + (f"  inbox {b.watcher.inbox}" if b.watcher else ""))
    print(f"token: {bridges[0].home}{os.sep}token   (Ctrl+C para sair)")
    sys.stdout.flush()
    try:
        while True:
            time.sleep(3600)
    except KeyboardInterrupt:
        pass
    finally:
        for b in bridges:
            b.stop()


if __name__ == "__main__":
    main()
