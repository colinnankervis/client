Simulation client
=================

This note describes the simulation client as a foreground UNIX
program. A person starts it from a shell, or a window manager starts
it from a script. It is not a daemon. It does not call setsid, does
not write a pid file, and does not install itself under OpenRC,
sysvinit, or systemd.

More than one copy may run. A second start is not an error. The
program does not take a lock to keep the second copy out.

A UNIX user is not a game account. The real job of the program is one
player's view of the simulation. The server allows an account one
login, from any host. The same UNIX user on one host may still run
two copies and log in as two different accounts. Those copies share
the home directory and must not share a session.

The program is a regular user. It does not expect root, and it does
not log to syslog or to a database. Its files live under one directory
in the user's home. The name of that directory is not fixed yet. This
note uses ~/.game.d.


1. Stay in the foreground
-------------------------

The process that main starts in is the process that exits. No fork to
detach, no second fork, no pid file, no supervise-daemon. A terminal
session shows the process until it exits. A window manager shows
nothing, which is why errors also go to a file.

Ctrl-C is SIGINT. Closing the terminal is SIGHUP. Both end the
process. They do not turn it into a daemon.

If the program later grows threads, the same rule as the engine
supervisor applies: block the interesting signals before creating
threads, and take them on one thread with sigwait. A client that is
still single-threaded can use a handler that only sets a flag. The
handler does not call malloc, printf, or a file writer.


2. The three streams
--------------------

File descriptors 0, 1, and 2 are stdin, stdout, and stderr. They are
not the same stream.

stdout is the product: a reply, a listing, a machine-readable line.
stderr is the conversation with the person: banner, prompt, warning,
error. A pipeline can capture stdout and still see the error.

At startup, if 0, 1, or 2 is closed, open /dev/null onto it. A
window-manager launch sometimes closes them. A later open must not
land on fd 1, or the next print writes into a file the program just
created.

isatty decides the shape of the run.

    stdin is a terminal
        Interactive. Print a prompt. Read a line. Repeat until EOF,
        quit, or a signal.

    stdin is a pipe or a file
        Batch. Read lines until EOF, run them, exit. No prompt.

    stdout is a pipe
        No banner on stdout. No color. No assumption about the width
        of a window. stdout is block-buffered when it is not a
        terminal, so flush a line a caller is waiting on.

    stderr is a terminal
        A short banner is allowed here. Color is allowed here, and
        only here, unless the person asked.

NO_COLOR, if set and not empty, turns color off even on a terminal.
The default is no color. A flag can force it on.

The prompt goes to stderr, and only when stdin is a terminal. That
keeps a redirected stdout clean. Do not change termios. Cooked mode
is the mode this program runs in. A later screen library would have
to save the attributes and restore them on the way out, including on
a signal. This program does not have that problem yet, and it should
not create it.


3. Exit status
--------------

0 is success. 2 is a usage error: unknown flag, missing argument,
--help is not a failure. 1 is any other failure: a bad config, a
missing home, a command that did not work.

Do not use 126, 127, or 128 and above. The shell uses those when it
cannot exec the program, or when a signal killed it.

--help and --version print to stdout and exit 0. A usage error prints
to stderr and exits 2. An interactive session does not exit 2 because
one typed command was unknown. It prints the error to stderr and
reads the next line. The exit status of a batch run is 1 if any
command failed, 0 if all of them ran.


4. Signals
----------

SIGINT interrupts the current wait and leaves the loop, or leaves the
program if no command is running. The terminal is still in cooked
mode, so there is nothing to restore. Exit 0 after a clean Ctrl-C
from the prompt. Exit 130 is what the shell reports if the signal
kills the process; a handler that exits on its own should exit 0
after finishing, or 128+SIGINT if a script needs to tell a signal
from a normal quit. Pick one and keep it. This program exits 0 on a
clean SIGINT from the prompt, and 130 if a command was in progress
when the signal arrived.

SIGTERM is the same clean path. Flush the error log, close the files,
exit 0.

SIGHUP means the terminal went away. Exit. Do not catch it in order
to keep running.

SIGPIPE is left at the default for a client. A pipe that closes
should end the write. A later socket mode can ignore it and treat
EPIPE as a lost peer. That is not this program yet.

