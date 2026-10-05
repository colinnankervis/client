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
        Config file. Overrides the file in the home directory.

    --cache PATH
        Cache directory. Overrides the cache under the home directory.

    --log PATH
        Error log. Overrides the log under the home directory.
        - means stderr only, no file.

    --account ID
        Game account this process will log in as. Selects
        accounts/<id>/ before the prompt. Two launches can name two
        accounts. The server still accepts or rejects the login.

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
        required; --config, --cache, and --log override the pieces.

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

The current directory is not a config location. A launch from a
window manager has whatever cwd the script left. Relative paths in
the program's own files are a bug. Paths from the person are used as
given.

XDG_CONFIG_HOME, XDG_CACHE_HOME, and XDG_STATE_HOME are the other
layout: config under ~/.config, cache under ~/.cache, logs under
~/.local/state. This program does not follow that split. One
directory is easier to explain and to remove. The split inside it
is the part that matters. Shared cache stays deletable. An account
directory is not.


8. Config
---------

A missing config file is the compiled default. The program may write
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

    game: ready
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


14. The Door, when there is more than one game
----------------------------------------------

The lobby is a different program, in the LAMP repository. This note
calls it the Door, after the BBS: the caller logs in once, and a door
is a game reached after that, told who the caller is, not given the
password again.

A Door identity and a game account are not the same row. The Door
holds the person: the credential, the lockout, the list of games they
may enter. A game holds the player: the name in that world, the seat
the one-session rule applies to. One person may have two accounts in
one game, and an account in another game, and run a client for each.
The one-session rule stays on the game account. It does not move up
to the person. If it did, the second local copy could not log in.

The game never sees the password. The client authenticates to the
Door and receives a short-lived ticket. The game accepts that ticket
and maps it to game accounts owned by that person. Creating an
account is allowed by the ticket. It is not a second password store.
A password per game would make the Door a menu, and the lockout and
the reset would drift between games.

A person may hold more than one Door session. Two copies on one host
each take a ticket. They do not share a ticket file. Logout of one
must not end the other. A saved Door refresh, if one is kept, is per
process or per account entry, mode 0600, and is not the game session.

The directory grows one level when a second game exists. The flat
accounts/ path in this note is the one-game shape.

    ~/.game.d/games/<game-id>/config
        Settings for this game. Not a secret.

    ~/.game.d/games/<game-id>/accounts/<id>/
        Session and cache for one account in that game. Same rules
        as accounts/<id>/ above.

    ~/.game.d/cache/shared/<game-id>/
        Assets that are the same for every account of that game.

<game-id> is the game's stable id, one path component, same rule as
<id>. The host config and the error log stay where they are. The
log line gains the game id next to the account id.

This is not built. The Door owns the person. The game owns the
session. The client keeps their files apart.
