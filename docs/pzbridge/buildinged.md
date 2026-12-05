# BuildingEd bridge: building, floors, rooms, roofs, tiles, clipboard, templates, export, checks

Port 47802. Every method that changes the building is one undo step and accepts `dryRun: true`
(the call is validated and the result says what it would do, nothing changes). No method opens a dialog.
`level` is optional everywhere and defaults to the current floor. Errors use the usual codes
(`InvalidParams`, `OutOfBounds`, `NotFound`, `NoDocument`, `InternalError`).

Tile entries (`exterior`, `floor`, `capTiles`...) are names from `tiles.list` (display tile name or `#index`).
Free tiles (`tile` in `btile.*` / `grime.paint`) are `tileset_index`, for example `fixtures_bathroom_01_0`.

## Building transforms

### building.resize
Params: `width`, `height`, `offsetX?` (0), `offsetY?` (0), `allowCrop?` (false; required when content would fall outside).
Returns `{width, height, crops, objectsRemoved}`.

```json
{"method": "building.resize", "params": {"width": 20, "height": 16, "offsetX": 2, "offsetY": 0}}
```

### building.rotate
Params: `dir?` = `right` (default) or `left`. Returns `{width, height}`. Fails with `InvalidParams` when painted tiles or attributes would leave the building (same rule as the menu).

```json
{"method": "building.rotate", "params": {"dir": "left"}}
```

### building.flip
Params: `axis?` = `horizontal` (default) or `vertical`. Returns `{ok}`.

```json
{"method": "building.flip", "params": {"axis": "vertical"}}
```

### building.crop
Params: `crop` = `selection` (room selection, see `rooms.select`), `minimum` (smallest box with rooms, objects and tiles) or `rect` with `x, y, w, h`.
Returns `{bounds, objectsRemoved}`.

```json
{"method": "building.crop", "params": {"crop": "minimum"}}
```

## Properties and key values

### building.properties
No params. Returns `{width, height, floors, tiles: {ExteriorWall: "...", ...}, keyValues: {...}, basementAccess: {x, y, dir} | null}`.

### building.setProperties
Params: `tiles` = `{slot: entry}` with the slots of `building.properties` (ExteriorWall, ExteriorWallTrim, Door, DoorFrame, Window, Curtains, Shutters, Stairs, RoofCap, RoofSlope, RoofTop, GrimeWall). Empty entry = none. Changing RoofCap/RoofSlope also updates every roof, like the dialog.
Returns `{changed: [slots], tiles}`.

```json
{"method": "building.setProperties", "params": {"tiles": {"ExteriorWall": "walls_exterior_house_01_0", "RoofCap": "#2"}}}
```

### building.keyValues
No params. Returns `{keyValues: {...}}`.

### building.setKeyValues
Params: `values?` `{key: value}` (strings, numbers or booleans), `remove?` `[keys]`, `replace?` (false = merge).
Returns `{keyValues}`.

```json
{"method": "building.setKeyValues", "params": {"values": {"type": "residential"}, "remove": ["old"]}}
```

## Floors and basement access

### floor.remove
Params: `level?`. The building keeps at least one floor. Returns `{floors, currentLevel}`.

### floor.move
Params: `level`, `to`. Returns `{level}`.

```json
{"method": "floor.move", "params": {"level": 0, "to": 1}}
```

### floor.addBelow
Params: `level?` (insert an empty floor at that index, pushing it up). Returns `{level, floors}`.

### basement.access
No params. Returns `{basementAccess: {x, y, dir} | null}`.

### basement.setAccess
Params: `dir` = `N`, `W` or `none`; `x`, `y`. Returns `{basementAccess}`.

```json
{"method": "basement.setAccess", "params": {"dir": "N", "x": 4, "y": 2}}
```

### basement.moveAccess
Params: `dx`, `dy`. Returns `{basementAccess}`.

## Rooms

### room.edit
Params: `room` (index, name or internalName), any of `name`, `internalName`, `color` (`#rrggbb`), `interior`, `interiorTrim`, `floor`, `grimeFloor`, `grimeWall`, `ceiling`, or `tiles` `{InteriorWall|InteriorWallTrim|Floor|GrimeFloor|GrimeWall|Ceiling: entry}`.
`exterior` / `exteriorTrim` change the building-wide exterior wall (rooms have no own exterior wall in BuildingEd).
Returns the room `{index, name, internalName, color, tiles}`.

```json
{"method": "room.edit", "params": {"room": "kitchen", "name": "Kitchen", "floor": "floors_interior_tilesandwood_01_0", "interior": "#3"}}
```

