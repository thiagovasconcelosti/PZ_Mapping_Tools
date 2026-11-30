"""Servidor MCP (stdio) do pzbridge, gerado do schema. Só stdlib.

Config do Claude Code / Desktop:
  {"mcpServers": {"pzed": {"command": "python", "args": ["-m", "pzed_mcp"],
                           "cwd": "<repo>/tools/pzed"}}}

Env:
  PZED_MODE=tcp|inbox        transporte (padrão tcp)
  PZED_WORK=<pasta>          raiz da inbox
  PZED_MCP_EDITORS=tilezed,buildinged   só ferramentas desses editores
  PZED_MCP_PHASES=1,2        só ferramentas dessas fases
"""
import json
import os
import sys
import threading

from pzed import __version__
from pzed.client import BridgeError, connect
from pzed.schema import EDITORS, Schema

SUPPORTED = ["2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"]
EDITOR_PROP = {"type": "string", "enum": list(EDITORS), "description": "Editor alvo"}


def tool_name(*parts):
    return "_".join(p.replace(".", "_") for p in parts)


def build_tools(schema, editors=None, phases=None):
    """{tool_name: {"tool": <MCP tool>, "method", "editors"}}"""
    editors = editors or list(EDITORS)
    groups = {}
    for md in schema.methods:
        if md["name"] == "auth":
            continue
        if phases and md["phase"] not in phases:
            continue
        eds = [e for e in md["editors"] if e in editors]
        if eds:
            groups.setdefault(md["name"], []).append((md, eds))
    tools = {}
    for name, entries in groups.items():
        same = all(json.dumps(e[0]["params"], sort_keys=True) == json.dumps(entries[0][0]["params"], sort_keys=True)
                   for e in entries)
        if same:
            md = entries[0][0]
            eds = sorted({e for _, es in entries for e in es}, key=EDITORS.index)
            variants = [(tool_name(name), md, eds)]
        else:
            variants = [(tool_name(es[0], name), md, es) for md, es in entries]
        for tname, md, eds in variants:
            schema_in = json.loads(json.dumps(md["params"]))
            if len(eds) > 1:
                schema_in["properties"]["editor"] = dict(EDITOR_PROP, enum=eds,
                                                         description=f"Editor alvo (padrão {eds[0]})")
            where = "todos os editores" if len(eds) == 3 else ", ".join(eds)
            desc = f"{md['description']} [{md['name']} · {where}"
            desc += " · altera o doc, 1 passo de undo; aceita label/dryRun/capture]" if md["mutates"] else "]"
            tools[tname] = {"tool": {"name": tname, "description": desc, "inputSchema": schema_in},
                            "method": md["name"], "editors": eds}
    tools["pzed_status"] = {"tool": {
        "name": "pzed_status", "description": "Quais editores estão abertos (app.info de cada um).",
        "inputSchema": {"type": "object", "properties": {}}}, "method": None, "editors": list(EDITORS)}
    tools["pzed_call"] = {"tool": {
        "name": "pzed_call",
        "description": "Chama qualquer método do pzbridge (para métodos novos ainda fora do schema).",
        "inputSchema": {"type": "object", "required": ["editor", "method"], "properties": {
            "editor": EDITOR_PROP, "method": {"type": "string"}, "params": {"type": "object"}}}},
        "method": None, "editors": list(EDITORS)}
    return tools


