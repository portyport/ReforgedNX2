#include <limits.h>
#include <stdarg.h>

#include "common.h"

#define NETF(type, x) #x,offsetof(type, x)
#define MSG_FIELDBIT(field, fields) (1u << ((field) - (fields)))
#define MSG_FIELD_COUNT(arr) ((int)(sizeof(arr) / sizeof((arr)[0]) - 1))

typedef enum {
    NFT_BYTE,
    NFT_SHORT,
    NFT_LONG,
    NFT_FLOAT,
    NFT_ROUND,
    NFT_PACKED_FLOAT,
    NFT_QUATERNION,
    NFT_VECTOR2,
    NFT_BOX2,
    NFT_VECTOR3,
    NFT_VECTOR3_FLOAT,
    NFT_DELTA_VEC3, /* Bit-exact 3D float delta: 1-byte axis/mode mask + changed axes as varint ord-delta or raw float. */
    NFT_ANGLE, /* Radians, one turn in 65536 unsigned wire steps. */
    NFT_DELTA_ANGLE, /* Radians, signed 16-bit step delta as zigzag varint (exact 65536-step turn grid). */
    NFT_DELTA_LONG, /* Bit-exact uint32_t delta as zigzag varint (e.g. animation frames advancing by FRAMETIME). */
    NFT_TEXT,
    NFT_DUPTEXT,
} netFieldType_t;

typedef struct {
    char *name;
    long offset;
    netFieldType_t type;
} netField_t;

netField_t entityStateFields[] = {
    { NETF(entityState_t, class_id), NFT_LONG },
    /* Whole-unit coordinates turned fractional RTS movement into visible grid steps. */
    { NETF(entityState_t, origin), NFT_DELTA_VEC3 },
    { NETF(entityState_t, angle), NFT_DELTA_ANGLE },
    { NETF(entityState_t, scale), NFT_PACKED_FLOAT },
    { NETF(entityState_t, frame), NFT_DELTA_LONG },
    { NETF(entityState_t, model), NFT_SHORT },
    { NETF(entityState_t, model2), NFT_SHORT },
    { NETF(entityState_t, effect), NFT_SHORT },
    { NETF(entityState_t, effect_flags), NFT_SHORT },
    { NETF(entityState_t, image), NFT_SHORT },
    { NETF(entityState_t, name), NFT_SHORT },
    { NETF(entityState_t, hover_value), NFT_LONG },
    { NETF(entityState_t, player), NFT_BYTE },
    { NETF(entityState_t, flags), NFT_LONG },
    { NETF(entityState_t, renderfx), NFT_BYTE },
    { NETF(entityState_t, ability), NFT_BYTE },
    { NETF(entityState_t, pathing_width), NFT_SHORT },
    { NETF(entityState_t, pathing_height), NFT_SHORT },
    { NETF(entityState_t, pathing_preview), NFT_LONG },
    /* Preserve both sub-unit selection circles and large building radii; integer rounding erased small rings. */
    { NETF(entityState_t, radius), NFT_FLOAT },
    /* Collision is a world-unit radius and can exceed the packed-float range.
     * It changes rarely, so preserve the exact value rather than rounding it. */
    { NETF(entityState_t, collision), NFT_FLOAT },
    { NETF(entityState_t, ground_offset), NFT_FLOAT },
    { NETF(entityState_t, splat), NFT_LONG },
    { NETF(entityState_t, shadow), NFT_SHORT },
    { NETF(entityState_t, shadow_rect), NFT_LONG },
    { NETF(entityState_t, stats), NFT_LONG },
    { NETF(entityState_t, event), NFT_BYTE },
    { NETF(entityState_t, sound), NFT_SHORT },
    { NETF(entityState_t, sound_damp), NFT_BYTE },
    { NETF(entityState_t, look_at), NFT_LONG },
    { NULL }
};

/* Wire fields for a single UI frame (uiFrame_t).
 *
 * The server generates all UI and sends each frame to the client as a
 * delta-encoded uiFrame_t — only fields that changed since the last
 * transmission are included.  Conceptually each frame carries:
 *
 *   parent        — parent frame index (UI_PARENT = 255 for layer root)
 *   flagsvalue    — frame type (FT_TEXT, FT_BACKDROP, FT_COMMANDBUTTON, …),
 *                   alpha mode, and generic retained-layout behavior flags
 *   x / y         — position on each axis; internally stored as three
 *                   4-byte uiFramePoint_t slots per axis (FPP_MIN/MID/MAX
 *                   = left/center/right for x, top/middle/bottom for y).
 *                   Each slot packs: used (1 b), targetPos (7 b),
 *                   relativeTo frame index (8 b), and offset (16 b, int) —
 *                   the offset is the coordinate multiplied by
 *                   UI_FRAMEPOINT_SCALE (32767), i.e. 0.02 → 655.
 *                   Typically one slot per axis is set; two slots allow
 *                   the frame to stretch between two anchor points.
 *   size          — explicit width/height in normalised screen units
 *                   (viewport is 0.8 × 0.6)
 *   tex.index     — texture/"pic" index resolved from the MPQ
 *   tex.coord     — UV sub-rectangle inside the texture (4 bytes:
 *                   xmin, xmax, ymin, ymax scaled to 0-255)
 *   stat          — player stat index shown as a live number;
 *                   0 means use the text string instead
 *   color         — RGBA tint
 *   text          — type-specific string (display text for text frames; optional
 *                   secondary click command for command buttons)
 *   tooltip       — tooltip string shown on hover
 *   onclick       — server command sent back when the element is clicked
 *                   (e.g. "button Amov")
 *
 * A small type-specific buffer is appended after these base fields for
 * backdrop edge textures, button states, label alignment, etc.
 * See UI_WriteFrame() in games/warcraft-3/game/hud/hud_write.c.
 */