SIGWINCH arrives when the terminal is resized. Ignore it until
something measures the window. A measurement is ioctl TIOCGWINSZ, not
a trust of COLUMNS, which a caller may have left stale.


5. Command line
---------------

Flags come from the command line, then the environment, then the
config file, then the compiled default. A flag wins over the
variable. The variable wins over the file.

Options come first. A bare -- ends them. Anything after that is an
operand, even if it starts with a dash. Unknown flags print a usage
line to stderr and exit 2. A missing argument to a flag does the same.

    --help
        Usage to stdout. Exit 0.

    --version
        One line to stdout. Exit 0.

    --config PATH
        Key file, including the file name. Required when present.
        A missing argument exits 2.

    --cache PATH
        Cache directory. Overrides the cache under the home directory.

    --log PATH
        Error log. Overrides the log under the home directory.
        - means stderr only, no file.

    --account ID
        Game account this process will log in as. Selects
        accounts/<id>/ before the prompt. Two launches can name two
        accounts. The server still accepts or rejects the login.

The key file is `--config`, otherwise `CLIENT_CONFIG` when that
variable is set and not empty, otherwise `./client.conf`. The
program opens that one path. A missing file prints
`cclient: cannot read config PATH` and exits 1. A file that does
not parse prints `cclient: bad config PATH` and exits 1. `--help`
and `--version` do not open it. A usage error exits 2 before
the file is opened.

The interactive program needs no flags. A command on the argument
list runs that command and exits, which is the script form. No
command and a terminal is the loop. No command and a pipe is the
loop without a prompt, until EOF.


6. Environment
--------------

HOME is required. It is how the program finds its directory. A
missing HOME is an error on stderr and exit 1. Do not guess / or
the current directory.

    GAME_HOME
        The directory this note calls ~/.game.d. An absolute path.
        Overrides the default of $HOME/.game.d. A flag is not
        required; --cache and --log override those pieces.

    PATH
        Left alone. The program does not search PATH for its config
        or its cache.

Nothing else is required. A window manager does not export the shell's
aliases, and it may export a short environment. The program has to
start from HOME and the flags.

Do not read a secret from an inherited variable and write it into the
log or the cache. A token belongs to one game account. It lives in
that account's directory, mode 0600, not in the shared config.


7. The home directory
---------------------

One directory holds the files. They are not the same kind, and the
account files are not the host files.

    ~/.game.d/config
        Host settings: paths, terminal preferences. A person edits
        this, or the program writes it. No account secret goes here.
        Two copies may read it. A copy writes it only for a setting
        that belongs to the UNIX user, not to a player.

    ~/.game.d/log/error.log
        Diagnostics for every copy. Append-only. Safe to truncate.
        Not config.

    ~/.game.d/cache/shared/
        Data that is the same for every account on this host. Safe
        to delete. Two copies may share it.

    ~/.game.d/accounts/<id>/
        One directory per game account. The session, and the cache
        of that account's view, live here. A second copy logged in
        as a different account uses a different <id> and does not
        open the first.

<id> is the account's stable id from the server, sanitized to a
single path component. No slash, no "..", no empty name. A display
name is not a path. Display names collide, and a name with a slash
would leave the directory.

Create the directory on first use, mode 0700. Create log, cache, and
an account directory the same way. A missing directory is not an
error from the person; the program makes it. A directory it cannot
create is an error on stderr and exit 1.

The key file is the exception. With no `--config` flag and no
`CLIENT_CONFIG` variable, the program reads `./client.conf`.
A launch from a window manager has whatever cwd the script left.
Relative paths in the program's own files are a bug. Paths from
the person are used as given.

XDG_CONFIG_HOME, XDG_CACHE_HOME, and XDG_STATE_HOME are the other
layout: config under ~/.config, cache under ~/.cache, logs under
~/.local/state. This program does not follow that split. One
directory is easier to explain and to remove. The split inside it
is the part that matters. Shared cache stays deletable. An account
directory is not.


8. Config
---------

The key file in section 5 is required. The host file below is
separate. A missing host file is the compiled default. The program may write
that default on first run. A config file that does not parse is an
error on stderr and exit 1. Do not start from a half-read file.

