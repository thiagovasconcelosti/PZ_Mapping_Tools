import json
import os
import socket
import sys
import time

import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from pzed import calllog, client as client_mod, doctor, lote, smoke, templates  # noqa: E402
from pzed.cli import main as cli_main  # noqa: E402
from pzed.client import BridgeError, TcpClient, is_retryable  # noqa: E402
from pzed.mock import MockBridge  # noqa: E402
from pzed.schema import Schema  # noqa: E402

SCHEMA = Schema.load()
ST = "floors_exterior_street_01_0"


@pytest.fixture
def env(tmp_path, monkeypatch):
    monkeypatch.setenv("PZBRIDGE_HOME", str(tmp_path / "home"))
    monkeypatch.setenv("PZED_WORK", str(tmp_path / "work"))
    for k in ("PZBRIDGE_PORT", "PZBRIDGE_TOKEN", "PZED_MODE", "PZED_LOG", "PZED_LOG_DIR", "PZED_PRINTS",
              "PZED_BACKUP_DIR", "PZTOOLS_TILES_DIR", "PZTOOLS_CONFIG_DIR", "PZTOOLS_INI"):
        monkeypatch.delenv(k, raising=False)
    monkeypatch.setattr(client_mod, "RETRY_DELAYS", (0.01, 0.02, 0.04))
    return tmp_path


@pytest.fixture
def tz(env):
    with MockBridge("tilezed", port=0) as mb:
        c = TcpClient("tilezed")
        yield mb, c
        c.close()


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


# ---------- P16 ms + área editada ----------

def test_ms_e_edited(tz):
    _, c = tz
    c.call("doc.new", {"width": 20, "height": 20})
    r = c.call_raw("tile.fill", {"layer": "0_Floor", "x": 2, "y": 3, "w": 4, "h": 5, "tile": ST})
    assert isinstance(r["ms"], int)
    assert r["edited"] == {"x": 2, "y": 3, "w": 4, "h": 5, "level": 0}
    assert c.last_ms == r["ms"] and c.last_edited == r["edited"]
    cmds = [{"method": "tile.set", "params": {"layer": "0_Floor", "x": x, "y": 1, "tile": ST}} for x in (1, 7)]
    assert c.call_raw("batch", {"commands": cmds})["edited"] == {"x": 1, "y": 1, "w": 7, "h": 1, "level": 0}
    assert "edited" not in c.call_raw("tile.get", {"layer": "0_Floor", "x": 1, "y": 1})
    assert c.call("app.info")["lastEdited"]["w"] == 7


def test_evento_edited_e_progress(tz):
    mb, c = tz
    ev = TcpClient("tilezed", port=mb.port)
    ev.call("events.subscribe", {"types": ["edited"]})
    c.call("doc.new", {"width": 200, "height": 10})
    seen = []
    c.on_progress = seen.append
    cmds = [{"method": "tile.set", "params": {"layer": "0_Floor", "x": i, "y": 0, "tile": ST}} for i in range(120)]
    c.call("batch", {"commands": cmds, "progress": True, "progressEvery": 50})
    assert [(e["done"], e["total"]) for e in seen] == [(50, 120), (100, 120), (120, 120)]
    got = ev.wait_event(timeout=3)
    assert got["type"] == "edited" and got["rect"] == {"x": 0, "y": 0, "w": 120, "h": 1}
    ev.close()


# ---------- P10 retry em busy ----------

def test_retry_busy(tz):
    mb, c = tz
    mb.ed.busy_next = 2
    assert c.call("app.info")["editor"] == "tilezed"
    assert c.last_attempts == 3
    mb.ed.busy_next = 10
    with pytest.raises(BridgeError) as e:
        c.call("app.info")
    assert e.value.code == -32004 and c.last_attempts == 4
    mb.ed.busy_next = 0
    assert not is_retryable(BridgeError(-32004, "x", {"retryable": False}))
    assert is_retryable(BridgeError(-32004, "x", {"retryable": True}))
    assert not is_retryable(BridgeError(-32602, "x"))


# ---------- P11 log + replay ----------

