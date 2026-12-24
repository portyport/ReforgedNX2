#ifndef net_h
#define net_h

#include "common/rle.h"

#define MAX_MSGLEN (256 * 1024) // bytes; largest netchan packet; over UDP it travels as NETCHAN_DATAGRAM_SIZE fragments

#define BZ_LOADING_HEADER_SIZE 13 // bytes; opcode and three 32-bit lengths; bounds loading-screen chunks

#define BZ_XSTR(x) BZ_STR(x)
#define BZ_STR(x) #x

#define PORT_SERVER 27910
#define PORT_SERVER_STRING BZ_XSTR(PORT_SERVER)
#define BZ_PROTOCOL_VERSION 88 // v88: svc_ground paints the ground a map's script changed.
                               // v87: rdflags hold RDF_CAMERA_LOCKED.
                               // v86: rdflags hold RDF_SCRIPT_MOUSE and RDF_NOCURSOR.
                               // v85: rdflags hold RDF_CAMERA_ABSOLUTE, a camera off the ground, and RDF_SCRIPT_KEYS.
                               // v84: svc_frames keeps a map script's own frames on the client and changes them singly.
                               // v83: playerState_t.viewlocal turns the camera where it stands.
                               // v82: the game datagram's BZ_GAME_DATAGRAM_PEERS section shows other players' pointers,
                               // plans and selections, from the BZ_INPUT_POINTER their clients send; a v81 client
                               // would count the flag as 4096 weather effects.
                               // v81: entityState_t.look_at names what a tower's head points at (#2900).
                               // v80: svc_sound_bus_gain can scale independent sound policy groups (#2656).
                               // v79: svc_minimap_ping can reset recall without drawing a marker (#2475).
                               // v78: entityState_t.flags can exempt models from the playable boundary tint (#2334).
                               // v77: svc_sound_control can seek a tagged start in source milliseconds (#2017).
                               // v76: tooltips may lead with UI_TOOLTIP_NEAR_SOURCE to anchor to the source (#2061).
                               // v75: tagged sound starts and reliable playback controls (#1961, #1962).
                               // v74: svc_sound_bus_gain carries a game-authored mixer bus gain (#1983).
                               // v73: every command-button hotkey goes as "quickcast", the game decides from the
                               // player's userinfo cl_quick_cast and CustomKeys.txt QuickCast (issue #2136); a v72
                               // game would quick cast every spell of a v73 client whose option is off.
                               // v71: uiLabel_t.flags may hold UILABEL_ELLIPSIS, a text wider than its frame cut with
                               // "..." (timer dialog titles); a v70 client would draw the whole text over the time.
                               // v70: TE_TEXT_TAG carries the tag's exact em after its font, which DRAW_REFERENCE_STEPS
                               // scales the reference glyph steps to (issue #1403); a v69 client would misread it.
                               // v69: uiLabel_t.flags may hold UILABEL_CLIP, a text cut pixel by pixel at its frame's
                               // edges (multiboard cells, issue #1345); a v68 client would drop the crossing letter.
                               // v68: entityState_t.flags EF_FRAME_CLOCK, a running animation the renderer advances
                               // between snapshots (issue #1317); a v67 client would draw it from 10 Hz samples.
                               // v67: lobby team LOBBY_TEAM_SHARED (254), a row that plays another row's map player
                               // on its seat (co-op campaign, issue #558); a v66 peer would read it as a team.
                               // v66: lobby_seat <team> moves a player within the map's forces, its own force to
                               // the next open slot (issue #1204); a v65 server would not know the command.
                               // v65: local replay chooser actions. v64 would forward them instead of editing local files.
                               // v64: chooser fetchCommand opens directory rows on double click. v63 edits them as files.
                               // v63: a terrain mask's cell on a tile's south-west corner holds that corner and its
                               // other cells the tile's read (WC3_IsBlightedAt, issue #1029); a v62 client read every
                               // cell as the corner nearest it;
                               // v62: uiEditBox_t.enterTarget and .enables, uiListBox_t.enables: a button Enter in an
                               // edit box clicks, and buttons enabled only while a box holds text or a list has a
                               // row selected (issue #843); a v61 client reads shorter edit and list buffers;
                               // v61: UILABEL_ICONS enables inline images. A v60 client consumes literal map text
                               // as image tags even on unmarked labels (#534).
                               // v60: UI_WINDOW_ESCAPE_BACK, a window whose Escape the client sends to the game as
                               // UI_WINDOW_ESCAPE_COMMAND (issue #966); a v59 client closes it;
                               // v59: uiTextArea_t.lineheight, a TEXTAREA's TextAreaLineHeight + TextAreaLineGap, fills
                               // the padding after its font (issue #965); a v58 client spaces those lines by the
                               // font's own advance;
                               // v58: uiTextArea_t carries the TEXTAREA's ControlBackdrop art (issue #929); a v57
                               // client reads the longer payload's first fields and draws no box behind the text;
                               // v57: uiLabel_t.flags may hold UILABEL_HIDE_OVERFLOW, a text not drawn when wider
                               // than its frame (issue #732); a v56 client draws it cut at both ends;
                               // v56: playerState_t.rdflags may hold RDF_NOMINIMAPFOG, a minimap without fog under a
                               // fogged world view (issue #761); a v55 client fogs its minimap there;
                               // v55: a tooltip's text may hold UI_TOOLTIP_DETAIL_BEGIN and _END around the detail
                               // the client hides while cl_enhanced_tooltips is 0 (issue #561); a v54 client draws
                               // the two bytes as boxes and always shows the detail;
                               // v54: clc_user_text, a player's own CustomKeys.txt sent before begin (issue #724);
                               // a v53 server would stop at the message;
                               // v53: svc_minimap_ping's flags may hold MINIMAP_PING_ALERT, and the signal's carry
                               // MINIMAP_PING_EXTRA_EFFECTS (issue #749); a v52 client opens both as plain pings;
                               // v52: svc_save_offer, and a multiplayer save's bytes fetched with "getsave" and
                               // sent as BZ_SAVEXFER_TAG pieces (issue #554); a v51 client would stop at the message;
                               // v51: TE_FLOATING_TEXT's two velocities are a share of the viewport's height per
                               // second, the data's own *TextVelocity (issue #591); a v50 client reads them as
                               // pixels and the text barely moves;
                               // v50: a slot's picks may hold LOBBY_PICK_SEAT, and its lobby_pick of another team then
                               // moves the player to an open slot of it (custom forces, issue #634); a v49 guest
                               // would leave its team button disabled;
                               // v49: a window's flags may hold UI_WINDOW_REFRESH, which updates the open window and
                               // never opens one (a multiplayer pause's menus, issue #554); a v48 client would open it;
                               // v48: the chat box has a prompt frame per line editor (UI_STAT_CLIENT_MESSAGE_TEXT,
                               // value 0 or 1) and messagemode2 sends say_all (issue #571); a v47 client would draw
                               // both prompts at once and its host would not know say_all;
                               // v47: a slot's team byte may be LOBBY_TEAM_OBSERVER and its picks LOBBY_PICK_OBSERVE,
                               // the observer and referee slots (issue #556); a v46 peer would read team 255;
                               // v46: svc_lobby_setup carries the team count ([byte teams] after the countdown) and
                               // each slot's picks byte, and a guest sets its own slot with lobby_pick (issue #572);
                               // v45: svc_lobby_setup carries the host's game options ([long options] after the
                               // speed: Warcraft III's Advanced Options as 1.29.2's map flags), so every guest's lobby
                               // and the game play them; a v44 peer would read the options as slot bytes.
                               // v44: svc_lobby_setup carries the start countdown ([byte starting] [byte countdown]
                               // after the revision), so the server runs retail's 5..1 count for every guest;
                               // v43: uiLabel_t.flags' high byte is the most lines a text draws (UILABEL_MAX_LINES,
                               // the loading text's twelve); a v42 peer would draw all of a long loading text.
                               // v42: UIFLAG_TEAM_COLOR text frames carry a team colour index in color.r that the
                               // viewer's palette (r_player_colors) resolves, where the game baked in its own RGB;
                               // a v41 client would draw such a name nearly black. v41: uiLabel_t's tail word is
                               // UILABEL_* flags, not padding: UILABEL_CUT_AT_WRAP cuts a leaderboard label where it
                               // would wrap; a v40 peer would wrap it instead.
                               // v40: uiLabel_t's alignment bitfields are uint8_t, so a Windows build sends the Unix
                               // label image (font at byte 6, not 8) and Linux-Windows LAN games draw text (#461).
                               // v39: MAX_SOUNDS 1024 -> 4096 moves every configstring index from CS_IMAGES on.
                               // v38: sequenced UDP (NA_IP) and online P2P (NA_EOS) payloads use raw-deflate
                               // compression when smaller (NETCHAN_COMPRESSED_BIT / ONLINE_SIZE_COMPRESSED_BIT), and
                               // entityState_t deltas encode origin, angle and frame as compact bit-exact field
                               // deltas, cutting LAN and online traffic by over half
                               // (v37: a snapshot lists every entity new to it, even one unchanged since its baseline,
                               // and the client starts every full snapshot empty, so a unit the server never sends a
                               // player (invisible to it) is no longer drawn from its baseline; a v37 client would drop
                               // the unchanged entities a v36 server leaves unlisted;
                               // v36: entityState_t.sound_damp carries a looping sound's authored volume, so day/night
                               // ambience and doodad loops play at their row's level instead of full scale;
                               // v35: uiLabel_t carries a line advance and a text shadow, and UIFLAG_CLIP_CHILDREN
                               // cuts child text, so game messages stack, fade and shade as retail's;
                               // v34: the game's minimap contact variant 2 is a creep camp, no longer a building;
                               // v33: player stats are 32-bit on the wire, so resource counters pass 65535;
                               // v32: 28 player numbers (1.29's 24 players, neutrals at 24-27, a client each), so
                               // player configstrings, lobby slots and UI stat rows moved; v31: svc_lobby_setup
                               // slots carry an AI difficulty and a handicap byte; v30: entity
                               // numbers up to 32767 and svc_sound's entity as a whole short plus a channel byte; v29
                               // LAN rejoin: svc_rejoin, the "rejoin" userinfo key and the client_reject reply)