Write a config by writing a temporary file in the same directory,
fsync, and rename over the old name. A crash mid-write must leave
the previous file. Mode 0600. Do not follow a symlink for the
replace: write the temporary next to the final name, so the rename
lands in the same directory the person pointed at.

Comments and blank lines are allowed. Unknown keys are a warning on
stderr, not a fatal error, so a newer file can be read by an older
binary. A key this binary knows, with a value it cannot use, is
fatal.


9. The error log
----------------

Every error goes to stderr. The same line is appended to the log
file, if the file opened. A terminal user sees it. A window-manager
launch, which has nowhere to show stderr, still has the file.

Open the log with O_APPEND and O_CLOEXEC. Write one whole line per
error. O_APPEND keeps two copies from tearing a line on Linux when
the write is one write of less than PIPE_BUF. Do not hold the file
locked across the run. A second instance appends too.

A line is time, pid, account, and the message. Time is local,
ISO-8601, from the wall clock, because a person reads it. The pid
tells two copies apart. The account is "-" until login succeeds, and
the id after that. Do not log a token, a password, or the contents
of the config beyond the key that failed.

If the log cannot be opened, say so on stderr and continue. The
session is not over because the file did not open. --log - skips the
file on purpose.

Cap the file. When it passes a fixed size, rename it aside and open
a new one. One old file is enough. A client log that grows without
bound becomes the problem it was meant to record. Do not rotate on
a timer.


10. The cache
-------------

The cache is a performance copy. The program must still run if it is
empty, only slower, or with a fresh fetch. A cache entry is written
by the same temporary-and-rename rule, so a reader never sees a half
file.

Shared cache is data every account would fetch the same: a static
asset, a map tile that is not secret. Two copies may write the same
name there. The rename is the commit. Last rename wins. An advisory
lock on one file is fine while that file is being built. That lock
is not a lock on the program. The other copy waits for the file, or
skips it, and keeps running.

Account cache is that player's view. It lives under the account
directory. Another copy, logged in as another account, does not read
it and does not write it. Mixing the two is how one player's data
leaks into the other's session.

Cache files are mode 0600. The directory is 0700. A shared entry past
a size or an age can be removed. Removal of cache/shared is a
supported operation. Removal of an account directory is not a cache
wipe: it also removes the saved session.


11. Accounts, and more than one copy
------------------------------------

The server decides whether an account may log in. One account, one
session, whatever host the other session is on. The client does not
keep a lock to imitate that rule. A lock on this host cannot see a
login on another host, and a lock on the UNIX user would refuse a
second copy that is about to authenticate as a different account.
That second copy is allowed.

A copy authenticates as one account. It does not write a session
file, and it does not open that account's cache, until the server
has accepted the login. A rejection, including "already logged in",
is a line on stderr and a failed command. The files of the copy that
already holds the account are left alone. There is nothing local to
steal from a login that lives on another host.

There is no file named current-account. Two copies would race to
rename it, and the second login would look like a switch of the
first. The running process remembers the account it was accepted as.
A saved session lives at accounts/<id>/session, mode 0600, written
after acceptance, replaced by the temporary-and-rename rule. The
next start of that same account may offer the saved session. A start
of a different account does not read it.

--account ID selects the directory before the prompt, so two
launches from a script name two accounts without sharing a login
state. Without the flag, the terminal asks. The answer is still one
account for this process.

A listen socket, if one is added later, is named with the pid or
with the account id. One well-known socket path would make the second
copy fail, which is the daemon rule. This program is not a daemon.
The server is the single point for the account.


12. How it is started
---------------------

From a terminal, stderr is a terminal. Print the short banner to
stderr, then the prompt.

    cclient: ready
    home: /home/user/.game.d

From a pipe, there is no banner and no prompt. Read, run, exit. The
caller asked to capture stdout.

From a window manager, there may be no terminal at all. Do not wait
for a prompt that nobody can answer. If the script passed a command,
run it and exit. If it did not, print one line to stderr, which the
session may discard, write the same line to the log, and exit 1.
The script that launches the program is the place that opens a
terminal if the interactive loop is what was wanted.

The working directory is irrelevant. The home directory is absolute.
A .desktop file or a script does not need to cd first.

umask is the user's. Do not set it. The explicit modes on the home
directory, the config, and the log are enough.


13. What this program does not do
---------------------------------

