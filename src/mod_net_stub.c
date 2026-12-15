/* Linux baseline: WinINet/WinHTTP network module is not ported yet.
 * Keeping the symbol here lets stdlib.c link without pretending features exist. */
#include "stdlib.h"

size_t mod_net_entries(const NativeEntry **out) {
    if (out) *out = NULL;
    return 0;
}
