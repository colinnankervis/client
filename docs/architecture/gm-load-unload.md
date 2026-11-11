# GM load / unload / slots (client)

Companion to agent and protocol `gm-load-unload.md`.

## Syntax

```
slots <worker>
load <key> <script>
load <key> <script> <ordinal>
load <key> <script> new
unload <key> <caste_type>-<ordinal>
drop <key> <caste_type>-<ordinal>
spawnunit <caste_id> <x> <y>
spawnunit <display_name>
```

`loadagent`, `loadfamily`, `unloadagent`, and `unloadfamily` are not commands.

Examples:

```
slots worker1
load testagent1 harvest
load testagent1 harvest 1
spawnunit 4 3 4
spawnunit harvest-1
```

A second bare load reattaches the only unplaced row of that script. `load ... new` inserts the next ordinal. Two unplaced rows are status 4 `ambiguous`. `spawnunit` is action 20. The id on the wire is `caste.id` from a load or slots reply, not the ordinal and not the grid slot. `spawnunit <display_name>` opens the cursor on the player when that stored name matches one cached reply. Enter sends action 20 for that `caste.id` at the cursor cell. No match notes `spawnunit <display_name> unknown` and sends nothing. Two matches note `spawnunit <display_name> ambiguous` and send nothing. `spawnunit 4` and `spawnunit foo` stay bad commands.

## Behavior

- A game-master session only.
- Load, unload, and drop go to the agenthost on the GM admin frame. `kind` is 0. The host picks the lowest empty slot. The reply prints placement, routing id, and display name.
- `spawnunit` goes to the simulation as a world action. It does not go to the agenthost.
- Load does not `ENTER`. The script starts with zero bodies.
- Unload drops that connection and keeps the `caste` row. It does not delete a unit. `drop` deletes the row. The simulation destroys units on `DESTROY`.
- The 129th load on one host is status 4 `grid-full`.

## Running parser

`parse_gm_line` accepts `slots <worker>`, `load <key> <script>`, `load <key> <script> <ordinal>`, `load <key> <script> new`, `unload <key> <caste_type>-<ordinal>`, and `drop <key> <caste_type>-<ordinal>`. `spawnunit <caste_id> <x> <y>` sends at once. `spawnunit <display_name>` uses the same display split, the last hyphen whose suffix is a decimal integer >= 1 with no leading zero, and resolves it from status-0 load lines and occupied slots lines. A fourth load token other than `new` or a decimal ordinal sends nothing. The old five-token `load <worker> <slot> <selector> <caste_id>` sends nothing.
