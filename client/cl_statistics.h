/* Optional usage statistics. Only the launcher writes consent. Events never take arbitrary text. */
#ifndef cl_statistics_h
#define cl_statistics_h

#include "common/common.h"

#define BZ_STATS_HOST "umami.saschb2b.com"
typedef enum { STATS_UNASKED, STATS_OFF, STATS_ON } statsChoice_t;
typedef enum {
    STATS_LAUNCHER, STATS_PLAY, STATS_EDITOR, STATS_GAME, STATS_LOCAL, STATS_REMOTE, STATS_REPLAY
} statsEvent_t;

statsChoice_t CL_StatisticsChoice(void);
bool CL_StatisticsSave(bool allow);
void CL_StatisticsEvent(statsEvent_t event);
void CL_StatisticsShutdown(void);

#endif