It does not daemonize, write a pid file, take a singleton lock, or
log to syslog. It does not run as root. If the effective uid is 0,
print that to stderr and exit 1. A sudo launch would otherwise write
root-owned files into a home directory the person can no longer edit.

It does not decide that an account is already in the game. The server
does, for every host. A local lock is the wrong tool for that, and
it would also block a second account on this host.

It does not link a screen library or a window system. Cooked mode
and the three streams are the interface. A later X11 mode is a
different front end on the same config, log, and account directories.
It is not described here.

It does not install an init script. A window-manager script is a
user session, not a service.


14. More than one game
----------------------

The Door is not the login path. The client POSTs the website game
list, picks one catalog id, and POSTs /join.php. The port selects
the game. The session file stays accounts/<account_id>/session.


15. ruleset6 on the screen
--------------------------

The lab binary links ncurses for the play screen. A ruleset6
snapshot fills that screen with the belief map. The title bar
stays on the top row. Affordances and cargo are a left column.
Game-master lines stay flush right. Four result rows sit above
the prompt. Redirected stdout stays the text 9×9.

The top bar is the display name, then the team name in brackets
when the account frame carried one, then health, thirst, and hunger
when this account's own object has `agent_mark` 1, then the game
name, and `tick` plus the snapshot's `sim_tick`. A frame with no
team name leaves that bracket off. The pipe
transcript does not include the team name. The three
numbers are `H`, `T`, and `U` in that order, taken from that
object only. A mark of 0, or a missing object, leaves them off
the bar. The client does not change those bytes. The display
name is the HELLO name when `name_len` is 1 through 32 and the
bytes are a letter followed by letters, digits, or underscore.
Otherwise the bar keeps the typed username. The number stays on
the bar. A later snapshot replaces it when the generation is
newer. While a command is waiting for a cell, the bar also shows
that cell, and the map cell is drawn in reverse. The wait starts
on the player. A HELLO kind of game master puts `GM` at the right
edge of that bar. Kinds other than game master and player are
refused. The say line sends the HELLO display name when that
name is 1 to 20 letters or digits. A longer name, or a name
with an underscore, sends the typed username instead. The
account name stays in the logs.

The map is the ephemeral belief cache, drawn across the terminal with the
player on the center cell. team_map allocates the cache shell. `LEAF_GRID`
names the store and loads one slot per leaf. There is no
MAP_IMAGE. A generation-0 window is ignored
once a non-zero generation is known, and terrain 0 does not wipe a stored
terrain. A carried player is left out of the
object list. The window center is the holder, and that cell keeps
the holder's glyph. Cells in the live 9×9 are full
intensity. Every other cell is dim. The picture for a pipe is
still the centered 9×9 from `rulesets/ruleset6/ruleset6.c`. Row numbers
and the column axis are not drawn. Terrain comes
from `proto_map_cell.material_id`, which is `terrain_id` on this
ruleset. The five terrain types stay distinct: water, coast,
plains, forest, and mountain. Water draws `~`, coast draws `.`,
plains draws `,`, forest draws `;`, and mountain draws `^`.
Entities cover the terrain. The glyph is the designation.
Kind 30 draws a digit for a login account 1 through 9, using
the object id minus `PROTO_PLAYER_OBJECT_BASE`, and `P` for any
other kind 30. Kind 31 is `p`, 40 is `H`, 41 is `h`, 50 is `D`,
51 is `d`, 60 is `R`, 61 is `r`, 70 is `S`, 71 is `s`, 80 is `L`,
81 is `l`, 90 is `B`, 91 is `b`, 20 is `#`, 22 is `@`, and 11 is
`{`. Anything else is `?`. Two kind-30 bodies keep the first.
Among the living letters 40, 50, 60, 70, 80, and 90 the lowest
kind wins, and the same rule covers the corpse letters. A
kind-30 body covers a letter on the same cell. The name table after
the object list names positioned entities. Harvest uses the one
published harvest entity as the command argument `target_id`. Deposit uses the selected
cargo id. That field is `proto_action.target_id`. The simulation journal's `target_id` is the body the resource enters (`historian/docs/architecture/schema.md`). Movement still sends target 1.

