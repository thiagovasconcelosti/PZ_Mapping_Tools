"""Gera pzbridge.schema.json (fonte única dos comandos do pzbridge).

Rodar:  python tools/pzed/schema/build_schema.py
O JSON gerado é o mesmo formato de `app.methods` (protocolo 0.1):
  {"protocol", "errors", "methods": [{name, editors, mutates, phase, description, params, result}]}
"""
import copy
import glob
import json
import os
import re
import sys

PROTOCOL = "0.2"

# ---------- tipos reutilizáveis ----------
INT = {"type": "integer"}
NAT = {"type": "integer", "minimum": 0}
POS = {"type": "integer", "minimum": 1}
STR = {"type": "string"}
BOOL = {"type": "boolean"}
OK = {"type": "object", "properties": {"ok": BOOL}}
TILE = {"type": "string", "description": 'Nome "<tileset>_<index>", ex. floors_exterior_street_01_0. "" = vazio'}
LAYER = {"type": "string", "description": 'Nome completo da camada, com andar: "0_Floor", "1_Walls"'}
LEVEL = {"type": "integer", "description": "Andar. 0 = térreo, negativo = porão"}
POINT = {"type": "array", "items": INT, "minItems": 2, "maxItems": 2}
POINTS = {"type": "array", "items": POINT, "minItems": 1}
RECT = {"type": "array", "items": INT, "minItems": 4, "maxItems": 4, "description": "[x, y, w, h]"}
RECTS = {"type": "array", "items": RECT, "minItems": 1}
CELL = {"type": "array", "items": INT, "minItems": 2, "maxItems": 2, "description": "[cx, cy] da célula"}
DIR_NW = {"type": "string", "enum": ["N", "W"], "description": "Borda do quadrado: N (norte) ou W (oeste)"}
DIR4 = {"type": "string", "enum": ["N", "S", "E", "W"]}
REGION = {"type": "object", "properties": {"x": INT, "y": INT, "w": POS, "h": POS}, "required": ["x", "y", "w", "h"]}
COLOR = {"type": "string", "pattern": "^#[0-9a-fA-F]{6}$", "description": "#rrggbb"}

ROOF_TYPES = [
    "SlopeW", "SlopeN", "SlopeE", "SlopeS", "PeakWE", "PeakNS",
    "DormerW", "DormerN", "DormerE", "DormerS", "FlatTop",
    "ShallowSlopeW", "ShallowSlopeN", "ShallowSlopeE", "ShallowSlopeS", "ShallowPeakWE", "ShallowPeakNS",
    "Slope30W", "Slope30N", "Slope30E", "Slope30S", "Peak30WE", "Peak30NS", "Peak30Quad",
    "Dormer30W", "Dormer30N", "Dormer30E", "Dormer30S",
]
ROOF_CORNERS = [
    "CornerInnerSW", "CornerInnerNW", "CornerInnerNE", "CornerInnerSE",
    "CornerOuterSW", "CornerOuterNW", "CornerOuterNE", "CornerOuterSE",
    "CornerSlope30InnerSW", "CornerSlope30InnerNW", "CornerSlope30InnerNE", "CornerSlope30InnerSE",
    "CornerSlope30OuterSW", "CornerSlope30OuterNW", "CornerSlope30OuterNE", "CornerSlope30OuterSE",
]
ROOF_DEPTHS = ["Zero", "Point5", "One", "OnePoint5", "Two", "TwoPoint5", "Three"]

ROOM_REF = {"type": ["integer", "string"],
            "description": "Cômodo: id (de room.create) ou nome. Nome permite usar no mesmo batch"}

ALL = ["tilezed", "buildinged", "worlded"]
TZ, BE, WE = ["tilezed"], ["buildinged"], ["worlded"]

ERRORS = {
    "-32700": "parse_error", "-32600": "invalid_request", "-32601": "method_not_found",
    "-32602": "invalid_params", "-32000": "unauthorized", "-32001": "no_document",
    "-32002": "not_found", "-32003": "out_of_bounds", "-32004": "busy",
    "-32005": "script_error", "-32006": "paused", "-32007": "cancelled", "-32010": "internal",
}

# Params comuns de métodos que alteram (adicionados automaticamente).
COMMON_MUTATING = {
    "label": {"type": "string", "description": 'Texto do passo de undo. Padrão "IA: <method>"'},
    "dryRun": {"type": "boolean", "description": "Valida e devolve o que faria, sem aplicar"},
    "capture": {"description": "true ou params de view.capture: devolve print após aplicar",
                "type": ["boolean", "object"]},
}
COMMON_ALL = {"doc": {"type": "string", "description": "Caminho do documento alvo. Padrão: ativo"}}

METHODS = []

EVENT_TYPES = ["doc.changed", "doc.saved", "doc.opened", "error", "edited", "progress", "selection.changed",
               "step.waiting", "step.mode", "queue.waiting", "queue.cancelled", "session.restored"]


