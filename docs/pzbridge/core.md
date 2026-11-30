# pzbridge core (protocol 0.2)

Shared by every editor that runs the pzbridge server (`shared/pzbridge`). TileZed listens on
47801, BuildingEd on 47802, WorldEd on 47803.

## Changes to every response

| Field | When | Meaning |
| --- | --- | --- |
| `ms` | always (result and error) | Time the editor spent on the request, in milliseconds |
| `edited` | a call that changed the document | `{x, y, w, h, level}`: bounding box of what changed, in tile coordinates (building grid in BuildingEd) |

`edited` comes from `Context::changed` when the handler sets it; otherwise the server infers it
from the params (`x/y/w/h`, `x1/y1/x2/y2`, `rect`, `region`, `rects`, `points`, `path`, `cells`,
`tiles`, `rows`) or from `result.changed` / `result.bounds`. A batch reports the union of its items.
Handlers can also call `Server::noteEdited(rect, level)`.

```json
{"jsonrpc":"2.0","id":7,"result":{"count":20},"ms":3,"edited":{"x":10,"y":10,"w":5,"h":4,"level":0}}
```

## Events

Sent as `{"jsonrpc":"2.0","method":"event","params":{"type": ..., ...}}` to connections that
called `events.subscribe` (all types, or the listed ones).

| Type | Data | When |
| --- | --- | --- |
| `edited` | `rect {x,y,w,h}`, `level`, `method` | After each call that changed the document. TileZed flashes that area for 1 s (`view.highlight`) |
| `progress` | `id`, `done`, `total` | During a batch: every `progressEvery` items (default 50) or every 250 ms, and once at the end. Also sent to the requesting connection when the batch has `progress: true` |
| `step.waiting` | `method`, `label` | Step mode: a command waits for Apply |
| `step.mode` | `enabled` | Step mode switched |
| `queue.waiting` | | A batch is held by pause |
| `queue.cancelled` | `dropped`, `running` | Stop / `queue.cancel` |
| `session.restored` | `docs` | After a restart reopened the documents |

## Error codes

| Code | Name | Client action |
| --- | --- | --- |
| -32004 | busy | Retry when `data.retryable` is not `false`. The server answers busy with `{"retryable": true, "reason": "dialog"\|"mouse", "dialog": title}` for requests that waited more than 5 s behind an open dialog or a mouse drag. Busy errors that will not clear by themselves (`undo.begin` open, action disabled, unsaved changes on restart) carry `"retryable": false` |
| -32007 | cancelled | The batch was stopped (Stop in the dock or `queue.cancel`) and undone, or the request was dropped from the queue. `data: {done, total}` |
| -32601 | method_not_found | `data.didYouMean`: closest method names |
| -32602 | invalid_params | With `dryRun`: `data.problems` and `data.warnings` (see below) |

Other codes are unchanged (-32700, -32600, -32000, -32001, -32002, -32003, -32005, -32006, -32010).
`paused` (-32006) is no longer returned: pause now holds the queue instead of refusing calls.

## Queue control

Requests still run one at a time on the GUI thread. `app.ping`, `queue.*` and `view.stepMode` are
answered as soon as they arrive over TCP, even while a batch runs or a dialog is open, so a client
can pause or stop a long batch. While a batch runs it processes events every 250 ms; user input then
only reaches the API dock, so nothing typed on the map lands inside the batch.

The API dock has Pausar/Continuar, Parar, Passo a passo, Aplicar and a progress bar.
Step mode is off by default; when off nothing waits.

### `queue.status`
Params: none. Returns `{paused, stepMode, waitingStep, waiting?, queued, executing}`.
```json
{"jsonrpc":"2.0","id":1,"method":"queue.status"}
```

### `queue.pause`
Holds the queue: queued requests wait, and a running batch waits between two items. Returns the status.
```json
{"jsonrpc":"2.0","id":2,"method":"queue.pause"}
```

### `queue.resume`
Releases a paused queue. Returns the status.

### `queue.cancel`
Stops the running batch between two items (it answers `cancelled` and is undone as one step) and drops
the queued requests (each answers `cancelled`). Returns `{running, dropped}`.
```json
{"jsonrpc":"2.0","id":3,"method":"queue.cancel"}
→ {"result":{"running":true,"dropped":2},"ms":0}
```

### `queue.step`
In step mode, applies the command that is waiting (same as Apply). Returns `{approved, command?}`.

### `view.stepMode`
Params: `enabled` (boolean, omit to read). Returns `{enabled}`. In step mode every mutating request,
and every item of a batch, waits for Apply / `queue.step`. Dry runs never wait.
```json
{"jsonrpc":"2.0","id":4,"method":"view.stepMode","params":{"enabled":true}}
```

## Batch

New params: `progress` (boolean), `progressEvery` (integer, default 50). `delayMs` now keeps the
dock responsive (pause and stop work during the delay).

With `dryRun: true` every item is checked against its method schema without running anything that
fails the check: the method exists, required params are present, and each param has the declared
type (and array items, one level). Items that pass run in dry-run mode, so the handler's own checks
(tile exists, layer exists, inside the map) also report. Nothing stops at the first problem.

```json
{"jsonrpc":"2.0","id":5,"method":"batch","params":{"dryRun":true,"commands":[
  {"method":"tile.fil","params":{}},
  {"method":"tile.set","params":{"layer":"0_Floor","x":"1","y":1,"tile":"floors_exterior_street_01_0"}}]}}
→ {"result":{"dryRun":true,"ok":false,"count":2,
    "results":[{"error":{...}},{"error":{...}}],
    "problems":[
      {"index":0,"method":"tile.fil","code":-32601,"message":"Unknown method 'tile.fil' (did you mean 'tile.fill'?)","didYouMean":["tile.fill","tile.get"]},
      {"index":1,"method":"tile.set","code":-32602,"param":"x","expected":"integer","got":"string","message":"tile.set: parameter 'x' must be integer, got string"}],
    "warnings":[]}}
```

