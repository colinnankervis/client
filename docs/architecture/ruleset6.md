# Ruleset 6 (client presentation)

## Viewport (Phase 1)
Live play shows the centered 9×9. Player body fixed at center, full intensity.

## Belief map (Phase 2)
Optional. Controlled by the per-account belief_map flag.
On connect, if the flag is set, issue system-channel load; report progress to stdout and errors to stderr before curses.
Cache only; never flushed.

Command PROTO_VIEW_MAP (key m, always available, not an affordance):
- blank screen,
- draw as much of the cache as the terminal allows,
- movement keys scroll,
- player body at true location,
- live 9×9 full intensity, all other cells dimmer,
- any non-scroll key exits.

Map is never rendered during normal play. Viewport-only (flag clear) remains fully supported.
