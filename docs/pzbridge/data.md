# pzbridge: map data, queries and validation

These methods are registered by `registerDataMethods` (`TileZed/src/tiled/tilezeddata.cpp`). They work on any Project Zomboid map open in TileZed.

Conventions:
- **Layer names** carry their level prefix (`0_Floor`, `1_Walls`).
- **Tile names** are `tileset_index` (`floors_exterior_street_01_16`).
- **Rects** are `x, y, w, h` in tile coordinates. They are given as top-level params or as a `rect` (or `region`) object, and default to the whole map.
- **Mutating methods** take `dryRun` and become one undo step. A dry run reports what would happen and changes nothing.
- **Dialogs** are never opened.
- **Errors** use the bridge's common codes. A wrong layer, tileset, tile, rule, tool or script name returns `NotFound`/`InvalidParams` with `data.didYouMean`.

Examples are shown as `method` + `params` → result.

## Layers

### layer.remove
Params: `name`. Result: `{removed}`.
```json
{"method":"layer.remove","params":{"name":"0_Furniture2"}}
```

### layer.rename
Params: `name`, `newName` (the level prefix stays). Result: `{name}`.
```json
{"method":"layer.rename","params":{"name":"0_Vegetation","newName":"0_Vegetation2"}}
```

### layer.visible
Params: `name` or `names[]`, `visible`. Result: `{layers, visible}`.

This changes view state only, so it is not mutating and has no undo step, because TileZed has no undo command for layer visibility.
```json
{"method":"layer.visible","params":{"names":["0_Floor","0_Walls"],"visible":false}}
```

### layer.move
Params: `name`, `direction` (`up` or `down`), `steps` (default 1), `crossLevels` (default false). Result: `{name, index, level}`.
```json
{"method":"layer.move","params":{"name":"0_FloorOverlay","direction":"up","steps":2}}
```

## Tilesets

### tileset.list
Params: `usedOnly`. Result: `{tilesets:[{name, tileCount, usedCells, missing, inCatalog, image}], count}`.
```json
{"method":"tileset.list","params":{"usedOnly":true}}
```

### tileset.add
Params: `name` or `names[]`, taken from the Tilesets.txt catalog. Result: `{added, alreadyInMap}`.
```json
{"method":"tileset.add","params":{"names":["street_trafficlines_01","blends_street_01"]}}
```

### tiles.missing
No params. Result: tilesets in the map or catalog whose image is not loaded, with the paths that were expected.
```json
{"method":"tiles.missing","params":{}}
```

### tileset.removeMissing
Params: `unusedOnly` (default false, as in the menu). Result: `{removed:[names]}`.
```json
{"method":"tileset.removeMissing","params":{"unusedOnly":true,"dryRun":true}}
```

## Tiles

### tile.search
Params: `query` (a substring, a `*` wildcard, or a regex when `regex:true`), `tileset`, `limit` (default 50). Result: `{tiles:[{name, tileset, index, inMap, enum?}], total, truncated, didYouMean?}`.
```json
{"method":"tile.search","params":{"query":"fixtures_doors_01_*","limit":20}}
```

### tile.query
Params: `x, y, w, h` (required), `layer`, `limit` (default 4096). Result: per layer, the cells and a count of each tile.
```json
{"method":"tile.query","params":{"x":10,"y":10,"w":5,"h":5,"layer":"0_Floor"}}
```

### tile.snapshot
Params: `x, y, w, h`, `layers[]`, `path` (also writes the JSON there), `keepEmptyLayers`. The result is in palette form:
```json
{"version":1,"x":10,"y":10,"w":2,"h":1,"tiles":["","floors_interior_tilesandwood_01_42"],
 "layers":{"0_Floor":[[1,1]]}}
```
In `layers`, 0 means an empty cell and -1 means the cell is not part of the grid.

