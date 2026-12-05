# WorldEd pzbridge (port 47803)

WorldEd (PZWorldEd) runs the same local JSON-RPC server as TileZed (47801) and
BuildingEd: editor name `worlded`, default port 47803, discovery file and token
like the other editors, and an "API" dock that logs commands and can pause them.
It starts with the main window (`startWorldEdBridge`, in `main.cpp`).

Common methods come from the shared server: `auth`, `events.subscribe`,
`app.ping`, `app.info`, `app.methods`, `undo.history/undo/redo/begin/end`,
`batch`, `action.list`, `action.trigger`, `view.capture`. WorldEd adds
`app.paths`, `app.setPaths`, `app.restart` (restart reopens the saved worlds).

Conventions:

- Undo goes to the active world's undo stack (cells share it). Every mutating
  call is one undo step, built from WorldEd's own undo commands. `tiles.replace`
  and `bmp.paint` rewrite files on disk; their undo step restores the old file
  bytes.
- Paths are absolute. No method opens a dialog: message boxes that the app code
  shows are closed (rejected) and their text comes back in `dialogs`/`warnings`.
- `dryRun: true` validates and returns `{dryRun, would, ...}` without changes.
- `cell` is `[x, y]` (or `{x, y}`) in project cell coordinates (0..width-1).
  `x, y` inside a cell are squares of that cell (0..cellSize-1, cellSize is 300
  or 256). Roads use world squares; street names use game squares (with the
  world origin).
- Errors use the shared codes: InvalidParams, NoDocument, NotFound, OutOfBounds,
  Busy, InternalError.

## Documents and world

| Method | Params | Result |
|---|---|---|
| `doc.list` | — | `{documents:[{index, kind:"world"\|"cell", path, cell, active, modified}]}` |
| `doc.activate` | `index` or `path` | `{ok}` |
| `doc.close` | `index?` (default active), `force?` | `{kind, path\|cell, closed, docCount}`; closing a world closes its cells; unsaved world answers Busy unless `force` |
| `world.new` | `path` (.pzw), `width`, `height`, `gridFormat` (`legacy-300` default, `native-256`), `overwrite` | world info (also saved at `path`) |
| `world.open` | `path` | world info |
| `world.save` | `path?` | `{path, warnings?}` (also writes streets.xml and the Lua exports set in the world) |
| `doc.open`, `doc.save` | as `world.open`, `world.save` | aliases (plan names) |
| `world.resize` | `width`, `height` (cells) | `{width, height, cellsWithContentRemoved}` |
| `world.info` | — | path, size, gridFormat, cellSize, worldOrigin, generateLots settings, counts, objectTypes, objectGroups, propertyDefinitions, templates |

```json
{"method":"world.new","params":{"path":"C:/maps/MyTown/MyTown.pzw","width":3,"height":2,"gridFormat":"native-256"}}
```

## Cells and view

| Method | Params | Result |
|---|---|---|
| `cell.setMap` | `x`, `y`, `path` (.tmx, `""` clears) | cell summary |
| `cell.info` | `x`, `y` | cell with `lots`, `objects`, `properties` |
| `cell.list` | `all?` | `{cells:[{x, y, gameCell, map, lotCount, objectCount, ...}]}` |
| `cell.edit` | `x`, `y` | opens the cell tab |
| `view.center` | `x`, `y` (cell in world view, square in cell view), `level?` | `{ok}` |
| `view.follow` | `enabled?` | `{enabled}` camera follows edits |
| `view.level` | `level` (-32..31) | `{ok, level, cell}`; needs a cell view (`cell.edit`) |
| `view.zoom` | `scale` (1 = 100%) | `{ok, scale, kind}` for the active world or cell view |

```json
{"method":"cell.setMap","params":{"x":0,"y":0,"path":"C:/maps/MyTown/cell_0_0.tmx"}}
```

## Lots

| Method | Params | Result |
|---|---|---|
| `lot.place` | `cell`, `path` (.tbx/.tmx), `x`, `y`, `level?` | `{cell, index, path, x, y, level, w, h}` |
| `lot.move` | `cell`, `index`, `x?`, `y?`, `level?`, `toCell?` | lot |
| `lot.remove` | `cell`, `index` | `{removed}` |
| `lot.list` | `cell?` | `{lots:[...]}` |

```json
{"method":"lot.place","params":{"cell":[0,0],"path":"C:/maps/MyTown/buildings/house1.tbx","x":120,"y":64,"level":0}}
```

## Roads