def m(name, editors, desc, props=None, required=(), result=None, mutates=False, phase=1, extra=None):
    props = dict(props or {})
    if mutates:
        props.update(COMMON_MUTATING)
    if not (name.startswith("app.") or name == "auth" or name.startswith("events.")
            or name in ("doc.new", "doc.open", "doc.list", "world.new", "world.open", "building.new")):
        props.update(COMMON_ALL)
    params = {"type": "object", "properties": props, "required": list(required), "additionalProperties": False}
    if extra:
        params.update(extra)
    METHODS.append({
        "name": name, "editors": editors, "mutates": mutates, "phase": phase,
        "description": desc, "params": params,
        "result": result or {"type": "object"},
    })


def obj(**props):
    return {"type": "object", "properties": props}


# ================= Núcleo (Fase 1, todos) =================
m("auth", ALL, "Autentica a conexão TCP (1ª mensagem). Não usado na inbox.",
  {"token": STR}, ["token"], OK)
m("app.ping", ALL, "Teste de vida.", result=obj(pong=BOOL, t=INT))
m("app.info", ALL, "Editor, versão, protocolo e documentos abertos.",
  result=obj(editor=STR, version=STR, protocol=STR, docs={"type": "array"}, activeDoc={"type": ["string", "null"]}))
m("app.methods", ALL, "Lista de métodos com JSON Schema (fonte para gerar ferramentas MCP).",
  result=obj(methods={"type": "array"}))
m("doc.list", ALL, "Documentos abertos.", result=obj(docs={"type": "array"}))
m("doc.open", ALL, "Abre arquivo (caminho explícito, nunca diálogo).", {"path": STR}, ["path"], obj(doc=STR))
m("doc.new", TZ, "Novo mapa .tmx (LevelIsometric). Padrão 256x256 e camadas padrão do TileZed.",
  {"width": dict(POS, maximum=4096), "height": dict(POS, maximum=4096), "path": STR,
   "layers": {"type": "array", "items": LAYER, "description": "Camadas com prefixo de andar"}},
  [], obj(doc=STR))
m("doc.save", ALL, "Salva (path opcional = salvar como).", {"path": STR}, result=obj(path=STR))
m("doc.close", ALL, "Fecha documento.", {"force": BOOL}, result=OK)
m("doc.activate", ALL, "Torna o documento ativo.", {"path": STR}, ["path"], OK)
m("undo.undo", ALL, "Desfaz.", {"steps": POS}, result=obj(index=INT))
m("undo.redo", ALL, "Refaz.", {"steps": POS}, result=obj(index=INT))
m("undo.history", ALL, "Pilha de undo.", result=obj(index=INT, entries={"type": "array"}))
m("undo.begin", ALL, "Abre macro de undo: tudo até undo.end vira 1 passo.", {"label": STR}, ["label"], OK)
m("undo.end", ALL, "Fecha macro de undo.", result=OK)
m("batch", ALL, "Lista de comandos numa chamada = 1 passo de undo.",
  {"commands": {"type": "array", "minItems": 1, "items": {
      "type": "object", "required": ["method"], "additionalProperties": False,
      "properties": {"method": STR, "params": {"type": "object"}}}},
   "stopOnError": BOOL,
   "delayMs": {"type": "integer", "minimum": 0, "maximum": 5000, "description": "Pausa entre comandos (para ver)"},
   "progress": {"type": "boolean", "description": "Manda eventos progress {id, done, total} nesta conexão"},
   "progressEvery": {"type": "integer", "minimum": 1, "description": "Progresso a cada N comandos (padrão 50; e a cada 250 ms)"},
   "editor": {"type": "string", "enum": ALL, "description": "Só para roteamento (CLI/inbox); o app ignora"}},
  ["commands"], obj(results={"type": "array"}, failedAt=INT), mutates=True)
m("action.list", ALL, "Ações do menu por nome.", result=obj(actions={"type": "array"}))
m("action.trigger", ALL, "Dispara ação do menu (as que abrem diálogo retornam busy).",
  {"name": STR, "checked": BOOL}, ["name"], OK, mutates=True)
m("view.center", ALL, "Centraliza a câmera.", {"x": INT, "y": INT, "level": LEVEL}, ["x", "y"], OK)
m("view.zoom", ALL, "Zoom.", {"scale": {"type": "number", "exclusiveMinimum": 0}}, ["scale"], OK)
m("view.level", ALL, "Andar visível.", {"level": LEVEL}, ["level"], OK)
m("view.follow", ALL, "Câmera segue a área editada.", {"enabled": BOOL}, ["enabled"], OK)
m("view.capture", ALL, "Print PNG da vista. Com path grava arquivo; sem path devolve base64.",
  {"region": REGION, "level": LEVEL, "scale": {"type": "number", "exclusiveMinimum": 0},
   "x": INT, "y": INT, "w": POS, "h": POS,
   "window": {"type": "boolean", "description": "Janela inteira em vez da vista do mapa"},
   "path": STR, "format": {"type": "string", "enum": ["png"]}},
  result=obj(path=STR, pngBase64=STR, width=INT, height=INT))
