# Project instructions

- Clients only. A same-named type in protocol/ is the definition; this tree is an implementation.
- The program is `client.c`. The test is `client_test.c`. The binary is `build/client`.
- text/ and gui/ have no anchor yet. Do not invent one in a source file.

## Branch rules

- Work on `code` only. Stay on that branch. It is the source of truth for the programs and the notes. Update markdown there. Do not check out `main` or `docs`.
- `docs` is the branch the Grok.com web UI pushes. A session may add markdown under `docs/architecture` there. `merge-to-main.sh docs` merges that branch into `main`. `merge-to-main.sh code` merges `code` into `main`. Then `sync-lanes.sh` brings `main` back into `code` and `docs`.
