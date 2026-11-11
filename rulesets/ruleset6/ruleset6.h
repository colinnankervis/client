/* ruleset6 presentation. A 9 by 9 viewport. The player body stays
 * at the center. Terrain and entity glyphs. Command characters
 * come from the client config. This header declares the export.
 * It does not define a second struct.
 */

#ifndef GAME_RULESET6_H
#define GAME_RULESET6_H

#include "ruleset_contract.h"

const struct ruleset_client *client_ruleset6_export(void);

#endif
