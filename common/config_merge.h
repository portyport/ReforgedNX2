/* config_merge.h - two programs that share config.cfg: the launcher and the game it started (config_merge.c). */
#ifndef config_merge_h
#define config_merge_h

#include "common/shared.h"

/* mine, this program's whole config, with what another program changed in the file since this one last read or wrote it
 * (base): now is the file today. Freed with MemFree. */
string_t Config_Merge(cstring_t mine, cstring_t base, cstring_t now);

#endif
