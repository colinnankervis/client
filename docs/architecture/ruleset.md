Client ruleset presentation
===========================

Clients get a **presentation**; agents get a **readout**. Both are the consumer’s perception of the ruleset. The simulation contract itself stays in the protocol repository.

The simulation contract stays in the protocol repository,
`rulesets/ruleset_contract.h`. The live server policy is
`ruleset/docs/architecture/ruleset6.md`. This note does not redefine
`struct sim_ruleset`. The client does not call `load`, `apply`, or
`legal_actions`. The ACTIONS frame is the list of ids this player
may send. The live presentation header is
`rulesets/ruleset6/ruleset_contract.h`. The Ruleset 5 header includes
that file and defines nothing of its own.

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
- Keep the presentation interface in one header. `rulesets/ruleset6/ruleset_contract.h`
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
  The dependency arrow points from the ruleset to `rulesets/ruleset6/ruleset_contract.h`
  and to protocol records (`proto_map6_cell`, `proto_map_object`,
  and the action ids in `queue/queue.h`). A protocol header does
  not include a client ruleset.
- Version the contract. `CLIENT_RULESET_VERSION` is 1.
  `ruleset_client.version` carries that value. The framework
  refuses a different version. The version is the shape of this
  struct, not the snapshot's ruleset id.
- Each ruleset lives in its own static library. That library
  exports only its `client_rulesetN_export` function. ruleset6
  exports `client_ruleset6_export`. ruleset5 exports
  `client_ruleset5_export`. Neither header defines a second struct.

The snapshot carries a small id, not the name. 0 names no ruleset.
6 is ruleset6. 5 is ruleset5. An id with no linked presentation fails the view.
HELLO does not carry the id. The header also carries `sim_tick`.
Each object record is 40 bytes. `agent_mark` 1 means that body
carries health, thirst, and hunger. The top bar reads those
three bytes from the player's own object and from no other.
A ruleset5 snapshot appends a name table after the objects, then
the affordance sets, then one cargo section. `PROTO_VIEW_RESULT`
is a separate frame. The framework reads both. A ruleset file
does not.


ruleset6
--------

`client_ruleset6_export` returns the presentation for snapshot id 6.
The picture is the centered 9×9. The player body stays at the center
and the map slides under it. Live cells are full intensity. On the belief-map view, a remembered
cell outside the live 9×9 is dim. That view is `ruleset6.md` in
this directory. Key names below are the same command ids. Glyphs for
terrain and for deer, meat, and hall are the same designations.

ruleset5
--------