typedef struct entityState_s entityState_t;

typedef enum {
    NA_LOOPBACK,
    NA_BROADCAST,
    NA_IP,
    NA_EOS,
    NA_IPX,
    NA_BROADCAST_IPX
} netadrtype_t;

typedef enum {
    NS_CLIENT, NS_SERVER
} NETSOURCE;

typedef struct sizeBuf_s {
    uint8_t *data;
    uint32_t maxsize;
    uint32_t cursize;
    uint32_t readcount;
    bool overflowed;
} sizeBuf_t;

typedef struct {
    netadrtype_t type;
    uint8_t ip[4];
    uint8_t ipx[10];
    unsigned short port;        // stored in network byte order
    char peer[33];              // EOS Product User ID, lowercase hex; never an IP alias
} netadr_t;

#define NETCHAN_HEADER_SIZE 8 // bytes; sequence word then acknowledge word, on sequenced (NA_IP) packets only
#define NETCHAN_RELIABLE_BIT (1u << 31) // sequence word: carries the reliable message; acknowledge word: its parity
#define NETCHAN_FRAGMENT_BIT (1u << 30) // sequence word: this datagram is one fragment of a larger packet
#define NETCHAN_COMPRESSED_BIT (1u << 29) // sequence word: payload after the header is raw-deflate compressed
#define NETCHAN_SEQUENCE_MASK (NETCHAN_COMPRESSED_BIT - 1) // 29 bits; sequence counter below the three flag bits
#define NETCHAN_COMPRESS_MIN 64 // bytes; skip deflate on tiny payloads that rarely shrink
#define NETCHAN_DATAGRAM_SIZE 1400 // bytes of UDP payload; a 1500-byte MTU holds it with IP/UDP headers, unsplit
#define NETCHAN_FRAGMENT_HEADER_SIZE 16 // bytes; the netchan header, then u32 offset and u32 size of the whole payload
#define NETCHAN_FRAGMENT_SIZE (NETCHAN_DATAGRAM_SIZE - NETCHAN_FRAGMENT_HEADER_SIZE) // bytes of payload per fragment
#define NETCHAN_MAX_FRAGMENTS (MAX_MSGLEN / NETCHAN_FRAGMENT_SIZE + 1) // fragments of the largest packet
#define NETCHAN_RELIABLE_MAX (144 * 1024) // bytes; one reliable message in flight plus one being built. A guest's begin
                                          // holds its CustomKeys.txt (BZ_USER_TEXT_MAX, 128 KiB), the host's answer the
                                          // whole HUD; 16 KiB fitted neither, so both went out once

