# Client delta apply

Follow-up to docs/architecture/deltas.md. The wire and the agent
apply path already exist. This step teaches the curses client to
apply a delta whose base matches, instead of always requesting full.

## Apply

- On a delta whose base_world_version equals the last applied
  snapshot's world_version, apply the ops (cell / object / afford /
  cargo replace, add, remove) onto the client's local arrays, then
  advance the stored world_version and agent_version and render.
  Object add and replace upsert the name trailer. Object remove drops
  that name. The action id list is rebuilt from afford rows that have
  a target.
- On a mismatch, do not patch. Send PROTO_VIEW_REQUEST_FULL and keep
  rendering the last consistent snapshot.
- A delta before the first full snapshot sends PROTO_VIEW_REQUEST_FULL
  and leaves the image empty.
- A failed op discards the scratch copy. Never render a half-updated view.

## Unchanged

- No new frame types.
- Command path (move, harvest, deposit, GM) is unchanged.
- Agent apply path is unchanged.

## Done

- A small delta (one move, one deer destroy) updates the rendered map.
- A delta with a stale base produces one request-full and does not tear the map.
- Existing command tests stay green.
