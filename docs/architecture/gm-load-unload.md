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
```

`loadagent`, `loadfamily`, `unloadagent`, and `unloadfamily` are not commands.

Examples:

```
slots worker1
load testagent1 harvest
load testagent1 harvest 1
spawnunit 4 3 4
```

A second bare load reattaches the only unplaced row of that script. `load ... new` inserts the next ordinal. Two unplaced rows are status 4 `ambiguous`. `spawnunit` is action 20. The id is `caste.id` from the load reply, not the ordinal and not the grid slot.

## Behavior

- A game-master session only.
- Load, unload, and drop go to the agenthost on the GM admin frame. `kind` is 0. The host picks the lowest empty slot. The reply prints placement, routing id, and display name.
- `spawnunit` goes to the simulation as a world action. It does not go to the agenthost.
- Load does not `ENTER`. The script starts with zero bodies.
- Unload drops that connection and keeps the `caste` row. It does not delete a unit. `drop` deletes the row. The simulation destroys units on `DESTROY`.
- The 129th load on one host is status 4 `grid-full`.

## Running parser

`parse_gm_line` accepts `slots <worker>`, `load <key> <script>`, `load <key> <script> <ordinal>`, `load <key> <script> new`, `unload <key> <caste_type>-<ordinal>`, `drop <key> <caste_type>-<ordinal>`, and `spawnunit <caste_id> <x> <y>`. The display split is the last hyphen whose suffix is a decimal integer >= 1 with no leading zero. A fourth load token other than `new` or a decimal ordinal sends nothing. The old five-token `load <worker> <slot> <selector> <caste_id>` sends nothing.