| Method | Params | Result |
|---|---|---|
| `road.add` | `x1, y1, x2, y2` (world squares, straight), `width?` (6), `tile?`, `lines?` | road |
| `road.edit` | `index` + any of the above | road |
| `road.remove` | `index` | `{removed}` |
| `road.list` | — | `{roads, roadTiles, trafficLines}` |

## Zones (world objects) and spawn points

| Method | Params | Result |
|---|---|---|
| `zone.add` | `cell`, `type`, `group?`, `name?`, rect `x, y, w, h` or `points` + `geometry` (`rect`, `polygon`, `polyline`, `point`), `lineWidth?`, `level?`, `properties?` `{name:value}`, `createType?` | object `{cell, index, name, type, group, level, geometry, x, y, w, h, points?, properties}` |
| `zone.edit` | `cell`, `index`, any of type/group/name/rect/points/level/lineWidth/properties (`null` removes a property) | object |
| `zone.remove` | `cell`, `index` or `indices` | `{removed}` |
| `zone.list` | `cell?`, `type?`, `group?`, `level?` | `{objects}` |
| `spawn.add` | `cell`, `x`, `y`, `level?`, `professions?` | SpawnPoint object (type, Professions definition and template are created if missing) |

Missing property definitions are added to the world in the same undo step.

```json
{"method":"zone.add","params":{"cell":[1,0],"type":"TownZone","x":0,"y":0,"w":256,"h":128}}
{"method":"zone.add","params":{"cell":[1,0],"type":"Forest","geometry":"polygon","points":[[10,10],[80,12],[60,90]]}}
{"method":"spawn.add","params":{"cell":[0,0],"x":140,"y":70,"professions":["unemployed","fireofficer"]}}
```

## Street names

| Method | Params | Result |
|---|---|---|
| `street.name` | new: `name`, `points` `[[x,y],...]`, `width?`; edit: `index` or `oldName` + `name?`/`points?`/`width?`; delete: `index`/`oldName` + `remove:true` | `{did, count, street?}` |
| `street.list` | — | `{streets:[{index, name, width, points}]}` |

Street names live in the Street Names dock (streets.xml), saved by `world.save`.

## BMP