`client_ruleset5_export` returns the presentation for snapshot id 5.
This is the old picture.
The picture is the 10 by 10 grid, with y 9 on the top row. The
row numbers and the column axis are not drawn. The
cell's `material_id` is `terrain_id`. The five types stay
distinct: 1 water, 2 coast, 3 plains, 4 forest, and 5 mountain.
Water draws `~`, coast draws `.`, plains draws `,`, forest
draws `;`, and mountain draws `^`. An entity covers the
terrain. An agent body is tested first. Its object id is
`PROTO_PLAYER_OBJECT_BASE` plus its actor id, and `agent_mark` is 1
with `actor_id` at or above `PROTO_AGENT_ACTOR_BASE`. The raw id is
that actor id minus the agent base. Raw 1 is `A` and raw 26 is `Z`.
Raw 0 or above 26 is `@`. A player is an object at or above
`PROTO_PLAYER_OBJECT_BASE` that is not an agent body. The account
id is that object id minus the base. Account 1 is `a` and account
26 is `z`. Any other account is `@`. The letter stays with the
account. A player letter covers that cell.
Designation 10 is `&`. Designation 20 is `#`. Designation 11 is
`{`. Anything else is `?`.
Command characters come from the key file. The names are the
protocol symbols. `QUIT` is the client's own key. The sample
`client.conf` binds `PROTO_ACTION_W` to `w` (north),
`PROTO_ACTION_A` to `a` (west),
`PROTO_ACTION_S` to `s` (south),
`PROTO_ACTION_D` to `d` (east), `PROTO_ACTION_HARVEST` to `h`,
and `PROTO_ACTION_DEPOSIT` to `b`. `QUIT` is `q`. The same
file also binds `PROTO_ACTION_KICK` to `k`, `PROTO_ACTION_DESTROY`
to `x`, `PROTO_ACTION_DEATH` to `y`, `PROTO_ACTION_PICKUP` to `g`,
and `PROTO_ACTION_DROP` to
`o`. `PROTO_ACTION_PAUSE` is `p` and `PROTO_ACTION_UNPAUSE` is
`u`. `PROTO_ACTION_TRACE_MODE` is `F1` and
`PROTO_ACTION_TRACE_TARGET` is `F2`. Those nine lines may be
omitted. `PROTO_ACTION_SCAN` is `i` in the sample and may be
omitted; an omitted scan name uses `i`. Create and terrain are
not keys. `SAY` is `ENTER`. It is the
client's own key, like `QUIT`, and it may be omitted. That key
edits a line on the bottom row. The `>` is drawn when that line
opens, and when trace or target is collecting digits. The `/`
key opens the same line with `/` already entered. Enter on
that open line sends `PROTO_VIEW_CHAT` for the current scope, or
only changes the scope when the line is a bare slash command.
A line that starts with `/` and is not `team`, `world`, or
`whisper` notes `unknown slash command` and sends nothing.
The GM key draws `:` on that row instead of `>`.
The result pane shows an incoming line as `name: text`. The top
bar uses the HELLO display name when the daemon sent one.
An example is `test2: haha`.
A value is one byte, or one of `UP`, `DOWN`, `LEFT`, `RIGHT`,
`ENTER`, and `F1` through `F12`. The match is exact. A byte and
a word cannot name two commands, and two words cannot either.
`ruleset5_map_key` matches bytes. A word is matched after the
escape sequence is read. Digit keys `1` through `8` select a
cargo line when that byte is not one of those keys. They are
not commands. `CURSOR_UP`, `CURSOR_DOWN`, `CURSOR_LEFT`, and
`CURSOR_RIGHT` are optional client names. The sample binds them
to `UP`, `DOWN`, `LEFT`, and `RIGHT`. A file that omits them
still maps those arrows to the cursor, unless the word is
already used. A cursor name can be a letter. That letter moves
the cursor and does not run an action or select cargo.
The highlight and the `(x,y)` on the status bar are drawn only
while a command is waiting for a cell. The cursor starts on the
player when that wait begins. A later wait starts there again.
Cursor keys do nothing until then. Movement, a harvest with one
target, and deposit still use x 0 and y 0. Movement keeps
target 1. Harvest puts the one published entity in `target_id`.
Deposit puts the selected cargo id in `target_id`. Harvest or
pickup with one target is sent on the key. With more than one
target the key waits, and Enter or the same key sends when the
cell is one of the targets. Deposit is sent when the set lists
that action with at least one target and the selected id is one
of those targets. Drop, kick, and destroy wait after the
command key. The first press does not send. Enter or the same
key sends the cursor cell. Kick and destroy use `target_id` 0.
Drop sends the selected cargo id with that cell. Pause and
unpause send `x` 0, `y` 0, and `target_id` 0, and do not raise
the highlight. Create and terrain are not keys. A game master
types `create <number>` or `terrain <number>` on the GM line.
Enter on that line does not send. It opens the cursor on the
player when the number is in that action's row. Enter then
sends the cursor cell. The number is the designation, 10 or
20, or the terrain id, 1 through 5. A number that is not in
the row notes `create <number> unknown` or
`terrain <number> unknown` and does not open the cursor. A
missing number, an extra token, or a leading zero is a bad
command. Trace and target wait for digits
and leave the highlight down. Enter sends `x` 0, `y` 0, and the
typed value. Trace accepts 0, 1, or 2. Target accepts a nonzero
id. A paused snapshot that still lists the action still sends.
Esc ends the wait when it is
not the start of an arrow or function sequence. A snapshot that
no longer offers the waiting action ends the wait.
The library is `build/libruleset5.a`, built from `rulesets/ruleset5/ruleset5.c`.