### tile.restore
Params: `snapshot` (an object, or the path of a .json), `x`/`y` (default: the snapshot's own position), `layers[]`, `eraseEmpty` (default true), `createLayers` (default true). Result: `{painted, erased, newLayers, bounds}`.
```json
{"method":"tile.restore","params":{"snapshot":"C:/tmp/before.json"}}
```

## Selection and stamps

### selection.copy
Params: `name`, a rect (default: the current tile selection), `layers[]`, `path` (also saves a .json stamp). The stamp is kept in memory for this session.
```json
{"method":"selection.copy","params":{"name":"bench","x":40,"y":12,"w":2,"h":1}}
```

### selection.paste
Params: `name`, `x`, `y`, `levelOffset`, `layers[]`, `eraseEmpty` (default false), `createLayers` (default true). Result: `{painted, erased, newLayers, bounds}`.
```json
{"method":"selection.paste","params":{"name":"bench","x":60,"y":12}}
```

### stamp.place
The same params as `selection.paste`, plus `path`, which can be a .json stamp or a .tmx/.tbx whose tile layers are stamped.
```json
{"method":"stamp.place","params":{"path":"C:/stamps/kiosk.tbx","x":80,"y":30}}
```

### stamp.list
Params: `dir`. Result: the stamps held in memory, plus the stamp files found in `dir`.

`TileZed/brushes` holds only BMP mask PNGs, not tile stamps, so it is not scanned.

## RoomDefs

### roomdef.list
Params: `level`. Result: `{roomdefs:[{level, index, name, type, x, y, w, h}]}`; every rect of a room is one entry.

### roomdef.add
Params: `name` (default `roomN`), `level`, and either a rect or `rects[]`. With several rects the name gets the `#` suffix, as TileZed does.
```json
{"method":"roomdef.add","params":{"name":"kitchen","level":0,"rects":[{"x":10,"y":10,"w":6,"h":4},{"x":16,"y":10,"w":2,"h":2}]}}
```

### roomdef.remove
Params: `level`, `name`, a rect, `all`. Result: `{removed, names}`.

### roomdef.merge
Params: `level`, `names[]` or a rect, `name`. Result: `{name, merged, rects}`.

### roomdef.auto
Params: `level`, rect. This is Auto RoomDefs from the walls and floors. Result: `{rooms, names}`.

## Object groups and objects

### objectgroup.list
No params. Result: `{groups:[{name, level, index, color, visible, objectCount}]}`.

### objectgroup.add
Params: `name` (with its level prefix), `color` (`#RRGGBB`).
```json
{"method":"objectgroup.add","params":{"name":"0_Zones","color":"#3399ff"}}
```

### object.add
Params:
- `group` (created if it does not exist), `level`, `type`, `name`;
- a shape: `x, y, w, h`, or `polygon`/`polyline` as `[[x,y],...]`;
- `props`.

Result: the object, with its `index`.
```json
{"method":"object.add","params":{"group":"0_Zones","type":"TownZone","name":"","x":0,"y":0,"w":300,"h":300}}
```

### object.list
Params: `group`, `type`, `name`, rect. Result: `{objects:[{group, index, name, type, x, y, w, h, points?, props}]}`.

### object.edit
Params: `group`, plus `index` or `name`. Then any of: `rename`, `type`, `x, y, w, h`, `polygon`, `polyline`, `props`, `removeProps[]`.
```json
{"method":"object.edit","params":{"group":"0_Zones","index":3,"w":120,"props":{"Biome":"forest"}}}
```

### object.remove
Params: `group`, plus `index` or `name`, or `type` with `all:true`. Result: `{removed}`.

## Lots

### lot.list
No params. Result: `{lots:[{group, index, level, path, resolved, exists, x, y, w, h}]}`.

### lot.add
Params: `path` (absolute, or relative to the map's folder), `x`, `y`, `level` (default 0), `group` (default: that level's Lots group, created if missing). The lot's size comes from the file. Result: the lot.
```json
{"method":"lot.add","params":{"path":"lots/gas_station.tbx","x":120,"y":40}}
```

### lot.move
Params: `group`, `index`, `x`, `y`, `level` (optional; moves the lot into that level's Lots group).

### lot.remove
Params: `group` and `index`, or `path` (removes every lot that uses the file). Result: `{removed}`.

### lot.fromSelection
This is "Convert Selection To Lot" without the dialog.
`lot.convert` (the plan name) is an alias of this method.

Params: `path` (a new .tmx), a rect (default: the tile selection), `level`, `levelIsometric` (true), `emptyLevels` (false), `eraseSource` (true), `addLot` (true), `group`.

It writes the tiles and RoomDefs of every level. Erasing the source and adding the lot happen in one undo step. Result: `{path, width, height, maxLevel, roomDefs, lot?}`.
```json
{"method":"lot.fromSelection","params":{"path":"C:/maps/lots/house1.tmx","x":30,"y":30,"w":20,"h":18}}
```

## Lua

### lua.tools
No params. Result: `{tools:[{label, name, script, exists, options:[{name, label, type, default, min, max, items}]}], files}`.

The options are read by running the tool's `options()` function without applying anything, so they appear only while a map is open.

### lua.runTool
Runs a LuaTools.txt tool without the mouse: a press at `x,y`, a drag to `x2,y2`, then a release.

Params:
- `name`: the tool's label or its script name.
- `x, y, x2, y2`: numbers. The fractional part picks the tile corner, as the mouse does.
- `options`: list options take the item's label or its 1-based index.
- `modifiers`: `{alt, control, shift}`.
- `layer`: the layer the tool sees as current.

Result: `{tool, applyCalls, output}`.
```json
{"method":"lua.runTool","params":{"name":"Draw Curb","x":10.5,"y":20,"x2":30.5,"y2":20,"options":{"Style":"Fancy"}}}
```

### lua.scripts
No params. Result: `{scripts:[{name, path, kind (tool, tool-data or script), description}], dir}`.

### lua.runScript
Params: `name` (a script name or a path), `args` (available to the script as the global `args`), and an optional rect, which the script sees as the tile selection. The selection is put back afterwards. Result: `{script, output, result?}`.
```json
{"method":"lua.runScript","params":{"name":"fix-sand","x":0,"y":0,"w":100,"h":100}}
```

## Properties

### props.get
Params: `target`, plus whatever that target needs:

| `target` | Also needs | Reads |
|---|---|---|
| `map` | nothing | the map's properties |
| `layer` | `layer` | that layer's properties |
| `tile` | `tile` | the tile's properties in the .tmx |
| `tiledef` | `tile`, `path` | the tile in a `.tiles` file |

Result: `{target, props}`.
```json
{"method":"props.get","params":{"target":"tiledef","tile":"fixtures_doors_01_0","path":"C:/pz/tiledefinitions.tiles"}}
```

### props.set
The same params as `props.get`, plus `set{}` and `remove[]`.
- `map`, `layer` and `tile` change in one undo step.
- `tiledef` rewrites the `.tiles` file, which has no undo.

```json
{"method":"props.set","params":{"target":"map","set":{"Author":"me"}}}
```

## Map

### automap.run
Params: `rules`, rect.
- **Without `rules`:** runs the map's own `automapping-rules.txt` (Automap), with any dialogs suppressed.
- **With `rules`:** a rules .txt list or a single rule .tmx, which can be limited to a rect.

Result: `{rules | ruleMaps, warnings?}`.
```json
{"method":"automap.run","params":{"rules":"C:/rules/fences.tmx","x":0,"y":0,"w":60,"h":60}}
```

### map.resize
Params: `width`, `height` (1 to 300 each), `offsetX`, `offsetY`. Result: `{width, height, croppedTiles}`. A dry run counts the tiles that would be cropped.

### map.offset
Params: `dx`, `dy`, `layers[]`, rect, `wrapX`, `wrapY`.

### map.saveImage
This is Save As Image without the dialog.

Params:
- `path` (required): the PNG to write.
- `level`: only that level.
- `scale`: default 0.25.
- rect.
- `lots` (true), `objects` (false), `noRender` (false), `visibleOnly` (false).

Result: `{width, height, path}`. Images larger than 16384 pixels on a side are refused.
```json
{"method":"map.saveImage","params":{"path":"C:/out/cell.png","level":0,"scale":0.5}}
```

## Validation

### map.lint
Params: `region` (or a rect), `rules[]` (default: all), `fix` (default false), `limit` (default 1000), `options`.

Result: `{issues:[{rule, x, y, layer, message, suggestion, fixable}], counts, total, truncated, fixable, fixed?}`. With `fix:true`, every fixable issue is repaired in one undo step. With `fix:true` and `dryRun`, the result reports `wouldFix` instead.

| Rule | What it reports | Fix |
|---|---|---|
| `missing-tile` | A cell whose tile has no image, or whose tileset is not in Tilesets.txt. | No |
| `orphan-blend` | A blend tile (from the map's BMP blend rules, or the shared Blends.txt) with no neighbouring cell in the blend's direction that holds the main tile. | Erase |
| `duplicate-blend` | The same blend twice in one cell, across that level's layers. | Erase the copy |
| `curb` | Curb pieces from Curbs.txt. A straight run with no curb neighbour along its axis is a loose end; a corner with fewer than 2 curb neighbours is open. | No |
| `wall-corner` | A wall corner with no NW piece (a W wall with an N wall at x+1, or an N wall with a W wall at y+1). Also a missing SE pillar (a W wall at y-1 and an N wall at x-1). Walls come from BuildingTiles.txt, falling back to the `walls_*` sheet layout. | Place the piece, when the matching tile is known |
| `opening-outside-wall` | A door, window or door frame with no wall of the same orientation in the cell. | No |
| `traffic-line` | A tile with a `lines` prefix (default `street_trafficlines`) that is not on asphalt (default prefixes `floors_exterior_street`, `blends_street`), or that lies inside an intersection: road runs longer than `roadWidth` (default 12) on both axes. | Erase |
| `wrong-layer` | A floor tile outside a Floor layer, a wall outside a Walls layer, or vegetation outside a Vegetation layer. | Move it to the expected layer |
| `cell-border` | On a map inside a WorldEd world, `borderLayers` (default `0_Floor`) along each edge is compared with the neighbouring cell's map. A mismatch means one side is empty or the tileset names differ. | No |

```json
{"method":"map.lint","params":{"rules":["orphan-blend","duplicate-blend","traffic-line"],"fix":true}}
```

These rules are heuristics, so read their results as hints, not certainties.

### check.map
This is Check Maps without the window. It reports missing tile sources, invisible tiles, the vegetation rules and rearranged tiles.

Params: `path` (a .tmx to check instead of the active map; it is loaded with adjacent maps off), `limit` (default 2000). Result: `{path, issues:[{message, x, y, level}], total, truncated}`.

### select.unknownWalls
This is Select Unknown Walls. It selects the wall tiles that BuildingTiles.txt does not know.

Params: `level`, rect, `select` (default true). The selection change is undoable. Result: the selected region, plus `hasWallsLayer`.

## View

### view.capture `region:"changed"`
Passing `region:"changed"` to `view.capture` (or using `capture:{region:"changed"}` on any call) frames the bounding rect of the last edit made through the API. It zooms and centres the view on that rect, grabs it, and crops the image to it.

Extra keys: `margin` (tiles, default 2), `level`, `crop` (default true).

Edits are tracked by every tile-changing method that goes through the Lua runner, and by lot, map and automap edits.

### view.changed
No params. Result: `{empty, rect?, level?}`, which is the rect that `region:"changed"` frames.

### view.diff
Params: `before`, `after`, `path` (writes the PNG there; otherwise the PNG comes back as base64), `threshold` (default 24), `cell` (default 8).

`before` and `after` are both PNG paths, or both snapshots (an object, or the path of a .json from `tile.snapshot`).
- **Two PNGs:** the result marks changed pixels in red over a greyed copy of `after`. Result: `{mode:"image", changedPixels, bounds, sizeMismatch}`.
- **Two snapshots:** the result draws one block per tile. Changed tiles are red, filled tiles are grey and empty ones are white. Result: `{mode:"snapshot", changedTiles, bounds, cells:[{x, y, layers:{name:{before, after}}}]}`, with at most 1000 cells.

```json
{"method":"view.diff","params":{"before":"C:/tmp/before.json","after":"C:/tmp/after.json","path":"C:/tmp/diff.png"}}
```

## .pack

`pack.create {pack, inputs:[{path, tilesheets?:true, tileW?, tileH?}], pageSize?:1024, scale50?, tileDefs?}`
builds a .pack like Tools > Create .pack (no dialog). Writes the file; not undoable.
