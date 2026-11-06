# MAP6 (client)

Companion to protocol docs/architecture/map6.md.

## Merge

Same sparse local map and merge routine as the agent. A lone player is
the degenerate case of one publisher.

## Deltas

The client may still ignore deltas and request full. The new header
fields must parse.

## Cache

Private cache under the account directory. Loaded at login when
geometry matches. Flushed only when the server says flush=on.