| Method | Params | Result |
|---|---|---|
| `bmp.list` | — | `{bmps:[{index, path, vegetation, x, y, w, h}], rulesFile}` |
| `bmp.paint` | `cell`, `x, y, w, h` and/or `points`, `color` (#rrggbb, with `layer` ground/vegetation) or `type` (Rules.txt label, alias or tile; picks the bitmap) | `{file, color, layer, rule?, pixels, changed}` |

Paints the world BMP image (BMP To TMX source) that covers the cell.

```json
{"method":"bmp.paint","params":{"cell":[0,0],"x":0,"y":100,"w":256,"h":6,"type":"DarkAsphalt"}}
```

## Tiles From -> To

`tiles.replace` — `from`, `to` (lists or strings; replacement is a random pick
from `to`), `layers?` (default every tile layer), or `rulesFile` (FromTo .txt),
`cells?` (`"all"` default or `[[x,y],...]`), `seed?`. Result
`{replaced, files:[{file, replaced}]}`.

```json
{"method":"tiles.replace","params":{"from":["blends_natural_01_64"],"to":["blends_natural_01_16","blends_natural_01_17"],"layers":["0_Floor"],"cells":[[0,0]]}}
```

## Lots generation and mod export

`lots.generate` — `cells?`, `outDir?`, `zombieSpawnMap?`, `createSpawnMap?`
(writes a black image if the file is missing), `tileDefFolder?` (default: the
game folder's newtiledefinitions.tiles), `worldOrigin?`, `threads?`,
`fillHoles?` (`report`, `nearest`, `tile`), `holeFillTile?`,
`preservePlacedTrees?`, `exportTextSources?`, `timeoutSec?` (3600; then the job
is cancelled). Settings changes are one undo step. Waits for the job and
returns `{exportDir, zombieSpawnMap, tileDefFolder, worldOrigin, threads, cells,
finished, timedOut, summary, failures, files}`.

`mod.export` — same params without `outDir`, plus `modsRoot`, `modId`,
`mapName`, `modName?`, `poster?`, `create42?` (true). Writes
`<modsRoot>/<modId>/common/media/maps/<mapName>/` lots, `mod.info` in
`common/` (and `42.0/`), `map.info`, poster and fishing zones. Adds `modDir`,
`metadataFiles`, `fishingWarnings`, `luaWarnings`.
Extra params: `description?`, `lots?` (map folders loaded under this one, e.g.
`["Muldraugh, KY"]`), `fixed2x?` (true), `overwriteInfo?` (false: keep an
existing map.info/mod.info), `thumb?` (PNG copied as `thumb.png`),
`spawnPyramidImage?` (PNG of the whole world turned into
`spawnSelectImagePyramid.zip`), `spawnPoints?` (true: `spawnpoints.lua` from the
SpawnPoint objects; the game needs it to offer the map), `objects?` (true:
`objects.lua`, read by the game for zones such as WaterZone, Animal, SpawnOrigin).

## Lua files, BMP <-> TMX, zombie density

| Method | Params | Notes |
|---|---|---|
| `world.luaFiles` | `spawnPoints?`, `objects?`, `roomTones?` | Files written on every `world.save` (room tones only by `lua.write`). Empty string turns one off. Undoable. Returns the current files. |
| `lua.write` | `kind` (`spawnPoints`, `objects`, `roomTones`), `path?` | Writes now, no dialog. |
| `bmp.add` | `path`, `x`, `y` (cell), `create?`, `w?`, `h?` (cells) | `create` writes a black image and its `_veg` image. Undoable. |
| `bmp.remove` | `index` | The file stays on disk. |
| `bmp.toTmx` | `cells?`, `exportDir?`, `rulesFile?`, `blendsFile?`, `mapbaseFile?`, `assignMaps?` (true), `updateExisting?`, `metadataOnly?`, `repairUnknownColors?`, `warnUnknownColors?` | BMP To TMX without the dialog; warnings from closed message boxes come back in `warnings`. |
| `tmx.toBmp` | `cells?`, `main?`, `vegetation?`, `buildings?`, `buildingsFile?` | TMX To BMP without the dialog. |
| `spawnmap.paint` | `cell`, `value` (0-255), `x?`,`y?`,`w?`,`h?` (squares in the cell), `path?` | One pixel per chunk. Creates the image if missing and sets it as the world's spawn map. Undoable. |
| `worldmap.pyramid` | `image`, `path` | Image pyramid .zip from a PNG of the whole world. |

Full flow for a playable map: `world.new` -> `bmp.add {create:true}` ->
`bmp.paint` -> `bmp.toTmx` -> edit cells in TileZed -> `spawn.add` ->
`spawnmap.paint` -> `world.save` -> `world.createImage` -> `mod.export
{spawnPyramidImage, thumb}`.

```json
{"method":"lots.generate","params":{"outDir":"C:/maps/MyTown/lots","zombieSpawnMap":"C:/maps/MyTown/spawn.png","createSpawnMap":true}}
{"method":"mod.export","params":{"modsRoot":"C:/Users/me/Zomboid/mods","modId":"MyTown","mapName":"MyTown","zombieSpawnMap":"C:/maps/MyTown/spawn.png"}}
```

## In-game map and images

| Method | Params | Result |
|---|---|---|
| `worldmap.generate` | `features?` (building, tree, water, road; default all), `cells?` | `{featuresBefore, featuresAfter, errors, failures}` (one undo step) |
| `worldmap.write` | `outDir`, `worldmap?` (true), `forest?` (false) | `{files}` worldmap.xml(.bin), worldmap-forest.xml(.bin), forest.png, forest.pyramid.zip |
| `world.createImage` | `path` (.png), `lotsDir?`, `rulesFile?` (MapToPNG.txt), `cellSize?` (256/300) | `{path, width, height}` |
| `buildings.toPng` | `path`, `buildings?`, `water?`, `trees?`, `onlyTrees?`, `bmpImages?`, `zones?`, `color?` | `{path}` |
| `zones.toPng` | `path`, `types?`, `colors?` `{type:#rrggbb}`, `background?` (#rrggbb or `transparent`) | `{path}` |

## Paths and restart

| Method | Params | Result |
|---|---|---|
| `app.paths` | — | `{config, configValid, tiles, tilesValid, game, gameValid, settingsFile}` |
| `app.setPaths` | `tiles?`, `config?`, `game?` | paths + `restartRequired` |
| `app.restart` | `force?`, `reopen?` (true) | `{restarting, reopen:[...]}` |

## Generic actions

`action.list` lists the menu actions of the WorldEd window by objectName
(`actionCreateWorldImage`, ...). `action.trigger` runs one and closes any Qt
dialog it opens. Actions that open a native file dialog cannot be driven this
way; use the methods above instead.
