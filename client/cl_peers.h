#ifndef cl_peers_h
#define cl_peers_h

#include "client.h"

/* What the other players show of their screens, and what this client tells of its own (client/cl_peers.c). */
void CL_ClearPeers(void);
bool CL_ParsePeers(sizeBuf_t *msg); /* false, with readcount untouched, for a section that is not whole */
void CL_AddPeers(void);             /* the structures and spell areas, into the frame's entities and decals */
void CL_MarkPeers(viewDef_t *view); /* the selections, onto the entities already in the view */
void CL_DrawPeers(void);
void CL_DrawPeersMinimap(void);
void CL_ReportPointer(void);
void CL_Peers_f(void); /* the console command `peers` of a scripted run */

#endif