def test_log_e_replay(tz, env, capsys):
    _, c = tz
    c.call("doc.new", {"width": 10, "height": 10})
    c.call("tile.fill", {"layer": "0_Floor", "x": 0, "y": 0, "w": 2, "h": 2, "tile": ST})
    c.call("tile.get", {"layer": "0_Floor", "x": 0, "y": 0})
    with pytest.raises(BridgeError):
        c.call("tile.set", {"layer": "0_Floor", "x": 99, "y": 0, "tile": ST})
    log = calllog.current_file()
    assert log.startswith(str(env / "work" / "pzed_log"))
    entries = calllog.read(log)
    assert [e["method"] for e in entries] == ["doc.new", "tile.fill", "tile.get", "tile.set"]
    assert entries[1]["ok"] and "ms" in entries[1] and entries[1]["edited"]["w"] == 2
    assert not entries[3]["ok"] and entries[3]["error"]["code"] == -32003
    saved = env / "lote.ndjson"
    saved.write_text(open(log, encoding="utf-8").read(), encoding="utf-8")
    with MockBridge("tilezed", port=0, write_discovery=False) as mb2:
        assert cli_main(["--port", str(mb2.port), "replay", str(saved)]) == 0
        err = capsys.readouterr().err
        assert "2 reenviada(s), 2 pulada(s)" in err
        c2 = TcpClient("tilezed", port=mb2.port)
        assert c2.call("tile.get", {"layer": "0_Floor", "x": 1, "y": 1})["tile"] == ST
        c2.close()


def test_log_desligado(tz, env, monkeypatch):
    monkeypatch.setenv("PZED_LOG", "0")
    _, c = tz
    c.call("app.ping")
    assert not os.path.exists(env / "work" / "pzed_log")


# ---------- P13 implemented ----------

def test_schema_implemented():
    assert SCHEMA.tracks_implementation()
    assert SCHEMA.is_implemented("tilezed", "tile.fill")
    assert SCHEMA.is_implemented("tilezed", "queue.cancel") and SCHEMA.is_implemented("buildinged", "view.stepMode")
    assert SCHEMA.is_implemented("tilezed", "lot.convert")  # alias of lot.fromSelection
    assert not SCHEMA.is_implemented("worlded", "tile.fill")
    assert SCHEMA.is_implemented("tilezed", "wall.rect")  # gerado do código-fonte
    assert SCHEMA.suggest("tile.fil")[0] == "tile.fill"


def test_build_schema_le_app_e_docs(tmp_path):
    sys.path.insert(0, os.path.join(ROOT, "schema"))
    import build_schema
    app = tmp_path / "app"
    app.mkdir()
    (app / "worlded.methods.json").write_text(json.dumps({"methods": [
        {"name": "cell.info", "mutates": False, "params": {"type": "object", "properties": {}}},
        {"name": "world.novidade", "description": "x", "mutates": True,
         "params": {"type": "object", "properties": {"n": {"type": "integer"}}, "required": ["n"]}}]}))
    data = build_schema.build(app_dir=str(app))
    by = {m["name"]: m for m in data["methods"]}
    assert by["cell.info"]["implemented"] == ["worlded"]
    assert by["world.novidade"]["generated"] == "app" and by["world.novidade"]["params"]["required"] == ["n"]
    assert "tilezed" in by["view.get"]["implemented"]
    repo = tmp_path / "repo"
    (repo / "shared" / "pzbridge").mkdir(parents=True)
    (repo / "docs" / "pzbridge").mkdir(parents=True)
    (repo / "docs" / "pzbridge" / "tilezed-ground.md").write_text("## `curb.draw`\n\n### `fence.draw`\n\n| `edited` | x |\n")
    data = build_schema.build(repo=str(repo), app_dir=str(tmp_path / "nada"))
    by = {m["name"]: m for m in data["methods"]}
    assert by["curb.draw"]["generated"] == "docs" and by["fence.draw"]["editors"] == ["tilezed"]


def test_mock_so_implementados(env):
    # Every planned method exists in the apps now; mark one as missing to test the refusal.
    data = json.loads(json.dumps(SCHEMA.data))
    for md in data["methods"]:
        if md["name"] == "lot.convert":
            md["implemented"] = []
    with MockBridge("tilezed", schema=Schema(data), port=0) as mb:
        c = TcpClient("tilezed", port=mb.port)
        c.call("doc.new", {"width": 10, "height": 10})
        with pytest.raises(BridgeError) as e:
            c.call("lot.convert", {})
        assert e.value.code == -32601 and "--all" in e.value.message
        with pytest.raises(BridgeError) as e:
            c.call("tile.fil", {})
        assert e.value.data["didYouMean"][0] == "tile.fill"
        names = {m["name"] for m in c.call("app.methods")["methods"]}
        assert "tile.fill" in names and "lot.convert" not in names
        c.close()
    with MockBridge("tilezed", port=0, all_methods=True) as mb:
        c = TcpClient("tilezed", port=mb.port)
        c.call("doc.new", {"width": 10, "height": 10})
        assert c.call("tile.line", {"layer": "0_Floor", "from": [0, 0], "to": [3, 3], "tile": ST})["count"] == 4
        c.close()


