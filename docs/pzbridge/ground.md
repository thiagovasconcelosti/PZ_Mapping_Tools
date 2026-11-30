# TileZed bridge: ground finishing and drawing

Methods for terrain (BMP + blends), curbs, edges, fences, walls, lines,
polygons and roads. Every method that changes the map is one undo step and
supports `dryRun: true` (it validates everything and returns what it would
change, without changing the map).

Coordinates:

- **Cells**: `[x, y]` is a tile.
- **Grid-line vertices** (curb, fence, wall and road paths): `[x, y]` is the
  north-west corner of tile `x, y`. A segment from `[2, 5]` to `[6, 5]` runs
  along the north edge of tiles 2..5 of row 5.

Regions (`terrain.paint`, `bmp.*`, `edge.draw`, `blend.cleanup`,
`road.decay`) accept any of: `x, y, w, h`; `rect: {x, y, w, h}`;
`rects: [{...}, ...]`; `polygon: [[x, y], ...]` (cells; outline and inside);
`cells: [[x, y], ...]`; or any of these nested under `region`. Everything is
checked against the map bounds (`OutOfBounds`).

Rule files are read from the configuration folder: the user configuration
folder first, then the shared configuration folder, then the application
configuration folder (`Rules.txt`, `Blends.txt`, `Roads.txt`). `Curbs.txt`,
`Edges.txt` and `Fences.txt` are read like their tool dialogs do (user file,
then application file). Wall styles come from `BuildingTiles.txt`.

Missing tilesets are added to the map and missing tile layers are created
(reported as `layersAdded`).

## Discovery

### terrain.types

Terrain types the map uses (its embedded BMP rules), or the configuration's
`Rules.txt` when the map has none yet.

Params: none. Returns `{source, blends, types: [{type, bmp, color, layer, tiles, obsolete?}]}`.

### ground.styles

Returns `{curbs: [{label, layer?}], edges: [...], fences: [...], lines: [names]}`
from `Curbs.txt`, `Edges.txt`, `Fences.txt` and `Roads.txt`; a file that
cannot be read gives `curbsError` etc.

## BMP terrain and blends

When the map has no BMP rules or blends yet, the first painting call loads
`Rules.txt` and `Blends.txt` into the map (same undo step; reported as
`rulesLoaded` / `blendsLoaded`). Painting uses the same command as the BMP
brush: TileZed's BmpBlender places the tiles and the blends and erases user
blend tiles the new pixels make wrong. The result is live in the BMP; use
`apply: true` or `bmp.apply` to bake it into the tile layers.

### terrain.paint

| Param | Type | |
| --- | --- | --- |
| `type` | string | Rules.txt label (`"Dark Grass"`, `"darkgrass"`), alias or tile name; `"none"` clears |
| `color` | string/array | Or the BMP color: `"#5a6423"`, `"90 100 35"`, `[90, 100, 35]` |
| region | | See above (required unless `rows`) |
| `rows` + `legend` | | Rows of characters from `x, y`; legend char -> type or color; `.` and space skip |
| `bmp` | integer | Only rules of this BMP (0 ground, 1 vegetation) |
| `seed` | integer | Re-seeds the tile variation of the painted cells (same seed, same tiles) |
| `apply` | boolean | Also run BMP To Layers on the result |

Returns `{painted: [{type, bmp, color, pixels, cells}], pixels, bounds, baked, rulesLoaded?}`.

```json
{"method": "terrain.paint", "params": {"type": "Dark Grass", "polygon": [[10,10],[40,12],[30,40]], "seed": 7}}
{"method": "terrain.paint", "params": {"x": 0, "y": 0, "rows": ["GGGSS", "GGSSS"], "legend": {"G": "Medium Grass", "S": "Sand"}}}
```

### bmp.paint

Same as `terrain.paint` with a required `bmp` (0 or 1).

```json
{"method": "bmp.paint", "params": {"bmp": 1, "type": "Dense Bushes + Grass", "x": 50, "y": 50, "w": 10, "h": 4}}
```

