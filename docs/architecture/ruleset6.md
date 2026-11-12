# Ruleset 6 (client presentation)

Presentation contract lives in `client/rulesets/ruleset6/`.
Consumes the centered 9×9 viewport stream.
The viewport keeps the player body fixed at the center. Live cells are full intensity.

A belief-map copy is not built. When it exists it stays in memory, non-authoritative, and this client does not flush it. Remembered cells would draw dimmer. The system-channel belief-map request is that later phase.