QUEUE = obj(paused=BOOL, stepMode=BOOL, waitingStep=BOOL, waiting=STR, queued=INT, executing=BOOL)
m("queue.status", ALL, "Estado da fila: pausada, passo a passo, comando esperando Aplicar, pedidos na fila.",
  result=QUEUE)
m("queue.pause", ALL, "Segura a fila: pedidos e o lote em andamento (entre 2 itens) esperam queue.resume. "
  "Atendido na hora, mesmo com lote rodando.", result=QUEUE)
m("queue.resume", ALL, "Solta a fila pausada.", result=QUEUE)
m("queue.cancel", ALL, "Para o lote em andamento entre 2 itens (responde cancelled e desfaz) e descarta a fila.",
  result=obj(running=BOOL, dropped=INT))
m("queue.step", ALL, "No modo passo a passo, aplica o comando que está esperando (= botão Aplicar).",
  result=obj(approved=BOOL, command=STR))
m("view.stepMode", ALL, "Modo passo a passo: cada comando espera Aplicar no painel API (ou queue.step). "
  "Padrão desligado; desligado nada espera.", {"enabled": BOOL}, result=obj(enabled=BOOL))
m("view.get", TZ, "Câmera de cada mapa aberto: tile central (x, y), zoom e andar.",
  result=obj(path=STR, x=INT, y=INT, scale={"type": "number"}, level=INT, docs={"type": "array"}))
m("view.highlight", TZ, "Pisca a área que cada chamada mudou (ligado por padrão). O evento 'edited' traz o mesmo retângulo.",
  {"enabled": BOOL, "ms": {"type": "integer", "minimum": 100, "maximum": 10000}}, result=obj(enabled=BOOL, ms=INT))
m("app.paths", ["tilezed", "buildinged"], "Pastas compartilhadas (Tiles, catálogos de config, jogo) e se são válidas.",
  result=obj(config=STR, configValid=BOOL, tiles=STR, tilesValid=BOOL, game=STR, gameValid=BOOL, settingsFile=STR))
m("app.setPaths", ["tilezed", "buildinged"], "Define as pastas compartilhadas. Tiles/config valem após app.restart (folhas novas na mesma pasta: tiles.reload).",
  {"tiles": STR, "config": STR, "game": STR, "dryRun": BOOL},
  result=obj(restartRequired=BOOL, tiles=STR, tilesValid=BOOL))
m("app.restart", ["tilezed", "buildinged"], "Reinicia o editor e reabre os documentos com a câmera. "
  "Recusa com alterações não salvas, salvo force.",
  {"force": BOOL, "reopen": {"type": "boolean", "description": "Reabrir docs e câmera (padrão true)"}, "dryRun": BOOL},
  result=obj(restarting=BOOL, sessionSaved=BOOL))
m("app.quit", ALL, "Fecha o editor pelo caminho normal (config salva, próximo início sem modo de recuperação). "
  "Recusa com alterações não salvas, salvo force. Use em vez de matar o processo.",
  {"force": {"type": "boolean", "description": "Fecha mesmo com alterações não salvas (perde)"}, "dryRun": BOOL},
  result=obj(quitting=BOOL, discarded={"type": "array"}))
m("app.bridge", ALL, "De onde a API tira token e inbox agora e o que o próximo início vai usar (config.json).",
  result=obj(port=INT, listening=BOOL, listenRetries=INT, tokenSource=STR, tokenFile=STR, inbox=STR,
             configFile=STR, config={"type": "object"}))
m("app.setBridge", ALL, "Grava token fixo (arquivo) e inbox usados em todo início dos editores (config.json), "
  "para a API voltar sozinha depois de qualquer reinício.",
  {"tokenFile": {"type": "string", "description": "Arquivo do token; \"\" esquece"},
   "inbox": {"type": "string", "description": "Pasta da inbox; \"\" desliga"},
   "applyNow": {"type": "boolean", "description": "Vale já neste editor (padrão true)"}, "dryRun": BOOL},
  result=obj(tokenSource=STR, tokenFile=STR, inbox=STR, config={"type": "object"}))
m("tiles.reload", ["tilezed", "buildinged"], "Relê as pastas Tiles sem reiniciar: folhas PNG novas entram, "
  "folhas alteradas desde a última leitura (ou todas / as citadas) recarregam, faltantes são procuradas de novo "
  "e os .tiles (propriedades) são relidos. Tilesets.txt não muda.",
  {"all": {"type": "boolean", "description": "Recarrega todas as folhas (padrão false)"},
   "names": {"type": "array", "items": STR, "description": "Folhas a recarregar mesmo sem mudança de data"},
   "dryRun": BOOL},
  result=obj(added={"type": "array"}, reloaded={"type": "array"}, missing={"type": "array"},
             addedCount=INT, reloadedCount=INT, missingCount=INT, tileDefinitionFiles=INT,
             tilesetCount=INT, tilesDirectory=STR, elapsedMs=INT))
m("tileset.reload", ["tilezed", "buildinged"], "Mesmo que tiles.reload.",
  {"all": BOOL, "names": {"type": "array", "items": STR}, "dryRun": BOOL})
