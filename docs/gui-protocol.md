# fastchess `--gui` protocol (v1)

Long-lived NDJSON server used by the FastChess GUI (Windows/desktop).

```
fastchess.exe --gui
```

- One JSON object per line on **stdin**.
- One JSON object per line on **stdout**. All fastchess logs go to **stderr**.
- Request correlation: every request carries an `id` (string or number); every
  reply echoes that `id`. Asynchronous engine events have no `id`.

## Handshake

On start the server emits:

```json
{"event":"hello","protocol":"fastchess-gui/1","version":"alpha 1.8.3"}
```

## Board / arbiter commands

Board state is owned by fastchess (`chess::Board`: legal moves, SAN, FEN,
repetition, 50-move, insufficient material, checkmate/stalemate) — the GUI
holds no rules engine.

### `ping`

```json
{"id":1,"cmd":"ping"}
```

### `set_position`

```json
{"id":2,"cmd":"set_position","fen":"<optional fen>","moves":["e2e4","e7e5"]}
```

`fen` defaults to the standard start position. `moves` is optional and applied
in order. Illegal FEN/moves reply `ok:false`.

### `apply_move`

```json
{"id":3,"cmd":"apply_move","move":"e2e4"}
```

Validates legality; reply includes `move`, `san`, and the full state.

### State fields (returned by `state`, `set_position`, `apply_move`, `import_pgn`)

`fen`, `start_fen`, `side` (`white`/`black`), `in_check`, `game_over`, `result`
(`ongoing` or `1-0`/`0-1`/`1/2-1/2`), `termination` (`none`, `checkmate`,
`stalemate`, `insufficient_material`, `fifty_move_rule`, `threefold_repetition`),
`legal_moves` (UCI), `legal_san` (SAN, same order as `legal_moves`), and
`history`: `[{"uci":"e2e4","san":"e4","fen":"<fen after move>"}, ...]` for every
move played from `start_fen`.

`import_pgn` also accepts FEN-only PGNs with zero moves (when the PGN has a
`FEN` header).

### `import_pgn`

```json
{"id":4,"cmd":"import_pgn","pgn":"[Event ...]\n\n1. e4 e5 2. Nf3 *\n"}
```

Loads the first playable game (uses its `FEN` header when present).

### `export_pgn`

```json
{"id":5,"cmd":"export_pgn","event":"My Event","white":"Alice","black":"Bob","result":"1-0"}
```

All tag overrides are optional; defaults are `Event "FastChess GUI"`, `White "?"`,
`Black "?"`, and the board's actual game result (`1-0`/`0-1`/`1/2-1/2`, or `*`
while ongoing). Move numbers start at the position's `fullMoveNumber`.

## Engine commands

Engine ids are arbitrary strings supplied by the client (`engine_id`); request
`id` is only for correlation. `path` is the engine executable.

### `engine_load`

```json
{"id":6,"cmd":"engine_load","engine_id":"lc0",
 "path":"C:/.../lc0.exe","args":"--weights=...","name":"Lc0",
 "dir":"<optional working dir>","options":{"Hash":"256"}}
```

Replies with the engine `name`, `author`, and typed `options` (`name`, `type`,
`value` where type is `button|check|combo|spin|string`; `spin` options also carry
`min`/`max`, `combo` options carry `vars[]`). String option values are passed
through unquoted.

### `engine_newgame`

```json
{"id":61,"cmd":"engine_newgame","engine_id":"lc0"}
```

Sends `ucinewgame` + `isready` (rejected while a search is running — stop first).

### `engine_setoption`

```json
{"id":7,"cmd":"engine_setoption","engine_id":"lc0","name":"Threads","value":"2"}
```

Rejected while the engine is searching (UCI rule); waits for `isready` before
replying.

### `engine_go`

```json
{"id":8,"cmd":"engine_go","engine_id":"lc0","nodes":10}
```

Optional time controls: `wtime`,`btime`,`winc`,`binc`,`movestogo` (ms); or
`movetime` (ms); or `depth`; or `nodes`; or `"infinite":true`. `"multipv":N`
sets the UCI `MultiPV` option (with `isready` sync) before searching. The
position sent to the engine is the full game: `position startpos moves …` or
`position fen <start_fen> moves …`, preserving history for repetition detection
and lc0 history planes. The reader and line callback are installed before any
engine command is written, so instant replies cannot be missed.

Replies `ok:true` immediately; the search runs on a worker thread. A completed
search's thread is joined before the next `engine_go`, so back-to-back searches
are safe without an explicit `engine_stop`.

Async events:

```json
{"event":"engine_info","engine":"lc0","depth":24,"seldepth":40,
 "score":{"cp":31},"nodes":1200000,"nps":97000,"time_ms":12000,
 "pv":["e2e4","e7e5"],"pv_san":["e4","e5"],"multipv":1,"bound":"lower"}
{"event":"bestmove","engine":"lc0","move":"e2e4","ok":true}
```

Scores in `engine_info` are normalized to **White POV** (UCI side-to-move POV
is flipped when Black is to move). `score` is `{"cp":N}` or `{"mate":N}`.

### `engine_stop`

```json
{"id":9,"cmd":"engine_stop","engine_id":"lc0"}
```

Writes `stop` and joins the search thread; the pending `bestmove` event is
emitted before the reply.

### `engine_unload`

```json
{"id":10,"cmd":"engine_unload","engine_id":"lc0"}
```

### `engine_compliance`

```json
{"id":11,"cmd":"engine_compliance","engine_id":"lc0"}
```

Currently a lightweight check (ready + has id name); the full `--compliance`
suite is not yet wired into the daemon.

## Error reply

```json
{"event":"reply","id":7,"ok":false,"error":"illegal move: e2e5"}
```
