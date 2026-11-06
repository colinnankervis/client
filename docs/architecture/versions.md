# World-version and agent-version (client)

Companion to protocol `docs/architecture/versions.md`.

## Rule

The client may ignore `world_version` and `agent_version`.
The fields must still be present on the snapshot and RESULT so the
frame parses.

## Done

- The client still moves, harvests, deposits, and issues GM commands
  after the layout change.
