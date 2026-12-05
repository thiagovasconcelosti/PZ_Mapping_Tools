# pzbridge: todos os métodos

Gerado de `tools/pzed/schema/pzbridge.schema.json` (lista real de cada app, via teste do CI). Detalhes de params e exemplos: `tilezed`/`ground.md`, `data.md`, `buildinged.md`, `worlded.md`, `core.md` nesta pasta.

## TileZed (porta 47801): 126 métodos

| Método | Muda o mapa | O que faz |
|---|---|---|
| `action.list` |  | Every menu and toolbar action by name. |
| `action.trigger` | sim | Run a menu action. Actions that open a dialog are refused. |
| `app.bridge` |  | Where this editor's API takes its token and inbox from, and what the next start will use (config.json). |
| `app.info` |  | Editor name, version, protocol and open documents. |
| `app.methods` |  | Every method with its JSON Schema. |
| `app.paths` |  | Shared paths used by WorldEd, TileZed and BuildingEd (Tiles, config catalogs, game). |
| `app.ping` |  | Check the editor answers. |
| `app.quit` |  | Close this editor the normal way (settings saved, next start is not a crash recovery). Refuses with unsaved changes unless force. Use this instead of killing the process. |
| `app.restart` |  | Restart this editor (same executable and arguments) and reopen the open documents with their camera. Refuses with unsaved changes unless force. |
| `app.setBridge` |  | Save the token file and inbox used on every start of the editors (config.json), so the API comes back after any restart without environment variables. |
| `app.setPaths` |  | Set shared paths for all three editors. Tiles changes apply after app.restart. |
| `auth` |  | Authenticate the connection. Must be the first message. |
| `automap.run` | sim | Apply Automapping rules without dialogs: the map's automapping-rules.txt, or a rules .txt/.tmx you pass (optionally only inside a rect). One undo step. |
| `batch` | sim | Run many commands in one call and one undo step. |
| `blend.cleanup` | sim | Erase blend tiles in level 0 layers that the BmpBlender would not place there (orphans, overlapping or duplicated blends), the same test the BMP brush uses. NoBlend cells are kept. One undo step. |
| `bmp.apply` | sim | BMP To Layers: put the tiles the BmpBlender made into the real tile layers and clear the BMP pixels (region, default whole map). One undo step. |
| `bmp.blends` | sim | Without path: the map's BMP blends (file, count, per layer, directions). With path: load that Blends.txt into the map (BMP settings), using the map's aliases. One undo step. |
| `bmp.fill` | sim | Flood fill in BMP 0 or 1 from x,y (connected pixels of the same color), like the BMP bucket. One undo step. |
| `bmp.fromImage` | sim | Copy an image into BMP 0 or 1 at x,y (pixel = BMP color). Transparent pixels are skipped; colors without a rule are skipped unless allColors. One undo step. |
| `bmp.noBlend` | sim | Turn the BMP NoBlend flag on or off in a region (blend layers), like the Prevent Blending tool. Turning it on also erases blend tiles drawn there. One undo step. |
| `bmp.paint` | sim | Paint a region of BMP 0 or 1 with a color or terrain type (blends recalculated). One undo step. |
| `bmp.rules` | sim | Without path: the map's BMP rules (file, rule and alias counts, aliases, colors per BMP). With path: load that Rules.txt into the map (BMP settings), like Import Rules in the BMP tool. One undo step. |
| `check.map` |  | Check Maps without the window: missing tile sources, invisible tiles, vegetation rules, rearranged tiles. Checks the active map, or a .tmx you pass. |
| `curb.draw` | sim | Draw a curb along a path of grid-line vertices with the Curbs.txt pieces (corners and joins picked like the Draw Curb tool), plus optional sunken (lowered) parts. One undo step. |
| `doc.activate` |  | Switch to an open map. |
| `doc.close` |  | Close the active map. Refuses unsaved changes unless force. |
| `doc.list` |  | Open maps. |
| `doc.new` |  | Create a new map (LevelIsometric, 64x32 tiles). |
| `doc.open` |  | Open a .tmx map (or switch to it if already open). |
| `doc.save` |  | Save the active map, optionally to a new path. |
| `edge.draw` | sim | Draw Edges.txt edges (w/n/e/s plus inner and outer corners, like the Draw Edge tool) around a region, or along a path of tile cells. One undo step. |
| `events.subscribe` |  | Receive event notifications on this connection. |
| `fence.draw` | sim | Draw a Fences.txt fence along a path of grid-line vertices (alternating pieces, NorthWest corners like the Draw Fence tool), with posts at free ends and corners, and optional gates. One undo step. |
| `ground.styles` |  | Styles from Curbs.txt, Edges.txt, Fences.txt and Roads.txt (traffic lines). |
| `layer.add` | sim | Add a tile layer, e.g. 1_Floor. |
| `layer.list` |  | Layers of the active map. |
| `layer.move` | sim | Move a layer up or down in the layer stack (draw order). One undo step. |
| `layer.remove` | sim | Remove a layer (tile or object). One undo step. |
| `layer.rename` | sim | Rename a layer; the level prefix stays. One undo step. |
| `layer.visible` |  | Show or hide layers in the editor (view state; TileZed has no undo for this). |
| `lot.add` | sim | Place a .tmx or .tbx as a lot at x,y on a level. One undo step. |
| `lot.convert` | sim | Same as lot.fromSelection. |
| `lot.fromSelection` | sim | Convert Selection To Lot without the dialog: writes the tiles (and RoomDefs) of a rect to a new .tmx, optionally erases them and places the new file as a lot. One undo step. |
| `lot.list` |  | Lots (other .tmx/.tbx maps placed as 'lot' objects) in the active map. |
| `lot.move` | sim | Move a lot to x,y and optionally to another level. One undo step. |
| `lot.remove` | sim | Remove a lot by group+index, or every lot of a path. One undo step. |
| `lua.exec` | sim | Run Lua on the active map (global 'map', print() and result(v) are captured). All changes are one undo step. |
| `lua.runScript` | sim | Run a script from the TileZed lua folder on the active map, without the file dialog. Global 'args' holds the arguments; with a rect the script sees it as the tile selection. One undo step. |
| `lua.runTool` | sim | Run a LuaTools.txt tool without the mouse: press at x,y, drag to x2,y2, release. Coordinates may be fractional (the fraction picks the tile corner, as with the mouse). Options as in the tool dialog. One undo step. |
| `lua.scripts` |  | Lua scripts in the TileZed lua folders (name, path, first comment lines). |
| `lua.tools` |  | Lua tools from LuaTools.txt with their options (needs an open map to read options). |
| `map.lint` | sim | Find placement errors: missing tiles, blends without their terrain, duplicate blends, loose curbs, open wall corners, doors/windows off walls, traffic lines off asphalt or across intersections, tiles in the wrong layer, cell border mismatches. fix:true repairs the simple ones in one undo step. |
| `map.offset` | sim | Shift layer contents (Offset Map without the dialog), optionally wrapping. One undo step. |
| `map.resize` | sim | Resize the map (Resize Map without the dialog); offset moves the old content. One undo step. |
| `map.saveImage` |  | Render the whole map (or a rect / one level) to a PNG, like Save As Image, without the dialog. |
| `object.add` | sim | Add a map object (zone, marker) to an object group: rect, polygon or polyline. One undo step. |
| `object.edit` | sim | Change a map object: rename, type, rect, polygon/polyline points, properties. One undo step. |
| `object.list` |  | Map objects, optionally filtered by group, type, name or a rect they touch. |
| `object.remove` | sim | Remove a map object by index or name, or every object of a type with all:true. One undo step. |
| `objectgroup.add` | sim | Add an object group, e.g. 0_Zones. One undo step. |
| `objectgroup.list` |  | Object groups (zones, RoomDefs, lots) of the active map. |
| `pack.create` |  | Create a .pack (no dialog) from folders of images: tilesheets or single images. Same as Tools > Create .pack. |
| `props.get` |  | Custom properties of the map, a layer, a tile (.tmx) or a tile in a .tiles file. |
| `props.set` | sim | Set or remove custom properties (map/layer/tile: one undo step; tiledef: writes the .tiles file). |
| `queue.cancel` |  | Stop the running batch between two items (it answers Cancelled and is undone) and drop the queued requests. |
| `queue.pause` |  | Hold the queue: queued requests, and the running batch between two items, wait until queue.resume. |
| `queue.resume` |  | Release a paused queue. |
| `queue.status` |  | Queue state: paused, step mode, command waiting for Apply, queued requests. |
| `queue.step` |  | In step mode, apply the command that is waiting (same as Apply in the API dock). |
| `road.build` | sim | Build a straight road with optional sidewalks on both sides. One undo step. |
| `road.decay` | sim | Wear on asphalt: potholes, cracks and stains from the rules (labels with Pothole, Crack, Stain/Oil) at a seeded density. mode bmp (default) paints the BMP so the blender adds the blends; mode tiles puts the tiles in an overlay layer. Only cells on asphalt are used. One undo step. |
| `road.intersection` | sim | A road crossing in one command: X (4 arms), T (3 arms) or L (2 arms) around the center vertex 'at', with sidewalks, curbs around the corners and center lines cut at the crossing. One undo step. |
| `road.profile` | sim | A whole road in one command along a path of center-line vertices (horizontal, vertical or 45 degree segments): sidewalks, asphalt (road.build), curbs around the asphalt with corner joins, and center lines that stop at turns. Diagonal segments get asphalt and sidewalk only. One undo step. |
| `room.build` | sim | Build a room: floor plus the four walls around the interior rect x,y,w,h, with corner and post pieces, and optional door/window openings. One undo step. |
| `roomdef.add` | sim | Add a RoomDef (one or more rects) on a level. Several rects get the '#' suffix, as TileZed does. One undo step. |
| `roomdef.auto` | sim | Create RoomDefs from the walls and floors (Auto RoomDefs), for a rect or the whole map. One undo step. |
| `roomdef.list` |  | RoomDefs of the map (N_RoomDefs object groups). |
| `roomdef.merge` | sim | Merge RoomDefs (by names or touching a rect) into one room (Merge RoomDefs). One undo step. |
| `roomdef.remove` | sim | Remove RoomDefs by name and/or those touching a rect (Remove RoomDefs). One undo step. |
| `select.unknownWalls` | sim | Select wall tiles that BuildingTiles.txt does not know (Select Unknown Walls). Undoable selection change. |
| `selection.copy` |  | Copy tiles of a rect (or the current tile selection) under a name, for selection.paste / stamp.place. |
| `selection.get` |  | Tile selection in the active map: rects, bounds, tile count. With tiles=true also lists the tiles in it (max 4096 cells). |
| `selection.paste` | sim | Paste a stamp from selection.copy at x,y. One undo step. |
| `selection.set` | sim | Set the tile selection (shows on screen, undoable). |
| `stamp.list` |  | Stamps kept by selection.copy in this session; with dir, also stamp files (.json/.tmx/.tbx) in that folder. |
| `stamp.place` | sim | Place a stamp by name (selection.copy) or from a file (.json, .tmx, .tbx) at x,y. One undo step. |
| `terrain.fromBmp` | sim | Paint the floor from a color image: each pixel becomes one tile, using the color rules of Rules.txt (bitmap 0) or a palette you pass. One undo step. |
| `terrain.paint` | sim | Paint terrain into the map BMP by type or color; TileZed's BmpBlender then picks the tiles and blends (Rules.txt + Blends.txt), as the BMP brush does. Loads the configuration's rules when the map has none. One undo step. |
| `terrain.types` |  | Terrain types (BMP rules) the map uses, or Rules.txt from the configuration folder when the map has none yet. |
| `tile.erase` | sim | Erase tiles in a rectangle. |
| `tile.fill` | sim | Fill a rectangle with one tile. |
| `tile.get` |  | Tile name at x,y in a layer (empty = no tile). |
| `tile.line` | sim | Tiles along a straight line between two cells (Bresenham). tiles are picked with a fixed seed. One undo step. |
| `tile.paint` | sim | Set many tiles at once (list, or rows + legend). Much faster than many tile.set calls. |
| `tile.polygon` | sim | Tiles on a polygon given by tile cells: outline (Bresenham) and, with fill (default), every cell inside; fill and outline use the same cells. One undo step. |
| `tile.query` |  | Tiles inside a rectangle, per layer, with a count of each tile name (max 4096 cells listed). |
| `tile.replace` | sim | Replace tile A with tile B (whole layer, or a rect). |
| `tile.restore` | sim | Write a snapshot back into the map (empty cells are erased). One undo step. |
| `tile.search` |  | Find tiles by name among the loaded tilesets (substring, * wildcard or regex). Suggests close names when nothing matches. |
| `tile.set` | sim | Set one tile. |
| `tile.snapshot` |  | Grid of tile names per layer for a rectangle (palette form). Feed it to tile.restore, selection.paste or view.diff. |
| `tiles.missing` |  | Tile sheets that Tilesets.txt or the map asks for but that are not loaded, with the expected image paths. |
| `tiles.reload` |  | Read the Tiles folders again without restarting: adds new PNG sheets, reloads sheets changed since the last reload (or all / the named ones), retries missing sheets and re-reads the tile properties (.tiles). Tilesets.txt is not changed. |
| `tiles.rescan` |  | Same as tiles.reload. |
| `tileset.add` | sim | Add tilesets from the Tilesets.txt catalog to the active map. One undo step. |
| `tileset.list` |  | Tilesets of the active map with how many cells use each. |
| `tileset.reload` |  | Same as tiles.reload. |
| `tileset.removeMissing` | sim | Remove tilesets whose images are missing from the active map (Remove Missing Tilesets). One undo step. |
| `tileset.rescan` |  | Same as tiles.reload. |
| `undo.begin` |  | Group every following call into one undo step until undo.end. |
| `undo.end` |  | Close the group opened by undo.begin. |
| `undo.history` |  | Undo stack entries of the active document. |
| `undo.redo` |  | Redo steps in the active document. |
| `undo.undo` |  | Undo steps in the active document. |
| `view.capture` |  | Screenshot of the view as PNG. |
| `view.center` |  | Center the view on a tile. |
| `view.changed` |  | Bounding rect of the last edit made through the API (what view.capture region:"changed" frames). |
| `view.diff` |  | Compare before/after: two PNGs (e.g. from view.capture) or two snapshots (tile.snapshot). Returns a PNG with the changes in red, plus the changed area. |
| `view.follow` |  | Camera follows each edit (default on). Returns the current setting. |
| `view.get` |  | Camera of every open map: center tile (x, y), zoom scale and level. |
| `view.highlight` |  | Flash the area each call changed (on by default). The 'edited' event carries the same rect. |
| `view.level` |  | Show a level (floor). |
| `view.stepMode` |  | Step mode: each command waits for Apply in the API dock (or queue.step). Off by default. |
| `view.zoom` |  | Set the zoom scale (1 = 100%). |
| `wall.path` | sim | Walls along a path of grid-line vertices. Walls only use the West and North pieces (a wall on the south or east side of a cell goes on the neighbor cell), NorthWest where two meet in a cell and the SouthEast post where they meet at a cell corner. Joins existing walls of the same style. One undo step. |
| `wall.rect` | sim | Walls around a room rectangle using one wall style (West, North, NorthWest corner, SouthEast pillar). |

