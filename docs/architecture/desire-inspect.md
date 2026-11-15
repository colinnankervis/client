# Desire and inspect (client)

Companion to protocol desire-inspect.md.

## Send

The GM line posts a PROTO_VIEW_DESIRE on the player socket:

```
desire <to_actor_id> <compulsion> <token> <goal> [constraint ...]
```

`to_actor_id` is a decimal integer. A leading zero is refused. `0` is sent; message drops it. `compulsion` is `0`, `1`, or `2`. `token` is one word of 1..64 bytes. `goal` is one word. Each later word is one constraint symbol. `from_account` is the session account. A bad line notes `bad gm command` and sends nothing. A good line is queued and is not waited on.

## Render

An inbound PROTO_VIEW_INSPECT is a result-pane line. The form is `inspect <kind> <body>`, or `inspect <kind> <token> <body>` when the token length is not 0. A byte outside 0x20..0x7e is shown as `.`. The pane keeps 80 bytes. A length the walker rejects is consumed and the session stays up.

## What the client does not do

The client does not send inspect frames. The client does not
evaluate desires. Existing move, harvest, deposit, and GM
commands stay unchanged. The belief-map path stays unchanged.