### room.delete
Params: `room`. Erases the room from every floor and removes it. Returns `{cellsErased}`.

## Roofs

### roof.types
No params. Returns `{types: [...]}`: SlopeW/N/E/S, PeakWE/NS, DormerW/N/E/S, FlatTop, ShallowSlopeW/N/E/S, ShallowPeakWE/NS, Slope30W/N/E/S, Peak30WE/NS, Peak30Quad, Dormer30W/N/E/S, CornerInnerSW/NW/NE/SE, CornerOuterSW/NW/NE/SE, CornerSlope30InnerSW/NW/NE/SE, CornerSlope30OuterSW/NW/NE/SE.

### roof.add
Replaces the earlier `roof.add` with every type. Params: `x, y, w, h, type`, `depth?` (0..3 step 0.5), `cappedW/N/E/S?`, `capTiles?`, `slopeTiles?`, `topTiles?` (entries in roof_caps / roof_slopes / roof_tops; default the building tiles), `level?`.
Corner and Peak30Quad roofs are square (the larger side wins). Returns the roof `{index, type: "roof", roofType, x, y, w, h, depth, halfDepth, cappedW..S, capTiles, slopeTiles, topTiles, level, valid}`.

```json
{"method": "roof.add", "params": {"x": 0, "y": 0, "w": 4, "h": 4, "type": "CornerOuterNE", "level": 1}}
```

### roof.edit
Params: `index` (from `object.list`), `level?`, any of `type`, `x`, `y`, `w`, `h`, `depth`, `cappedW/N/E/S`, `capTiles`, `slopeTiles`, `topTiles`. A new type resets the caps to that type's defaults before explicit caps apply. Returns the roof (same shape as `roof.add`).

```json
{"method": "roof.edit", "params": {"index": 3, "type": "Slope30S", "depth": 2, "topTiles": ""}}
```

## Free tiles and grime (Draw Tiles)

### btile.paint
Params: `layer` (Floor, FloorOverlay, FloorGrime, Walls, WallOverlay, Furniture, Furniture2, Roof...; see `btile.list`), then either `tile` with `x, y, w?, h?` (default 1x1) or `cells: [{x, y, tile}]`. Coordinates go up to width/height (the outer edge row/column). Returns `{layer, level, changed}`.

```json
{"method": "btile.paint", "params": {"layer": "WallOverlay", "cells": [{"x": 3, "y": 0, "tile": "signs_one-off_01_5"}, {"x": 4, "y": 0, "tile": "signs_one-off_01_6"}]}}
```

### btile.erase
Params: `layer` (name or `*` for every layer), `x, y, w, h`, `level?`. Returns `{erased}`.

### btile.list
Params: `layer?`, `x?, y?, w?, h?`, `level?`, `limit?` (5000). Returns `{level, layers: [layer names of that level], tiles: [{layer, x, y, tile}], truncated?}`.

### grime.paint
Params: `kind` = `floor` (FloorGrime) or `wall` (WallGrime), `layer?` (e.g. FloorGrime2), `tile` (empty or `erase: true` erases), `x, y, w, h`, `level?`. Returns `{layer, changed}`.

```json
{"method": "grime.paint", "params": {"kind": "wall", "tile": "overlay_grime_wall_01_0", "x": 0, "y": 0, "w": 6, "h": 1}}
```

## Select, cut, copy, paste and move rooms

Area params for these methods: `x, y, w, h` (default: the room selection), `level?`, `allLevels?` (every floor).

### rooms.select
Params: `x, y, w, h` (w or h 0 clears). Sets the room selection used by `building.crop` and the methods below. Returns `{bounds}`.

### rooms.copy
Area params plus `tiles?` (true), `objects?` (true). Copies rooms, free tiles and objects touching the area into the bridge clipboard (kept in the app, shared across open buildings). Not an undo step. Returns `{w, h, levels, rooms, tileLayers, objects}`.

### rooms.cut
Same as `rooms.copy`, then erases the rooms, tiles and objects of the area. Returns the clipboard summary.

### rooms.paste
Params: `x, y` (top-left), `level?` (level of the first copied floor), `rooms?` = `auto` (reuse the same room when pasting into the source building, else a room with the same internalName and name, else add a copy), `match` (same internalName) or `new` (always add copies), `clip?` (drop what falls outside instead of failing).
Returns `{roomsAdded, objectsAdded, objectsSkipped}`.

```json
{"method": "rooms.copy", "params": {"x": 0, "y": 0, "w": 8, "h": 6, "allLevels": true}}
{"method": "rooms.paste", "params": {"x": 10, "y": 0, "level": 0}}
```

