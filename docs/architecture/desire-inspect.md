# Desire and inspect (client)

Companion to protocol desire-inspect.md.

## Send

A new command (or a GM command) posts a PROTO_VIEW_DESIRE on the
player socket. The fields match the protocol layout. The client
does not wait for a reply in this cut.

## Render

An inbound PROTO_VIEW_INSPECT is rendered as a log line or a
simple pane. The kind and body are shown. The correlation token
is shown if present.

## What the client does not do

The client does not send inspect frames. The client does not
evaluate desires. Existing move, harvest, deposit, and GM
commands stay unchanged. The belief-map path stays unchanged.