netField_t uiFrameFields[] = {
    { NETF(uiFrame_t, parent), NFT_SHORT },
    { NETF(uiFrame_t, flagsvalue), NFT_LONG },
    { NETF(uiFrame_t, points.x[FPP_MIN]), NFT_LONG },
    { NETF(uiFrame_t, points.x[FPP_MID]), NFT_LONG },
    { NETF(uiFrame_t, points.x[FPP_MAX]), NFT_LONG },
    { NETF(uiFrame_t, points.y[FPP_MIN]), NFT_LONG },
    { NETF(uiFrame_t, points.y[FPP_MID]), NFT_LONG },
    { NETF(uiFrame_t, points.y[FPP_MAX]), NFT_LONG },
    { NETF(uiFrame_t, size), NFT_VECTOR2 },
    { NETF(uiFrame_t, textLength), NFT_SHORT },
    { NETF(uiFrame_t, tex.index), NFT_LONG },
    { NETF(uiFrame_t, tex.coord), NFT_LONG },
    { NETF(uiFrame_t, stat), NFT_BYTE },
    { NETF(uiFrame_t, color), NFT_LONG },
    { NETF(uiFrame_t, text), NFT_TEXT },
    { NETF(uiFrame_t, tooltip), NFT_TEXT },
    { NETF(uiFrame_t, onclick), NFT_TEXT },
    { NETF(uiFrame_t, hotkey), NFT_BYTE },
    { NETF(uiFrame_t, value), NFT_FLOAT },
    { NULL }
};

/* Player-state deltas use a 32-bit mask; map metadata moved to configstrings, leaving room for generic camera and presentation fields. */
netField_t playerStateFields[] = {
    { NETF(player_t, viewangles), NFT_VECTOR3_FLOAT },
    { NETF(player_t, vieworigin), NFT_VECTOR3_FLOAT },
    { NETF(player_t, fov), NFT_FLOAT },
    { NETF(player_t, viewoffset), NFT_VECTOR3_FLOAT },
    { NETF(player_t, eyeoffset), NFT_VECTOR3_FLOAT },
    /* distance, znear, zfar are consecutive FLOATs packed as one VECTOR3 field. */
    { NETF(player_t, distance), NFT_VECTOR3_FLOAT },
    { NETF(player_t, rdflags), NFT_LONG },
    { NETF(player_t, uiflags), NFT_LONG },
    { NETF(player_t, client_ui_state), NFT_LONG },
    /* portrait-present flag, team, color, race are consecutive BYTEs; full portrait model index is a 16-bit stat. */
    { NETF(player_t, cinematic_portrait), NFT_LONG },
    { NETF(player_t, name), NFT_DUPTEXT },
    { NETF(player_t, start_location), NFT_LONG },
    { NETF(player_t, cinefade), NFT_FLOAT },
    { NETF(player_t, texts[0]), NFT_DUPTEXT },
    { NETF(player_t, texts[1]), NFT_DUPTEXT },
    /* Append fields so existing player-state delta bit assignments stay stable. */
    { NETF(player_t, cinefilter_image), NFT_LONG },
    { NETF(player_t, cinefilter_color), NFT_LONG },
    { NETF(player_t, cinefilter_blendmode), NFT_LONG },
    { NETF(player_t, cinefilter_uv), NFT_BOX2 },
    { NETF(player_t, cinefilter_texmapflags), NFT_LONG },
    { NETF(player_t, viewlocal), NFT_VECTOR3_FLOAT },
    /* Only small generic presentation values remain here. */
    { NULL }
};

_Static_assert(MAX_STATS <= 32, "player-stat delta mask is 32 bits");
_Static_assert(MSG_FIELD_COUNT(playerStateFields) <= 32, "player-state delta mask is 32 bits");
_Static_assert(MSG_FIELD_COUNT(entityStateFields) <= 32, "entity-state delta mask is 32 bits");
_Static_assert(MSG_FIELD_COUNT(uiFrameFields) <= 32, "ui-frame delta mask is 32 bits");

