# Chat (client)

Scope is a single piece of client state. It changes only on a slash command.

- `/<scope>` ENTER → set scope, send nothing.
- `/<scope> <message>` ENTER → set scope and send <message>.
- ENTER <message> ENTER → send <message> to the current scope.

Scopes: `/say`, `/team`, `/world`, `/whisper <display_name>`.

Every outbound frame is fully qualified (from_account, scope, target, text).
Incoming chat lines are displayed. The belief-map and viewport paths are unchanged.
