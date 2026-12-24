/* cl_replay.h — replay playback in the client: client/cl_replay.c plays a recording as if a server sent it,
 * client/cl_replay_bar.c draws the viewer's controls (docs/architecture/replays.md). */
#ifndef cl_replay_h
#define cl_replay_h

#include "../common/replay.h"

#define CL_REPLAY_BACK_MSEC 10000 // game ms; the viewer's "jump back" and "jump ahead" step
#define CL_REPLAY_NUM_SPEEDS 5    // entries of cl_replay_speeds: 0.5x, 1x, 2x, 4x, 8x
#define CL_REPLAY_NORMAL_SPEED 1  // index of 1x in cl_replay_speeds
#define CL_REPLAY_EXIT_MSEC 1000  // real ms the end holds before Single Player; 1.29.2: 1000-1120 at 1x and 4x (#845)

/* The playback state; written by cl_replay.c, read by the controls. Lives from CL_ReplayStart to CL_ReplayStop. */
typedef struct {
    replay_t rp;
    bool active, paused;
    bool seeking;                 /* records are being applied to reach a time: no sounds */
    uint32_t perspective;         /* rp.header.perspectives index shown */
    replayView_t view;            /* the player's fog or full vision */
    uint32_t time;                /* game time shown, rp.header.start .. start + duration */
    uint32_t half;                /* half milliseconds carried over at 0.5x */
    uint32_t cursor;              /* next rp.entries index Replay_Advance applies */
    uint32_t speed;               /* index into cl_replay_speeds */
    uint32_t held;                /* real ms the end has shown, to CL_REPLAY_EXIT_MSEC */
} clReplay_t;

extern clReplay_t cl_replay;
extern uint32_t const cl_replay_speeds[CL_REPLAY_NUM_SPEEDS]; /* speed in half steps: 1 = 0.5x .. 16 = 8x */

void CL_ReplayInit(void);
bool CL_ReplayStart(cstring_t path);
void CL_ReplayStop(void);
void CL_ReplayFrame(uint32_t msec);
void CL_ReplaySeek(uint32_t time);
bool CL_ReplaySetView(uint32_t perspective, replayView_t view);
uint32_t CL_ReplayEnd(void);
uint32_t CL_ReplayViewFlags(void);
uint32_t CL_ReplayList(cstring_t dir, string_t out, uint32_t out_size);
bool CL_ReplayReadHeader(cstring_t name, replayHeader_t *hdr);
static inline bool CL_ReplayActive(void) { return cl_replay.active; }

/* client/cl_replay_record.c: a guest records the game it plays on another machine; the parser calls the hooks. */
void CL_RecordMessage(sizeBuf_t const *msg);
void CL_RecordCommand(uint8_t cmd, uint32_t start);
void CL_RecordSnapshot(bool applied);
void CL_RecordMessageEnd(void);
void CL_RecordLoadingScreen(uint8_t const *data, uint32_t size);
void CL_RecordLobby(lobbyState_t const *lobby);
bool CL_RecordActive(void);
void CL_RecordStop(void);

/* client/cl_replay_bar.c */
union SDL_Event;
bool CL_ReplayInputEvent(union SDL_Event const *event);
void CL_ReplayDraw(void);

#endif
