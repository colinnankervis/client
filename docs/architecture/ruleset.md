Client ruleset presentation
===========================

The simulation contract stays in the protocol repository,
`rulesets/ruleset_contract.h`, and is described in that repository's
`docs/architecture/ruleset.md`. This note does not redefine
`struct sim_ruleset`. The client does not call `load`, `apply`, or
`legal_actions`. The ACTIONS frame is the list of ids this player
may send.

The UNIX program is the mechanism: the threads, the terminal, the
socket, and the view stream. A ruleset file is the policy for one
snapshot id: how that image is drawn, and which key becomes an
action id. The same shape separates mechanism from policy on the
server. Static linking is the path today. The export name is also
what a later `dlopen` would resolve.


Design
------

- Keep the simulation interface in protocol. A ruleset may include
  `rulesets/ruleset_contract.h`. The client does not define a second
  `struct sim_ruleset`.
- Keep the presentation interface in one header. `game/ruleset_contract.h`
  is that contract. A ruleset includes it. The framework does not
  define a second `struct ruleset_client`.
- Registration is data-driven and optional. The entry point is
  `client_rulesetN_export`. The framework calls that function for
  each library it linked. There is no constructor and no
  linker-only table. A build that does not link the library does
  not call the export, and that ruleset is absent.
- Hide private state. Drawing helpers stay static in the ruleset
  file. The framework calls `draw`, `map_key`, and `fits`. The
  ruleset does not include the terminal, the socket, or ncurses.
  The dependency arrow points from the ruleset to `game/ruleset_contract.h`
  and to protocol records (`proto_map_cell`, `proto_map_object`,
  and the action ids in `queue/queue.h`). A protocol header does
  not include a client ruleset.
- Version the contract. `CLIENT_RULESET_VERSION` is 1.
  `ruleset_client.version` carries that value. The framework
  refuses a different version. The version is the shape of this
  struct, not the snapshot's ruleset id.
- Each ruleset lives in its own static library. That library
  exports only its `client_rulesetN_export` function. ruleset5
  exports `client_ruleset5_export` and no other symbol.
  `game/ruleset5.h` declares that function and includes
  `game/ruleset_contract.h`. It does not define a second struct.

The snapshot carries a small id, not the name. 0 names no ruleset.
5 is ruleset5. An id with no linked presentation fails the view.
HELLO does not carry the id. The header also carries `sim_tick`.
A ruleset5 snapshot appends a name table after the objects.
`PROTO_VIEW_RESULT` is a separate frame. The framework reads both.
A ruleset file does not.


ruleset5
--------

`client_ruleset5_export` returns the presentation for snapshot id 5.
The picture is the 10 by 10 grid, with y 9 on the top row. The
cell's `material_id` is `terrain_id`. 1 is `~` (water), 2 is `.`
(coast), 3 is a space (plains),
4 is `:` (forest), and 5 is `^` (mountain). An entity covers the
terrain. Players are objects at or above `PROTO_PLAYER_OBJECT_BASE`.
They sort by `object_id`. The first twenty-six are `a` through `z`.
Any further player is `@`. The same set keeps the same letters. A deer
is `D`: the name table says `deer`, or the designation is 10. A
hall is `H`: the name is `hall`, or the designation is 20. A name
wins when it disagrees with the designation. Anything else is `?`.
`w`, `a`, `s`, and `d` map to W, A, S, and D. `h` maps to HARVEST
(9) and `g` maps to DEPOSIT (10). The command still uses x 0 and
y 0. Movement keeps target 1. Harvest and deposit put the one
published entity in `target_id`. Zero targets, or more than one,
send nothing. The library is `build/libruleset5.a`, built from
`game/ruleset5.c`.

The framework prints `sim_tick` on the top bar, keeps a result
block, keeps one cargo line, and keeps a fixed Affordances pane
to the right of the map. Each snapshot clears that pane and
draws this account's affordance set. That set follows the name
table: `proto_view_affords`, then each actor, each action, and
each `proto_afford_target`. W, D, S, and A are north, east,
south, and west. A published move is one line, `N -> (x,y)`.
A harvest target is `h <name> (x,y)`, and a deposit target is
`g <name> (x,y)`. The name is the table entry for that entity,
or the entity id when the table has none. An empty set reads
`none`. A movement key with no target in that set is not sent.
`h` and `g` are sent only when that action has exactly one
target. A result of `PROTO_RESULT_NOT_AFFORDED` reads
`not afforded`. A pipe prints the same words:
`tick`, the grid, `affordances`, `results`, and `cargo: empty`
or `cargo: holding`.
`PROTO_VIEW_RESULT` feeds the block. A move into water or mountain
is `rejected water` or `rejected mountain`, and the glyph stays
where the snapshot left it. Harvest success sets cargo to holding.
A deposit result of ok or empty clears it. The name table is
`proto_view_names` and then each `proto_view_name`, its bytes, and
pad to 4. A snapshot id other than 5 does not carry the name
table or the affordance sets. The view fails when that id has
no linked presentation.


Out of scope
------------

- Physics, time, and which ids are legal. Those stay on the server.
- A second copy of `struct sim_ruleset`.
