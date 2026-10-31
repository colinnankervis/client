Client authentication
=====================

The client is not a browser. A browser cookie is a web session for
the board and the profile. It never crosses to a daemon, and this
program does not present it.

Login
-----

The client posts the username and password to the website over HTTP.
Plain HTTP is acceptable only on the lab. The path does not change
when that becomes HTTPS.

The client POSTs /games.php with the username and password, picks one
catalog id, then POSTs /join.php. The join body is the raw game key,
the host, and the port. The key was drawn with `random_bytes`. The
database holds only a fast hash. The client keeps the raw key in
memory.

Join
----

The client opens that host and port. This is not a browser redirect.
The first message is the login frame in the protocol repository:
the raw key, and nothing else. It is not a view HELLO. The client
does not send a database name and does not send a role. The port
selects the game.

The communication daemon hashes the key, matches the unexpired row,
and re-reads the role. A bad key, an expired row, or a failed
membership re-read closes the socket. There is no error body. On
success the daemon speaks first, with a view HELLO. The record
is 104 bytes. The client learns its account id from that record,
and a display name when `name_len` is 1 through 32 and the bytes
are a profile ident. An empty name leaves the typed username on
the top bar. `name_reserved` and `name_tail` must be 0, and bytes
past `name_len` must be 0. A game master or a player is accepted.
An agent kind or a family kind is refused. client-app.md stores the
session under that id.

Logout invalidates the active-player row. The website session can
still be alive. They are different secrets.

This file is the handoff. The view protocol is a separate document.
The website side is auth.md in the historian repository.