/* Quake 2 netchan. message is the unreliable stream (frames, sounds, layouts): sent once, never resent. reliable
 * is the reliable stream (live configstrings, a client's "nodelta", and on NA_IP everything a start waits for,
 * Netchan_MessageToReliable): resent until the peer acknowledges it. Only NA_IP is sequenced; loopback and EOS (reliable-ordered) deliver every packet in order, so they carry no header and
 * the reliable stream rides in front of the message, or in its own packet just before it when both do not fit.
 * A sequenced packet larger than NETCHAN_DATAGRAM_SIZE goes as fragments, as in Quake 3. The receiver gathers them in
 * `fragments` and passes the packet on only once every fragment is in, so a lost fragment loses that packet. */
struct netchan {
    netadr_t remote_address;    // where packets are sent/expected from
    sizeBuf_t message;
    uint8_t message_buf[MAX_MSGLEN];
    sizeBuf_t reliable;         // lazily initialised by Netchan_Reliable
    uint8_t reliable_buf[NETCHAN_RELIABLE_MAX];
    uint8_t inflight_buf[NETCHAN_RELIABLE_MAX];
    uint32_t inflight_length;
    uint32_t outgoing_sequence, incoming_sequence, incoming_acknowledged;
    uint32_t restart_sequence;  // outgoing_sequence when Netchan_Restart took over the address; 0 for a new channel
    uint32_t restart_incoming;  // the peer's last packet of the session before that restart; 0 for a new channel
    bool peer_behind;           // a packet came from a peer that has not restarted: it missed the restart's notice
    uint32_t last_reliable_sequence;
    uint32_t unreliable_sequence; // the last packet that carried the unreliable message
    uint32_t dropped;           // packets lost between the last two accepted packets
    uint8_t reliable_sequence, incoming_reliable_sequence, incoming_reliable_acknowledged; // alternating 0/1 bits
    bool ack_owed;              // the last accepted packet carried data the peer is waiting to hear acknowledged
    /* Optional observer of what the peer receives (the server's replay recorder, server/sv_replay.c): called by
     * Netchan_BuildPacket with each reliable message the first time it goes out and with each unreliable message, in
     * the order the peer parses them. Resends are not repeated. NULL for none. */
    void (*tap)(struct netchan *chan, uint8_t const *data, uint32_t size, bool reliable);
    struct {                    // the fragmented packet being received; a fragment of a newer packet replaces it
        uint32_t sequence, total, received; // its sequence, payload size and payload bytes collected so far
        uint32_t have[(NETCHAN_MAX_FRAGMENTS + 31) / 32]; // one bit per fragment already in, so duplicates don't count
        uint8_t buf[MAX_MSGLEN];
    } fragments;
};

