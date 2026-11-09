# GM load / unload / slots (client)

Companion to agent and protocol `gm-load-unload.md`.

## Syntax

```
slots <worker>
loadagent  <key> <script> <none|single|multi>
loadfamily <family> <script> <none|single|multi>
unloadagent <key>
unloadfamily <caste_type>-<ordinal>
spawnunit <caste_id> <x> <y>
```

Examples:

```
slots worker1
loadagent testagent1 harvest multi
loadfamily testfamily1 soldier multi
loadfamily testfamily1 overmind none
spawnunit 40 3 4
```

## Behavior

- A game-master session only.
- Load and unload go to the agenthost on the GM admin frame. The host picks the slot. The reply prints placement, routing id, and display name.
- `spawnunit` goes to the simulation as a world action. `<caste_id>` is the routing id from the load reply, not the display name.
- Load does not `ENTER`. The script starts with zero bodies.
- Unload drops that connection. It does not, by itself, delete a unit. The simulation destroys units.

## Running parser

`parse_gm_line` still accepts `slots`, `unload <worker> <slot>`, and `load <worker> <slot> <selector> <caste_id>`. A sixth token is a bad command. This file is the grammar that parser changes to.
