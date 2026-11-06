# Delta snapshots (client)

Companion to protocol `docs/architecture/deltas.md`.

## Rule

The client may ignore delta frames and always request a full snapshot.
The frame must still parse so an unexpected delta does not break the
session.

## Done

- The client still moves, harvests, deposits, and issues GM commands
  when deltas are present on the wire.
