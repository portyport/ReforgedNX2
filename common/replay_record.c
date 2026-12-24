/*
 * replay_record.c — a recording in progress (replay.h, docs/architecture/replays.md): LastReplay.owr.part under
 * <home>/replays, its TICK, signon and configstring records, and closing it into LastReplay.owr with the copy
 * Automatically Save Replays keeps. The server's recorder (server/sv_replay.c) records every player of its game and a
 * guest's client (client/cl_replay_record.c) what the host sent it; both write these parts alike.
 */
#include <time.h>

#include "common.h"
#include "replay.h"

/* The lobby's rows for the replay list; a game started without a lobby (+map) lists none. */
void Replay_LobbyPlayers(replayHeader_t *hdr, lobbyState_t const *lobby) {
    if (!lobby->active) return;
    snprintf(hdr->map_name, sizeof(hdr->map_name), "%s", lobby->map_name);
    FOR_LOOP(i, MIN(lobby->slot_count, BZ_REPLAY_MAX_PLAYERS)) {
        lobbySlot_t const *slot = &lobby->slots[i];
        if (!slot->visible || (slot->type != LOBBY_SLOT_COMPUTER && !(slot->type == LOBBY_SLOT_HUMAN && slot->occupied)))
            continue;
        replayPlayer_t *pl = &hdr->players[hdr->num_players++];
        *pl = (replayPlayer_t){ .type = slot->type, .race = slot->race, .team = slot->team, .color = slot->color,
                                .map_player = slot->map_player };
        snprintf(pl->name, sizeof(pl->name), "%s", slot->name);
    }
}

/* Open LastReplay.owr.part with hdr, its version, protocol and date stamped here. False when it cannot be written;
 * the owner does not try again until the next game. */
bool Replay_Begin(replayRecording_t *rec, replayHeader_t const *hdr) {
    PATHSTR dir;
    FS_UserPath(BZ_REPLAY_DIR, dir, sizeof(dir));
    FS_CreateDirectoryPath(dir);
    /* A home folder too long for the file names is refused, not truncated into another file's name. */
    if (snprintf(rec->path, sizeof(rec->path), "%s/%s", dir, BZ_REPLAY_LAST) >= (int)sizeof(rec->path) ||
        snprintf(rec->part, sizeof(rec->part), "%s.part", rec->path) >= (int)sizeof(rec->part)) {
        fprintf(stderr, "Replay: %s is too long a folder for replays; this game is not recorded\n", dir);
        return false;
    }
    rec->header = *hdr;
    rec->header.version = BZ_REPLAY_VERSION, rec->header.protocol = BZ_PROTOCOL_VERSION;
    rec->header.date = (int64_t)time(NULL);
    if (!Replay_Create(&rec->writer, rec->part, &rec->header)) return false;
    if (!(hdr->flags & REPLAY_FLAG_GUEST)) Replay_StartOutput(&rec->writer);
    fprintf(stderr, "Replay: recording %s to %s\n", rec->header.map, rec->path);
    rec->ticked = false;
    SZ_Init(&rec->work, rec->work_buf, sizeof(rec->work_buf));
    return true;
}

/* A new server frame starts a TICK record; every record after it carries its game time. */
void Replay_Tick(replayRecording_t *rec, uint32_t time, uint32_t framenum) {
    if (rec->ticked && framenum == rec->tick_frame) return;
    uint32_t const tick[2] = { time, framenum };
    if (!rec->ticked) rec->header.start = time;
    rec->ticked = true, rec->tick_frame = framenum;
    rec->header.ticks++, rec->header.duration = time - rec->header.start;
    Replay_Write(&rec->writer, REPLAY_REC_TICK, 0, 0, tick, sizeof(tick));
}

/* Write the work buffer as one record and start it again. */
void Replay_WriteWork(replayRecording_t *rec, replayRecord_t type, uint32_t perspective) {
    if (rec->work.cursize) Replay_Write(&rec->writer, type, perspective, 0, rec->work.data, rec->work.cursize);
    SZ_Clear(&rec->work);
}

/* Every configstring, cut into records of BZ_REPLAY_CHUNK. The first record is `first`, the rest `rest`, so a begin
 * stays one BEGIN however large its table. */
