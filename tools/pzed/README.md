# pzed — controlar TileZed / BuildingEd / WorldEd por IA

Cliente Python do `pzbridge` (servidor dentro de cada editor). Serve para **qualquer mapa**.
Só stdlib, Python 3.9+. Contrato: protocolo pzbridge 0.2 (detalhes do núcleo em `docs/pzbridge/core.md`).

| Parte | Pasta / comando | Para quê |
| --- | --- | --- |
| Schema | `schema/pzbridge.schema.json` | Métodos com JSON Schema e `implemented` por editor. Fonte única |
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
9. `pzed doctor` — confere o ambiente (tabela abaixo)
10. `pzed replay work/pzed_log/20261130.ndjson` — refaz as chamadas de um log
11. `pzed queue pause|resume|cancel|step|status|on|off` — fila do app e modo passo a passo
12. `pzed smoke --editor tilezed --out smoke -- TileZed.exe` — teste pós-build (usado no CI)

Qualquer método, inclusive os novos que ainda não estão no schema: `pzed call <método> chave=valor ...`
(fora do schema só avisa e envia; o app responde com "quis dizer").

### Automações

| Recurso | Como | Detalhe |
| --- | --- | --- |
| Tempo | sempre | Toda resposta traz `ms`; a CLI mostra `# método: N ms no app` |
| Retry em busy | sempre | 3 novas tentativas (0,5 s, 1 s, 2 s) quando o app responde busy, salvo `retryable:false` |
| Log | sempre | Cada chamada vira 1 linha em `<work>/pzed_log/<AAAAMMDD>.ndjson` (`PZED_LOG=0` desliga, `PZED_LOG_DIR` muda a pasta). Base64 de print não entra |
| Replay | `pzed replay <log>` | Reenvia as chamadas que deram certo, pulando as só de leitura (`--all`, `--include-errors`, `--dry-run`, `--start/--end`, `--keep-going`) |
| Templates | `pzed run sala.json w=6 h=4 x=10 y=10` | `{{w}}`, `{{x + w - 1}}`, `{{max(w, h)}}`, `{{'a' if w > 5 else 'b'}}`. Padrões no arquivo: `{"vars": {...}, "commands": [...]}`. Variável faltando = erro antes de enviar |
| Prints por lote | `pzed run lote.json --capture` | `<work>/prints/<AAAA-MM-DD>/NNN_<label>.png` + `index.md`. Enquadra a área mudada (`edited` da resposta, com 2 tiles de margem) |
| Backup | automático no TileZed | Lote com mais de 500 tiles (`--backup-over N`, `PZED_BACKUP_OVER`, 0 desliga) salva cópia com data em `<work>/backups/`. Documento salvo: cópia do arquivo. Com alterações: `doc.save` na cópia e de volta no original |
| Progresso | `pzed run lote.json --progress` | Mostra os eventos `progress` do batch |
| Validação | sempre | Params conferidos com o schema antes de enviar; método ainda não implementado no editor gera aviso |

### Doctor

`pzed doctor` (`--tiles <pasta>`, `--ini <PZTools.ini>`, `--json`) mostra uma linha por item com
`ok`, `aviso`, `ERRO` ou `info` e o que fazer: Python, pasta e token do pzbridge, `config.json`,
portas 47801-47803 (e arquivos de descoberta antigos), versão do protocolo, pasta Tiles (precisa de
`2x/` ou `1x/` com PNG), pasta de config (Tilesets.txt, TMXConfig.txt, BuildingTiles.txt...), pasta
do jogo, `tiles.missing` quando o app responde, e métodos do app fora do schema. As pastas vêm de
`app.paths` com o app aberto, senão de `work/PZTools-portable/settings/PZTools.ini` e `PZTOOLS_*`.
Exit 1 se houver ERRO.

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
python -m pzed mock --all            # aceita também os métodos do schema que o app ainda não tem
```

Por padrão o mock só aceita os métodos marcados `implemented` para o editor (os mesmos que o app
tem), para um lote não passar no mock e falhar no app. TileZed: camadas, tiles, undo, batch,
dryRun (batch com dryRun devolve `problems` com "quis dizer"), print PNG (cores por tileset), `ms`,
`edited`, eventos `edited`/`progress`, `queue.*`, `view.stepMode`. BuildingEd/WorldEd: valida e
guarda cada comando com id. Testes: `python -m pytest tests` (sem o app).

## Mudar o schema

1. Editar `schema/build_schema.py`
2. `python schema/build_schema.py` (`--check` só confere; o CI roda)
3. `python -m pytest tests`

`build_schema.py` marca `implemented` por editor lendo os `addMethod(...)` do C++
(`shared/pzbridge`, `TileZed/src/tiled/*bridge*.cpp`, `tilezed*.cpp`, `buildinged*.cpp`,
`WorldEd/src/**/*bridge*.cpp`) e, quando existem, as listas do app em `schema/app/<editor>.methods.json`
(`pzed compare --save` com o app aberto, ou o artefato `smoke` do CI). Métodos que o app tem e o
schema não (ou citados em `docs/pzbridge/*.md`) entram como entradas geradas (`"generated"`), com os
params do app quando a lista existe.
