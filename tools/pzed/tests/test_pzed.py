import base64
import io
import json
import os
import subprocess
import sys
import threading

import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from pzed.cli import main as cli_main  # noqa: E402
from pzed.client import BridgeError, InboxClient, TcpClient  # noqa: E402
from pzed.mock import MockBridge  # noqa: E402
from pzed.schema import Schema  # noqa: E402
from pzed_mcp.server import Server, build_tools  # noqa: E402

SCHEMA = Schema.load()
ST = "floors_exterior_street_01_0"


@pytest.fixture
def env(tmp_path, monkeypatch):
    monkeypatch.setenv("PZBRIDGE_HOME", str(tmp_path / "home"))
    monkeypatch.setenv("PZED_WORK", str(tmp_path / "work"))
    for k in ("PZBRIDGE_PORT", "PZBRIDGE_TOKEN", "PZED_MODE"):
        monkeypatch.delenv(k, raising=False)
    return tmp_path


@pytest.fixture
def tz(env):
    with MockBridge("tilezed", port=0, inbox_root=str(env / "work")) as mb:
        c = TcpClient("tilezed")  # porta vem da descoberta
        yield mb, c
        c.close()


# ---------- schema ----------

def test_schema_gerado_atualizado():
    sys.path.insert(0, os.path.join(ROOT, "schema"))
    import build_schema
    with open(os.path.join(ROOT, "schema", "pzbridge.schema.json"), encoding="utf-8") as f:
        assert json.load(f) == json.loads(json.dumps(build_schema.build())), "rode schema/build_schema.py"


def test_schema_valida():
    ok = {"layer": "0_Floor", "x": 0, "y": 0, "w": 2, "h": 2, "tile": ST}
    assert SCHEMA.validate("tilezed", "tile.fill", ok) == []
    assert SCHEMA.validate("tilezed", "tile.fill", dict(ok, w=0))
    assert SCHEMA.validate("tilezed", "tile.fill", dict(ok, x="a"))  # tipo errado
    assert "não existe no buildinged" in SCHEMA.validate("buildinged", "tile.fill", ok)[0]
    b = {"commands": [{"method": "tile.set", "params": {"layer": "0_Floor", "x": 1, "y": 1}}]}
    errs = SCHEMA.validate("tilezed", "batch", b)
    assert errs and "commands[0](tile.set)" in errs[0] and "tile" in errs[0]
    assert SCHEMA.validate("buildinged", "roof.add",
                           {"level": 0, "x": 0, "y": 0, "w": 4, "h": 4, "type": "Telhado"})
    assert SCHEMA.default_editor("room.paint") == "buildinged"
    assert SCHEMA.default_editor("batch", {"commands": [{"method": "lot.place"}]}) == "worlded"


# ---------- mock TCP ----------

def test_auth(tz):
    mb, _ = tz
    bad = TcpClient("tilezed", port=mb.port, token="errado")
    with pytest.raises(BridgeError) as e:
        bad.connect()
    assert e.value.code == -32000


def test_fluxo_tilezed(tz):
    mb, c = tz
    assert c.call("app.info")["protocol"] == "0.2"
    c.call("doc.new", {"width": 50, "height": 50, "layers": ["0_Floor", "0_Walls", "1_Floor", "1_Walls"]})
    names = [L["name"] for L in c.call("layer.list")["layers"]]
    assert "0_Floor" in names and "1_Walls" in names
    assert c.call("tile.fill", {"layer": "0_Floor", "x": 1, "y": 1, "w": 3, "h": 3, "tile": ST,
                                "label": "IA: rua"})["count"] == 9
    assert c.call("tile.get", {"layer": "0_Floor", "x": 2, "y": 2})["tile"] == ST
    with pytest.raises(BridgeError) as e:
        c.call("tile.set", {"layer": "0_Floor", "x": 99, "y": 0, "tile": ST})
    assert e.value.code == -32003
    with pytest.raises(BridgeError) as e:
        c.call("tile.set", {"layer": "9_Nada", "x": 0, "y": 0, "tile": ST})
    assert e.value.code == -32002
    h = c.call("undo.history")
    assert h["index"] == 1 and h["entries"][0]["text"] == "IA: rua"
    c.call("undo.undo")
    assert c.call("tile.get", {"layer": "0_Floor", "x": 2, "y": 2})["tile"] == ""
    c.call("undo.redo")
    assert c.call("tile.get", {"layer": "0_Floor", "x": 2, "y": 2})["tile"] == ST