## BuildingEd (porta 47802): 107 métodos

| Método | Muda o mapa | O que faz |
|---|---|---|
| `action.list` |  | Every menu and toolbar action by name. |
| `action.trigger` | sim | Run a menu action. Actions that open a dialog are refused. |
| `app.bridge` |  | Where this editor's API takes its token and inbox from, and what the next start will use (config.json). |
| `app.info` |  | Editor name, version, protocol and open documents. |
| `app.methods` |  | Every method with its JSON Schema. |
| `app.paths` |  | Shared paths used by WorldEd, TileZed and BuildingEd (Tiles, config catalogs, game). |
| `app.ping` |  | Check the editor answers. |
| `app.quit` |  | Close this editor the normal way (settings saved, next start is not a crash recovery). Refuses with unsaved changes unless force. Use this instead of killing the process. |
| `app.restart` |  | Restart this editor (same executable and arguments) and reopen the open documents with their camera. Refuses with unsaved changes unless force. |
| `app.setBridge` |  | Save the token file and inbox used on every start of the editors (config.json), so the API comes back after any restart without environment variables. |
| `app.setPaths` |  | Set shared paths for all three editors. Tiles changes apply after app.restart. |
| `auth` |  | Authenticate the connection. Must be the first message. |
| `basement.access` |  | Basement access (x, y, dir) or null. |
| `basement.moveAccess` | sim | Move the basement access by dx, dy (Move Basement Access). |
| `basement.setAccess` | sim | Set the basement access (Basement Access North/West/None, Basement Access tool). |
| `batch` | sim | Run many commands in one call and one undo step. |
| `btile.erase` | sim | Erase free tiles in x,y,w,h on one layer, or on every layer with layer "*". |
| `btile.list` |  | Free tiles of a floor (all layers or one), optionally in x,y,w,h; also lists the layer names. |
| `btile.paint` | sim | Draw free tiles on a floor layer (Draw Tiles tool): one tile over x,y,w,h, or a list of cells. |
| `building.crop` | sim | Crop the building: crop = selection (room selection), minimum (smallest box with content) or rect (x, y, w, h). |
| `building.exportBinary` |  | Export the open building as a new binary .pzby (Export New Binary), no dialog. Returns the basements.lua line when it has one. |
| `building.exportTmx` |  | Export the open building as a .tmx map (Export TMX), no dialog. |
| `building.flip` | sim | Mirror the whole building (Flip Horizontal / Flip Vertical). |
| `building.fromTemplate` |  | New building w x h from a template (template.list), with the template's first room (or room) painted over the whole footprint on every floor. |
| `building.info` |  | Size, floors, rooms and building tiles. |
| `building.keyValues` |  | Building key values (KeyValues dialog). |
| `building.new` |  | Create a new building (one floor). |
| `building.properties` |  | Building tiles (Building Properties), key values, basement access and size. |
| `building.resize` | sim | Resize the building (Resize Building). offsetX/offsetY move the old content inside the new size. |
| `building.rotate` | sim | Rotate the whole building 90 degrees (Rotate Right / Rotate Left). |
| `building.setKeyValues` | sim | Set, replace or remove building key values. |
| `building.setProperties` | sim | Set building tiles by slot, like the Building Properties dialog (roofs follow RoofCap/RoofSlope). |
| `building.setTile` | sim | Set a building-wide tile: ExteriorWall, ExteriorWallTrim, Door, DoorFrame, Window, Curtains, Shutters, Stairs, RoofCap, RoofSlope, RoofTop, GrimeWall. |
| `building.toMap` |  | Export a building to .tmx (no dialog) and place it in the map open in TileZed at x,y through TileZed's lot.add. mode lot (default): lot object in <level>_Lots; mode merge: copy its tiles into the map. TileZed must be running. |
| `building.unlitRooms` |  | Rooms (per floor and connected part) without a light switch, like Highlight Unlit Rooms. |
| `check.building` |  | Gap Check and validation: rooms without floor tiles, missing walls, bad objects, unlit rooms, unused rooms, missing tilesets. |
| `doc.activate` |  | Switch to an open map. |
| `doc.close` |  | Close the active map. Refuses unsaved changes unless force. |
| `doc.list` |  | Open maps. |
| `doc.open` |  | Open a .tmx map (or switch to it if already open). |
| `doc.save` |  | Save the active map, optionally to a new path. |
| `door.add` | sim | Place a door on a wall edge. |
| `events.subscribe` |  | Receive event notifications on this connection. |
| `export.binary` |  | Same as building.exportBinary. |
| `export.tmx` |  | Same as building.exportTmx. |
| `floor.add` | sim | Add a floor on top (or at index). |
| `floor.addBelow` | sim | Insert an empty floor below a level (Add Floor Below). Default: below the current floor. |
| `floor.copy` | sim | Insert a copy of floor from (rooms and objects) at index to (default: on top). |
| `floor.move` | sim | Move a floor to another position in the stack (Floors dialog Move Up/Down). |
| `floor.remove` | sim | Remove a floor (Remove Current Floor). Default: the current floor. |
| `floor.select` |  | Show and edit a floor. |
| `furniture.add` | sim | Place furniture from furniture.list (group + index + orient). |
| `furniture.create` |  | Add a furniture item (tiles per orientation) to a group, created if missing. Writes BuildingFurniture.txt. |
| `furniture.list` |  | Furniture groups, or the items of one group. |
| `grime.paint` | sim | Paint grime (Floor Grime / wall grime tiles) over x,y,w,h; empty tile or erase=true erases. |
| `object.delete` | sim | Delete an object by index (object.list) on a floor. |
| `object.list` |  | Map objects, optionally filtered by group, type, name or a rect they touch. |
| `object.move` | sim | Move an object to x,y. |
| `queue.cancel` |  | Stop the running batch between two items (it answers Cancelled and is undone) and drop the queued requests. |
| `queue.pause` |  | Hold the queue: queued requests, and the running batch between two items, wait until queue.resume. |
| `queue.resume` |  | Release a paused queue. |
| `queue.status` |  | Queue state: paused, step mode, command waiting for Apply, queued requests. |
| `queue.step` |  | In step mode, apply the command that is waiting (same as Apply in the API dock). |
| `roof.add` | sim | Roof over a rectangle. Any type from roof.types: slopes, peaks, dormers, flat top, Shallow*, *30*, CornerInner*/CornerOuter*, CornerSlope30*. |
| `roof.delete` | sim | Delete a roof by index (from roof.list) on a level, or all roofs of the level with all=true. |
| `roof.edit` | sim | Change a roof object (index from object.list): type, size, depth, caps, position and cap/slope/top tiles. |
| `roof.list` |  | Roof objects (all floors, or one level). |
| `roof.types` |  | Every roof type name accepted by roof.add/roof.edit. |
| `roofCorner.add` | sim | Same as roof.add. |
| `room.create` | sim | Create a room type (name used by the game, e.g. kitchen, bedroom, bathroom, livingroom). |
| `room.delete` | sim | Delete a room type and erase it from every floor (Rooms dialog Remove). |
| `room.edit` | sim | Change a room: name, internalName, color and tiles (Rooms dialog). exterior/exteriorTrim set the building-wide exterior wall. |
| `room.fill` | sim | Flood fill from x,y: the connected cells holding the same room as x,y (or empty) get the room. Free-standing walls stop the fill unless walls=false. room "" erases. |
| `room.list` |  | Rooms of the building. |
| `room.paint` | sim | Paint a room over a rectangle of the floor grid (room empty = erase). |
| `room.setTile` | sim | Change a room tile: InteriorWall, InteriorWallTrim, Floor, GrimeFloor, GrimeWall, Ceiling. |
| `rooms.copy` |  | Copy rooms, free tiles and objects in an area to the bridge clipboard (default area: the room selection). |
| `rooms.cut` | sim | Copy like rooms.copy, then erase the rooms, tiles and objects from the area. |
| `rooms.move` | sim | Move rooms and free tiles in an area by dx,dy (Select and Move Rooms; objects=true is the Shift drag, allLevels the Ctrl drag). |
| `rooms.paste` | sim | Paste the bridge clipboard with its top-left at x,y (rooms: auto reuses matching rooms, new always adds copies). |
| `rooms.select` | sim | Set the room selection (Select Rooms tool); empty w/h clears it. |
| `stairs.add` | sim | Place stairs (dir W = runs west-east, N = north-south). |
| `template.apply` | sim | Apply a template to the open building: its building tiles and its rooms (merge updates rooms with the same internalName, add only adds missing ones, tiles skips rooms). |
| `template.fromBuilding` | sim | Create a template from the open building's tiles and rooms (Template From Building) and save the templates file. |
| `template.list` |  | Building templates. |
| `template.save` |  | Write the templates to BuildingTemplates.txt, or export them to path. |
| `tiles.addEntry` |  | Add a tile to a BuildingTiles category (walls, floors, doors...). Writes BuildingTiles.txt. |
| `tiles.categories` |  | Building tile categories. |
| `tiles.list` |  | Entries of one tile category (use the name or #index in other calls). |
| `tiles.paint` | sim | Same as btile.paint. |
| `tiles.reload` |  | Read the Tiles folders again without restarting: adds new PNG sheets, reloads sheets changed since the last reload (or all / the named ones), retries missing sheets and re-reads the tile properties (.tiles). Tilesets.txt is not changed. |
| `tiles.rescan` |  | Same as tiles.reload. |
| `tileset.reload` |  | Same as tiles.reload. |
| `tileset.rescan` |  | Same as tiles.reload. |
| `undo.begin` |  | Group every following call into one undo step until undo.end. |
| `undo.end` |  | Close the group opened by undo.begin. |
| `undo.history` |  | Undo stack entries of the active document. |
| `undo.redo` |  | Redo steps in the active document. |
| `undo.undo` |  | Undo steps in the active document. |
| `view.capture` |  | Screenshot of the view as PNG. |
| `view.center` |  | Center the view on a tile. |
| `view.follow` |  | Camera follows each edit (default on). Returns the current setting. |
| `view.level` |  | Show a level (floor). |
| `view.stepMode` |  | Step mode: each command waits for Apply in the API dock (or queue.step). Off by default. |
| `view.zoom` |  | Set the zoom scale (1 = 100%). |
| `wall.add` | sim | Free-standing wall from x,y along dir (W = horizontal edge, N = vertical edge). |
| `window.add` | sim | Place a window on a wall edge. |

## WorldEd (porta 47803): 77 métodos

| Método | Muda o mapa | O que faz |
|---|---|---|
| `action.list` |  | Every menu and toolbar action by name. |
| `action.trigger` | sim | Run a menu action. Actions that open a dialog are refused. |
| `app.bridge` |  | Where this editor's API takes its token and inbox from, and what the next start will use (config.json). |
| `app.info` |  | Editor name, version, protocol and open documents. |
| `app.methods` |  | Every method with its JSON Schema. |
| `app.paths` |  | Shared paths used by WorldEd, TileZed and BuildingEd (Tiles, config catalogs, game). |
| `app.ping` |  | Check the editor answers. |
| `app.quit` |  | Close this editor the normal way (settings saved, next start is not a crash recovery). Refuses with unsaved changes unless force. Use this instead of killing the process. |
| `app.restart` |  | Restart this editor (same executable and arguments) and reopen the open documents with their camera. Refuses with unsaved changes unless force. |
| `app.setBridge` |  | Save the token file and inbox used on every start of the editors (config.json), so the API comes back after any restart without environment variables. |
| `app.setPaths` |  | Set shared paths for all three editors. Tiles changes apply after app.restart. |
| `auth` |  | Authenticate the connection. Must be the first message. |
| `batch` | sim | Run many commands in one call and one undo step. |
| `bmp.add` | sim | Add a world BMP image at a cell; create:true writes a new black image (and _veg). One undo step. |
| `bmp.list` |  | World BMP images (BMP To TMX sources): file, cells covered, vegetation image. |
| `bmp.paint` | sim | Paint pixels of the world BMP covering a cell (rect and/or points, cell squares) with a color or a Rules.txt type (label, alias or tile). Undoable. |
| `bmp.remove` | sim | Remove a world BMP image from the world (the file stays). Undoable. |
| `bmp.toTmx` | sim | BMP To TMX with no dialog: build each cell .tmx from the BMP images, Rules.txt and Blends.txt; links the maps to the cells. |
| `buildings.toPng` |  | Buildings To PNG: image of the world with buildings, water, trees, zones, BMP images. |
| `cell.edit` |  | Open a cell for editing (its own tab). |
| `cell.info` |  | One cell: map, lots, objects, properties. |
| `cell.list` |  | Cells of the world (default only those with a map, lots or objects). |
| `cell.setMap` | sim | Assign a .tmx to a cell (empty path clears it). |
| `doc.activate` |  | Switch to an open map. |
| `doc.close` |  | Close the active map. Refuses unsaved changes unless force. |
| `doc.list` |  | Open maps. |
| `doc.open` |  | Open a .tmx map (or switch to it if already open). |
| `doc.save` |  | Save the active map, optionally to a new path. |
| `events.subscribe` |  | Receive event notifications on this connection. |
| `lot.list` |  | Lots (other .tmx/.tbx maps placed as 'lot' objects) in the active map. |
| `lot.move` | sim | Move a lot to x,y and optionally to another level. One undo step. |
| `lot.place` | sim | Place a .tbx/.tmx as a lot in a cell at local square x,y and level. |
| `lot.remove` | sim | Remove a lot by group+index, or every lot of a path. One undo step. |
| `lots.generate` | sim | Generate Lots (.lotheader/.lotpack/chunkdata) with no dialog. Settings changes are one undo step. Returns the files written, failures and summary. |
| `lua.write` |  | Write spawnpoints.lua, objects.lua or the room tones Lua now, with no dialog. |
| `mod.export` | sim | Export Complete Mod (8x8): mod folder, mod.info, map.info, lots and fishing zones, no dialog. |
| `queue.cancel` |  | Stop the running batch between two items (it answers Cancelled and is undone) and drop the queued requests. |
| `queue.pause` |  | Hold the queue: queued requests, and the running batch between two items, wait until queue.resume. |
| `queue.resume` |  | Release a paused queue. |
| `queue.status` |  | Queue state: paused, step mode, command waiting for Apply, queued requests. |
| `queue.step` |  | In step mode, apply the command that is waiting (same as Apply in the API dock). |
| `road.add` | sim | Add a straight road in world square coordinates (x1==x2 or y1==y2). |
| `road.edit` | sim | Change a road's ends, width, tile or traffic lines. |
| `road.list` |  | Roads of the world, plus the road tiles and traffic lines from Roads.txt. |
| `road.remove` | sim | Remove a road. |
| `spawn.add` | sim | Add a player spawn point (SpawnPoint object, 1x1) with professions. |
| `spawnmap.paint` | sim | Paint zombie density (0-255, one pixel per chunk) on the zombie spawn map. Undoable. |
| `street.list` |  | Street names of the active world. |
| `street.name` | sim | Street names (streets.xml, saved with world.save): add a named polyline, rename/reshape one (index or oldName), or remove it. |
| `tiles.replace` | sim | Tiles From -> To in the TMX of every cell (or the listed cells): from/to/layers, or a FromTo rulesFile. Rewrites the .tmx files; undo restores them. |
| `tmx.toBmp` | sim | TMX To BMP with no dialog: rewrite the world BMP images from the cells .tmx. |
| `undo.begin` |  | Group every following call into one undo step until undo.end. |
| `undo.end` |  | Close the group opened by undo.begin. |
| `undo.history` |  | Undo stack entries of the active document. |
| `undo.redo` |  | Redo steps in the active document. |
| `undo.undo` |  | Undo steps in the active document. |
| `view.capture` |  | Screenshot of the view as PNG. |
| `view.center` |  | Center the view on a tile. |
| `view.follow` |  | Camera follows each edit (default on). Returns the current setting. |
| `view.level` |  | Show a level (floor). |
| `view.stepMode` |  | Step mode: each command waits for Apply in the API dock (or queue.step). Off by default. |
| `view.zoom` |  | Set the zoom scale (1 = 100%). |
| `world.createImage` |  | Create World Image (PNG of the game map) from generated lots and MapToPNG.txt. |
| `world.info` |  | Active world: size, grid format, Generate Lots settings, counts, object types/groups. |
| `world.luaFiles` | sim | Get or set the Lua files the world writes (spawnpoints.lua, objects.lua, room tones). Undoable. |
| `world.new` |  | Create a world (grid of cells) and save it at path (.pzw). |
| `world.open` |  | Open a .pzw world (or switch to it if already open). |
| `world.resize` | sim | Resize the world grid (cells). Cells cut off keep their content in undo. |
| `world.save` |  | Save the active world, optionally to a new .pzw path. Also writes streets.xml and the Lua exports set in the world. |
| `worldmap.generate` | sim | InGameMap: Generate Building/Tree/Water/Road features for all or some cells (one undo step). |
| `worldmap.pyramid` |  | Create an image pyramid .zip (spawnSelectImagePyramid.zip) from a PNG of the whole world. |
| `worldmap.write` |  | Write Worldmap (worldmap.xml + .bin, non-forest features) and optionally Worldmap-Forest into outDir. |
| `zone.add` | sim | Add a world object (zone) to a cell: type/group, rect or points, level, properties. |
| `zone.edit` | sim | Change a world object: type, group, name, rect or points, level, properties. |
| `zone.list` |  | World objects of one cell or all cells, filtered by type, group or level. |
| `zone.remove` | sim | Remove world objects from a cell (index or indices). |
| `zones.toPng` |  | Zones To PNG: image of the world's zones of the chosen types, each in its color. |
