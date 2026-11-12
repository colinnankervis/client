# MAP6 (client)

Companion to protocol docs/architecture/map6.md.

## Presentation

The client’s perception of the ruleset is called the presentation. For Ruleset 6 the program draws the centered 9×9 it was sent. The player body stays at the center. A Ruleset 6 `OBJECT_REPLACE` of an id this window does not have is an appearance. No belief-map file is loaded, and this client does not flush one. The next server-side file is `communication/docs/architecture/map6.md`. It is not the source of truth for this program.

## Merge

Not built. The current view is one window. That window carries origin, publisher, and `world_gen`. There is no geometry-id field. A later merge would accept more than one publisher on the same snapshot shape. A lone player would be publisher 0.

Cells and objects in the sent window stay in world coordinates. The curses view keeps the player body fixed at the center and slides the map underneath. Live cells are full intensity. Remembered cells outside that window, drawn dimmer, are the later belief-map phase. They are not in the current view.

## Persistence

Not built. The client does not write a map cache, and `flush` does not start a thread here. The view lasts for the session.

## Chunking and deltas

A multi-frame reply keeps `PROTO_VIEW_MORE` set until the final frame. The client does not treat the map as complete until the flag clears. A Ruleset 6 delta applies when `base_world_version` matches and the origin and `world_gen` match the held window. A mismatch requests a full snapshot. A matching generation that is not newer is ignored.