def test_batch_um_undo_e_rollback(tz):
    _, c = tz
    c.call("doc.new", {"width": 20, "height": 20})
    cmds = [{"method": "tile.set", "params": {"layer": "0_Floor", "x": i, "y": 0, "tile": ST}} for i in range(5)]
    assert len(c.call("batch", {"commands": cmds})["results"]) == 5
    assert c.call("undo.history")["index"] == 1
    bad = cmds + [{"method": "tile.set", "params": {"layer": "0_Floor", "x": 50, "y": 0, "tile": ST}}]
    bad[0] = {"method": "tile.set", "params": {"layer": "0_Floor", "x": 0, "y": 5, "tile": ST}}
    with pytest.raises(BridgeError) as e:
        c.call("batch", {"commands": bad})
    assert e.value.data["failedAt"] == 5
    assert c.call("tile.get", {"layer": "0_Floor", "x": 0, "y": 5})["tile"] == ""  # nada aplicado
    assert c.call("undo.history")["index"] == 1


def test_dryrun_macro_capture(tz):
    _, c = tz
    c.call("doc.new", {"width": 10, "height": 10})
    r = c.call("tile.fill", {"layer": "0_Floor", "x": 0, "y": 0, "w": 2, "h": 2, "tile": ST, "dryRun": True})
    assert r["dryRun"] and c.call("undo.history")["index"] == 0
    c.call("undo.begin", {"label": "IA: casa"})
    c.call("tile.set", {"layer": "0_Floor", "x": 0, "y": 0, "tile": ST})
    c.call("tile.set", {"layer": "0_Walls", "x": 0, "y": 0, "tile": "walls_exterior_house_01_0"})
    c.call("undo.end")
    assert [e["text"] for e in c.call("undo.history")["entries"]] == ["IA: casa"]
    r = c.call("tile.set", {"layer": "0_Floor", "x": 1, "y": 1, "tile": ST, "capture": {"scale": 2}})
    png = base64.b64decode(r["capture"]["pngBase64"])
    assert png[:8] == b"\x89PNG\r\n\x1a\n" and r["capture"]["width"] == 20


def test_eventos(tz):
    mb, c = tz
    ev = TcpClient("tilezed", port=mb.port)
    ev.call("events.subscribe", {"types": ["doc.changed"]})
    c.call("doc.new", {"width": 10, "height": 10})
    c.call("tile.set", {"layer": "0_Floor", "x": 0, "y": 0, "tile": ST})
    got = ev.wait_event(timeout=3)
    assert got["type"] == "doc.changed" and got["undoIndex"] == 1
    ev.close()


def test_buildinged_generico(env):
    with MockBridge("buildinged", port=0) as mb:
        c = TcpClient("buildinged", port=mb.port)
        c.call("building.new", {"width": 10, "height": 8, "floors": 2})
        room = c.call("room.create", {"name": "kitchen", "internalName": "kitchen", "floor": "floors_interior_tilesandwood_01_42"})["room"]
        c.call("batch", {"commands": [
            {"method": "room.paint", "params": {"room": str(room), "level": 0, "x": 0, "y": 0, "w": 5, "h": 4}},
            {"method": "door.add", "params": {"level": 0, "x": 2, "y": 0, "dir": "N"}},
            {"method": "roof.add", "params": {"level": 1, "x": 0, "y": 0, "w": 10, "h": 8, "type": "PeakWE"}},
        ]})
        assert c.call("undo.history")["index"] == 2
        with pytest.raises(BridgeError) as e:
            c.call("door.add", {"level": 0, "x": 2, "y": 0, "dir": "S"})
        assert e.value.code == -32602
        c.close()


# ---------- inbox ----------

def test_inbox(tz, env):
    mb, _ = tz
    ib = InboxClient("tilezed", timeout=10)
    ib.call("doc.new", {"width": 10, "height": 10})
    r = ib.call("tile.set", {"layer": "0_Floor", "x": 0, "y": 0, "tile": ST, "capture": True})
    assert os.path.exists(r["capture"]["path"])
    rid = ib.submit("tile.get", {"layer": "0_Floor", "x": 0, "y": 0})
    assert ib.wait(rid)["result"]["tile"] == ST
    assert os.path.exists(os.path.join(ib.inbox, "done", rid + ".json"))
    # array no arquivo = batch
    p = os.path.join(ib.inbox, "lote.json")
    with open(p, "w") as f:
        json.dump([{"method": "tile.set", "params": {"layer": "0_Floor", "x": 3, "y": 3, "tile": ST}}], f)
    assert len(ib.wait("lote")["result"]["results"]) == 1


# ---------- CLI ----------