### rooms.move
Area params plus `dx, dy`, `objects?` (false; true also moves objects touching the area, objects that would leave the floor are removed). Same as Select and Move Rooms (Shift = objects, Ctrl = allLevels).
Returns `{objectsMoved, objectsRemoved}`.

```json
{"method": "rooms.move", "params": {"x": 2, "y": 2, "w": 4, "h": 3, "dx": 1, "dy": 0, "objects": true}}
```

## Templates

### template.apply
Params: `name` (from `template.list`), `rooms?` = `merge` (default: rooms with the same internalName take the template room, missing ones are added), `add` (only add missing) or `tiles` (building tiles only). Also merges the template's used tiles and furniture.
Returns `{tilesChanged, roomsAdded, roomsChanged}`.

```json
{"method": "template.apply", "params": {"name": "House", "rooms": "add"}}
```

### template.fromBuilding
Params: `name`, `overwrite?` (false), `save?` (true, writes BuildingTemplates.txt). Returns `{name, rooms, path?}`.

### template.save
Params: `path?` (export to that file; default writes the editor's BuildingTemplates.txt). Returns `{path, templates}`.

## Export

### building.exportTmx
Params: `path` (.tmx). Same as Export TMX. Returns `{path}`.

```json
{"method": "building.exportTmx", "params": {"path": "C:/maps/out/house.tmx"}}
```

### building.exportBinary
Params: `dir?` (default the folder of the .tbx), `name?` (default the .tbx name; a `ba_` prefix marks a basement access building). Exports the current state, saved or not, as `<name>.pzby` (Export New Binary). Returns `{path, luaCode}` (`luaCode` is the basements.lua line, empty when the building has none).

## Checks

### check.building
Params: `walls?` (true), `limit?` (500), `gapBackground?` (turns the view's Gap Check Background on/off).
Returns `{ok, errors, warnings, infos, issues: [{severity, type, message, level?, x?, y?, ...}], truncated?}`.
Issue types: `noFloorTile` (room square with no floor tile, the gap the magenta background shows), `wallGap` (room edge with no wall, door or window; `side` W/N/E/S), `invalidObject`, `stairsNoFloorAbove`, `doorNoRoom`, `windowNoRoom`, `duplicateObject`, `noExteriorDoor`, `unusedRoom`, `roomNoInternalName`, `roomNoFloorTile`, `unlitRoom`, `missingTileset`.

```json
{"method": "check.building", "params": {"walls": true}}
```

### building.unlitRooms
Params: `highlight?` (turns Highlight Unlit Rooms on/off). Returns `{count, unlit: [{level, room, name, internalName, bounds, cells}]}`, one entry per floor and connected part of a room with no light switch (lighting_indoor_01 switches), like Highlight Unlit Rooms.

## Documents and view

### doc.activate
Params: `index` (position in `doc.list`) or `path`. Returns `{index, path, modified, active, level, floors}`.

```json
{"method": "doc.activate", "params": {"index": 1}}
```

### doc.close
Closes the active building. Params: `force?` (close with unsaved changes; they are lost). Without `force`, a modified building answers `Busy`. Returns `{closed, docCount, active?}`.

### view.center
Params: `x`, `y`, `level?` (also switches to that floor). Centers every view that shows the building. Returns `{ok, level}`.

```json
{"method": "view.center", "params": {"x": 10, "y": 6, "level": 1}}
```

### view.follow
Params: `enabled?` (omit to read). When on (default), the views center on the area each edit changed. Returns `{enabled}`.

### view.level
Params: `level`. Shows that floor (current level), like Up/Down Level. Returns `{ok, level, floors}`.

### view.zoom
Params: `scale` (1 = 100%). Applies to the views that show the building. Returns `{ok, scale, views}`.

## Plan names (aliases)

Same method, second name: `export.tmx` = `building.exportTmx`, `export.binary` = `building.exportBinary`,
`roofCorner.add` = `roof.add` (corner types `CornerInner*`, `CornerOuter*`, `CornerSlope30*`), `tiles.paint` = `btile.paint`.

## Own tiles and furniture in the catalogues

`tiles.addEntry {category, tile}` adds a tile (e.g. `my_walls_01_0`) to a
BuildingTiles category and writes BuildingTiles.txt. `furniture.create {group,
tiles:{W,N,E,S: "sheet_N" or rows [["a_0","a_1"]]}, layer?, corners?}` adds a
furniture item and writes BuildingFurniture.txt. Neither is undoable (they
change the shared catalogues, like the Tiles dialog). Load new sheets first with
`tiles.reload`.
