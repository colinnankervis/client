# Chat (client)

Scope is a single piece of client state. It changes only on a slash command.

- ENTER opens an empty `>` line.
- `/` opens that line with `/` already entered.
- `/<scope>` ENTER → set scope, send nothing.
- `/<scope> <message>` ENTER → set scope and send <message>.
- ENTER <message> ENTER → send <message> to the current scope.
- A line that starts with `/` and is not one of the scopes notes `unknown slash command` and sends nothing.

Scopes: `/team`, `/world`, `/whisper <display_name>`.
The scope starts as world. Say is not a scope.

The GM line is a separate prompt. Its mark is `:`.

`/whisper` takes the display name as its argument and sends that name. Communication writes the account.

Every outbound frame carries the sender's display name, the scope, and the text. A whisper also carries the target display name.
An incoming line is `name: text`, using the display name on the frame. An empty name shows the account id. The belief-map and viewport paths are unchanged.
