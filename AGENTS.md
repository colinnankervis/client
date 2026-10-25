# Project instructions

- Clients only. A same-named type in protocol/ is the definition; this tree is an implementation.
- text/ and gui/ have no anchor yet. Do not invent one in a source file.

## Branch rules

- Work on `code` only. Stay on that branch. It is the source of truth for the programs and the notes. Update markdown there. Do not check out `main` or `docs`.
- `docs` is for the grok.com web UI. A discussion there may add a new context file. Bring that new file to `main`, then into `code`. Do not take any other change from `docs`.
- Overwrite `docs` from `main` after `code` is merged. Do not merge `docs` into `main` or `code`.