void MSG_Write(sizeBuf_t *buf, void const *value, uint32_t size) {
    if (!size) return;
    if (buf->cursize + size > buf->maxsize) {
        fprintf(stderr,
                "Write buffer overflow (msg): size=%u cursize=%u maxsize=%u\n",
                (unsigned)size,
                (unsigned)buf->cursize,
                (unsigned)buf->maxsize);
        buf->overflowed = true;
        return;
    }
    memcpy(buf->data + buf->cursize, value, size);
    buf->cursize += size;
}

void MSG_WriteByte(sizeBuf_t *buf, int value) {
    uint8_t val = (uint8_t)value;
    MSG_Write(buf, &val, 1);
}

void MSG_WriteShort(sizeBuf_t *buf, int value) {
    short val = value;
    MSG_Write(buf, &val, 2);
}

void MSG_WriteLong(sizeBuf_t *buf, int value) {
    MSG_Write(buf, &value, 4);
}

void MSG_WriteFloat(sizeBuf_t *buf, float value) {
    MSG_Write(buf, &value, 4);
}

void MSG_WriteFloat2(sizeBuf_t *buf, float value) {
    MSG_WriteShort(buf, value * 0xffff);
}

void MSG_WriteString(sizeBuf_t *buf, cstring_t value) {
    MSG_Write(buf, value, (int)strlen(value) + 1);
}

void MSG_WritePos(sizeBuf_t *buf, vec3_t const *pos) {
    MSG_WriteShort(buf, pos->x);
    MSG_WriteShort(buf, pos->y);
    MSG_WriteShort(buf, pos->z);
}

void MSG_ReadPos(sizeBuf_t *buf, vec3_t *pos) {
    pos->x = MSG_ReadShort(buf);
    pos->y = MSG_ReadShort(buf);
    pos->z = MSG_ReadShort(buf);
}

void MSG_WriteDir(sizeBuf_t *buf, vec3_t const *dir) {
    MSG_WriteFloat(buf, dir->x);
    MSG_WriteFloat(buf, dir->y);
    MSG_WriteFloat(buf, dir->z);
}

void MSG_ReadDir(sizeBuf_t *buf, vec3_t *dir) {
    dir->x = MSG_ReadFloat(buf);
    dir->y = MSG_ReadFloat(buf);
    dir->z = MSG_ReadFloat(buf);
}

void MSG_WriteAngle(sizeBuf_t *buf, float f) {
    MSG_WriteByte(buf, (int)(f*256/(2*M_PI))&0xff);
}

float MSG_ReadAngle(sizeBuf_t *buf) {
    return MSG_ReadByte(buf)*(2*M_PI)/256;
}

int MSG_Read(sizeBuf_t *buf, handle_t value, uint32_t size) {
    if (!size) return 0;
    if (buf->readcount + size > buf->cursize) {
        return 0;
    }
    memcpy(value, buf->data + buf->readcount, size);
    buf->readcount += size;
    return size;
}

int MSG_ReadByte(sizeBuf_t *buf) {
    uint8_t value = 0;
    MSG_Read(buf, &value, 1);
    return value;
}

int MSG_ReadShort(sizeBuf_t *buf) {
    short value = 0;
    MSG_Read(buf, &value, 2);
    return value;
}

int MSG_ReadLong(sizeBuf_t *buf) {
    int value = 0;
    MSG_Read(buf, &value, 4);
    return value;
}

float MSG_ReadFloat(sizeBuf_t *buf) {
    float value = 0;
    MSG_Read(buf, &value, 4);
    return value;
}

void MSG_ReadStringN(sizeBuf_t *buf, string_t value, int maxlen) {
    int i = 0;
    for (;;) {
        int c = MSG_ReadByte(buf);
        if (c == 0)
            break;
        if (i < maxlen - 1)
            value[i++] = (char)c;
    }
    value[i] = '\0';
}

cstring_t MSG_ReadString2(sizeBuf_t *buf) {
    static _Thread_local char buffer[2048];
    MSG_ReadStringN(buf, buffer, sizeof(buffer));
    return buffer;
}

static uint32_t MSG_ZigzagEncode(uint32_t diff) { return (diff << 1) ^ (0u - (diff >> 31)); }
static uint32_t MSG_ZigzagDecode(uint32_t zz) { return (zz >> 1) ^ (0u - (zz & 1u)); }

/* Order-preserving bijection between IEEE-754 float32 and uint32_t so small moves stay small deltas across sign/exponents. */
static uint32_t MSG_FloatToOrd(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return (u & 0x80000000u) ? ~u : (u ^ 0x80000000u);
}

