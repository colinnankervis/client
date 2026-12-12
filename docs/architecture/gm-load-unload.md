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
birth <caste_id> <designation> <x> <y>
birth <display_name> <designation>
spawn <number>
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
birth 4 40 3 4
birth harvest-1 40
spawn 50
create 10
terrain 3
```

A second bare load reattaches the only unplaced row of that script. `load ... new` inserts the next ordinal. Two unplaced rows are status 4 `ambiguous`. Birth is action 20. The id on the wire is `caste.id` from a load or slots reply, not the ordinal and not the grid slot. The designation is appended to the resume token. `birth <display_name> <designation>` opens the cursor on the player when that stored name matches one cached reply. Enter sends action 20 for that `caste.id` at the cursor cell. No match notes `birth <display_name> unknown` and sends nothing. Two matches note `birth <display_name> ambiguous` and sends nothing. `birth 4` and `birth foo` stay bad commands. The ruleset refuses designation 0. Any other designation is born and gets a mind. Death is a cursor key, the same shape as destroy. `create <number>` and `terrain <number>` open that same cursor. Enter on the line does not send. Enter on the cursor sends `PROTO_ACTION_CREATE` or `PROTO_ACTION_MODIFY_TERRAIN` for that cell. The number is the designation or the terrain id. A missing number, an extra token, or a leading zero is a bad command. Create accepts any number at least 1. A terrain number that is not in the affordance row notes `terrain <number> unknown` and sends nothing. `spawn <number>` opens that same cursor. Enter sends `PROTO_ACTION_SPAWN` with that kind as the target. Kind 50 is the deer. A missing number, an extra token, or a leading zero is a bad command and sends nothing.

## Behavior

- A game-master session only.
- Load, unload, and drop go to the agenthost on the GM admin frame. `kind` is 0. The host picks the lowest empty slot. The reply prints placement, routing id, and display name.
- `birth` goes to the simulation as a world action. It does not go to the agenthost.
- The display-name table starts empty. Login does not fill it. `birth harvest-1 40` notes `birth harvest-1 unknown` until this session has seen that name on a status-0 load line or an occupied slots line. `slots worker1` stores the occupied names for that worker. `birth 4 40 3 4` does not use the table and sends at once.
- `create`, `spawn`, and `terrain` go to the simulation as view actions. They do not go to the agenthost.
- `desire` posts PROTO_VIEW_DESIRE on the player socket. It is not a host command.
- Load does not `ENTER`. The script starts with zero bodies.
- Unload drops that connection and keeps the `caste` row. It does not delete a unit. `drop` deletes the row. Death unbinds a living unit. `DESTROY` removes the corpse.
- The 129th load on one host is status 4 `grid-full`.

## Running parser

`parse_gm_line` accepts `slots <worker>`, `load <key> <script>`, `load <key> <script> <ordinal>`, `load <key> <script> new`, `unload <key> <caste_type>-<ordinal>`, and `drop <key> <caste_type>-<ordinal>`. `birth <caste_id> <designation> <x> <y>` sends at once. `birth <display_name> <designation>` uses the same display split, the last hyphen whose suffix is a decimal integer >= 1 with no leading zero, and resolves it from status-0 load lines and occupied slots lines. The designation is `1..65535` with no leading zero. `spawn <number>`, `create <number>`, and `terrain <number>` are read before that parser. The number is a decimal integer >= 1 with no leading zero. Spawn and create accept any such number and do not look it up in the row. A terrain number in the row opens the cursor. A well-formed terrain number missing from the row notes unknown. Anything else with that verb is a bad command. A fourth load token other than `new` or a decimal ordinal sends nothing. The old five-token `load <worker> <slot> <selector> <caste_id>` sends nothing. `spawnunit` is not parsed.