// Initialise loopback state. UDP sockets are opened lazily by NET_Config().
void NET_Init(void);
void NET_Config(bool multiplayer);
void NET_ConfigSource(NETSOURCE netsrc, bool open);
bool NET_IsConfigured(NETSOURCE netsrc);
void NET_Shutdown(void);

// Parse "host", "host:port" or "eos:<ProductUserId>" into a netadr_t. default_port is used
// when no port is present in the string.  Returns true on success.
bool NET_StringToAdr(cstring_t s, unsigned short default_port, netadr_t *adr);
cstring_t NET_AdrToString(netadr_t const *adr);
bool NET_CompareAdr(netadr_t const *a, netadr_t const *b);

/* One of this computer's IPv4 networks (net_interfaces.c), both addresses in network byte order. */
typedef struct {
    uint32_t addr, broadcast;
} netInterface_t;
#define NET_MAX_INTERFACES 128 // networks; a PC with VPNs, virtual machines and containers passes the former 16
void NET_WatchInterfaces(uint32_t msec);
/* This computer's addresses where a LAN search finds its game, as "a, b"; "" without a network. Returns a serial that
 * changes with the networks, 0 where the platform does not tell them. out may be NULL. */
uint32_t NET_LocalAddresses(string_t out, uint32_t size);
uint32_t NET_BroadcastTargets(uint32_t *out, uint32_t max);
/* Tests stand in for the system's networks; NULL restores them. Either forgets what was read. */
void NET_SetInterfaceHook(uint32_t (*hook)(netInterface_t *out, uint32_t max));
/* Append one IPv4 broadcast address (network byte order) to a deduplicated list, skipping zero and loopback. */
uint32_t NET_AddBroadcastAddr(uint32_t *out, uint32_t count, uint32_t max, uint32_t addr_be);