### bmp.fill

Flood fill like the BMP bucket: connected pixels with the color found at
`x, y`. Params: `bmp`, `x`, `y`, `type` or `color`, `within?: {x, y, w, h}`.
Returns `{type, bmp, color, pixels, bounds}`.

```json
{"method": "bmp.fill", "params": {"bmp": 0, "x": 120, "y": 80, "type": "Light Grass"}}
```

### bmp.rules

Without `path`: the map's BMP rules. With `path`: loads that Rules.txt into the
map (BMP settings), like Import Rules in the BMP tool; one undo step, `dryRun`
reads and checks the file only. Params: `path?`.
Returns `{file, rules, aliasCount, aliases: [{name, tiles}], colors: [{bmp, color, label, obsolete?}], loaded?}`
(`colors` has one entry per BMP + color).

```json
{"method": "bmp.rules", "params": {"path": "C:/maps/MyTown/Rules.txt"}}
```

### bmp.blends

Without `path`: the map's BMP blends. With `path`: loads that Blends.txt into the
map using the map's aliases (load the rules first); one undo step. Params:
`path?`, `list?` (also list each blend). Returns
`{file, count, layers: {layer: n}, directions: {dir: n}, mainTiles, blends?: [{layer, main, blend, dir, exclude?, exclude2?}], loaded?}`.

```json
{"method": "bmp.blends", "params": {"list": true}}
```

### bmp.fromImage

Copies an image into a BMP at `x, y` (default 0, 0). Transparent pixels are
skipped; colors without a rule for that BMP are skipped unless
`allColors: true`. Params: `bmp`, `path`, `x?`, `y?`, `allColors?`.
Returns `{pixels, skippedUnknownColors, colors: {"#rrggbb": n}}`.

```json
{"method": "bmp.fromImage", "params": {"bmp": 0, "path": "C:/maps/cell_ground.png", "x": 0, "y": 0}}
```

### bmp.noBlend

Sets (`on: true`, default) or clears the NoBlend flag in a region, in the
given blend layers (`layers`, default all), like the Prevent Blending tool.
Turning it on also erases blend tiles drawn in those cells.
Returns `{on, layers, cells, erasedBlendTiles: {layer: n}}`.

```json
{"method": "bmp.noBlend", "params": {"rect": {"x": 30, "y": 30, "w": 5, "h": 5}, "on": true}}
```

### bmp.apply

BMP To Layers for a region (default the whole map): the blender's tiles go
into the real layers and the BMP pixels are cleared. Returns `{pixels, bounds?}`.

```json
{"method": "bmp.apply", "params": {"x": 0, "y": 0, "w": 100, "h": 100}}
```

### blend.cleanup

Erases blend tiles in level 0 layers that the BmpBlender would not place
there (no neighbor terrain that justifies them, an overlapping edge under a
corner, the same blend twice), using the same test as the BMP brush. Cells
with NoBlend are kept. Params: region (default whole map), `list?` (return up
to 500 removed tiles). Returns `{removed, layers: {layer: n}, tiles?}`.

```json
{"method": "blend.cleanup", "params": {"dryRun": true, "list": true}}
```

## Curbs, edges, fences

### curb.draw

