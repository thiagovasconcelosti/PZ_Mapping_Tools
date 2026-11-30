# pzed — controlar TileZed / BuildingEd / WorldEd por IA

Cliente Python do `pzbridge` (servidor dentro de cada editor). Serve para **qualquer mapa**.
Só stdlib, Python 3.9+. Contrato: protocolo pzbridge 0.1.

| Parte | Pasta / comando | Para quê |
| --- | --- | --- |
| Schema | `schema/pzbridge.schema.json` | Lista dos 97 métodos com JSON Schema. Fonte única |
| CLI | `python -m pzed ...` | Scripts, terminal, Remote Control |
| MCP | `python -m pzed_mcp` | Claude Code / Claude Desktop no PC |
| Inbox | `pzed --inbox ...` | Uso pela nuvem (pasta conectada) |
| Mock | `python -m pzed mock` | Editor falso para testar sem o app |

## Instalar

```
cd tools/pzed
pip install -e .        # opcional: cria os comandos pzed e pzed-mcp
```

Sem instalar: rode de dentro de `tools/pzed` com `python -m pzed`.

## CLI

1. `pzed status` — quais editores estão abertos
2. `pzed tile.fill layer=0_Floor x=10 y=10 w=5 h=5 tile=floors_exterior_street_01_0`
3. `pzed run lote.tilezed.json` — pedido JSON-RPC, `{commands:[...]}` ou array (= batch)
4. `pzed validate pasta/` — confere arquivos contra o schema, **sem o app**
5. `pzed capture print.png --region 0,0,64,64`
6. `pzed methods --phase 2` · `pzed describe roof.add`
7. `pzed events` — eventos ao vivo (edição manual, save)
8. `pzed compare --missing` — compara `app.methods` do app aberto com o schema

Valores `chave=valor` viram JSON quando possível (`x=3` → número, `points=[[0,0],[4,4]]` → lista).
Editor alvo: deduzido do método (`room.*` → BuildingEd), do nome do arquivo (`x.worlded.json`) ou `-e`.

## MCP

`.mcp.json` / config do Claude Desktop:

```json
{"mcpServers": {"pzed": {"command": "python", "args": ["-m", "pzed_mcp"],
                         "cwd": "D:/Projetos pessoais/REA/Zomboid/tools/editor/tools/pzed"}}}
```

| Env | Efeito |
| --- | --- |
| `PZED_MODE=inbox` | Usa a pasta inbox em vez de TCP |
| `PZED_MCP_EDITORS=tilezed` | Só ferramentas desse(s) editor(es) (menos contexto) |
| `PZED_MCP_PHASES=1,2` | Só ferramentas dessas fases |

Ferramentas: uma por método (`tile_fill`, `room_paint`...), `editor` opcional nos comuns,
`pzed_status` e `pzed_call` (qualquer método). `view_capture` devolve a imagem.

## Inbox (nuvem)

```
<work>/pzed_inbox/<editor>/<id>.json     pedido (objeto JSON-RPC ou array = batch)
<work>/pzed_outbox/<editor>/<id>.json    resposta (+ <id>.png se capture)
<work>/pzed_inbox/<editor>/done/         pedidos já lidos
```

`<work>` padrão no Windows: `D:\Projetos pessoais\REA\Zomboid\work` (env `PZED_WORK`).

## Mock

```
python -m pzed mock                  # 3 editores, portas 47801-47803
python -m pzed mock --inbox          # + inbox em <work>
```

TileZed: camadas, tiles, undo, batch, dryRun, print PNG (cores por tileset). WorldEd: células com
mapa, lots, propriedades e `world.generateLots` (grava arquivos falsos no exportDir). BuildingEd:
valida e guarda cada comando com id. Testes: `python -m pytest tests`.

WorldEd escuta na porta 47803 (ou `PZBRIDGE_PORT_WORLDED`); o cliente acha a porta pela descoberta
`%APPDATA%\pzbridge\worlded.json`.

## Mudar o schema

1. Editar `schema/build_schema.py`
2. `python schema/build_schema.py`
3. `python -m pytest tests`
4. Avisar o lado C++ (o app serve o mesmo JSON em `app.methods`)
