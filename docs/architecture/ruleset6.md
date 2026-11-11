# Ruleset 6 (client presentation)

Presentation contract lives in client/rulesets/ruleset6/.
Consumes the centered 9×9 viewport stream.
Maintains an in-memory belief-map copy (non-authoritative).
On connect issues system-channel belief-map request; reports progress to stdout and errors to stderr before curses starts.
Applies subsequent viewports and belief-map deltas to the in-memory copy.
Viewport keeps the player body fixed at center; live cells full intensity, remembered cells dimmer.
Never flushes to disk.
