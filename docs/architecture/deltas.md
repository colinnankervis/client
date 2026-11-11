# Delta snapshots (client)

Companion to protocol `docs/architecture/deltas.md`.

## Rule

The client applies a delta whose base matches the held world version.
A delta with no held snapshot, a mismatched base, or a failed op asks
for a full snapshot and leaves the image unchanged. A generation that
is not newer is ignored.

## Done

- The client still moves, harvests, deposits, and issues GM commands
  when deltas are present on the wire.
