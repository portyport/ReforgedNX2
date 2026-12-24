/* lua_image_calls.c: whether the calls of a waiting coroutine fit each other. The interpreter trusts a coroutine it
 * goes on with: that each call lies where its caller's instruction put it, and that the registers the compiler keeps
 * for itself hold what it put there. A save is asked the same, so that none is written that would not load. */

#include "lua_image_local.h"

#define BZ_LUA_REGISTERS 256 // registers; more than one function can have (Proto.maxstacksize is a byte)

static Proto const *lua_frame_proto(luaCalls_t const *calls, luaFrame_t const *frame) {
    return clLvalue(calls->thread->stack + frame->func)->p;
}

/* =========================================================================
 * Registers
 * ========================================================================= */

/* The variable that has register `slot` while the instruction `at` runs. The compiler gives variables their registers
 * in order, so the n-th that is alive has the n-th. */
static LocVar const *lua_frame_local(Proto const *p, int at, uint32_t slot) {
    for (int i = 0; i < p->sizelocvars && p->locvars[i].startpc <= at; i++)
        if (at < p->locvars[i].endpc && !slot--) return p->locvars + i;
    return NULL;
}

/* FORLOOP reads the three registers of a numeric loop as numbers of one kind without looking. */
static bool lua_frame_loops_fit(luaCalls_t const *calls, luaFrame_t const *frame, uint32_t end) {
    Proto const *const p = lua_frame_proto(calls, frame);
    int const at = (int)frame->pc - 1;
    uint32_t slot = frame->base;
    for (int i = 0; i < p->sizelocvars && p->locvars[i].startpc <= at; i++) {
        if (at >= p->locvars[i].endpc) continue;
        TValue const *const value = calls->thread->stack + slot++;
        if (strcmp(getstr(p->locvars[i].varname), "(for index)")) continue;
        if (slot + 2 > end) return false;
        if (!ttisnumber(value) || rttype(value + 1) != rttype(value) || rttype(value + 2) != rttype(value)) return false;
    }
    return slot <= end;
}

/* SETLIST stores into the table of a constructor without looking. One whose values are being made has its NEWTABLE
 * behind this instruction and its SETLIST ahead. */
static bool lua_frame_tables_fit(luaCalls_t const *calls, luaFrame_t const *frame, uint32_t end) {
    Proto const *const p = lua_frame_proto(calls, frame);
    int made[BZ_LUA_REGISTERS]; /* the last NEWTABLE seen for each register, + 1 */
    memset(made, 0, sizeof(made));
    for (int pc = 0; pc < p->sizecode; pc++) {
        Instruction const code = p->code[pc];
        int const slot = GETARG_A(code);
        if (GET_OPCODE(code) == OP_NEWTABLE) made[slot] = pc + 1;
        if (GET_OPCODE(code) != OP_SETLIST) {
            if (GET_OPCODE(code) == OP_LOADKX) pc++; /* the next word is its number */
            continue;
        }
        if (GETARG_C(code) == 0) pc++;
        if (pc < (int)frame->pc) continue;
        if (!made[slot]) return false;
        if (made[slot] > (int)frame->pc) continue;
        uint32_t const place = frame->base + (uint32_t)slot;
        if (place >= end || !ttistable(calls->thread->stack + place)) return false;
    }
    return true;
}

/* An open upvalue may be at a variable that some function made in its scope takes. The compiler closes it at the end
 * of such a scope only; at any other register it would stay open over what the compiler keeps there next. */
static bool lua_frame_captures(Proto const *p, LocVar const *local, uint32_t slot) {
    int const start = local->startpc > 0 ? local->startpc - 1 : 0; /* `local function f` starts after its own closure */
    for (int pc = start; pc < local->endpc && pc < p->sizecode; pc++) {
        if (GET_OPCODE(p->code[pc]) != OP_CLOSURE) continue;
        Proto const *const inner = p->p[GETARG_Bx(p->code[pc])];
        for (int i = 0; i < inner->sizeupvalues; i++)
            if (inner->upvalues[i].instack && inner->upvalues[i].idx == slot) return true;
    }
    return false;
}

static char const *lua_open_upvalues_fit(luaCalls_t const *calls) {
    uint32_t frame = calls->num_frames;
    for (uint32_t i = 0; i < calls->num_open; i++) {
        uint32_t const place = calls->open[i];
        if (i && place >= calls->open[i - 1]) return "its open upvalues are out of order";
        while (frame && calls->frames[frame - 1].func >= place) frame--;
        luaFrame_t const *const at = frame ? calls->frames + frame - 1 : NULL;
        if (!at || at->kind != LUA_FRAME_SCRIPT || place < at->base) return "an open upvalue is at no variable";
        Proto const *const p = lua_frame_proto(calls, at);
        LocVar const *const local = lua_frame_local(p, (int)at->pc - 1, place - at->base);
        if (!local || *getstr(local->varname) == '(' || !lua_frame_captures(p, local, place - at->base))
            return "an open upvalue is at no variable";
    }
    return NULL;
}

/* =========================================================================
 * Calls
 * ========================================================================= */

/* Where the call that a script function's last instruction made must lie, and how many results it wants: luaV_execute
 * and luaV_finishOp. A metamethod's call lies above all registers. */