The framework prints `sim_tick` on the top bar. A snapshot with
`PROTO_VIEW_PAUSED` set adds `PAUSE` on that bar. A HELLO kind of
game master puts `GM` at the right edge. It keeps a result
block, keeps a fixed Affordances pane to the right of the map,
and keeps the cargo pane one column to the right of that.
Kick, destroy, create, terrain, trace, and target are a second
list, flush to the right edge of the curses screen, on the row
under the status bar. That list has no title. Pause and unpause
stay in the Affordances pane. A snapshot with `PROTO_VIEW_PAUSE_GM`
set draws those two words on the second list instead, after
trace and target. The pipe still prints the second list inside
the affordances block, and in that case pause and unpause follow
trace and target and precede pickup and drop.
Each snapshot clears the affordance pane and
draws this account's affordance set. That set follows the name
table: `proto_view_affords`, then each actor, each action, and
each `proto_afford_target`. W, D, S, and A are north, east,
south, and west. A published move is one line, `N -> (x,y)`.
A harvest target is the configured character, a space, the name,
and the cell. With the sample file that line is `h <name> (x,y)`.
The name is the table
entry for that entity, or the entity id when the table has none.
A deposit target uses the same shape. With the sample file it is
`j <cargo name> (x,y)`. The name comes from
the cargo array, or the decimal id when that id is absent. The
cell is the hall cell, for display. There can be more than one
deposit line. Kick and destroy are one word each. Trace and target are one
word each. With the sample file those lines are `F1 trace` and
`F2 target`. A result for those ids reads `trace` or `target`
and the result word. A create
line is the designation and a fixed name: `10 deer` or
`20 hall`. A terrain line is the terrain id and a fixed name:
`1 water`, `2 coast`, `3 plains`, `4 forest`, `5 mountain`.
An id with no fixed name is the number alone. These lines have
no key prefix. They do not use the object name table.
Pickup keeps the cell. Drop names the carried item. An empty set reads `none`. A movement key with no
target in that set is not sent. A result of
`PROTO_RESULT_NOT_AFFORDED` reads `not afforded`. A pipe prints
`tick`, the grid, `affordances`, `results`, and the cargo lines.
An empty pack is

    cargo:
    empty

A carried item is one line. `>` marks the selected line. The
other lines are indented two spaces. Kind, quantity, and id are
decimal:

    cargo:
    > meat kind 11 qty 1 id 1000
      hide kind 12 qty 1 id 1001

On the curses screen that pane starts one column past the
right edge of the Affordances pane, on the row under the status
bar. The heading is reverse video. It reads
`cargo: empty` when the pack is empty, `cargo: full` when every
slot is used, and `cargo:` when at least one slot is free. The
item lines under it are regular video.

`PROTO_VIEW_RESULT` feeds the block. `PROTO_VIEW_CHAT` is painted
in that same block, in the order the frames arrive. The line is
`name: text` using the display name on the chat frame. An empty
name shows the account id. An
example is `test2: haha`. A move into water or mountain
is `rejected water` or `rejected mountain`, and the glyph stays
where the snapshot left it. The next snapshot replaces the pack.
A result updates the result block and leaves the pack as that
snapshot published it. The name table is `proto_view_names` and
then each `proto_view_name`, its bytes, and pad to 4. The cargo
section follows the last affordance target: `proto_view_cargo`,
then each `proto_view_cargo_item`, its name bytes, and pad to 4.
It is present on a ruleset 6 snapshot and on a ruleset 5 snapshot.
Count 0 is the 16-byte header and no items. Both of those ids
carry the name table, the affordance sets, and the cargo section.
The view fails when an id has no linked presentation.


Out of scope
------------

- Physics, time, and which ids are legal. Those stay on the server.
- A second copy of `struct sim_ruleset`.
