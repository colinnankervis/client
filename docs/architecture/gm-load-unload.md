# GM load / unload / slots (client)

Companion to agent and protocol `gm-load-unload.md`.

## Syntax

```
slots <worker>
load <key> <script>
unload <key> <caste_type>-<ordinal>
spawnunit <caste_id> <x> <y>
```

`loadagent`, `loadfamily`, `unloadagent`, and `unloadfamily` are not commands.

Examples:

```
slots worker1
load testagent1 harvest
load testagent1 harvest
spawnunit 40 3 4
```

The second load is `harvest-2`. `spawnunit` is not built.

## Behavior

- A game-master session only.
- Load and unload go to the agenthost on the GM admin frame. `kind` is 0. The host picks the slot. The reply prints placement, routing id, and display name.
- `spawnunit` goes to the simulation as a world action. `<caste_id>` is `caste.id`, the routing id from the load reply, not the display name and not the worker slot.
- Load does not `ENTER`. The script starts with zero bodies. Nothing in this cut spawns a body.
- Unload drops that connection. It does not, by itself, delete a unit. The simulation destroys units.
- The 129th load on one host is status 4 `grid-full`.

## Running parser

`parse_gm_line` accepts `slots <worker>`, `load <key> <script>`, and `unload <key> <caste_type>-<ordinal>`. The split is the last hyphen whose suffix is a decimal integer >= 1 with no leading zero. A fourth token, or `load <worker> <slot> <selector> <caste_id>`, sends nothing.