On the left, under the title bar, a pane is titled Affordances.
It stops before the live 9×9.
Each snapshot clears that pane and draws it again from the
affordance sets that follow the name table. The sets kept are
this account's. W is north, D is east, S is south, and A is
west. Each published move is one line, `N -> (x,y)`. A harvest
target is the configured character, the name, and the cell. With
the sample file that is `h <name> (x,y)`, using the name table
or the entity id. A withdraw target is the next line, the same
shape, and the sample file binds it to `l`. The name is the
table entry. The cell is the holder's cell. A deposit target uses the cargo array or the
decimal id, at that hall or bag. With the sample file that is
`j <cargo name> (x,y)`. There can be more
than one deposit line. An empty set reads `none`. The pane is
advisory. A movement key whose action has no target in the
latest set is not sent. The harvest key sends when that action
has exactly one target. Attack is the same shape. The sample
bind is `f`. One neighbor sends that body's id. Several
neighbors arm the cursor. More than one harvest, attack, or
pickup target waits for a cell after the key. Enter, or the
same key, sends when the cell is one of the targets. Drop, kick, and destroy
wait the same way. The first press does not send. Create, spawn, and
terrain are not keys and are not listed in the pane. A game master types `create <number>`, `spawn <number>`, or
`terrain <number>` on the GM line. Enter on that line opens
the cursor on the player and sends nothing. Enter on the
cursor sends that cell. Spawn and create accept any number at least 1
and do not look it up in the action's row. A missing number, an extra token, or a leading zero is a bad command and sends nothing. Terrain opens the
cursor only when the number is in that row. Any other terrain
number notes `terrain <number> unknown` and sends nothing. The deposit key sends when the set lists
deposit with at least one target and the selected id is one of
them. The sample binds those keys to `h` and `j`. A bind may be
a byte or one of `UP`, `DOWN`, `LEFT`, `RIGHT`, `ENTER`, and
`F1` through `F12`. The sample's cursor names are `CURSOR_UP`
through `CURSOR_RIGHT`, bound to the arrow words. Digit keys `1`
through `8` select that cargo line when the byte is not a bound
key. They are not commands. The
result line is the outcome when a command is applied. A move the
server reports as not in the set reads `not afforded`.

Above the prompt, four rows hold command results. There is no
heading. Each `PROTO_VIEW_RESULT`
adds one line: the action, then the outcome. A move the server
rejected for water or mountain reads `rejected water` or
`rejected mountain`. The client does not step the glyph. The
next snapshot is what moves it. Admission `REJECT` is still the
`command refused` note on the bottom row, with no chevron. It is
not a line in this block. The `>` on that row is drawn while
say is open, or while trace or target is collecting digits.
The GM line draws `:` there instead. The `/` key opens the say
line with `/` already entered. The row
stays reserved when the mark is off.

Kick, destroy, death, scan, trace, and target leave that pane. Create, spawn, and terrain are not on it. On the curses
screen they are their own list, each line flush to the right edge,
starting on the row under the status bar. The list has no reverse
title. Pause and unpause stay in the Affordances pane unless the
snapshot sets `PROTO_VIEW_PAUSE_GM`, which puts those two words
on that list. Cargo stays in the left column. The pipe
still prints those lines inside `affordances`.

The curses cargo pane starts under the Affordances pane, in the
same left column, and stops above the result rows. Its heading is
reverse video. An empty pack titles that heading `cargo: empty`.
A full pack titles it `cargo: full`. A pack with at least one
free slot titles it `cargo:`. Item lines are regular video, in
snapshot order, and the pane grows by one row per carried item
so every slot can show. A short screen keeps the heading and
clips the highest indexes. An empty pack on the pipe is

    cargo:
    empty

A pack with items marks the selected line with `>` and indents
the others by two spaces. Kind, quantity, and id are decimal.
A name length of 0 prints the decimal id in the name position:

    cargo:
    > meat kind 11 qty 1 id 1000
      hide kind 12 qty 1 id 1001

The next snapshot replaces the pack, including the first snapshot
after login and after reconnect. A result updates the result
block and leaves the pack as that snapshot published it. A
missing cargo section fails the frame.

A pipe has no curses window. It prints the same words in order:
the tick line, the grid, `affordances`, each affordance line or
`none`, `results`, each result line, `cargo:`, and either
`empty` or one line per item.
