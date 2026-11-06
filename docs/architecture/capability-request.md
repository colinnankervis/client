# Capability-request (client)

Companion to protocol `docs/architecture/capability-request.md`.

## Rule

The client does not send capability-request packets. It continues to
send binary commands with a synthetic resume-token.

The frame must still parse if one arrives, so an unexpected packet
does not drop the session. The client may ignore the body.

## Done

- Client still moves, harvests, deposits, and issues GM commands.
