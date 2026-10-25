# client

For clients, text and gui

Lanes:

- `main` is the integration branch.
- `code` is the only working branch and the source of truth. Stay on it. Do not check out `main` or `docs`.
- `docs` is what the web UI reads. Overwrite it from `main`. A new file that exists only on `docs` can be added to `main` and then to `code`. Do not merge `docs` back.
