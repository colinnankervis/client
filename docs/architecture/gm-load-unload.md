# GM load / unload (client)

Post-Phase-1 GM-only commands. Companion to agent and protocol `gm-load-unload.md`.

## Syntax

```
unload <worker> <slot>
load <worker> <slot> <selector> <caste_id>
```

Example: `load worker1 0 testagent1 1`

## Behavior

- Available only to a game-master session.
- Sent on the normal client command path (or a small admin channel).
- Status reply is displayed to the GM.
- Unload causes the agent to LEAVE; it does not delete the MySQL row.
- Load causes the script to ENTER on success.

No message service and no simulation changes are required for these two commands.
