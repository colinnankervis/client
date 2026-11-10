# MAP6 (client)

Companion to protocol docs/architecture/map6.md.

## Presentation

Family fields in STR, MAP, and OBJ, and the `families/` belief path in the protocol MAP6 note, stay until the MAP6 pass removes them.

The client’s perception of the ruleset is called the presentation. The client holds one sparse local map (same geometry as the world) that starts empty. It is a non-authoritative cache. The server-side belief map is the source of truth and is loaded on login when present and geometry matches.

## Merge

One merge routine accepts a sequence of ordinary snapshots. Each carries origin/offset, publisher tag, geometry id, and per-cell generation watermark. A lone player is the degenerate case of a single publisher (tag 0, own 9×9). The same path will later accept teammate snapshots without change.

Cells and objects are placed at world coordinates. The live window is the 9×9 centered on the player (derived on the fly). Cells outside it are remembered. The presentation (curses viewport) keeps the player body fixed at center and slides the map underneath; live cells are full intensity, remembered cells are dimmer.

## Persistence

When the server indicates flush=on the client may run a background thread that writes its local cache (e.g. under ~/.game/map_cache). The file is never read back as authority. When flush=off the local map is RAM-only for the session.

## Chunking and deltas

Base-map or large replies keep PROTO_VIEW_MORE set until the final frame. The client does not treat the map as complete until the flag clears. Deltas apply only on matching base_world_version and geometry; otherwise request full.