// Send a packet.  Routes to the loopback buffer (NA_LOOPBACK) or the
// UDP socket (NA_IP / NA_BROADCAST) or EOS P2P (NA_EOS), based on to.type.
// False when the transport refused the packet (it logs why); a test packet hook always takes it.
bool NET_SendPacket(NETSOURCE netsrc, int length, void const *data, netadr_t to);

// Receive one packet.  Checks the loopback buffer first, then the UDP
// socket.  Fills *from with the sender's address.  Returns packet size
// (> 0) on success, 0 when no packet is available.
int NET_GetPacket(NETSOURCE netsrc, netadr_t *from, sizeBuf_t *msg);
int NET_GetLoopPacket(NETSOURCE netsrc, netadr_t *from, sizeBuf_t *msg);
void NET_ClearLoopPackets(NETSOURCE netsrc);

uint32_t Netchan_Transmit(NETSOURCE netsrc, struct netchan *netchan); // bytes sent, headers included
// Tests divert every outgoing packet (any address type) into a simulated link; NULL restores real routing.
void NET_SetPacketHook(void (*hook)(NETSOURCE netsrc, int length, void const *data, netadr_t to));
uint32_t Netchan_BuildPacket(struct netchan *netchan, uint8_t *out, uint32_t out_size);
uint32_t Net_DeflatePayload(uint8_t const *src, uint32_t length, uint8_t *dst, uint32_t capacity);
int Net_InflatePayload(uint8_t const *src, uint32_t comp_len, uint8_t *dst, uint32_t capacity);
sizeBuf_t *Netchan_Reliable(struct netchan *netchan);
bool Netchan_MessageToReliable(struct netchan *netchan);
bool Netchan_IsSequenced(struct netchan const *netchan);
void Netchan_Reset(struct netchan *netchan);
void Netchan_Restart(struct netchan *netchan, uint32_t sequence, uint32_t incoming);
bool Netchan_Process(struct netchan *netchan, sizeBuf_t *msg); // false: stale, duplicate or malformed; drop it
void Netchan_OutOfBand(NETSOURCE netsrc, netadr_t adr, uint32_t length, uint8_t *data);

/* LAN map transfer, connectionless like the original game's map download (docs/architecture/network.md):
 * a joiner without the lobby map asks "getmap <protocol> <offset>"; the host answers with up to BZ_MAPXFER_BURST
 * packets of BZ_MAPXFER_TAG, then u32 file size, u32 CRC-32, u32 offset, u16 length (little-endian) and the bytes.
 * The host reads each burst from disk and the joiner writes each piece to disk, so neither holds the map in memory.
 * The joiner then confirms with the reliable command "mapready <crc> <path>"; the host starts only when all have.
 * BZ_MAPXFER_MAX_SIZE is a sanity bound, not a limit on maps, which reach a few hundred MB; the map browser uses it
 * too. It was 128 MiB while both sides held the whole map in memory, which refused a 177 MB map. */