# ---------- dryRun ----------

def test_batch_dryrun_problemas(tz):
    _, c = tz
    c.call("doc.new", {"width": 10, "height": 10})
    r = c.call("batch", {"dryRun": True, "commands": [
        {"method": "tile.fil", "params": {}},
        {"method": "tile.set", "params": {"layer": "0_Floor", "x": "1", "y": 1, "tile": ST}},
        {"method": "tile.set", "params": {"layer": "0_Floor", "x": 1, "y": 1, "tile": ST, "tyle": 1}},
        {"method": "tile.fill", "params": {"layer": "0_Floor", "x": 1}},
    ]})
    assert r["dryRun"] and not r["ok"] and r["count"] == 4
    idx = {p["index"] for p in r["problems"]}
    assert idx == {0, 1, 3}
    assert r["problems"][0]["didYouMean"][0] == "tile.fill"
    assert r["warnings"][0]["didYouMean"] == ["tile"]
    assert c.call("undo.history")["index"] == 0


# ---------- P15 templates ----------

def test_templates():
    t = {"vars": {"h": 2}, "label": "sala {{w}}x{{h}}", "commands": [
        {"method": "tile.fill", "params": {"layer": "0_Floor", "x": "{{x}}", "y": "{{y}}", "w": "{{w}}", "h": "{{h}}"}},
        {"method": "tile.set", "params": {"x": "{{x + w - 1}}", "y": "{{max(y, 3) * 2}}", "v": "{{w / 2}}",
                                          "c": "{{'a' if w > 5 else 'b'}}"}}]}
    out = templates.apply(t, {"w": 6, "x": 10, "y": 1})
    assert out["label"] == "sala 6x2" and out["commands"][0]["params"]["w"] == 6
    p = out["commands"][1]["params"]
    assert p == {"x": 15, "y": 6, "v": 3, "c": "a"}
    with pytest.raises(templates.TemplateError) as e:
        templates.apply(t, {"w": 1})
    assert "x=..." in str(e.value)
    with pytest.raises(templates.TemplateError):
        templates.evaluate("__import__('os')", {})


def test_cli_run_template(tz, env, capsys):
    _, c = tz
    c.call("doc.new", {"width": 30, "height": 30})
    f = env / "sala.json"
    f.write_text(json.dumps([{"method": "tile.fill", "params": {
        "layer": "0_Floor", "x": "{{x}}", "y": "{{y}}", "w": "{{w}}", "h": "{{h}}", "tile": ST}}]))
    assert cli_main(["run", str(f), "w=6", "h=4", "x=10", "y=10"]) == 0
    assert c.call("tile.get", {"layer": "0_Floor", "x": 15, "y": 13})["tile"] == ST
    assert cli_main(["run", str(f), "w=6"]) == 2
    assert "faltam variáveis" in capsys.readouterr().err


# ---------- P6 prints ----------

def test_cli_run_capture(tz, env, capsys):
    _, c = tz
    c.call("doc.new", {"width": 30, "height": 30})
    f = env / "02_rua.json"
    f.write_text(json.dumps({"label": "rua norte", "commands": [
        {"method": "tile.fill", "params": {"layer": "0_Floor", "x": 3, "y": 3, "w": 5, "h": 2, "tile": ST}}]}))
    assert cli_main(["run", str(f), "--capture"]) == 0
    assert cli_main(["run", str(f), "--capture"]) == 0
    day = os.listdir(env / "work" / "prints")[0]
    d = env / "work" / "prints" / day
    assert sorted(os.listdir(d)) == ["001_rua_norte.png", "002_rua_norte.png", "index.md"]
    assert (d / "001_rua_norte.png").read_bytes()[:4] == b"\x89PNG"
    idx = (d / "index.md").read_text(encoding="utf-8")
    assert "| 001 |" in idx and "3,3 5x2" in idx
    assert "ms no app" in capsys.readouterr().err


# ---------- P14 backup ----------

def test_count_tiles():
    assert lote.count_tiles("tile.fill", {"x": 0, "y": 0, "w": 30, "h": 20}) == 600
    assert lote.count_tiles("batch", {"commands": [{"method": "tile.set", "params": {"x": 1, "y": 1}}] * 3}) == 3
    assert lote.count_tiles("lua.exec", {"code": "x"}) == lote.LARGE
    assert lote.count_tiles("tile.get", {"x": 1, "y": 1}) == 0
    assert lote.count_tiles("tile.fill", {"x": 0, "y": 0, "w": 30, "h": 30, "dryRun": True}) == 0


