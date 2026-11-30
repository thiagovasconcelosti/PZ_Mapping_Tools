"""Tile catalog built from the editors' own data files (any PZ map).

Sources (shipped with WorldEd/TileZed, so the names match the game):
  WorldEd/Rules.txt      ground types: grass, dirt, sand, asphalt, paving...
  WorldEd/Roads.txt      road tiles and traffic lines
  BuildingEditor/BuildingTiles.txt  walls (with corners), floors, doors, windows

Usage: python -m pzed.tilecatalog <repo_root> <out_dir>
Writes tile_catalog.json and tile_catalog.md.
"""
import json
import re
import sys
from pathlib import Path


def parse_blocks(text):
    """Parse the 'name { key = value  key = [ a b ] child { ... } }' format."""
    tokens = re.findall(r'\{|\}|\[|\]|=|[^\s{}\[\]=]+(?:[ \t]+[^\s{}\[\]=]+)*', text)
    pos = 0

    def block():
        nonlocal pos
        items = []
        while pos < len(tokens):
            t = tokens[pos]
            if t == '}':
                pos += 1
                return items
            if pos + 1 < len(tokens) and tokens[pos + 1] == '{':
                pos += 2
                items.append((t.strip(), block()))
                continue
            if pos + 1 < len(tokens) and tokens[pos + 1] == '=':
                key = t.strip()
                pos += 2
                if pos < len(tokens) and tokens[pos] == '[':
                    pos += 1
                    vals = []
                    while tokens[pos] != ']':
                        vals.extend(tokens[pos].split())
                        pos += 1
                    pos += 1
                    items.append((key, vals))
                elif (pos < len(tokens) and tokens[pos] not in ('{', '}', '=')
                      and not (pos + 1 < len(tokens) and tokens[pos + 1] in ('=', '{'))):
                    # value is the rest of the token, unless the next token is a key
                    items.append((key, tokens[pos].strip()))
                    pos += 1
                else:
                    items.append((key, ''))
                continue
            pos += 1
        return items

    return block()


def game_name(tile):
    """industry_01_008 -> industry_01_8 (BuildingTiles pads the index)."""
    m = re.match(r'^(.*)_(\d+)$', tile or '')
    return f'{m.group(1)}_{int(m.group(2))}' if m else tile


def as_list(v):
    return v if isinstance(v, list) else ([v] if v else [])


def rules_catalog(path):
    text = re.sub(r'#.*', '', path.read_text(encoding='utf-8', errors='replace'))
    items = parse_blocks(text)
    aliases = {}
    for name, body in items:
        if name == 'alias':
            d = dict(body)
            aliases[d.get('name', '')] = as_list(d.get('tiles'))
    ground = []
    for name, body in items:
        if name != 'rule':
            continue
        d = dict(body)
        tiles = []
        for t in as_list(d.get('tiles')):
            tiles.extend(aliases.get(t, [t]))
        ground.append({
            'label': d.get('label', '').strip(),
            'layer': d.get('layer', ''),
            'bmpColor': d.get('color', ''),
            'bitmap': d.get('bitmap', ''),
            'tiles': [t for t in tiles if t and t.lower() != 'null'],
        })
    return ground, aliases


def roads_catalog(path):
    items = parse_blocks(path.read_text(encoding='utf-8', errors='replace'))
    roads = [dict(b).get('tile') for n, b in items if n == 'road']
    lines = []
    for n, b in items:
        if n != 'lines':
            continue
        d = dict(b)
        entry = {'name': d.get('name', '')}
        for part in ('inner', 'outer'):
            if part in d:
                entry[part] = dict(d[part])
        lines.append(entry)
    return roads, lines


def building_catalog(path, per_category=40):
    items = parse_blocks(path.read_text(encoding='utf-8', errors='replace'))
    out = {}
    for n, b in items:
        if n != 'category':
            continue
        d = dict(b)
        entries = []
        for en, eb in b:
            if en != 'entry':
                continue
            e = {k: game_name(v) for k, v in eb if isinstance(v, str) and v}
            if e:
                entries.append(e)
        out[d.get('name', '')] = {'label': d.get('label', ''), 'count': len(entries),
                                 'entries': entries[:per_category]}
    return out


def build(root):
    root = Path(root)
    ground, _ = rules_catalog(root / 'WorldEd' / 'Rules.txt')
    roads, lines = roads_catalog(root / 'WorldEd' / 'Roads.txt')
    building = building_catalog(root / 'TileZed' / 'src' / 'tiled' / 'BuildingEditor' / 'BuildingTiles.txt')
    return {
        'source': 'WorldEd/Rules.txt, WorldEd/Roads.txt, BuildingEditor/BuildingTiles.txt',
        'ground': ground,
        'roads': {'tiles': roads, 'lines': lines},
        'building': building,
    }


WALL_KEYS = ['West', 'North', 'NorthWest', 'SouthEast', 'WestDoor', 'NorthDoor', 'WestWindow', 'NorthWindow']


def to_markdown(cat):
    md = ['# Catálogo de tiles', '', f'Fonte: {cat["source"]}', '']
    md += ['## Chão (layer 0_Floor, Rules.txt)', '', '| Tipo | Tiles |', '| --- | --- |']
    for g in cat['ground']:
        if g['layer'] == '0_Floor' and g['tiles']:
            md.append(f'| {g["label"]} | {", ".join(g["tiles"][:6])}{" …" if len(g["tiles"]) > 6 else ""} |')
    md += ['', '## Ruas (Roads.txt)', '', '| Item | Tiles |', '| --- | --- |',
           f'| Asfalto | {", ".join(cat["roads"]["tiles"])} |']
    for l in cat['roads']['lines']:
        inner = l.get('inner', {})
        md.append(f'| Faixa: {l["name"]} | ns={inner.get("ns", "")}, we={inner.get("we", "")} |')
    for key, title in (('exterior_walls', 'Paredes externas'), ('interior_walls', 'Paredes internas')):
        c = cat['building'].get(key)
        if not c:
            continue
        md += ['', f'## {title} ({c["count"]} estilos, primeiros 10)', '',
               '| ' + ' | '.join(WALL_KEYS) + ' |', '|' + ' --- |' * len(WALL_KEYS)]
        for e in c['entries'][:10]:
            md.append('| ' + ' | '.join(e.get(k, '') for k in WALL_KEYS) + ' |')
    c = cat['building'].get('floors')
    if c:
        md += ['', f'## Pisos internos ({c["count"]}, primeiros 15)', '']
        md.append(', '.join(e.get('Floor', next(iter(e.values()), '')) for e in c['entries'][:15]))
    md += ['', 'Paredes: West = parede no lado oeste do tile, North = lado norte, '
           'NorthWest = canto (as duas), SouthEast = pilar do canto oposto.', '']
    return '\n'.join(md)


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    cat = build(argv[1])
    out = Path(argv[2])
    out.mkdir(parents=True, exist_ok=True)
    (out / 'tile_catalog.json').write_text(json.dumps(cat, indent=1, ensure_ascii=False), encoding='utf-8')
    (out / 'tile_catalog.md').write_text(to_markdown(cat), encoding='utf-8')
    print(f'ground={len(cat["ground"])} roads={len(cat["roads"]["tiles"])} '
          f'walls={cat["building"].get("exterior_walls", {}).get("count", 0)} -> {out}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
