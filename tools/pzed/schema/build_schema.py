"""Gera pzbridge.schema.json (fonte única dos comandos do pzbridge).

Rodar:  python tools/pzed/schema/build_schema.py
O JSON gerado é o mesmo formato de `app.methods` (protocolo 0.1):
  {"protocol", "errors", "methods": [{name, editors, mutates, phase, description, params, result}]}
"""
import json
import os

PROTOCOL = "0.1"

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
    "-32005": "script_error", "-32006": "paused", "-32010": "internal",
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
   "path": STR, "format": {"type": "string", "enum": ["png"]}},
  result=obj(path=STR, pngBase64=STR, width=INT, height=INT))
m("events.subscribe", ALL, "Recebe eventos na conexão (notificações 'event').",
  {"types": {"type": "array", "items": {"type": "string",
                                         "enum": ["doc.changed", "doc.saved", "doc.opened", "error"]}}},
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
m("lot.add", TZ, "Coloca .tbx/.tmx no mapa em x,y: lot (objeto em <level>_Lots) ou merge (copia tiles e objetos).",
  {"path": dict(STR, description=".tbx ou .tmx"), "tbx": STR, "tmx": STR, "x": INT, "y": INT, "level": LEVEL,
   "mode": {"type": "string", "enum": ["lot", "merge"]}}, ["x", "y"],
  obj(mode=STR, path=STR, x=INT, y=INT, level=INT, w=INT, h=INT, layer=STR, index=INT,
      layers={"type": "array"}, objects=INT), True, P2)
m("lot.list", TZ, "Objetos lot do mapa.", {"level": LEVEL}, result=obj(lots={"type": "array"}), phase=P2)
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

LOT_MODE = {"type": "string", "enum": ["lot", "merge"],
            "description": "lot: objeto lot em <level>_Lots (padrão); merge: copia tiles e objetos para as camadas do mapa"}
m("building.toMap", BE, "Exporta o prédio para .tmx (sem diálogo) e coloca no mapa aberto do TileZed via lot.add. "
  "O TileZed precisa estar aberto.",
  {"tbx": dict(STR, description="Arquivo .tbx; padrão o prédio ativo"),
   "tmx": dict(STR, description="Onde gravar o .tmx; padrão ao lado do .tbx"),
   "x": INT, "y": INT, "level": LEVEL, "mode": LOT_MODE,
   "timeout": dict(POS, description="ms de espera pelo TileZed (padrão 60000)")},
  ["x", "y"], obj(tmx=STR, mode=STR, x=INT, y=INT, level=INT, tilezed={"type": "object"}), phase=P3)
m("roof.list", BE, "Telhados (todos os andares ou um level).", {"level": LEVEL},
  result=obj(roofs={"type": "array"}), phase=P3)
m("roof.delete", BE, "Apaga telhado pelo index de roof.list no level, ou todos do level com all=true.",
  {"index": NAT, "level": LEVEL, "all": BOOL}, result=obj(deleted=INT), mutates=True, phase=P3)
m("room.fill", BE, "Balde de tinta: células ligadas a (x,y) com o mesmo cômodo (ou vazias) recebem o cômodo. "
  "Paredes soltas barram (walls=false ignora). room \"\" apaga.",
  {"room": ROOM_REF, "x": NAT, "y": NAT, "level": LEVEL, "walls": BOOL}, ["room", "x", "y"],
  obj(filled=INT, bounds={"type": "object"}), True, P3)
m("building.fromTemplate", BE, "Prédio novo w x h a partir de um modelo, com o 1º cômodo do modelo (ou room) "
  "pintado em toda a área de cada andar.",
  {"template": STR, "w": POS, "h": POS, "floors": POS,
   "room": dict(STR, description='Cômodo do modelo; "" = nenhum'), "path": STR},
  ["template", "w", "h"], obj(path=STR, template=STR, room=STR, floors=INT), phase=P3)
m("floor.copy", BE, "Insere cópia do andar from (cômodos e objetos) no índice to (padrão: no topo).",
  {"from": NAT, "to": NAT, "rooms": BOOL, "objects": BOOL}, ["from"], obj(level=INT, floors=INT, objects=INT),
  True, P3)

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


def build():
    return {"protocol": PROTOCOL, "errors": ERRORS, "methods": METHODS}


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "pzbridge.schema.json")
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(build(), f, ensure_ascii=False, indent=1)
        f.write("\n")
    print(f"{len(METHODS)} métodos -> {out}")
