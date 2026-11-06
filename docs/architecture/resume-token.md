# Resume-token (client)

Companion to protocol `docs/architecture/resume-token.md`.
Every command the curses client sends must carry a non-empty token.

## Synthetic token

The client has no sketch. Generate a synthetic token for each command:

- Format: `player:<seq>` where `<seq>` is a monotonic counter for the session,
  or any other printable ASCII string of length 1..64.
- Fill `proto_action.resume_token` and `token_len` before the COMMAND is sent.
- `token_len` 0 is illegal and will be rejected.

## Echo

The client may ignore the token echoed on RESULT or REJECT today.
The field must still be present so the frame parses.

## Done

- The client can still move, harvest, deposit, and issue GM commands.
- A command with a missing token is rejected by communication.