m("tiles.rescan", ["tilezed", "buildinged"], "Mesmo que tiles.reload.",
  {"all": BOOL, "names": {"type": "array", "items": STR}, "dryRun": BOOL})
m("tileset.rescan", ["tilezed", "buildinged"], "Mesmo que tiles.reload.",
  {"all": BOOL, "names": {"type": "array", "items": STR}, "dryRun": BOOL})
m("events.subscribe", ALL, "Recebe eventos na conexão (notificações 'event').",
  {"types": {"type": "array", "items": {"type": "string",
                                         "enum": EVENT_TYPES}}},
  result=OK)

# ================= TileZed (Fase 2) =================
P2 = 2
m("layer.list", TZ, "Camadas do mapa.", result=obj(layers={"type": "array"}), phase=P2)
m("layer.add", TZ, "Nova camada.",
  {"name": LAYER, "level": LEVEL, "type": {"type": "string", "enum": ["tile", "object"]}}, ["name"],
  OK, True, P2)
m("layer.remove", TZ, "Remove camada.", {"name": LAYER}, ["name"], OK, True, P2)
m("layer.rename", TZ, "Renomeia camada.", {"name": LAYER, "newName": LAYER}, ["name", "newName"], OK, True, P2)
m("layer.visible", TZ, "Mostra/esconde camada.", {"name": LAYER, "visible": BOOL}, ["name", "visible"], OK, True, P2)
m("tile.set", TZ, "Um tile.", {"layer": LAYER, "x": NAT, "y": NAT, "tile": TILE}, ["layer", "x", "y", "tile"],
  OK, True, P2)
m("tile.get", TZ, "Lê um tile.", {"layer": LAYER, "x": NAT, "y": NAT}, ["layer", "x", "y"],
  obj(tile={"type": "string", "description": '"" = vazio'}), phase=P2)
m("tile.fill", TZ, "Retângulo de tiles.",
  {"layer": LAYER, "x": NAT, "y": NAT, "w": POS, "h": POS, "tile": TILE},
  ["layer", "x", "y", "w", "h", "tile"], obj(count=INT), True, P2)
m("tile.erase", TZ, "Apaga retângulo.", {"layer": LAYER, "x": NAT, "y": NAT, "w": POS, "h": POS},
  ["layer", "x", "y", "w", "h"], obj(count=INT), True, P2)
m("tile.line", TZ, "Linha (polilinha) de tiles.",
  {"layer": LAYER, "points": POINTS, "tile": TILE, "width": POS}, ["layer", "points", "tile"],
  obj(count=INT), True, P2)
m("tile.polygon", TZ, "Polígono preenchido.", {"layer": LAYER, "points": POINTS, "tile": TILE},
  ["layer", "points", "tile"], obj(count=INT), True, P2)
m("tile.replace", TZ, "Troca tile A por B na camada (retângulo opcional; to vazio apaga).",
  {"layer": LAYER, "from": TILE, "to": TILE, "x": NAT, "y": NAT, "w": POS, "h": POS},
  ["layer", "from", "to"], obj(replaced=INT), True, P2)
m("tileset.list", TZ, "Tilesets carregados.", result=obj(tilesets={"type": "array"}), phase=P2)
m("tileset.add", TZ, "Adiciona tileset ao mapa.", {"name": STR}, ["name"], OK, True, P2)
m("tile.search", TZ, "Procura tiles vanilla por nome.", {"query": STR, "limit": POS}, ["query"],
  obj(tiles={"type": "array", "items": STR}), phase=P2)
m("bmp.paint", TZ, "Pinta BMP (regra/cor) em retângulo ou polígono.",
  {"layer": {"type": "string", "enum": ["main", "veg"]}, "color": COLOR, "rule": STR,
   "region": REGION, "points": POINTS}, [], obj(count=INT), True, P2)
m("bmp.rules", TZ, "Regras BMP do mapa.", result=obj(rules={"type": "array"}), phase=P2)
m("bmp.blends", TZ, "Blends BMP do mapa.", result=obj(blends={"type": "array"}), phase=P2)
m("bmp.apply", TZ, "Aplica BMP nas camadas de tile.", {"region": REGION}, result=OK, mutates=True, phase=P2)
m("automap.run", TZ, "Roda regras do Automapper.", {"rules": STR, "region": REGION}, result=OK, mutates=True, phase=P2)
m("roomdef.add", TZ, "RoomDef.", {"name": STR, "level": LEVEL, "rects": RECTS}, ["name", "level", "rects"],
  OK, True, P2)
m("roomdef.list", TZ, "RoomDefs.", {"level": LEVEL}, result=obj(rooms={"type": "array"}), phase=P2)
m("selection.set", TZ, "Seleção de tiles.", {"rects": {"type": "array", "items": RECT}}, ["rects"], OK, phase=P2)
m("selection.get", TZ, "Seleção atual.", result=obj(rects={"type": "array"}), phase=P2)
m("lot.convert", TZ, "Converte o mapa em lot.", {"path": STR}, result=obj(path=STR), mutates=True, phase=P2)
m("lua.exec", TZ, "Script Lua no mapa aberto (sem os/io por padrão), 1 passo de undo.",
  {"code": STR, "allowIo": BOOL}, ["code"], obj(output={"type": "array", "items": STR}, result={}), True, P2)

