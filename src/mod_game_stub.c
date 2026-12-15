/* Linux baseline: the Windows console/audio/game module is not ported yet.
 * Keeping the symbol here lets stdlib.c link without pretending features exist. */
#include "stdlib.h"

size_t mod_game_entries(const NativeEntry **out) {
    if (out) *out = NULL;
    return 0;
}
