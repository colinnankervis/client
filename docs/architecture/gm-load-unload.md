# GM load / unload / slots (client)

Post-Phase-1 GM-only commands. Companion to agent and protocol `gm-load-unload.md`.

## Syntax

```
slots <worker>
unload <worker> <slot>
load <worker> <slot> <selector> <caste_id>
```

Examples:
```
slots worker1
load worker1 0 testagent1 1
```

## Behavior

- Available only to a game-master session.
- Sent on the normal client command path (or a small admin channel).
- `slots` prints one line per slot (slot, selector, `caste_id`, ready/not-ready).
- Status replies for load/unload are displayed to the GM.
- Unload causes the agent to LEAVE; it does not delete the MySQL row.
- Load causes the script to ENTER on success.

No message service and no simulation changes are required for these commands.