def test_backup_antes_de_lote_grande(tz, env, capsys):
    _, c = tz
    c.call("doc.new", {"width": 40, "height": 40})
    mapa = env / "mapa.tmx"
    c.call("doc.save", {"path": str(mapa)})
    assert cli_main(["tile.fill", "layer=0_Floor", "x=0", "y=0", "w=30", "h=30", f"tile={ST}"]) == 0
    err = capsys.readouterr().err
    assert "backup" in err and "cópia do arquivo" in err
    files = os.listdir(env / "work" / "backups")
    assert len(files) == 1 and files[0].startswith("mapa_") and files[0].endswith(".tmx")
    # com alterações não salvas: doc.save na cópia e de volta no original
    time.sleep(1.1)
    assert cli_main(["tile.fill", "layer=0_Floor", "x=0", "y=0", "w=30", "h=30",
                     f"tile={ST}"]) == 0
    assert "[doc.save]" in capsys.readouterr().err
    assert c.call("doc.list")["docs"][0]["path"] == str(mapa)
    assert cli_main(["tile.fill", "layer=0_Floor", "x=0", "y=0", "w=2", "h=2", f"tile={ST}"]) == 0
    assert "backup" not in capsys.readouterr().err


# ---------- P1 doctor ----------

def test_doctor(tz, env, capsys):
    tiles = env / "Tiles"
    (tiles / "2x").mkdir(parents=True)
    (tiles / "2x" / "floors_exterior_street_01.png").write_bytes(b"x")
    rows = {r.check: r for r in doctor.run(SCHEMA, tiles=str(tiles))}
    port = tz[0].port
    assert rows["token"].status == doctor.OK
    assert rows[f"porta {port} tilezed"].status == doctor.OK
    assert rows["protocolo tilezed"].status == doctor.OK
    assert rows["pasta Tiles"].status == doctor.OK and "2x: 1 PNG" in rows["pasta Tiles"].detail
    assert rows["tiles.missing"].status in (doctor.OK, doctor.INFO)
    assert rows["schema tilezed"].status == doctor.OK
    loose = env / "Solto"
    loose.mkdir()
    (loose / "a.png").write_bytes(b"x")
    assert doctor.tiles_layout(str(loose))[0] is False
    assert cli_main(["doctor", "--tiles", str(loose)]) == 1
    out = capsys.readouterr().out
    assert "pasta Tiles" in out and "-> aponte" in out and "erro(s)" in out


def test_doctor_sem_app(env):
    rows = {r.check: r for r in doctor.run(SCHEMA)}
    assert rows["token"].status == doctor.ERR and "abra o TileZed" in rows["token"].fix
    assert rows["porta 47803 worlded"].status in (doctor.INFO, doctor.OK)


# ---------- fila / passo a passo / chamada genérica ----------

def test_cli_queue_e_call_generico(tz, capsys):
    _, c = tz
    assert cli_main(["queue", "on"]) == 0
    assert '"enabled": true' in capsys.readouterr().out
    assert c.call("queue.status")["stepMode"] is True
    assert cli_main(["queue", "off"]) == 0
    assert cli_main(["call", "queue.cancel"]) == 0
    assert '"dropped": 0' in capsys.readouterr().out
    assert cli_main(["call", "tile.fil", "x=1"]) == 1
    err = capsys.readouterr().err
    assert "não está no schema" in err and "quis dizer" in err


# ---------- smoke + compare ----------

def test_smoke_com_mock(env, capsys):
    port = free_port()
    out = env / "smoke"
    cmd = [sys.executable, "-m", "pzed.mock", "--editor", "tilezed", "--port", str(port)]
    old = os.getcwd()
    os.chdir(ROOT)
    try:
        assert smoke.run("tilezed", cmd, str(out), port=port, wait=20, log=lambda *a: None) == 0
    finally:
        os.chdir(old)
    assert (out / "tilezed.png").read_bytes()[:4] == b"\x89PNG"
    summary = json.loads((out / "tilezed.smoke.json").read_text(encoding="utf-8"))
    steps = [s["method"] for s in summary["steps"]]
    # Passos de métodos que o app (aqui, o mock) não lista em app.methods são pulados.
    assert summary["ok"] and steps[:2] == ["doc.new", "tile.fill"] and steps[-1] == "view.capture"
    assert cli_main(["-e", "tilezed", "compare", "--methods-dir", str(out)]) == 0
    assert smoke.run("worlded", [], str(out), port=free_port(), wait=1, tolerant=True, log=lambda *a: None) == 0
    assert smoke.run("worlded", [], str(out), port=free_port(), wait=1, log=lambda *a: None) == 1
