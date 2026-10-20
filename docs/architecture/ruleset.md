Client ruleset presentation
===========================

The simulation contract stays in the protocol repository,
`rulesets/ruleset1.h`, and is described in that repository's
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
  `rulesets/ruleset1.h`. The client does not define a second
  `struct sim_ruleset`.
- Keep the presentation interface in one header. `game/ruleset.h`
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
  The dependency arrow points from the ruleset to `game/ruleset.h`
  and to protocol records (`proto_map_cell`, `proto_map_object`,
  and the action ids in `queue/queue.h`). A protocol header does
  not include a client ruleset.
- Version the contract. `CLIENT_RULESET_VERSION` is 1.
  `ruleset_client.version` carries that value. The framework
  refuses a different version. The version is the shape of this
  struct, not the snapshot's ruleset id.
- Each ruleset lives in its own static library. That library
  exports only its `client_rulesetN_export` function. ruleset1
  exports `client_ruleset1_export` and no other symbol. ruleset3
  exports `client_ruleset3_export` and no other symbol. ruleset4
  exports `client_ruleset4_export` and no other symbol.
  `game/ruleset3.h` and `game/ruleset4.h` each declare their
  function and include `game/ruleset.h`. They do not define a
  second struct.

The snapshot carries a small id, not the name. 0 names no ruleset.
1 is ruleset1. 3 is ruleset3. 4 is ruleset4. HELLO does not carry
the id.


ruleset1
--------

`client_ruleset1_export` returns the presentation for snapshot id 1.
The picture is one row in wire order. `r` and `l` map to RIGHT and
LEFT. The library is `build/libruleset1.a`.


ruleset3
--------

`client_ruleset3_export` returns the presentation for snapshot id 3.
The picture is the 10 by 10 grid, with y 9 on the top row. `@` is
this body, `*` is another body, a digit is scenery, and an empty
cell shows its material id. `w`, `a`, `s`, and `d` map to W, A, S,
and D. The library is `build/libruleset3.a`, built from
`game/ruleset3.c`. `game/ruleset3_space.c` is the same grid with a
space for an empty cell. It is not linked.


ruleset4
--------

`client_ruleset4_export` returns the presentation for snapshot id 4.
The picture and the keys are the same as ruleset3: the 10 by 10
grid, and `w`, `a`, `s`, and `d`. The library is
`build/libruleset4.a`, built from `game/ruleset4.c`.


Out of scope
------------

- Physics, time, and which ids are legal. Those stay on the server.
- A second copy of `struct sim_ruleset`.