| Param | |
| --- | --- |
| `style` | Curbs.txt label (default the first) |
| `path` | Grid-line vertices; horizontal/vertical segments on whole grid lines; ends may be `.5` (half tiles) |
| `side` | `near` (default) or `far` piece set (the tool's Alt) |
| `sunken` | Lowered parts: `[x, y]` = a straight curb tile, lowered over `sunkenLength` (default 3) tiles centered on it; or `[[x0, y0], [x1, y1]]` |
| `layer` | Default: style layer, else `0_Curbs` if present, else `0_FloorOverlay` |
| `suppressBlend` | Erase blend tiles under the curb and set NoBlend (tool option), default false |

Segments are drawn one after the other with the tool's rules, so corners and
joins come from the neighbors (including curbs already in the layer).
Horizontal segment on line `y` puts pieces in row `y - 1`; vertical segment on
line `x` in column `x - 1`. Returns `{tiles, layers, bounds, style, layer, segments, sunken, noBlend}`.

```json
{"method": "curb.draw", "params": {"style": "Street Curb", "path": [[10,20],[30,20],[30,40]], "side": "near", "sunken": [[20,19]]}}
```

### edge.draw

Edges.txt pieces (w, n, e, s, inner and outer corners) chosen like the Draw
Edge tool.

- With a region: every border cell of the region gets the edge facing out.
- With `path` (cells, horizontal/vertical): `side` gives the edge for
  horizontal (`n`/`s`) and vertical (`w`/`e`) segments, e.g. `"nw"` (default).

Other params: `style`, `dash: [len, gap]`, `layer` (default style layer, else
`0_FloorOverlay`), `suppressBlend`. Returns `{tiles, layers, style, layer, runs, noBlend}`.

```json
{"method": "edge.draw", "params": {"style": "Floor Grime (Darker)", "rect": {"x": 40, "y": 40, "w": 8, "h": 6}}}
{"method": "edge.draw", "params": {"style": "Traffic Lines (Faded White)", "path": [[10,30],[40,30]], "side": "n", "dash": [2, 2]}}
```

### fence.draw

Params: `style`, `path` (grid-line vertices), `closed?`, `posts?` (default
true: a post on each path vertex whose tile is still free, i.e. free ends and
outer corners), `gates?: [[x, y]]` (fence cells; the piece becomes the
gate-space piece and the door goes on `gateLayer`, default `<level>_Walls2`;
styles without a gate-space piece get the door in place), `layer` (default
style layer, else `0_Walls`). Pieces alternate 1/2 and corners get the
NorthWest piece as in the tool. Returns `{tiles, layers, style, layer, posts, gates}`.

```json
{"method": "fence.draw", "params": {"style": "White Picket", "path": [[60,60],[70,60],[70,68]], "gates": [[64,60]]}}
```

## Walls

### wall.path

| Param | |
| --- | --- |
| `path` | Grid-line vertices, horizontal/vertical segments |
| `closed` | Join the last point to the first |
| `style` | BuildingTiles.txt wall entry by its West tile (`walls_exterior_house_01_0`), or a tileset name (first entry of that tileset; otherwise pieces `_0 _1 _2 _3 _8 _9 _10 _11`) |
| `tiles` | Overrides: `west, north, northWest, southEast, westDoor, northDoor, westWindow, northWindow` |
| `openings` | `[{at: [x, y], type: door|window, side?: north|west, tile?: frame piece, object?: tile}]` |
| `objectLayer` | For `object`, default `<level>_Walls2` |
| `layer` / `level` | Default `<level>_Walls`, level 0 |

Walls use only the West and North pieces: a horizontal edge is the North wall
of the cell below the line, a vertical edge the West wall of the cell right of
it, so south/east sides of a room land on the neighbor cells. A cell with both
gets NorthWest; a vertex where a wall from the west meets one from the north
gets the SouthEast post. Existing North/West/NorthWest pieces of the same
style are joined. An opening on a NorthWest cell needs `side`; the other wall
of that cell goes on `<level>_Walls2`.
Returns `{tiles, layers, layer, walls, pillars, openings, pieces, styleFrom?}`.

```json
{"method": "wall.path", "params": {"path": [[20,20],[30,20],[30,28],[20,28]], "closed": true,
  "style": "walls_exterior_house_01_0", "openings": [{"at": [24,28], "type": "door"}, {"at": [20,23], "type": "window"}]}}
```

## Lines and polygons

### tile.line

Params: `layer`, `tile` or `tiles` (one picked per cell with `seed`), `from: [x, y]`, `to: [x, y]`.
Bresenham line. Returns `{tiles, layers, cells}`.

```json
{"method": "tile.line", "params": {"layer": "0_FloorOverlay", "tile": "street_trafficlines_01_2", "from": [10,10], "to": [30,18]}}
```

### tile.polygon

Params: `layer`, `tile`/`tiles`, `points: [[x, y], ...]` (cells), `fill`
(default true), `seed`. The outline cells are the Bresenham lines between the
points and the filled cells always include them, so fill and outline match.
Returns `{tiles, layers, cellCount}`.

```json
{"method": "tile.polygon", "params": {"layer": "0_Floor", "tiles": ["floors_exterior_natural_01_0", "floors_exterior_natural_01_1"], "points": [[5,5],[20,8],[12,20]]}}
```

## Roads

Shared params:

| Param | |
| --- | --- |
| `width` | Asphalt width, default 6 |
| `sidewalk` | Sidewalk width per side, default 2 (0 for none) |
| `tiles` | Asphalt tiles (default those of `road.build`) |
| `sidewalkTile` | Default `floors_exterior_tilesandstone_01_0` |
| `curb` | Curbs.txt style, `true` (first style) or `false`; default true when there is a sidewalk |
| `curbLayer`, `curbSwap`, `suppressBlend` | Curb layer; swap far/near sets; curb blend option |
| `lines` | Center lines: Roads.txt `lines` name, `true` (first), or `{innerNS, innerWE, outerNS, outerWE}` |
| `linesLayer` | Default `<level>_FloorOverlay` |
| `level`, `seed` | |

Sidewalks and asphalt are painted with `road.build`. Curbs follow the outline
of the asphalt (the open road ends excluded): sidewalk on the north/west side
of a curb line gets the far pieces, south/east the near pieces, and corners
are joined by the curb rules. The double center line uses the Roads.txt
inner piece on the center row/column and the outer piece on the one before.

### road.profile

`path`: center-line vertices; segments horizontal, vertical or 45 degrees.
Turns get a full square of asphalt; lines stop at turns. Diagonal segments
get asphalt and sidewalk only (no curb pieces exist for them; the result has
`curbSkipped`). Returns `{asphaltTiles, sidewalkTiles, curbSegments, lineTiles, curbStyle?, curbLayer?, lines?, overlay, bounds, segments, diagonalTiles?}`.

```json
{"method": "road.profile", "params": {"path": [[0,40],[60,40],[60,100]], "width": 6, "sidewalk": 2, "curb": "Street Curb", "lines": "Double Yellow"}}
```

### road.intersection

Params: `at: [x, y]` center vertex, `type` X (default), T or L, `stem` (T:
stem direction, default `s`), `arms` (explicit, e.g. `["n","e"]`),
`armLength` (default width + 2), plus the shared params. Lines stop at the
crossing square; curbs turn the corners between arms and run straight where
an arm is missing. Returns the road result plus `{arms, crossing}`.

```json
{"method": "road.intersection", "params": {"at": [128,128], "type": "T", "stem": "s", "width": 6, "sidewalk": 2, "lines": true}}
```

### road.decay

Params: region (required), `density` (0..1, default 0.04), `seed`, `kinds`
(`potholes`, `cracks`, `stains`; default potholes and cracks), `mode` (`bmp`
default, `tiles`), `layer` (tiles mode, default `0_FloorOverlay`),
`stainTiles`, `onlyOn` (floor tile names/prefixes that count as asphalt).

Kinds come from the rules whose labels contain Pothole, Crack, Stain or Oil.
In `bmp` mode the rule colors are painted into the BMP (potholes into BMP 0,
road cracks into BMP 1), so the blender adds their tiles and blends as for
hand-painted ones. In `tiles` mode the rule tiles are put directly in the
overlay layer. Only asphalt cells are used: floor tiles starting with
`floors_exterior_street`, tiles and BMP colors of rules whose label has
Asphalt, Street or Road, or `onlyOn`. Returns `{mode, asphaltCells, defects: {kind: n}, pixels | tiles}`.

```json
{"method": "road.decay", "params": {"x": 0, "y": 37, "w": 60, "h": 6, "density": 0.05, "seed": 3}}
```