#define BZ_MAPXFER_TAG      "mapdata\n"
#define BZ_MAPXFER_TAG_SIZE 8
#define BZ_MAPXFER_HEADER   (BZ_MAPXFER_TAG_SIZE + 14)
#define BZ_MAPXFER_CHUNK    1200                 // bytes per packet; header included it stays under a 1400-byte LAN MTU
#define BZ_MAPXFER_BURST    32                   // packets per request (about 38 KiB per round trip)
#define BZ_MAPXFER_MAX_SIZE 0x7fffffffu          // bytes; 2 GiB - 1: larger is garbage; offsets fit Windows' long
#define BZ_MAPXFER_RETRY    250                  // ms without a new piece before a UDP joiner asks again (a loss)
/* An Internet game (NA_EOS) carries the same datagrams over EOS P2P, which is reliable and ordered but takes packets
 * of at most 1170 bytes (1158 after online_packet.c's fragment header). Its pieces fit one packet whole, its window is
 * larger (nothing is lost, and a relay's round trip is long), and only a long silence is worth asking again: each
 * re-ask makes the host send the window again behind the one still in the P2P queue. */
#define BZ_MAPXFER_CHUNK_EOS  1132                        // bytes per piece; 4 + 22 header + 1132 = 1158, one packet
#define BZ_MAPXFER_WINDOW_EOS (128 * BZ_MAPXFER_CHUNK_EOS) // bytes per request (about 142 KiB per round trip)
#define BZ_MAPXFER_RETRY_EOS  3000                        // ms without a new piece before an EOS guest asks again
/* Map-transfer pacing of one transport: bytes per piece, bytes per request and ms of silence before a re-ask. The
 * host (sv_lan.c) and the joiner (cl_mapxfer.c) both take it from the joiner's address type, so they agree on it. */
typedef struct { uint32_t chunk, window, retry; } mapXferPace_t;
static inline mapXferPace_t NET_MapXferPace(netadrtype_t type) {
    return type == NA_EOS ? (mapXferPace_t){ BZ_MAPXFER_CHUNK_EOS, BZ_MAPXFER_WINDOW_EOS, BZ_MAPXFER_RETRY_EOS }
                          : (mapXferPace_t){ BZ_MAPXFER_CHUNK, BZ_MAPXFER_BURST * BZ_MAPXFER_CHUNK, BZ_MAPXFER_RETRY };
}
/* A stored file the host sends one client (a multiplayer save, docs/games/warcraft-3/multiplayer-save-load.md): the
 * reliable svc_save_offer names it, the client asks "getsave <protocol> <offset>" and the host answers with pieces of
 * the map transfer's shape under this tag, paced the same; "saveready <crc>" then lets the host forget it. */
#define BZ_SAVEXFER_TAG "savedata"
void Netchan_OutOfBandPrint(NETSOURCE netsrc, netadr_t adr, cstring_t format, ...);

/* LAN rejoin (docs/architecture/network.md, "LAN rejoin"). A remote player gets svc_rejoin when it begins; a connect
 * whose userinfo carries "\\game\\<id>\\rejoin\\<token>" and the same name takes that slot back mid-game. A refused
 * connect is answered "client_reject <protocol> <attempt>\n<reason>". */
#define BZ_REJOIN_MINUTES 10 // minutes; sv_rejoin_minutes default; long enough to restart the game or reboot a PC
#define BZ_REJOIN_KEEP    8  // games the client remembers a token for in <home>/rejoin.txt

/* A run of entity states in number order inside a ring (the server's svs.client_entities) or a plain array (size =
 * count, first = 0): one snapshot's entities for MSG_WritePacketEntities. */
typedef struct {
    entityState_t const *ring;
    uint32_t size, first, count;
} entityList_t;

/* What MSG_WritePacketEntities writes: the snapshot `to` as a delta from `from` (count 0 for a full snapshot), new
 * entities against `baseline` (NULL: an empty state). The server and a guest's replay recorder fill it. */
typedef struct {
    entityList_t from, to;
    entityState_t const *(*baseline)(uint32_t number);
    int debug;          /* sv_debug_entities' level: 1 logs each change, 2 also a summary */
    uint32_t frame;     /* the frame the log lines name */
    cstring_t tag;      /* the log lines' prefix ("SV") */
} packetEntities_t;

