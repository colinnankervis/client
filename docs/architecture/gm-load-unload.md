# GM load / unload / slots (client)

Companion to agent and protocol `gm-load-unload.md`.

## Syntax

```
slots <worker>
loadagent  <key> <script>
loadfamily <family> <script>
unloadagent <key>
unloadfamily <caste_type>-<ordinal>
spawnunit <caste_id> <x> <y>
```

Examples:

```
slots worker1
loadagent testagent1 harvest
loadfamily testfamily1 soldier
loadfamily testfamily1 overmind
spawnunit 40 3 4
```

## Behavior

- A game-master session only.
- Load and unload go to the agenthost on the GM admin frame. The host picks the slot. The reply prints placement, routing id, and display name.
- `spawnunit` goes to the simulation as a world action. `<caste_id>` is the routing id from the load reply, not the display name.
- Load does not `ENTER`. The script starts with zero bodies.
- Unload drops that connection. It does not, by itself, delete a unit. The simulation destroys units.

## Running parser

`parse_gm_line` accepts `slots <worker>`, `loadagent`, `loadfamily`, `unloadagent`, and `unloadfamily <caste_type>-<ordinal>`. The split is the last hyphen whose suffix is an integer of 1 or more, with no leading zero. A fourth token, or `load <worker> <slot> <selector> <caste_id>`, sends nothing.