# ================= BuildingEd (Fase 3) =================
P3 = 3
TILE_OPT = {"exteriorWall": TILE, "interiorWall": TILE, "floor": TILE, "grimeWall": TILE}
m("building.new", BE, "Novo prédio .tbx.", {"width": POS, "height": POS, "floors": POS, "path": STR},
  ["width", "height"], obj(doc=STR), phase=P3)
m("building.resize", BE, "Redimensiona.", {"width": POS, "height": POS}, ["width", "height"], OK, True, P3)
m("building.rotate", BE, "Gira 90°.", {"clockwise": BOOL}, result=OK, mutates=True, phase=P3)
m("building.flip", BE, "Espelha.", {"horizontal": BOOL}, result=OK, mutates=True, phase=P3)
m("building.properties", BE, "Tiles padrão do prédio.",
  dict(TILE_OPT, door=TILE, doorFrame=TILE, window=TILE, curtains=TILE, stairs=TILE,
       roofCap=TILE, roofSlope=TILE, roofTop=TILE), result=OK, mutates=True, phase=P3)
m("building.keyValues", BE, "Chaves do prédio.",
  {"set": {"type": "object", "additionalProperties": STR}, "remove": {"type": "array", "items": STR}},
  result=OK, mutates=True, phase=P3)
m("floor.add", BE, "Insere andar (index = level; negativo = porão).", {"index": INT}, result=obj(index=INT),
  mutates=True, phase=P3)
m("floor.remove", BE, "Remove andar.", {"index": INT}, ["index"], OK, True, P3)
m("floor.move", BE, "Reordena andar.", {"from": INT, "to": INT}, ["from", "to"], OK, True, P3)
m("floor.select", BE, "Andar atual na tela.", {"index": INT}, ["index"], OK, phase=P3)
m("room.create", BE, "Cria cômodo (vale para todos os andares; nome único).", dict(TILE_OPT, name=STR, internalName=STR), ["name"],
  obj(room=INT), True, P3)
m("room.edit", BE, "Edita cômodo.", dict(TILE_OPT, room=ROOM_REF, name=STR, internalName=STR), ["room"],
  OK, True, P3)
m("room.delete", BE, "Apaga cômodo.", {"room": ROOM_REF}, ["room"], OK, True, P3)
m("room.paint", BE, "Desenha cômodo na grade (rects e/ou cells). erase=true apaga.",
  {"room": ROOM_REF, "level": LEVEL, "rects": {"type": "array", "items": RECT},
   "cells": {"type": "array", "items": POINT}, "erase": BOOL}, ["level"], obj(count=INT), True, P3)
m("wall.add", BE, "Parede solta.", {"level": LEVEL, "x": NAT, "y": NAT, "length": POS, "dir": DIR_NW, "tile": TILE},
  ["level", "x", "y", "length", "dir"], obj(object=INT), True, P3)
m("door.add", BE, "Porta.", {"level": LEVEL, "x": NAT, "y": NAT, "dir": DIR_NW, "tile": TILE, "frame": TILE},
  ["level", "x", "y", "dir"], obj(object=INT), True, P3)
m("window.add", BE, "Janela.", {"level": LEVEL, "x": NAT, "y": NAT, "dir": DIR_NW, "tile": TILE, "curtains": TILE},
  ["level", "x", "y", "dir"], obj(object=INT), True, P3)
m("stairs.add", BE, "Escada (sobe para level+1).", {"level": LEVEL, "x": NAT, "y": NAT, "dir": DIR_NW, "tile": TILE},
  ["level", "x", "y", "dir"], obj(object=INT), True, P3)
m("furniture.list", BE, "Catálogo de móveis.", {"query": STR}, result=obj(furniture={"type": "array"}), phase=P3)
m("furniture.add", BE, "Móvel do catálogo.",
  {"level": LEVEL, "x": NAT, "y": NAT, "furniture": STR, "orient": DIR4}, ["level", "x", "y", "furniture"],
  obj(object=INT), True, P3)
ROOF_TILES = {"capTiles": STR, "slopeTiles": STR, "topTiles": STR}
m("roof.add", BE, "Telhado.",
  dict(ROOF_TILES, level=LEVEL, x=NAT, y=NAT, w=POS, h=POS,
       type={"type": "string", "enum": ROOF_TYPES}, depth={"type": "string", "enum": ROOF_DEPTHS},
       capped={"type": "array", "items": DIR4, "description": "Lados com cap (empena)"}),
  ["level", "x", "y", "w", "h", "type"], obj(object=INT), True, P3)