void MSG_WritePacketEntities(sizeBuf_t *msg, packetEntities_t const *pe);
uint32_t MSG_ConfigStringWireSize(uint32_t index, cstring_t value);
void MSG_WriteConfigString(sizeBuf_t *msg, uint32_t index, cstring_t value);
void MSG_Write(sizeBuf_t *buf, void const *value, uint32_t size);
void MSG_WriteByte(sizeBuf_t *buf, int value);
void MSG_WriteShort(sizeBuf_t *buf, int value);
void MSG_WriteLong(sizeBuf_t *buf, int value);
void MSG_WriteFloat(sizeBuf_t *buf, float value);
void MSG_WriteFloat2(sizeBuf_t *buf, float value);
void MSG_WriteString(sizeBuf_t *buf, cstring_t value);
void MSG_WriteDeltaEntity(sizeBuf_t *buf, entityState_t const *from, entityState_t const *to, bool force);
void MSG_WriteDeltaUIFrame(sizeBuf_t *msg, uiFrame_t const *from, uiFrame_t const *to, bool force);
void MSG_WriteDeltaUIWindowFrame(sizeBuf_t *msg, uiFrame_t const *from, uiFrame_t const *to, bool force);
void MSG_WriteDeltaPlayerState(sizeBuf_t *msg, player_t const *from, player_t const *to);
void MSG_WriteEntityBits(sizeBuf_t *buf, uint32_t bits, uint32_t number);
void MSG_WritePlayerBits(sizeBuf_t *buf, uint32_t bits, uint32_t number);
void MSG_WriteInput(sizeBuf_t *buf, inputCmd_t const *cmd);
bool MSG_ReadInput(sizeBuf_t *buf, inputCmd_t *cmd);
void MSG_WritePos(sizeBuf_t *buf, vec3_t const *pos);
void MSG_WriteDir(sizeBuf_t *buf, vec3_t const *dir);
void MSG_WriteAngle(sizeBuf_t *buf, float f);

int MSG_Read(sizeBuf_t *buf, handle_t value, uint32_t size);
int MSG_ReadByte(sizeBuf_t *buf);
int MSG_ReadShort(sizeBuf_t *buf);
int MSG_ReadLong(sizeBuf_t *buf);
float MSG_ReadFloat(sizeBuf_t *buf);
/* Read a string into a char array, which cuts it to its size; the string is always read to its end. This was a function
 * that knew no size: a longer string from a host or a replay went over whatever lies behind the array, on the stack for
 * svc_mirror. A pointer does not compile (its own size would cut the string to seven letters): use MSG_ReadStringN. */
#define MSG_ReadString(buf, array) \
    MSG_ReadStringN(buf, array, _Generic(&(array), char (*)[sizeof(array)]: sizeof(array)))
void MSG_ReadStringN(sizeBuf_t *buf, string_t value, int maxlen);
void MSG_ReadPos(sizeBuf_t *buf, vec3_t *pos);
void MSG_ReadDir(sizeBuf_t *buf, vec3_t *dir);
float MSG_ReadAngle(sizeBuf_t *buf);
cstring_t MSG_ReadString2(sizeBuf_t *buf);
void MSG_ReadDeltaEntity(sizeBuf_t *buf, entityState_t *edict, int number, int bits);
void MSG_ReadDeltaUIFrame(sizeBuf_t *msg, uiFrame_t *edict, int number, int bits);
bool MSG_ReadDeltaUIWindowFrame(sizeBuf_t *msg, uiFrame_t *edict, int number, int bits);
void MSG_ReadDeltaPlayerState(sizeBuf_t *msg, player_t *edict, int number, int bits);
void MSG_CopyPlayerState(player_t *to, player_t const *from);
int MSG_ReadEntityBits(sizeBuf_t *msg, uint32_t *bits);
int MSG_ReadPlayerBits(sizeBuf_t *msg, uint32_t *bits);

handle_t SZ_GetSpace(sizeBuf_t *buf, uint32_t length);
void SZ_Write(sizeBuf_t *buf, void const *data, uint32_t length);
void SZ_Printf(sizeBuf_t *msg, cstring_t fmt, ...);
void SZ_Init(sizeBuf_t *buf, uint8_t *data, uint32_t length);
void SZ_Clear(sizeBuf_t *buf);

#endif
