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
create <number>
terrain <number>
desire <to_actor_id> <compulsion> <token> <goal> [constraint ...]
```

`loadagent`, `loadfamily`, `unloadagent`, and `unloadfamily` are not commands.

Examples:

```
slots worker1
load testagent1 harvest
load testagent1 harvest 1
spawnunit 4 3 4
spawnunit harvest-1
create 10
terrain 3
```

A second bare load reattaches the only unplaced row of that script. `load ... new` inserts the next ordinal. Two unplaced rows are status 4 `ambiguous`. `spawnunit` is action 20. The id on the wire is `caste.id` from a load or slots reply, not the ordinal and not the grid slot. `spawnunit <display_name>` opens the cursor on the player when that stored name matches one cached reply. Enter sends action 20 for that `caste.id` at the cursor cell. No match notes `spawnunit <display_name> unknown` and sends nothing. Two matches note `spawnunit <display_name> ambiguous` and send nothing. `spawnunit 4` and `spawnunit foo` stay bad commands. `create <number>` and `terrain <number>` open that same cursor. Enter on the line does not send. Enter on the cursor sends `PROTO_ACTION_CREATE` or `PROTO_ACTION_MODIFY_TERRAIN` for that cell. The number is the designation or the terrain id. A missing number, an extra token, or a leading zero is a bad command. A number that is not in the affordance row notes `create <number> unknown` or `terrain <number> unknown` and sends nothing.

## Behavior

- A game-master session only.
- Load, unload, and drop go to the agenthost on the GM admin frame. `kind` is 0. The host picks the lowest empty slot. The reply prints placement, routing id, and display name.
- `spawnunit` goes to the simulation as a world action. It does not go to the agenthost.
- The display-name table starts empty. Login does not fill it. `spawnunit harvest-1` notes `spawnunit harvest-1 unknown` until this session has seen that name on a status-0 load line or an occupied slots line. `slots worker1` stores the occupied names for that worker. `spawnunit 1 4 4` does not use the table and sends at once.
- `create` and `terrain` go to the simulation as view actions. They do not go to the agenthost.
- `desire` posts PROTO_VIEW_DESIRE on the player socket. It is not a host command.
- Load does not `ENTER`. The script starts with zero bodies.
- Unload drops that connection and keeps the `caste` row. It does not delete a unit. `drop` deletes the row. The simulation destroys units on `DESTROY`.
- The 129th load on one host is status 4 `grid-full`.

## Running parser

`parse_gm_line` accepts `slots <worker>`, `load <key> <script>`, `load <key> <script> <ordinal>`, `load <key> <script> new`, `unload <key> <caste_type>-<ordinal>`, and `drop <key> <caste_type>-<ordinal>`. `spawnunit <caste_id> <x> <y>` sends at once. `spawnunit <display_name>` uses the same display split, the last hyphen whose suffix is a decimal integer >= 1 with no leading zero, and resolves it from status-0 load lines and occupied slots lines. `create <number>` and `terrain <number>` are read before that parser. The number is a decimal integer >= 1 with no leading zero. A listed number opens the cursor. Anything else with that verb is a bad command, except a well-formed number missing from the row, which notes unknown. A fourth load token other than `new` or a decimal ordinal sends nothing. The old five-token `load <worker> <slot> <selector> <caste_id>` sends nothing.