m("roof.edit", BE, "Edita telhado.",
  dict(ROOF_TILES, object=NAT, x=NAT, y=NAT, w=POS, h=POS,
       type={"type": "string", "enum": ROOF_TYPES}, depth={"type": "string", "enum": ROOF_DEPTHS},
       capped={"type": "array", "items": DIR4}), ["object"], OK, True, P3)
m("roofCorner.add", BE, "Canto de telhado.",
  dict(ROOF_TILES, level=LEVEL, x=NAT, y=NAT, w=POS, h=POS,
       type={"type": "string", "enum": ROOF_CORNERS}, depth={"type": "string", "enum": ROOF_DEPTHS}),
  ["level", "x", "y", "w", "h", "type"], obj(object=INT), True, P3)
m("object.list", BE, "Objetos (portas, janelas, móveis, telhados...).", {"level": LEVEL},
  result=obj(objects={"type": "array"}), phase=P3)
m("object.move", BE, "Move objeto.", {"object": NAT, "x": NAT, "y": NAT, "level": LEVEL}, ["object", "x", "y"],
  OK, True, P3)
m("object.delete", BE, "Apaga objeto.", {"object": NAT}, ["object"], OK, True, P3)
BE_LAYERS = [
    "Floor", "FloorGrime", "FloorGrime2", "FloorFurniture", "Walls", "WallTrim", "Walls2", "WallTrim2",
    "RoofCap", "RoofCap2", "WallOverlay", "WallOverlay2", "WallGrime", "WallGrime2", "WallFurniture",
    "WallFurniture2", "Frames", "Doors", "Windows", "Curtains", "Furniture", "Furniture2", "Furniture3",
    "Furniture4", "Curtains2", "WallFurniture3", "WallFurniture4", "WallOverlay3", "WallOverlay4",
    "Roof", "Roof2", "RoofTop",
]  # buildingmap.cpp gLayerNames
PAINT = {"level": LEVEL, "layer": {"type": "string", "enum": BE_LAYERS}, "region": REGION, "cells": {"type": "array", "items": POINT}, "tile": TILE}
m("tiles.paint", BE, "Tiles soltos por camada do andar (Floor, Walls, Furniture...).", PAINT,
  ["level", "layer", "tile"], obj(count=INT), True, P3)
m("grime.paint", BE, "Sujeira por camada.", PAINT, ["level", "layer", "tile"], obj(count=INT), True, P3)
m("template.list", BE, "Modelos de prédio.", result=obj(templates={"type": "array"}), phase=P3)
m("template.apply", BE, "Aplica modelo.", {"name": STR}, ["name"], OK, True, P3)
m("template.fromBuilding", BE, "Cria modelo a partir do prédio.", {"name": STR}, ["name"], OK, phase=P3)
m("export.tmx", BE, "Exporta para .tmx.", {"path": STR}, ["path"], obj(path=STR), phase=P3)
m("export.binary", BE, "Exporta binário novo.", {"path": STR}, ["path"], obj(path=STR), phase=P3)

# ================= WorldEd (Fase 4) =================
P4 = 4
m("world.new", WE, "Novo projeto .pzw.", {"width": POS, "height": POS, "path": STR}, ["width", "height"],
  obj(doc=STR), phase=P4)
m("world.open", WE, "Abre .pzw.", {"path": STR}, ["path"], obj(doc=STR), phase=P4)
m("world.resize", WE, "Redimensiona (em células).", {"width": POS, "height": POS}, ["width", "height"],
  OK, True, P4)
m("cell.setMap", WE, ".tmx da célula.", {"cell": CELL, "path": STR}, ["cell", "path"], OK, True, P4)
m("cell.info", WE, "Dados da célula.", {"cell": CELL}, ["cell"], obj(map=STR, lots={"type": "array"}), phase=P4)
m("lot.place", WE, "Coloca .tbx/.tmx na célula.", {"cell": CELL, "path": STR, "x": NAT, "y": NAT, "level": LEVEL},
  ["cell", "path", "x", "y"], obj(lot=INT), True, P4)
m("lot.move", WE, "Move lot.", {"cell": CELL, "lot": NAT, "x": NAT, "y": NAT, "level": LEVEL},
  ["cell", "lot", "x", "y"], OK, True, P4)
m("lot.remove", WE, "Remove lot.", {"cell": CELL, "lot": NAT}, ["cell", "lot"], OK, True, P4)
m("road.add", WE, "Estrada (coordenadas do mundo, em tiles).",
  {"x1": INT, "y1": INT, "x2": INT, "y2": INT, "width": POS, "tile": TILE,
   "trafficLines": {"type": "string", "enum": ["none", "single", "double"]}},
  ["x1", "y1", "x2", "y2"], obj(road=INT), True, P4)
m("road.edit", WE, "Edita estrada.",
  {"road": NAT, "x1": INT, "y1": INT, "x2": INT, "y2": INT, "width": POS, "tile": TILE,
   "trafficLines": {"type": "string", "enum": ["none", "single", "double"]}}, ["road"], OK, True, P4)
m("zone.add", WE, "Zona (objeto do mapa).",
  {"cell": CELL, "name": STR, "type": STR, "level": LEVEL, "x": NAT, "y": NAT, "w": POS, "h": POS},
  ["cell", "type", "x", "y", "w", "h"], obj(zone=INT), True, P4)
