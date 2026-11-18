# Inspect request (client)

Companion to protocol inspect-request.md.

## GM verb

```
inspect <actor_id> <kind> <token>
```

- actor_id: decimal body id
- kind: 0 thought, 1 doctrine, 2 lineage, 3 status
- token: one word, 1..64 bytes

A bad line notes `bad gm command` and sends nothing. A good line
queues PROTO_VIEW_INSPECT_REQUEST and does not wait. from_account
is the player's account. It is not proto_gm_admin and not a
simulation action.

Existing desire, slots, load, unload, drop, birth, death, create,
and terrain stay unchanged.

## Render

An inbound PROTO_VIEW_INSPECT is already rendered. The token
echoes so the reply can be matched to the request.

## What the client does not do

The client does not send inspect frames. The client does not
evaluate the request. Belief-map path stays unchanged.
