/* ruleset5 presentation. A 10 by 10 grid. Terrain and entity
 * glyphs. Command characters come from the client config. This header
 * declares the export. It does not define a second struct.
 * docs/architecture/ruleset.md.
 */

#ifndef GAME_RULESET5_H
#define GAME_RULESET5_H

#include "rulesets/ruleset5/ruleset_contract.h"

const struct ruleset_client *client_ruleset5_export(void);

#endif
