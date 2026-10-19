/* ruleset3 presentation. A 10 by 10 grid. The keys are w, a, s,
 * and d. This header declares the export. It does not define a
 * second struct. docs/architecture/ruleset.md.
 */

#ifndef GAME_RULESET3_H
#define GAME_RULESET3_H

#include "game/ruleset.h"

const struct ruleset_client *client_ruleset3_export(void);

#endif