m("zone.edit", WE, "Edita zona.",
  {"cell": CELL, "zone": NAT, "name": STR, "type": STR, "level": LEVEL, "x": NAT, "y": NAT, "w": POS, "h": POS},
  ["cell", "zone"], OK, True, P4)
m("bmp.paint", WE, "Pinta BMP do terreno da célula.",
  {"cell": CELL, "layer": {"type": "string", "enum": ["main", "veg"]}, "color": COLOR, "region": REGION,
   "points": POINTS}, ["cell", "color"], obj(count=INT), True, P4)
m("lots.generate", WE, "Gera .lotheader/.lotpack.", {"cells": {"type": "array", "items": CELL}, "outDir": STR},
  result=obj(files={"type": "array"}), phase=P4)


# ================= O que o app implementa =================
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
APP_DIR = os.path.join(HERE, "app")   # <editor>.methods.json = result de app.methods (CI ou pzed compare --save)

_ADD_RE = re.compile(r'addMethod\(\s*(?:L|QStringLiteral|QLatin1String)\(\s*"([A-Za-z0-9_.]+)"')
_ALIAS_RE = re.compile(r'addAlias\(\s*(?:L|QStringLiteral|QLatin1String)\(\s*"([A-Za-z0-9_.]+)"')
_NAME_RE = re.compile(r'\.name\s*=\s*(?:L|QStringLiteral|QLatin1String)\(\s*"([A-Za-z0-9_.]+)"\s*\)')
_DOC_HEAD_RE = re.compile(r'^\s{0,3}#{2,4}\s+`([a-z][A-Za-z0-9]*(?:\.[A-Za-z0-9]+)+)`')


def _editors_with_server(repo):
    eds = []
    if os.path.exists(os.path.join(repo, "TileZed", "src", "tiled", "tilezedbridge.cpp")):
        eds.append("tilezed")
    if os.path.exists(os.path.join(repo, "TileZed", "src", "tiled", "buildingedbridge.cpp")):
        eds.append("buildinged")
    if glob.glob(os.path.join(repo, "WorldEd", "src", "**", "*bridge*.cpp"), recursive=True):
        eds.append("worlded")
    return eds


def _editors_for_source(path, repo):
    rel = os.path.relpath(path, repo).replace(os.sep, "/")
    base = os.path.basename(rel)
    if rel.startswith("shared/pzbridge/"):
        return _editors_with_server(repo)
    if base == "pathsbridge.cpp":
        return ["tilezed", "buildinged"]
    if rel.startswith("WorldEd/"):
        return ["worlded"]
    if base.startswith("buildinged"):
        return ["buildinged"]
    if base.startswith("tilezed"):
        return ["tilezed"]
    return []


def scan_sources(repo=REPO):
    """{método: set(editores)} lido dos addMethod do C++. None se não há código-fonte."""
    if not os.path.isdir(os.path.join(repo, "shared", "pzbridge")):
        return None
    found = {}
    files = glob.glob(os.path.join(repo, "shared", "pzbridge", "*.cpp"))
    files += glob.glob(os.path.join(repo, "TileZed", "src", "tiled", "*bridge*.cpp"))
    files += glob.glob(os.path.join(repo, "TileZed", "src", "tiled", "tilezed*.cpp"))
    files += glob.glob(os.path.join(repo, "TileZed", "src", "tiled", "buildinged*.cpp"))
    files += glob.glob(os.path.join(repo, "WorldEd", "src", "**", "*bridge*.cpp"), recursive=True)
    for f in sorted(set(files)):
        eds = _editors_for_source(f, repo)
        if not eds:
            continue
        with open(f, encoding="utf-8", errors="replace") as fh:
            text = fh.read()
        names = set(_ADD_RE.findall(text)) | set(_NAME_RE.findall(text)) | set(_ALIAS_RE.findall(text))
        if f.replace(os.sep, "/").endswith("shared/pzbridge/pzbridgeserver.cpp"):
            names |= {"auth", "events.subscribe"}
        for n in names:
            found.setdefault(n, set()).update(eds)
    return found


