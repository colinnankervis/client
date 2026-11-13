# Ruleset 6 (client presentation)

## Viewport (Phase 1)
Live play shows the centered 9×9. Player body fixed at center, full intensity.

## Belief map (Phase 2)
Optional. Controlled by the per-account belief_map flag delivered as PROTO_VIEW_ACCOUNT after HELLO. A clear flag omits that frame. The client then takes the first observation and never allocates a cache. Key `m` is consumed and does nothing. No system-channel request is sent. Redirected stdout stays the text 9×9.

When the flag is set, the client sends PROTO_VIEW_MAP_REQUEST with an empty body before curses starts. It reads PROTO_VIEW_MAP_IMAGE chunks until PROTO_VIEW_MORE clears, and it demuxes an actor-channel observation that arrives during that load. Progress is one stdout line, `belief map <n>/<n>`, when the last chunk arrives. A short read, a bad frame, or a delta before the image is ready prints `belief map load failed` on stderr and exits without curses and without the extra `client: view failed` line. The interactive UI starts only after the final chunk and the first observation are both applied.

The image is an in-memory cache. This process does not open or write a path. Each applied ruleset-6 viewport is merged into that cache by world coordinate. A viewport whose world_gen does not match sends one MAP_REQUEST naming the cache world_gen and its highest watermark, and then accepts either a delta or a chunked snapshot. The cache is not cleared locally on that mismatch.

Key `m` is hardcoded. It is not an affordance and not a ruleset bind. During say or GM line entry it is a character. Otherwise it calls drop-wait, clears the screen, and draws the largest rectangle of the cache that fits the terminal. The window scrolls so the player starts on screen. WASD and the arrow binds scroll that rectangle across the full map. The player body is drawn at its true world cell. Cells inside the live 9×9 are full intensity. Every other drawn cell is dim. Terrain 0 is blank. A cache update while the map is open redraws it. Any other key, including quit, closes the map and is not sent. A second quit then leaves the program.

The belief map is never drawn during normal play. Frame types ACCOUNT, MAP_IMAGE, and MAP_DELTA are consumed even when no cache is held, so a stray frame does not close a flag-clear session. A malformed body still closes.
