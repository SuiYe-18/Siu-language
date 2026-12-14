#ifndef SIU_MOD_WS_H
#define SIU_MOD_WS_H

#include <stdbool.h>
#include "stdlib.h"

/* WebSocket client lives in its own translation unit: MinGW's winhttp.h and
 * wininet.h cannot be included together. mod_net.c owns the registry rows and
 * calls these; the WinHTTP handles stay private to mod_ws.c. */
Status net_ws_connect(NativeCall *c);
Status net_ws_send(NativeCall *c);
Status net_ws_recv(NativeCall *c);
Status net_ws_close(NativeCall *c);
void   net_ws_conf(int timeout_ms, bool insecure);

#endif