def scan_docs(repo=REPO, sources=None):
    """{método: set(editores)} com título próprio em docs/pzbridge/*.md (## `nome`)."""
    out = {}
    for f in sorted(glob.glob(os.path.join(repo, "docs", "pzbridge", "*.md"))):
        base = os.path.basename(f).lower()
        eds = [e for e in ALL if base.startswith(e)]
        with open(f, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m_ = _DOC_HEAD_RE.match(line)
                if not m_ or m_.group(1) in EVENT_TYPES:
                    continue
                name = m_.group(1)
                guess = set(eds) or set((sources or {}).get(name, ())) or set(_editors_with_server(repo) if base == "core.md" else ())
                if guess:
                    out.setdefault(name, set()).update(guess)
    return out


def load_app_lists(app_dir=APP_DIR):
    """{editor: {método: entrada de app.methods}} de <app_dir>/<editor>.methods.json, quando existem."""
    out = {}
    for e in ALL:
        p = os.path.join(app_dir, f"{e}.methods.json")
        if os.path.exists(p):
            with open(p, encoding="utf-8") as fh:
                data = json.load(fh)
            out[e] = {md["name"]: md for md in data.get("methods", data if isinstance(data, list) else [])}
    return out


def build(repo=REPO, app_dir=APP_DIR):
    methods = copy.deepcopy(METHODS)
    sources = scan_sources(repo)
    docs = scan_docs(repo, sources)
    app = load_app_lists(app_dir)
    known = {md["name"] for md in methods}

    def implemented_in(name, editors):
        eds = set()
        if sources is not None:
            eds |= sources.get(name, set())
        for e, lst in app.items():
            if name in lst:
                eds.add(e)
        return [e for e in ALL if e in eds and e in editors]

    # Editors that expose a known method in their app.methods list count as
    # editors of that method even when the hand-written entry missed them.
    covered = {}
    for md in methods:
        covered.setdefault(md["name"], set()).update(md["editors"])
    for md in methods:
        for e in ALL:
            if e in app and md["name"] in app[e] and e not in covered[md["name"]]:
                covered[md["name"]].add(e)
                md["editors"] = [x for x in ALL if x in md["editors"] or x == e]

    track = sources is not None or bool(app)
    if track:
        for md in methods:
            md["implemented"] = implemented_in(md["name"], md["editors"])

    # The running app is the source of truth for params: when a method is in an
    # app.methods list, its params replace the hand-written ones. A method that
    # several editors expose gets the union of their properties and only the
    # params every editor requires. Hand-written limits (minimum, enum...) stay
    # on properties of the same name.
    for md in methods:
        lives = [app[e][md["name"]] for e in md["editors"]
                 if e in app and md["name"] in app[e] and isinstance(app[e][md["name"]].get("params"), dict)]
        if not lives:
            continue
        old = md.get("params") or {}
        oldprops = old.get("properties", {})
        props, required = {}, None
        for live in lives:
            lp = live["params"]
            for k, v in lp.get("properties", {}).items():
                merged = copy.deepcopy(v)
                hand = oldprops.get(k)
                if isinstance(hand, dict) and isinstance(merged, dict) and hand.get("type") == merged.get("type"):
                    for key, val in hand.items():
                        merged.setdefault(key, copy.deepcopy(val))
                props.setdefault(k, merged)
            req = set(lp.get("required", []))
            required = req if required is None else required & req
        params = {"type": "object", "properties": props, "required": sorted(required or [])}
        if any(l["params"].get("additionalProperties", True) is not False for l in lives):
            params["additionalProperties"] = True
        else:
            params["additionalProperties"] = False
        md["params"] = params
        md["mutates"] = any(bool(l.get("mutates")) for l in lives)
        if lives[0].get("description"):
            md["description"] = lives[0]["description"]

    extra = {}
    for name, eds in list((sources or {}).items()) + list(docs.items()):
        if name not in known:
            extra.setdefault(name, set()).update(eds)
    for e, lst in app.items():
        for name in lst:
            if name not in known:
                extra.setdefault(name, set()).add(e)
    for name in sorted(extra):
        eds = [e for e in ALL if e in extra[name]]
        live = next((app[e][name] for e in eds if e in app and name in app[e]), None)
        params = copy.deepcopy(live["params"]) if live and isinstance(live.get("params"), dict) else \
            {"type": "object", "properties": {}, "required": [], "additionalProperties": True}
        params.setdefault("properties", {})
        md = {"name": name, "editors": eds, "mutates": bool(live and live.get("mutates")), "phase": 2,
              "description": (live or {}).get("description") or "Gerado do código/docs do app; veja app.methods.",
              "params": params, "result": (live or {}).get("result") or {"type": "object"},
              "generated": "app" if live else ("source" if sources and name in sources else "docs")}
        if track:
            md["implemented"] = implemented_in(name, eds)
        methods.append(md)
    return {"protocol": PROTOCOL, "errors": ERRORS, "methods": methods}


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(description="Gera pzbridge.schema.json")
    ap.add_argument("--app-dir", default=APP_DIR, help="pasta com <editor>.methods.json (lista do app)")
    ap.add_argument("--repo", default=REPO)
    ap.add_argument("--check", action="store_true", help="só confere se o JSON está atualizado (exit 1 se não)")
    a = ap.parse_args(argv)
    data = build(a.repo, a.app_dir)
    out = os.path.join(HERE, "pzbridge.schema.json")
    text = json.dumps(data, ensure_ascii=False, indent=1) + "\n"
    if a.check:
        with open(out, encoding="utf-8") as f:
            same = f.read() == text
        print("atualizado" if same else f"desatualizado: rode python {os.path.relpath(__file__)}")
        return 0 if same else 1
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    impl = sum(1 for md in data["methods"] if md.get("implemented"))
    print(f"{len(data['methods'])} métodos ({impl} implementados em algum editor) -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