static float MSG_OrdToFloat(uint32_t o) {
    uint32_t const u = (o & 0x80000000u) ? (o ^ 0x80000000u) : ~o;
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static uint16_t MSG_QuantizeAngle(float rad) {
    return (uint16_t)((int)floor(fmod(rad, 2 * M_PI) * (65536 / (2 * M_PI)) + 0.5) & 0xffff);
}

static void MSG_WriteVarUInt(sizeBuf_t *msg, uint32_t v) {
    while (v >= 0x80u) MSG_WriteByte(msg, (int)((v & 0x7fu) | 0x80u)), v >>= 7;
    MSG_WriteByte(msg, (int)v);
}

static uint32_t MSG_ReadVarUInt(sizeBuf_t *msg) {
    uint32_t v = 0;
    for (uint32_t shift = 0; shift < 35 && msg->readcount < msg->cursize; shift += 7) {
        uint32_t const b = (uint32_t)MSG_ReadByte(msg);
        v |= (b & 0x7fu) << shift;
        if (!(b & 0x80u)) return v;
    }
    return v;
}

static uint32_t MSG_GetBits(void const *from, void const *to, netField_t *fields, bool text_offsets)
{
    uint32_t bits = 0;
    for (netField_t *field = fields; field->name; field++) {
        int *fromF = (int *)((uint8_t *)from + field->offset);
        int *toF = (int *)((uint8_t *)to + field->offset);
        switch (field->type) {
            case NFT_VECTOR2:
                if (memcmp(fromF, toF, sizeof(vec2_t))!=0) bits |= MSG_FIELDBIT(field, fields);
                break;
            case NFT_BOX2:
                if (memcmp(fromF, toF, sizeof(box2_t))!=0) bits |= MSG_FIELDBIT(field, fields);
                break;
            case NFT_VECTOR3:
            case NFT_VECTOR3_FLOAT:
            case NFT_DELTA_VEC3:
                if (memcmp(fromF, toF, sizeof(vec3_t))!=0) bits |= MSG_FIELDBIT(field, fields);
                break;
            case NFT_QUATERNION:
                if (memcmp(fromF, toF, sizeof(quaternion_t))!=0) bits |= MSG_FIELDBIT(field, fields);
                break;
            case NFT_BYTE:
                if (*(uint8_t *)fromF != *(uint8_t *)toF) bits |= MSG_FIELDBIT(field, fields);
                break;
            case NFT_SHORT:
                if (*(uint16_t *)fromF != *(uint16_t *)toF) bits |= MSG_FIELDBIT(field, fields);
                break;
            default:
                if (*fromF != *toF) {
                    if (!text_offsets && (field->type == NFT_TEXT || field->type == NFT_DUPTEXT) && **((cstring_t *)toF) == 0) {
                        continue;
                    }
                    bits |= MSG_FIELDBIT(field, fields);
                }
                break;
        }
    }
    return bits;
}

static void MSG_WriteFields(sizeBuf_t *msg,
                            void const *from,
                            void const *to,
                            netField_t *fields,
                            uint32_t bits,
                            bool text_offsets)
{
    for (netField_t *field = fields; field->name; field++) {
        if ((bits & MSG_FIELDBIT(field, fields)) == 0)
            continue;
        int *toF = (int *)((uint8_t *)to + field->offset);
        float *_float = (float *)toF;
        switch (field->type) {
            case NFT_FLOAT: MSG_WriteFloat(msg, *_float); break;
            case NFT_ROUND: MSG_WriteShort(msg, *_float); break;
            case NFT_PACKED_FLOAT: MSG_WriteShort(msg, *_float * 500); break;
            case NFT_ANGLE:
                MSG_WriteShort(msg, MSG_QuantizeAngle(*_float));
                break;
            case NFT_DELTA_ANGLE: {
                uint16_t const base = from ? MSG_QuantizeAngle(*(float const *)((uint8_t const *)from + field->offset)) : 0;
                uint16_t const cur = MSG_QuantizeAngle(*_float);
                MSG_WriteVarUInt(msg, MSG_ZigzagEncode((uint32_t)(int32_t)(int16_t)(cur - base)));
                break;
            }
            case NFT_LONG: MSG_WriteLong(msg, *toF); break;
            case NFT_DELTA_LONG: {
                uint32_t const base = from ? *(uint32_t const *)((uint8_t const *)from + field->offset) : 0;
                MSG_WriteVarUInt(msg, MSG_ZigzagEncode(*(uint32_t const *)toF - base));
                break;
            }
            case NFT_SHORT: MSG_WriteShort(msg, *(uint16_t *)toF); break;
            case NFT_BYTE: MSG_WriteByte(msg, *(uint8_t *)toF); break;
            case NFT_TEXT:
                if (text_offsets) MSG_WriteLong(msg, *toF);
                else MSG_WriteString(msg, *(cstring_t *)toF);
                break;
            case NFT_DUPTEXT: MSG_WriteString(msg, *(cstring_t *)toF); break;
            case NFT_VECTOR2: FOR_LOOP(i, 2) MSG_WriteFloat(msg, _float[i]); break;
            case NFT_BOX2: FOR_LOOP(i, 4) MSG_WriteFloat(msg, _float[i]); break;
            case NFT_VECTOR3: FOR_LOOP(i, 3) MSG_WriteShort(msg, _float[i]); break;
            case NFT_VECTOR3_FLOAT: FOR_LOOP(i, 3) MSG_WriteFloat(msg, _float[i]); break;
            case NFT_DELTA_VEC3: {
                float const *base = from ? (float const *)((uint8_t const *)from + field->offset) : NULL;
                uint8_t mask = 0;
                uint32_t zz[3] = { 0 };
                FOR_LOOP(i, 3) {
                    float const bv = base ? base[i] : 0.0f;
                    if (!memcmp(&bv, &_float[i], sizeof(float))) continue;
                    mask |= (uint8_t)(1u << i);
                    zz[i] = MSG_ZigzagEncode(MSG_FloatToOrd(_float[i]) - MSG_FloatToOrd(bv));
                    if (zz[i] >= (1u << 21)) mask |= (uint8_t)(8u << i); /* 4+ byte varint: send raw 4-byte float */
                }
                MSG_WriteByte(msg, mask);
                FOR_LOOP(i, 3) {
                    if (!(mask & (1u << i))) continue;
                    if (mask & (8u << i)) MSG_WriteFloat(msg, _float[i]);
                    else MSG_WriteVarUInt(msg, zz[i]);
                }
                break;
            }
            case NFT_QUATERNION: FOR_LOOP(i, 4) MSG_WriteShort(msg, _float[i] * 32767); break;
        }
    }
}

/* A text field is used where it lies in the message. One the message ends in the middle of is no text: its end was
 * looked for behind the message, and reading went on from there. */
static cstring_t MSG_ReadText(sizeBuf_t *msg) {
    cstring_t const text = (cstring_t)(msg->data + msg->readcount);
    uint8_t const *end = memchr(text, 0, msg->cursize - msg->readcount);
    msg->readcount = end ? (uint32_t)(end + 1 - msg->data) : msg->cursize;
    return end ? text : "";
}

static void MSG_ReadFields(sizeBuf_t *msg,
                           void const *edict,
                           netField_t *fields,
                           uint32_t bits,
                           bool text_offsets)
{
    for (netField_t *field = fields; field->name; field++) {
        if ((bits & MSG_FIELDBIT(field, fields)) == 0)
            continue;
        int *toF = (int *)((uint8_t *)edict + field->offset);
        float *_float = (float *)toF;
        switch (field->type) {
            case NFT_FLOAT: *_float = MSG_ReadFloat(msg); break;
            case NFT_ROUND: *_float = MSG_ReadShort(msg); break;
            case NFT_PACKED_FLOAT: *_float = MSG_ReadShort(msg) / 500.f; break;
            case NFT_ANGLE: *_float = (uint16_t)MSG_ReadShort(msg) * (2 * M_PI / 65536); break;
            case NFT_DELTA_ANGLE: {
                uint16_t const step = (uint16_t)(MSG_QuantizeAngle(*_float) + (int16_t)MSG_ZigzagDecode(MSG_ReadVarUInt(msg)));
                *_float = step * (2 * M_PI / 65536);
                break;
            }
            case NFT_LONG: *toF = MSG_ReadLong(msg); break;
            case NFT_DELTA_LONG: *(uint32_t *)toF += MSG_ZigzagDecode(MSG_ReadVarUInt(msg)); break;
            case NFT_SHORT: *(uint16_t *)toF = (uint16_t)MSG_ReadShort(msg); break;
            case NFT_BYTE: *(uint8_t *)toF = (uint8_t)MSG_ReadByte(msg); break;
            case NFT_TEXT:
                if (text_offsets) *toF = MSG_ReadLong(msg);
                else *((cstring_t *)toF) = MSG_ReadText(msg);
                break;
            case NFT_DUPTEXT:
                if (*((string_t *)toF)) {
                    MemFree(*((string_t *)toF));
                }
                *((cstring_t *)toF) = strdup(MSG_ReadText(msg));
                break;
            case NFT_VECTOR2: FOR_LOOP(i, 2) _float[i] = MSG_ReadFloat(msg); break;
            case NFT_BOX2: FOR_LOOP(i, 4) _float[i] = MSG_ReadFloat(msg); break;
            case NFT_VECTOR3: FOR_LOOP(i, 3) _float[i] = MSG_ReadShort(msg); break;
            case NFT_VECTOR3_FLOAT: FOR_LOOP(i, 3) _float[i] = MSG_ReadFloat(msg); break;
            case NFT_DELTA_VEC3: {
                uint8_t const mask = (uint8_t)MSG_ReadByte(msg);
                FOR_LOOP(i, 3) {
                    if (!(mask & (1u << i))) continue;
                    if (mask & (8u << i)) _float[i] = MSG_ReadFloat(msg);
                    else _float[i] = MSG_OrdToFloat(MSG_FloatToOrd(_float[i]) + MSG_ZigzagDecode(MSG_ReadVarUInt(msg)));
                }
                break;
            }
            case NFT_QUATERNION:
                FOR_LOOP(i, 4) _float[i] = ((float)MSG_ReadShort(msg)) / 32767;
                break;
        }
    }
}

void MSG_WriteDeltaEntity(sizeBuf_t *msg,
                          entityState_t const *from,
                          entityState_t const *to,
                          bool force)
{
    /* Unchanged snapshots dominate static scenes; the old path walked every wire field before discovering no delta. */
    if (!force && memcmp(from, to, sizeof(*to)) == 0)
        return;
    uint32_t bits = MSG_GetBits(from, to, entityStateFields, false);
    if (bits == 0 && !force)
        return;
    MSG_WriteEntityBits(msg, (uint32_t)bits, to->number);
    MSG_WriteFields(msg, from, to, entityStateFields, bits, false);
}

void MSG_ReadDeltaEntity(sizeBuf_t *msg,
                         entityState_t *edict,
                         int number,
                         int bits)
{
    edict->number = number;
    MSG_ReadFields(msg, edict, entityStateFields, bits, false);
}

/* INT_MAX is the merge sentinel for an exhausted old or new entity list: above every real entity number. It was 9999
 * while entities went up to MAX_GAME_ENTITIES (16000), which hung or crashed the delta once numbers passed it. */
_Static_assert(MAX_GAME_ENTITIES < INT_MAX, "the delta merge sentinel must exceed every entity number");

static entityState_t const *MSG_ListEntity(entityList_t const *list, int i) {
    return i < (int)list->count ? &list->ring[(list->first + (uint32_t)i) % list->size] : NULL;
}

/* svc_packetentities from one entity list to the next, as Quake II's SV_EmitPacketEntities: an entity in both is a
 * delta, a new one is written against its baseline (forced: the client starts a full snapshot empty and draws only
 * what the snapshot names), a gone one gets U_REMOVE. The server writes its clients' snapshots with it and a guest's
 * client its replay's (client/cl_replay_record.c), each from its own copy of the entity lists. */
void MSG_WritePacketEntities(sizeBuf_t *msg, packetEntities_t const *pe) {
    entityState_t const nullstate = { 0 };
    int added = 0, removed = 0, changed = 0;
    MSG_WriteByte(msg, svc_packetentities);
    for (int newindex = 0, oldindex = 0; newindex < (int)pe->to.count || oldindex < (int)pe->from.count;) {
        entityState_t const *newent = MSG_ListEntity(&pe->to, newindex), *oldent = MSG_ListEntity(&pe->from, oldindex);
        int const newnum = newent ? newent->number : INT_MAX, oldnum = oldent ? oldent->number : INT_MAX;
        if (newnum == oldnum) {
            if (pe->debug && (oldent->model != newent->model || oldent->class_id != newent->class_id)) {
                fprintf(stderr, "%s entity change frame=%u ent=%d model=%u->%u class=%u->%u\n", pe->tag,
                        (unsigned)pe->frame, newnum, (unsigned)oldent->model, (unsigned)newent->model,
                        (unsigned)oldent->class_id, (unsigned)newent->class_id);
                changed++;
            }
            MSG_WriteDeltaEntity(msg, oldent, newent, false);
            oldindex++, newindex++;
        } else if (newnum < oldnum) {
            entityState_t const *base = pe->baseline((uint32_t)newnum);
            if (pe->debug) {
                fprintf(stderr, "%s entity add frame=%u ent=%d model=%u class=%u origin=(%.1f %.1f %.1f) radius=%.1f\n",
                        pe->tag, (unsigned)pe->frame, newnum, (unsigned)newent->model, (unsigned)newent->class_id,
                        newent->origin.x, newent->origin.y, newent->origin.z, newent->radius);
                added++;
            }
            MSG_WriteDeltaEntity(msg, base ? base : &nullstate, newent, true);
            newindex++;
        } else {
            if (pe->debug) {
                fprintf(stderr, "%s entity remove frame=%u ent=%d model=%u class=%u origin=(%.1f %.1f %.1f)\n", pe->tag,
                        (unsigned)pe->frame, oldnum, (unsigned)oldent->model, (unsigned)oldent->class_id,
                        oldent->origin.x, oldent->origin.y, oldent->origin.z);
                removed++;
            }
            MSG_WriteLong(msg, 1u << U_REMOVE);
            MSG_WriteShort(msg, oldnum);
            oldindex++;
        }
    }
    MSG_WriteEntityBits(msg, 0, 0); // end of packetentities
    if (pe->debug > 1 && (added || removed || changed))
        fprintf(stderr, "%s entity summary frame=%u add=%d remove=%d change=%d to=%u from=%u\n", pe->tag,
                (unsigned)pe->frame, added, removed, changed, (unsigned)pe->to.count, (unsigned)pe->from.count);
}

/* The bytes svc_configstring takes for `value`: a fixed binary slot for CS_STATUSBAR, a string for every other. */
uint32_t MSG_ConfigStringWireSize(uint32_t index, cstring_t value) {
    return 1 + 2 + (index == CS_STATUSBAR ? (uint32_t)sizeof(PATHSTR) : (uint32_t)strlen(value) + 1);
}

/* svc_configstring as a client parses it (CL_ParseConfigString); the server's and a recorder's configstrings. */
void MSG_WriteConfigString(sizeBuf_t *msg, uint32_t index, cstring_t value) {
    MSG_WriteByte(msg, svc_configstring);
    MSG_WriteShort(msg, (int)index);
    if (index == CS_STATUSBAR) MSG_Write(msg, value, sizeof(PATHSTR));
    else MSG_WriteString(msg, value);
}

void MSG_WriteDeltaUIFrame(sizeBuf_t *msg,
                           uiFrame_t const *from,
                           uiFrame_t const *to,
                           bool force)
{
    uint32_t bits = MSG_GetBits(from, to, uiFrameFields, false);
    if (bits == 0 && !force)
        return;
    MSG_WriteEntityBits(msg, (uint32_t)bits, to->number);
    MSG_WriteFields(msg, from, to, uiFrameFields, bits, false);
}

void MSG_ReadDeltaUIFrame(sizeBuf_t *msg,
                          uiFrame_t *edict,
                          int number,
                          int bits)
{
    edict->number = number;
    MSG_ReadFields(msg, edict, uiFrameFields, bits, false);
}

/* Window frame strings are uint32_t offsets into the packet's trailing text arena. */
void MSG_WriteDeltaUIWindowFrame(sizeBuf_t *msg, uiFrame_t const *from, uiFrame_t const *to, bool force) {
    uint32_t bits = MSG_GetBits(from, to, uiFrameFields, true);
    if (!bits && !force) return;
    MSG_WriteEntityBits(msg, (uint32_t)bits, to->number);
    MSG_WriteFields(msg, from, to, uiFrameFields, bits, true);
}

bool MSG_ReadDeltaUIWindowFrame(sizeBuf_t *msg, uiFrame_t *edict, int number, int bits) {
    uint32_t size = 0, known = 0;

    for (netField_t *field = uiFrameFields; field->name; field++) {
        uint32_t bit = 1u << (field - uiFrameFields);
        if (!(bits & bit)) continue;
        known |= bit;
        switch (field->type) {
            case NFT_BYTE: size += 1; break;
            case NFT_ROUND: case NFT_PACKED_FLOAT: case NFT_ANGLE: case NFT_SHORT: size += 2; break;
            case NFT_FLOAT: case NFT_LONG: case NFT_TEXT: size += 4; break;
            case NFT_VECTOR2: size += 8; break;
            case NFT_BOX2: size += 16; break;
            case NFT_VECTOR3: size += 6; break;
            case NFT_VECTOR3_FLOAT: size += 12; break;
            case NFT_QUATERNION: size += 8; break;
            default: return false;
        }
    }
    if (((uint32_t)bits & ~known) || msg->readcount > msg->cursize || size > msg->cursize - msg->readcount) return false;
    edict->number = number;
    MSG_ReadFields(msg, edict, uiFrameFields, bits, true);
    return true;
}

void MSG_WriteDeltaPlayerState(sizeBuf_t *msg,
                               player_t const *from,
                               player_t const *to)
{
    uint32_t bits = MSG_GetBits(from, to, playerStateFields, false);
    MSG_WritePlayerBits(msg, bits, to->number);
    MSG_WriteFields(msg, from, to, playerStateFields, bits, false);
    /* Q2-style stat mask: every generic stat has a wire representation without
     * consuming one of the fixed player-field delta bits per pair. */
    uint32_t statbits = 0;
    FOR_LOOP(i, MAX_STATS) if (from->stats[i] != to->stats[i]) statbits |= 1u << i;
    MSG_WriteLong(msg, statbits);
    FOR_LOOP(i, MAX_STATS) if (statbits & (1u << i)) MSG_WriteLong(msg, (int)to->stats[i]);
}

void MSG_ReadDeltaPlayerState(sizeBuf_t *msg,
                              player_t *edict,
                              int number,
                              int bits)
{
    edict->number = number;
    MSG_ReadFields(msg, edict, playerStateFields, bits, false);
    uint32_t const statbits = (uint32_t)MSG_ReadLong(msg);
    FOR_LOOP(i, MAX_STATS) if (statbits & (1u << i)) edict->stats[i] = (uint32_t)MSG_ReadLong(msg);
}

/* Copy a player state that was read from a message, with its texts. A state owns them: reading the next one frees each
 * that it replaces (NFT_DUPTEXT), so a plain copy had them freed under it, or a second time through it. `to` frees
 * those it had; an empty `from` leaves it none. */
void MSG_CopyPlayerState(player_t *to, player_t const *from) {
    player_t copy = *from;
    for (netField_t *field = playerStateFields; field->name; field++) {
        if (field->type != NFT_DUPTEXT) continue;
        string_t *text = (string_t *)((uint8_t *)&copy + field->offset);
        if (*text) *text = strdup(*text);
        MemFree(*(string_t *)((uint8_t *)to + field->offset));
    }
    *to = copy;
}

void SZ_Printf(sizeBuf_t *msg, cstring_t fmt, ...) {
    va_list argptr;
    int written;

    if (msg->cursize >= msg->maxsize) {
        msg->overflowed = true;
        return;
    }

    va_start(argptr, fmt);
    written = vsnprintf((string_t)(msg->data + msg->cursize), msg->maxsize - msg->cursize, fmt, argptr);
    va_end(argptr);

    if (written < 0 || (uint32_t)written >= msg->maxsize - msg->cursize) {
        fprintf(stderr,
                "Write buffer overflow (msg): maxsize=%u cursize=%u\n",
                (unsigned)msg->maxsize,
                (unsigned)msg->cursize);
        msg->overflowed = true;
        return;
    }
    msg->cursize += written + 1;
}

void MSG_WriteEntityBits(sizeBuf_t *buf, uint32_t bits, uint32_t number) {
    MSG_WriteLong(buf, bits);
    MSG_WriteShort(buf, number);
}

int MSG_ReadEntityBits(sizeBuf_t *buf, uint32_t *bits) {
    *bits = MSG_ReadLong(buf);
    return MSG_ReadShort(buf);
}

void MSG_WritePlayerBits(sizeBuf_t *buf, uint32_t bits, uint32_t number) {
    MSG_WriteLong(buf, bits);
    MSG_WriteShort(buf, number);
}

int MSG_ReadPlayerBits(sizeBuf_t *buf, uint32_t *bits) {
    *bits = MSG_ReadLong(buf);
    return MSG_ReadShort(buf);
}

/* Each controller operation carries only its typed payload; no native struct padding goes on the wire. */
void MSG_WriteInput(sizeBuf_t *buf, inputCmd_t const *cmd) {
    MSG_WriteByte(buf, cmd->action);
    switch (cmd->action) {
    case BZ_INPUT_FOCUS:
        MSG_WriteFloat(buf, cmd->focus.x); MSG_WriteFloat(buf, cmd->focus.y);
        break;
    case BZ_INPUT_VIEW:
        MSG_WriteDir(buf, &cmd->view.angles); MSG_WriteFloat(buf, cmd->view.distance);
        break;
    case BZ_INPUT_MOVE:
        MSG_WriteByte(buf, cmd->move.buttons); MSG_WriteShort(buf, cmd->move.msec);
        break;
    case BZ_INPUT_CAMERA_PREFERENCE:
        MSG_WriteFloat(buf, cmd->camera_preference.default_distance);
        MSG_WriteFloat(buf, cmd->camera_preference.maximum_distance);
        break;
    case BZ_INPUT_POINTER:
        MSG_WriteByte(buf, cmd->pointer.on); MSG_WriteShort(buf, cmd->pointer.x); MSG_WriteShort(buf, cmd->pointer.y);
        break;
    }
}

/* Validate the complete operation before the server passes it to an authoritative player edict. */
bool MSG_ReadInput(sizeBuf_t *buf, inputCmd_t *cmd) {
    static uint32_t const sizes[] = { 8, 16, 3, 8, 5 };
    if (buf->readcount >= buf->cursize) return false;
    *cmd = (inputCmd_t){ .action = MSG_ReadByte(buf) };
    if (cmd->action > BZ_INPUT_POINTER || sizes[cmd->action] > buf->cursize - buf->readcount) return false;
    switch (cmd->action) {
    case BZ_INPUT_FOCUS:
        cmd->focus = (vec2_t){ MSG_ReadFloat(buf), MSG_ReadFloat(buf) };
        return isfinite(cmd->focus.x) && isfinite(cmd->focus.y);
    case BZ_INPUT_VIEW:
        MSG_ReadDir(buf, &cmd->view.angles); cmd->view.distance = MSG_ReadFloat(buf);
        return isfinite(cmd->view.angles.x) && isfinite(cmd->view.angles.y) && isfinite(cmd->view.angles.z) &&
            isfinite(cmd->view.distance) && cmd->view.distance >= 0;
    case BZ_INPUT_MOVE:
        cmd->move.buttons = MSG_ReadByte(buf); cmd->move.msec = (uint16_t)MSG_ReadShort(buf);
        return !(cmd->move.buttons & ~BZ_INPUT_MOVE_MASK) && cmd->move.msec <= BZ_INPUT_MAX_MSEC;
    case BZ_INPUT_CAMERA_PREFERENCE:
        cmd->camera_preference.default_distance = MSG_ReadFloat(buf);
        cmd->camera_preference.maximum_distance = MSG_ReadFloat(buf);
        return isfinite(cmd->camera_preference.default_distance) && cmd->camera_preference.default_distance >= 0.0f &&
            isfinite(cmd->camera_preference.maximum_distance) && cmd->camera_preference.maximum_distance >= 0.0f;
    case BZ_INPUT_POINTER: {
        uint8_t const on = MSG_ReadByte(buf);
        int16_t const x = (int16_t)MSG_ReadShort(buf), y = (int16_t)MSG_ReadShort(buf);
        cmd->pointer.on = on != 0, cmd->pointer.x = x, cmd->pointer.y = y;
        return on <= 1;
    }
    }
    return false;
}