static char const *lua_frame_callee_fits(luaCalls_t const *calls, luaFrame_t const *frame, luaFrame_t *callee) {
    Proto const *const p = lua_frame_proto(calls, frame);
    Instruction const code = p->code[frame->pc - 1];
    uint32_t const first = frame->base + (uint32_t)GETARG_A(code);
    uint32_t place = frame->top;
    callee->results = 1;
    switch (GET_OPCODE(code)) {
        case OP_CALL:
            place = first, callee->results = GETARG_C(code) - 1;
            break;
        case OP_TAILCALL: /* only a C function is still called from here */
            if (callee->kind == LUA_FRAME_SCRIPT) return "a tail call left its caller behind";
            place = first, callee->results = LUA_MULTRET;
            break;
        case OP_TFORCALL:
            place = first + 3, callee->results = GETARG_C(code); /* above the loop's function, state and variable */
            break;
        case OP_CONCAT:
            if (callee->func < frame->base + (uint32_t)GETARG_B(code) + 2 ||
                callee->func > frame->base + (uint32_t)GETARG_C(code) + 1) return "a call is out of place";
            place = callee->func;
            break;
        case OP_SETTABUP: case OP_SETTABLE:
            callee->results = 0;
            break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD: case OP_POW: case OP_BAND:
        case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR: case OP_UNM: case OP_BNOT: case OP_LEN: case OP_GETTABUP:
        case OP_GETTABLE: case OP_SELF: case OP_EQ: case OP_LT: case OP_LE:
            break;
        default:
            return "it waits in an instruction that calls nothing";
    }
    if ((frame->flags & CIST_LEQ) && GET_OPCODE(code) != OP_LE) return "a comparison is out of place";
    return callee->func == place ? NULL : "a call is out of place";
}

/* A script function's call by itself: its registers and its instruction are inside. */
static char const *lua_script_frame_fits(luaCalls_t *calls, luaFrame_t *frame, luaFrame_t *callee) {
    TValue const *const function = calls->thread->stack + frame->func;
    if (!callee || !ttisLclosure(function)) return "a call has no function";
    Proto const *const p = clLvalue(function)->p;
    if (frame->flags & ~(CIST_TAIL | CIST_LEQ)) return "a call has an unknown state";
    if (frame->pc < 1 || frame->pc >= (uint32_t)p->sizecode) return "a call is outside its function";
    if (p->is_vararg ? frame->base < frame->func + 1 + p->numparams : frame->base != frame->func + 1)
        return "a call has its registers out of place";
    frame->top = frame->base + p->maxstacksize;
    char const *const error = lua_frame_callee_fits(calls, frame, callee);
    if (error) return error;
    if (callee->func < frame->base) return "a call is out of place";
    bool const fits = lua_frame_loops_fit(calls, frame, callee->func) && lua_frame_tables_fit(calls, frame, callee->func);
    return fits ? NULL : "a register has the wrong kind of value";
}

/* pcall and xpcall are the only C functions the library goes on with: finishpcall, over the stack they left. */
static char const *lua_c_frame_fits(luaCalls_t const *calls, luaFrame_t *frame, luaFrame_t *callee) {
    TValue const *const function = calls->thread->stack + frame->func;
    if (frame->flags) return "a call has an unknown state";
    if (frame->kind == LUA_FRAME_LEAF)
        return callee || (!ttislcf(function) && !ttisCclosure(function)) ? "it waits in no function" : NULL;
    bool const plain = frame->kind == LUA_FRAME_PCALL;
    if (!callee || (!plain && frame->kind != LUA_FRAME_XPCALL)) return "a call has an unknown kind";
    if (!ttislcf(function) || fvalue(function) != (plain ? lua_vendor_pcall : lua_vendor_xpcall))
        return "a call has no function";
    if (callee->func != frame->func + (plain ? 2 : 4)) return "a call is out of place";
    callee->results = LUA_MULTRET;
    return NULL;
}

char const *lua_image_calls(luaCalls_t *calls) {
    uint32_t const live = (uint32_t)(calls->thread->top - calls->thread->stack);
    uint32_t handler = 0;
    if (!calls->num_frames || calls->frames[0].func != 1) return "it has no calls";
    calls->frames[0].results = LUA_MULTRET;
    for (uint32_t i = 0; i < calls->num_frames; i++) {
        luaFrame_t *const frame = calls->frames + i, *const callee = i + 1 < calls->num_frames ? frame + 1 : NULL;
        if (frame->func >= live || (callee && callee->func >= live)) return "a call is outside its stack";
        if (callee && callee->func <= frame->func) return "a call is out of place";
        frame->handler = handler;
        frame->top = callee ? callee->func + 1 : live;
        char const *const error = frame->kind == LUA_FRAME_SCRIPT ? lua_script_frame_fits(calls, frame, callee)
                                                                 : lua_c_frame_fits(calls, frame, callee);
        if (error) return error;
        if (frame->kind != LUA_FRAME_SCRIPT) frame->top += LUA_MINSTACK;
        if (frame->top > LUAI_MAXSTACK) return "its stack is too large";
        if (frame->kind == LUA_FRAME_PCALL) handler = 0;
        if (frame->kind == LUA_FRAME_XPCALL) handler = frame->func + 2;
    }
    return lua_open_upvalues_fit(calls);
}
