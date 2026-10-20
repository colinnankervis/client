/* ruleset4 presentation. The same 10 by 10 grid and w, a, s, d
 * keys as ruleset3. This header declares the export. It does not
 * define a second struct. docs/architecture/ruleset.md.
 */

#ifndef GAME_RULESET4_H
#define GAME_RULESET4_H

#include "game/ruleset.h"

const struct ruleset_client *client_ruleset4_export(void);

#endif