class Server:
    def __init__(self, schema=None, out=None):
        self.schema = schema or Schema.load()
        eds = [e for e in os.environ.get("PZED_MCP_EDITORS", "").split(",") if e in EDITORS]
        ph = [int(p) for p in os.environ.get("PZED_MCP_PHASES", "").split(",") if p.strip().isdigit()]
        self.tools = build_tools(self.schema, eds or None, ph or None)
        self.clients = {}
        self.out = out or sys.stdout
        self.wlock = threading.Lock()

    # ----- transporte -----
    def client(self, editor):
        c = self.clients.get(editor)
        if c is None:
            c = self.clients[editor] = connect(editor)
        return c

    def bridge_call(self, editor, method, params):
        try:
            return self.client(editor).call(method, params)
        except BridgeError as e:
            if e.code == -32010:  # conexão caiu: tenta reconectar 1 vez
                c = self.clients.pop(editor, None)
                if c:
                    c.close()
                return self.client(editor).call(method, params)
            raise

    # ----- MCP -----
    def handle(self, msg):
        method, rid = msg.get("method"), msg.get("id")
        if rid is None:
            return None  # notificação
        try:
            if method == "initialize":
                want = (msg.get("params") or {}).get("protocolVersion")
                result = {"protocolVersion": want if want in SUPPORTED else SUPPORTED[0],
                          "capabilities": {"tools": {"listChanged": False}},
                          "serverInfo": {"name": "pzed", "version": __version__},
                          "instructions": "Controla TileZed (mapa), BuildingEd (prédio) e WorldEd (mundo) "
                                          "ao vivo. Cada chamada que altera = 1 passo de undo. Use batch para "
                                          "muitos comandos e view_capture para ver o resultado."}
            elif method == "ping":
                result = {}
            elif method == "tools/list":
                result = {"tools": [t["tool"] for t in self.tools.values()]}
            elif method == "tools/call":
                p = msg.get("params") or {}
                result = self.call_tool(p.get("name"), p.get("arguments") or {})
            else:
                return {"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": f"método {method}"}}
        except Exception as e:
            return {"jsonrpc": "2.0", "id": rid, "error": {"code": -32603, "message": str(e)}}
        return {"jsonrpc": "2.0", "id": rid, "result": result}

    def call_tool(self, name, args):
        t = self.tools.get(name)
        if not t:
            return _err(f"ferramenta desconhecida: {name}")
        args = dict(args)
        if name == "pzed_status":
            rows = {}
            for e in EDITORS:
                try:
                    rows[e] = self.bridge_call(e, "app.info", {})
                except BridgeError as ex:
                    rows[e] = {"aberto": False, "erro": ex.message}
            return _ok(rows)
        if name == "pzed_call":
            editor, method, params = args["editor"], args["method"], args.get("params") or {}
        else:
            method = t["method"]
            editor = args.pop("editor", None) or (
                self.schema.default_editor(method, args) if len(t["editors"]) > 1 else t["editors"][0])
            if editor not in t["editors"]:
                editor = t["editors"][0]
            params = args
        errs = self.schema.validate(editor, method, params) if self.schema.get(editor, method) else []
        if errs:
            return _err("params inválidos:\n- " + "\n- ".join(errs[:20]))
        try:
            res = self.bridge_call(editor, method, params)
        except BridgeError as e:
            return _err(f"erro {e.code}: {e.message}" + (f"\n{json.dumps(e.data, ensure_ascii=False)[:2000]}"
                                                         if e.data else ""))
        return _ok(res)

    def serve(self, inp=None):
        inp = inp or sys.stdin
        for line in inp:
            line = line.strip()
            if not line:
                continue
            try:
                msg = json.loads(line)
            except ValueError:
                self.send({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "JSON inválido"}})
                continue
            msgs = msg if isinstance(msg, list) else [msg]
            for m in msgs:
                resp = self.handle(m)
                if resp is not None:
                    self.send(resp)

    def send(self, obj):
        with self.wlock:
            self.out.write(json.dumps(obj, ensure_ascii=False) + "\n")
            self.out.flush()


def _images(res, out):
    """Tira PNGs base64 do result e devolve como conteúdo de imagem do MCP."""
    if isinstance(res, dict):
        if isinstance(res.get("pngBase64"), str):
            out.append({"type": "image", "data": res["pngBase64"], "mimeType": "image/png"})
            res = dict(res, pngBase64=f"<imagem {len(out)}>")
        res = {k: _images(v, out) if isinstance(v, (dict, list)) else v for k, v in res.items()}
    elif isinstance(res, list):
        res = [_images(v, out) for v in res]
    return res


def _ok(res):
    imgs = []
    clean = _images(res, imgs)
    text = json.dumps(clean, ensure_ascii=False, indent=1)
    if len(text) > 50000:
        text = text[:50000] + "\n... (cortado)"
    return {"content": [{"type": "text", "text": text}] + imgs, "isError": False}


def _err(msg):
    return {"content": [{"type": "text", "text": msg}], "isError": True}


def main():
    if sys.platform == "win32":
        sys.stdin.reconfigure(encoding="utf-8")
        sys.stdout.reconfigure(encoding="utf-8")
    Server().serve()


if __name__ == "__main__":
    main()
