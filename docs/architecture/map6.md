# MAP6 (client)

Companion to protocol docs/architecture/map6.md.

## Presentation

The client’s perception of the ruleset is called the presentation. For Ruleset 6 the curses screen fills with the belief map. The player body stays at the center of the terminal. The live 9×9 is full intensity and every other cell is dim. A Ruleset 6 `OBJECT_REPLACE` of an id this window does not have is an appearance. The map cache file is `<root>/<gamename>/map_cache/store/store.str`. A missing file starts empty. A bad file exits without writing. The session cache and the `m` view are `docs/architecture/ruleset6.md`. The next server-side file is `communication/docs/architecture/map6.md`. It is not the source of truth for this program.

## Merge

The live view is still one window. That window carries origin, publisher, and `world_gen`. There is no geometry-id field. Cells and objects in the sent window stay in world coordinates. The curses view keeps the viewpoint fixed at the center and slides the map underneath. A carried player is centered on the holder, and the center cell shows that holder. Live cells are full intensity. When team_map is set, those same cells are also merged into the ephemeral in-memory square by world coordinate. A generation-0 window is ignored once a non-zero generation is known. Terrain 0 does not wipe a stored terrain. There is no MAP_IMAGE. The client skips LEAF_GRID. Play draws the remembered cells around that center. Key `m` scrolls the whole cache.

## Persistence

A flag-set session loads `<root>/<gamename>/map_cache/store/store.str` before the first snapshot and writes it on exit, including `client: view failed`. A missing file is created by that exit write. A present file that cannot be read exits without writing. `flush` does not start a thread here. A flag-clear session keeps none and does not open the path.

## Chunking and deltas

A multi-frame reply keeps `PROTO_VIEW_MORE` set until the final frame. The client does not treat the map as complete until the flag clears. A Ruleset 6 delta applies when `base_world_version` matches and the origin and `world_gen` match the held window. A mismatch requests a full snapshot. A matching generation that is not newer is ignored.