void Replay_WriteConfigStrings(replayRecording_t *rec, replayRecord_t first, replayRecord_t rest, uint32_t perspective) {
    replayRecord_t type = first;
    FOR_LOOP(i, MAX_CONFIGSTRINGS) {
        cstring_t const value = rec->configstring(i);
        if (!*value) continue;
        if (rec->work.cursize + MSG_ConfigStringWireSize(i, value) > BZ_REPLAY_CHUNK)
            Replay_WriteWork(rec, type, perspective), type = rest;
        MSG_WriteConfigString(&rec->work, i, value);
    }
    Replay_WriteWork(rec, type, perspective);
}

/* The signon every perspective starts from, as a connecting client gets it: configstrings, the loading screen (a
 * client registers the map only under it; SV_SendLoadingScreen's chunks), then each entity's baseline. */
void Replay_WriteSignon(replayRecording_t *rec, sizeBuf_t const *loading, uint32_t num_entities) {
    entityState_t const empty = { 0 };
    Replay_WriteConfigStrings(rec, REPLAY_REC_SIGNON, REPLAY_REC_SIGNON, 0);
    if (!loading->cursize) fprintf(stderr, "Replay: no loading screen to record; a viewer cannot load this game\n");
    for (uint32_t pos = 0, size; pos < loading->cursize; pos += size) {
        size = MIN(loading->cursize - pos, BZ_REPLAY_CHUNK - BZ_LOADING_HEADER_SIZE);
        MSG_WriteByte(&rec->work, svc_loading_screen);
        MSG_WriteLong(&rec->work, (int)loading->cursize);
        MSG_WriteLong(&rec->work, (int)pos);
        MSG_WriteLong(&rec->work, (int)size);
        MSG_Write(&rec->work, loading->data + pos, size);
        Replay_WriteWork(rec, REPLAY_REC_SIGNON, 0);
    }
    FOR_LOOP(i, num_entities) {
        entityState_t const *base = rec->baseline(i);
        if (!base) continue;
        entityState_t numbered = *base;
        if (rec->work.cursize + 128 > BZ_REPLAY_CHUNK) Replay_WriteWork(rec, REPLAY_REC_SIGNON, 0);
        numbered.number = (int)i;
        MSG_WriteByte(&rec->work, svc_spawnbaseline);
        MSG_WriteDeltaEntity(&rec->work, &empty, &numbered, true);
    }
    Replay_WriteWork(rec, REPLAY_REC_SIGNON, 0);
}

/* Automatically Save Replays (sv_replay_autosave, Options' Gameplay page): a copy of the finished replay where 1.29.2
 * keeps one, Replay\Autosaved\Custom for a game on this computer and ...\Multiplayer for a network game, named
 * Replay_YYYY_MM_DD_HHMM by when it is saved, not when the game began (measured: games that began a minute earlier
 * were named by the minute they ended). */
static void Replay_Autosave(replayRecording_t const *rec, bool multiplayer) {
    time_t const date = time(NULL);
    char stamp[32], rel[64];
    PATHSTR dir, copy;
    if (!Cvar_Integer("sv_replay_autosave", 0)) return;
    strftime(stamp, sizeof(stamp), "Replay_%Y_%m_%d_%H%M", localtime(&date));
    snprintf(rel, sizeof(rel), "%s/Autosaved/%s", BZ_REPLAY_DIR, multiplayer ? "Multiplayer" : "Custom");
    FS_UserPath(rel, dir, sizeof(dir));
    if (!FS_CreateDirectoryPath(dir) ||
        snprintf(copy, sizeof(copy), "%s/%s%s", dir, stamp, BZ_REPLAY_EXTENSION) >= (int)sizeof(copy)) {
        fprintf(stderr, "Replay: no autosaved copy: cannot make %s or a file in it\n", dir);
        return;
    }
    if (Replay_Copy(rec->path, copy)) fprintf(stderr, "Replay: autosaved %s\n", copy);
}

/* Close the recording and make it LastReplay.owr, with its autosaved copy; true when it was saved. */
bool Replay_End(replayRecording_t *rec, bool multiplayer) {
    rec->header.flags |= REPLAY_FLAG_COMPLETE;
    if (!Replay_Close(&rec->writer, &rec->header)) {
        fprintf(stderr, "Replay: the replay of %s could not be written\n", rec->header.map);
        remove(rec->part);
        return false;
    }
    remove(rec->path); /* rename does not replace an existing file on Windows */
    if (rename(rec->part, rec->path)) {
        fprintf(stderr, "Replay: cannot rename %s to %s\n", rec->part, rec->path);
        return false;
    }
    fprintf(stderr, "Replay: saved %s (%u s)\n", rec->path, rec->header.duration / 1000);
    Replay_Autosave(rec, multiplayer);
    return true;
}