`warnings` lists unknown params with a "did you mean" (`{index, method, param, didYouMean, message}`).
A single call with `dryRun: true` gets the same schema check and answers `invalid_params` with
`data.problems` when it fails.

## Restart keeps the session

### `app.restart` (TileZed, BuildingEd)
Params: `force` (boolean), `reopen` (boolean, default true), `dryRun`. Returns `{restarting, sessionSaved}`.
Before restarting the editor writes `<config>/pzbridge/<editor>.session.json` with the open documents
(`doc.list`) and, when the editor has `view.get`, each map's camera. The new process reads it at start
(if younger than 10 minutes), reopens each file with `doc.open`, restores `view.center` / `view.zoom`,
activates the document that was active and emits `session.restored`. `PZBRIDGE_NO_RESTORE=1` skips it.
Editors can replace this with `Server::setSessionHandlers(save, restore)`.
```json
{"jsonrpc":"2.0","id":6,"method":"app.restart","params":{"force":false}}
```

## TileZed view helpers (`TileZed/src/tiled/tilezedlive.cpp`)

### `view.get`
Params: none. Returns the active map's camera `{path, x, y, scale, level, active}` plus `docs`: the
same for every open map (`x, y` = tile at the center of the view).
```json
{"jsonrpc":"2.0","id":8,"method":"view.get"}
→ {"result":{"path":"C:\\maps\\a.tmx","x":120,"y":88,"scale":0.5,"level":0,"active":true,"docs":[...]}}
```

### `view.highlight`
Params: `enabled` (boolean), `ms` (integer 100..10000, default 1000). Returns `{enabled, ms}`.
When on, the area of each `edited` event flashes on the map for `ms`.
```json
{"jsonrpc":"2.0","id":9,"method":"view.highlight","params":{"enabled":false}}
```

## Other additions

* `auth` returns `protocol`.
* `app.info` adds `stepMode`, `queued` and `lastEdited {x,y,w,h,level}`.
* `Server` API for handlers: `Context::changed` / `changedLevel`, `noteEdited()`, `lastEditedRect()`,
  `validateParams()`, `suggestMethods()`, `hasMethod()`, `cancelAll()`, `setStepMode()`, `approveStep()`,
  `setControlArea()`, `saveSession()`, `setSessionHandlers()`, `addAlias(alias, target)` (copy of a
  method under a second name, description "Same as <target>."); signals `edited`, `progress`,
  `stepWaiting`, `stepModeChanged`, `cancelled`.

## Token e inbox fixos (a API volta sozinha)

O app escolhe o token nesta ordem:

1. `PZBRIDGE_TOKEN`
2. `PZBRIDGE_TOKEN_FILE` (arquivo com o token)
3. `config.json` → `tokenFile`, depois `token`
4. `%APPDATA%\pzbridge\token` (criado se faltar)

| O quê | Como |
|---|---|
| Lembrar | Token e inbox vindos do ambiente vão para `%APPDATA%\pzbridge\config.json`. O próximo início (reinício, atalho, duplo clique) usa os mesmos. `PZBRIDGE_NO_REMEMBER=1` desliga. |
| Gravar sem ambiente | `app.setBridge {"tokenFile": "...\\.pzbridge\\token", "inbox": "...\\work\\pzed_inbox"}` ou `pzed bridge --token-file ... --inbox-dir ...` |
| Ver | `app.bridge` / `pzed bridge` (nunca mostra o token) |
| Porta ocupada | O app tenta de novo a cada 1 s (1 min), depois a cada 10 s. A inbox liga mesmo sem a porta. |
| `app.restart` | Fecha a porta e a inbox antes, passa token/inbox ao processo novo e o novo espera o antigo fechar. |

O arquivo de descoberta (`<editor>.json`) traz `tokenFile` e `inbox`; o `pzed` lê o token por lá também.

## Recarregar folhas sem reiniciar

`tiles.reload` (apelidos `tiles.rescan`, `tileset.reload`, `tileset.rescan`), `pzed reload`, ou menu **Tools → Reload Tiles**.

1. PNG novo na pasta Tiles (ou `2x`, subpastas, `*.pack`): entra no catálogo e na paleta.
2. Folha alterada desde a última leitura: recarrega do disco. `all=true` recarrega todas; `names=[...]` força algumas.
3. Folha faltando: procura de novo.
4. `.tiles` (propriedades): relidos.

`Tilesets.txt` não muda. Resposta: `added`, `reloaded`, `missing`, contagens e `elapsedMs`.

## Fechar sem quebrar (nunca matar o processo)

| Situação | O que fazer |
|---|---|
| Fechar | `app.quit` (ou `pzed call app.quit`). Recusa se houver mapa não salvo; `force=true` descarta. |
| Reiniciar | `app.restart`. Agora fecha a janela do jeito normal antes de abrir o novo. |
| Abrir com mapa e já existe um editor aberto | O arquivo vai para o aberto e o novo processo sai (padrão). `PZTOOLS_NEW_INSTANCE=1` abre uma instância separada. |
| Depois de fechamento forçado | O TileZed abre em "Session Recovery" sem restaurar a sessão. A vista do mapa agora desenha normal (antes ficava cinza). |