def test_cli_validate(env, capsys):
    d = env / "lotes"
    d.mkdir()
    (d / "01_ruas.tilezed.json").write_text(json.dumps({"jsonrpc": "2.0", "id": "a", "method": "batch", "params": {
        "label": "IA: ruas", "editor": "tilezed", "commands": [
            {"method": "tile.fill", "params": {"layer": "0_Floor", "x": 0, "y": 0, "w": 3, "h": 1, "tile": ST}}]}}))
    (d / "02_lot.worlded.json").write_text(json.dumps([
        {"method": "lot.place", "params": {"cell": [0, 0], "file": "a.tbx", "x": 1, "y": 1}}]))
    assert cli_main(["validate", str(d)]) == 1
    out = capsys.readouterr().out
    assert "ok    " in out and "falta 'path'" in out and "2 arquivo(s), 2 comando(s), 1 com erro" in out


def test_cli_call_e_run(tz, env, capsys):
    assert cli_main(["doc.new", "width=20", "height=20"]) == 0
    assert cli_main(["tile.fill", "layer=0_Floor", "x=0", "y=0", "w=2", "h=2", f"tile={ST}"]) == 0
    assert '"count": 4' in capsys.readouterr().out
    assert cli_main(["tile.fill", "layer=0_Floor", "x=0"]) == 2  # validação local
    f = env / "x.json"
    f.write_text(json.dumps([{"method": "tile.set", "params": {"layer": "0_Floor", "x": 5, "y": 5, "tile": ST}}]))
    assert cli_main(["run", str(f)]) == 0
    assert cli_main(["--inbox", "tile.get", "layer=0_Floor", "x=5", "y=5"]) == 0
    assert ST in capsys.readouterr().out
    out = env / "cap.png"
    assert cli_main(["capture", str(out), "--region", "0,0,10,10"]) == 0
    assert out.read_bytes()[:4] == b"\x89PNG"


def test_cli_compare(tz, capsys):
    assert cli_main(["-e", "tilezed", "compare"]) == 0  # mock serve o próprio schema


# ---------- MCP ----------

def test_mcp_tools():
    tools = build_tools(SCHEMA)
    assert "tile_fill" in tools and "auth" not in tools
    assert "tilezed_bmp_paint" in tools and "worlded_bmp_paint" in tools  # params diferentes
    assert "editor" in tools["view_capture"]["tool"]["inputSchema"]["properties"]
    assert "editor" not in tools["tile_fill"]["tool"]["inputSchema"]["properties"]
    assert len(build_tools(SCHEMA, ["worlded"], [4])) < 20


def _rpc(srv, method, params=None, rid=1):
    return srv.handle({"jsonrpc": "2.0", "id": rid, "method": method, "params": params or {}})


def test_mcp_chamada(tz):
    srv = Server(SCHEMA, out=io.StringIO())
    init = _rpc(srv, "initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                    "clientInfo": {"name": "t", "version": "0"}})
    assert init["result"]["protocolVersion"] == "2025-06-18"
    assert any(t["name"] == "tile_fill" for t in _rpc(srv, "tools/list")["result"]["tools"])
    call = lambda n, a: _rpc(srv, "tools/call", {"name": n, "arguments": a})["result"]  # noqa: E731
    assert not call("doc_new", {"width": 10, "height": 10})["isError"]
    r = call("tile_fill", {"layer": "0_Floor", "x": 0, "y": 0, "w": 2, "h": 2, "tile": ST})
    assert not r["isError"] and '"count": 4' in r["content"][0]["text"]
    r = call("tile_fill", {"layer": "0_Floor", "x": 0})
    assert r["isError"] and "falta" in r["content"][0]["text"]
    r = call("view_capture", {"scale": 1})
    assert r["content"][1]["type"] == "image" and r["content"][1]["mimeType"] == "image/png"
    r = call("pzed_status", {})
    assert '"tilezed"' in r["content"][0]["text"]


def test_mcp_sdk_oficial(tz, env):
    """Confere o servidor com o cliente MCP oficial (se instalado)."""
    mcp = pytest.importorskip("mcp")
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client
    import anyio

    async def go():
        params = StdioServerParameters(command=sys.executable, args=["-m", "pzed_mcp"], cwd=ROOT,
                                       env={**os.environ, "PYTHONPATH": ROOT})
        async with stdio_client(params) as (r, w):
            async with ClientSession(r, w) as s:
                await s.initialize()
                tools = await s.list_tools()
                assert any(t.name == "tile_set" for t in tools.tools)
                res = await s.call_tool("app_ping", {"editor": "tilezed"})
                assert not getattr(res, "is_error", getattr(res, "isError", False)) and "pong" in res.content[0].text
    anyio.run(go)
