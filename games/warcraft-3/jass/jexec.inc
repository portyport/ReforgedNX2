/* Synchronous token continuations. Included by jdo.c to share its value and native operations.
 * These frames run to completion within one VM entry and never become snapshot frames. */

#define JASS_EVAL_PAGE_SIZE 32u
#define JASS_EVAL_LIMIT (1u << 18)

typedef enum {
    EXEC_BLOCK, EXEC_LOOP, EXEC_CALL, EXEC_FUNCTION, EXEC_IF, EXEC_LOGIC,
    EXEC_RETURN, EXEC_EXITWHEN, EXEC_ASSIGN, EXEC_ARRAY_READ, EXEC_LANES,
} jassEvalKind_t;

typedef struct {
    jassEvalKind_t kind;
    unsigned phase;
    token_t const *token, *next;
    uint32_t base, operand, count, mask, order_mask;
    jassFunc_t const *func;
    jassAssign_t assign;
    jassdict_t *decl;
    jassVar_t const *item;
    jassVar_t *result;
    jassType_t const *type;
    player_t *previous_player;
    bool writes, lane_context, forced_lane;
} jassEvalFrame_t;

struct jass_eval_page {
    struct jass_eval_page *prev;
    jassEvalFrame_t frames[JASS_EVAL_PAGE_SIZE];
};

static jassEvalFrame_t *jass_evaltop(jass_t *j) {
    return j->eval_page->frames + (j->eval_depth - 1) % JASS_EVAL_PAGE_SIZE;
}

static jassEvalFrame_t *jass_pusheval(jass_t *j, jassEvalKind_t kind, token_t const *token) {
    if (j->eval_depth >= JASS_EVAL_LIMIT) jass_rterror(j, "script continuation limit reached");
    if (!j->eval_page || (j->eval_depth && j->eval_depth % JASS_EVAL_PAGE_SIZE == 0)) {
        struct jass_eval_page *page = jass_alloc(sizeof(*page));
        page->prev = j->eval_page;
        j->eval_page = page;
    }
    j->eval_depth++;
    jassEvalFrame_t *frame = jass_evaltop(j);
    *frame = (jassEvalFrame_t){ .kind = kind, .token = token, .base = j->num_stack };
    return frame;
}

static void jass_popeval(jass_t *j) {
    jassEvalFrame_t *frame = jass_evaltop(j);
    if (frame->lane_context) currentplayer = frame->previous_player;
    if (frame->decl) jass_deletedict(frame->decl);
    if (frame->result) {
        jass_setnull(frame->result);
        jass_free(frame->result);
    }
    j->eval_depth--;
    if (j->eval_depth && j->eval_depth % JASS_EVAL_PAGE_SIZE == 0) {
        struct jass_eval_page *page = j->eval_page;
        j->eval_page = page->prev;
        jass_free(page);
    }
}

static void jass_unwindeval(jass_t *j, uint32_t depth) {
    while (j->eval_depth > depth) jass_popeval(j);
}

static void jass_freeeval(jass_t *j) {
    jass_unwindeval(j, 0);
    SAFE_DELETE(j->eval_page, jass_free);
}

static void jass_startexpr(jass_t *j, token_t const *token) {
    if (!token) return;
    if (token->type != TT_CALL) jass_charge(j, token->type == TT_LOGIC ? 2 : 1);
    switch (token->type) {
        case TT_INTEGER: VM_EvalInteger(j, token); break;
        case TT_REAL: VM_EvalReal(j, token); break;
        case TT_STRING: VM_EvalString(j, token); break;
        case TT_BOOLEAN: VM_EvalBoolean(j, token); break;
        case TT_IDENTIFIER: VM_EvalIdentifier(j, token); break;
        case TT_FOURCC: VM_EvalFourCC(j, token); break;
        case TT_CALL: jass_pusheval(j, EXEC_CALL, token); break;
        case TT_LOGIC: jass_pusheval(j, EXEC_LOGIC, token); break;
        case TT_ARRAYACCESS: jass_pusheval(j, EXEC_ARRAY_READ, token); break;
        default: fprintf(stderr, "Can't evaluate expression token of type %d\n", token->type); break;
    }
}

static void jass_requestexpr(jass_t *j, jassEvalFrame_t *frame, token_t const *token) {
    frame->operand = j->num_stack;
    jass_startexpr(j, token);
}

static void jass_startblock(jass_t *j, token_t const *token) {
    if (token) jass_pusheval(j, EXEC_BLOCK, token);
}

static void jass_startfunction(jass_t *j, uint32_t args, jassFunc_t const *func) {
    jass_t *root = jass_root(j);
    jassEvalFrame_t *frame = jass_pusheval(j, EXEC_FUNCTION, NULL);
    frame->base = j->num_stack - args - 1;
    frame->operand = j->stack_base;
    frame->func = root->calling_function;
    j->stack_base = frame->base;
    jassVar_t *slot = jass_slot(j, frame->base);
    slot->env.done = false;
    slot->env.break_pending = false;
    slot->env.returnstack = UINT32_MAX;
    slot->env.lane_frame = currentplayer != NULL;
    jassdict_t **tail = &slot->env.locals;
    uint32_t argnum = 1;
    FOR_EACH_LIST(jassarg_t const, arg, func->args) {
        jassdict_t *local = JASSALLOC(jassdict_t);
        *local = (jassdict_t){ .key = arg->name, .value.type = arg->type, .argument = true };
        *tail = local;
        tail = &local->next;
        if (argnum <= args) jass_copy(j, &local->value, jass_slot(j, frame->base + argnum));
        argnum++;
    }
    root->calling_function = func;
    jass_startblock(j, func->code);
}

#ifdef WC3_TRACE_AI
static void jass_traceexpr(jass_t *j, token_t const *token, uint32_t base, bool entering) {
    if (!jass_host.FunctionTrace || strcmp(token->primary, "PrepSuicideOnPlayer")) return;
    jasscoroutine_t *co = jass_root(j)->current_coroutine;
    bool const result = !entering && !(co && co->yielded) && j->num_stack > base && jass_toboolean(j, -1);
    char const *phase = entering ? "expression_enter" : co && co->yielded ? "expression_yielded" :
        result ? "expression_return_true" : "expression_return_false";
    jass_host.FunctionTrace(j, co, token->primary, phase);
}
#endif

static void jass_stepcall(jass_t *j, jassEvalFrame_t *frame) {
    enum { CALL_SETUP, CALL_ARGUMENT, CALL_RETURN };
    token_t const *token = frame->token;
    if (frame->phase == CALL_RETURN) {
#ifdef WC3_TRACE_AI
        jass_traceexpr(j, token, frame->base, false);
#endif
        if (frame->writes) jass_discard(j, j->num_stack - frame->base);
        jass_popeval(j);
        return;
    }
    if (frame->phase == CALL_SETUP) {
        if (!strcmp(token->primary, "CommentString") && token->args) {
            fprintf(stdout, "%s\n", token->args->primary);
            jass_popeval(j);
            return;
        }
        frame->func = find_function(j, token->primary);
        if (frame->func) {
            if (frame->func->native && !frame->func->nativefunc) jass_missingcall(j, token->primary, true);
            jass_pushfunction(j, frame->func);
        } else {
            jassCFunction_t native = find_cfunction(j, token->primary);
            if (!native) jass_missingcall(j, token->primary, false);
            jass_pushcfunction(j, native);
            jass_rawcode_lookup(token->primary, &frame->mask, &frame->order_mask);
        }
        frame->next = token->args;
    } else {
        if (j->num_stack == frame->operand) jass_pushnull(j);
        frame->count++;
    }
    if (frame->next) {
        token_t const *arg = frame->next;
        frame->next = arg->next;
        frame->phase = CALL_ARGUMENT;
        jass_requestexpr(j, frame, arg);
        return;
    }
#ifdef WC3_TRACE_AI
    if (frame->func) jass_traceexpr(j, token, frame->base, true);
#endif
    if (frame->func && !frame->func->nativefunc) {
        jass_script_cost(j, frame->count);
        frame->phase = CALL_RETURN;
        jass_startfunction(j, frame->count, frame->func);
        return;
    }
    /* Binary operators save and restore the first operand. A unary operator only executes. */
    bool const unary = frame->count == 1 && (!strcmp(token->primary, "__unm") || !strcmp(token->primary, "__not"));
    jass_charge(j, unary ? 1 : 1 + frame->count);
    jass_rawcode_swap_args(j, j->num_stack - frame->count, frame->mask, frame->order_mask);
    if (jass_hasperplayerargs(j, frame->count)) jass_callperplayer(j, frame->count, token->primary);
    else jass_native_call(j, frame->count);
    if (((frame->mask | frame->order_mask) & JASS_RAWCODE_RESULT) && j->num_stack > frame->base)
        jass_rawcode_swap_var(jass_topvalue(j), !(frame->mask & JASS_RAWCODE_RESULT));
#ifdef WC3_TRACE_AI
    if (frame->func) jass_traceexpr(j, token, frame->base, false);
#endif
    if (frame->writes) jass_discard(j, j->num_stack - frame->base);
    jass_popeval(j);
}

static void jass_steplogic(jass_t *j, jassEvalFrame_t *frame) {
    bool const is_or = !strcmp(frame->token->primary, "__or");
    if (frame->phase == 0) {
        frame->phase = 1;
        jass_requestexpr(j, frame, frame->token->args);
        return;
    }
    if (j->num_stack == frame->operand) jass_pushnull(j);
    uint32_t const mask = jass_popmask(j);
    if (frame->phase == 2) jass_pushmask(j, is_or ? frame->mask | mask : frame->mask & mask);
    else if (mask == (is_or ? BZ_JASS_ALL_LANES : 0)) {
        jass_charge(j, 1); /* Short circuit supplies the result without evaluating the right operand. */
        jass_pushboolean(j, is_or);
    } else {
        frame->mask = mask;
        frame->phase = 2;
        jass_requestexpr(j, frame, frame->token->args->next);
        return;
    }
    jass_popeval(j);
}

static void jass_eval_lanes(jassEvalFrame_t *frame, bool writes) {
    frame->kind = EXEC_LANES;
    frame->phase = 0;
    frame->count = 0;
    frame->lane_context = true;
    frame->previous_player = currentplayer;
    frame->writes = writes;
}

static void jass_step_lanes(jass_t *j, jassEvalFrame_t *frame) {
    if (frame->phase && !frame->writes) {
        if (j->num_stack == frame->operand) jass_pushnull(j);
        if (!frame->result) frame->result = JASSALLOC(jassVar_t);
        jass_poplane(j, frame->result, frame->count - 1);
        jass_discard(j, j->num_stack - frame->operand);
    }
    while (frame->count < BZ_JASS_LANES) {
        if (!jass_enterlane(frame->count++)) continue;
        frame->phase = 1;
        frame->operand = j->num_stack;
        if (frame->writes) jass_pusheval(j, EXEC_ASSIGN, frame->token)->forced_lane = true;
        else jass_startexpr(j, frame->token);
        return;
    }
    if (!frame->writes) {
        if (frame->result) jass_pushlanes(j, frame->result);
        else jass_pushnull(j);
    }
    jass_popeval(j);
}

static void jass_step_array_read(jass_t *j, jassEvalFrame_t *frame) {
    if (!frame->phase) {
        frame->phase = 1;
        frame->next = frame->token;
        jass_requestexpr(j, frame, frame->next->index);
        return;
    }
    if (j->num_stack - frame->operand != 1) jass_pushnull(j);
    if (jass_topvalue(j)->lanes) {
        jass_discard(j, 1);
        jass_eval_lanes(frame, false);
        return;
    }
    int32_t const index = jass_popinteger(j);
    if (frame->next == frame->token) {
        cstring_t const name = frame->token->primary;
        jassVar_t const *var = find_dict(jass_stackvalue(j, 0)->env.locals, name);
        if (!var) var = find_global(j, name);
        if (!var) { jass_pushnull(j); jass_popeval(j); return; }
        frame->item = var;
        frame->type = var->type;
    }
    frame->item = frame->item && index >= 0 ? find_array_value(frame->item, (uint32_t)index) : NULL;
    if ((frame->next = frame->next->body)) jass_requestexpr(j, frame, frame->next->index);
    else {
        if (frame->item) jass_pushvalue(j, frame->item);
        else jass_push_array_default(j, frame->type);
        jass_popeval(j);
    }
}

static void jass_startassign_value(jass_t *j, jassEvalFrame_t *frame) {
    frame->base = j->num_stack;
    if (frame->assign.op) {
        jassCFunction_t op = find_cfunction(j, frame->assign.op);
        assert(op);
        jassVar_t const empty = { .type = frame->type };
        jass_pushcfunction(j, op);
        jass_pushvalue(j, frame->assign.dest ? frame->assign.dest : &empty);
    }
    jass_requestexpr(j, frame, frame->assign.init);
}

static void jass_finishassign(jass_t *j, jassEvalFrame_t *frame) {
    /* Array stores preserve the index across the right hand side. Locals also declare a slot. */
    jass_charge(j, 1 + 2 * (frame->token->index != NULL) + (frame->token->type == TT_VARDECL));
    if (frame->assign.op) {
        if (j->num_stack == frame->operand) jass_pushnull(j);
        jass_native_call(j, 2);
    }
    uint32_t count = j->num_stack - frame->base;
    jassAssign_t const *a = &frame->assign;
    if (frame->token->index && count != 1) {
        jass_pushnull(j);
        count++;
    }
    if (count && a->dest) {
        float const before = jass_numbervalue(a->dest);
        jass_assign(j, a->dest, jass_topvalue(j), a->lanewrite);
        jass_discard(j, count);
        /* 1.29.2 does not count what a globals block sets, but takes one off when the script first sets that global to
         * something else. So `timer t = CreateTimer()` gives its living timer's number to the next object right then,
         * and Random Farm TD, which reads the version from such a number, blacked the screen without it (#2897). */
        if (frame->token->type == TT_GLOBAL) jass_countvar(a->dest, false);
        if (!frame->token->index && a->name && jass_host.VariableChanged && jass_getvarbasetype(a->dest) == jasstype_real)
            jass_host.VariableChanged(a->name, before, jass_numbervalue(a->dest));
    } else jass_discard(j, count);
    if (frame->decl) {
        if (frame->token->type == TT_GLOBAL) jass_addglobal(j, frame->decl);
        else {
            ADD_TO_LIST(frame->decl, jass_stackvalue(j, 0)->env.locals);
        }
        frame->decl = NULL;
    }
    jass_popeval(j);
}

static void jass_stepassign(jass_t *j, jassEvalFrame_t *frame) {
    enum { ASSIGN_SETUP, ASSIGN_INDEX, ASSIGN_VALUE };
    token_t const *token = frame->token;
    if (frame->phase == ASSIGN_VALUE) { jass_finishassign(j, frame); return; }
    if (frame->phase == ASSIGN_SETUP) {
        if (token->type == TT_SET) {
            jassVar_t *dest = find_dict(jass_stackvalue(j, 0)->env.locals, token->secondary);
            bool const local = dest != NULL;
            if (!dest) dest = find_global(j, token->secondary);
            if (!dest) { fprintf(stderr, "Can't find variable %s\n", token->secondary); jass_popeval(j); return; }
            frame->assign = (jassAssign_t){ .dest = dest, .init = token->init, .op = token->primary,
                .name = local ? NULL : token->secondary,
                .lanewrite = frame->forced_lane || !local || !jass_stackvalue(j, 0)->env.lane_frame };
            frame->type = dest->type;
        } else {
            frame->decl = jass_declare(j, token);
            frame->assign = (jassAssign_t){ .dest = &frame->decl->value, .init = token->init };
        }
        frame->next = token->index ? token : NULL;
    } else {
        if (j->num_stack - frame->operand != 1) jass_pushnull(j);
        if (frame->next == token && jass_topvalue(j)->lanes) {
            jass_discard(j, 1);
            jass_eval_lanes(frame, true);
            return;
        }
        int32_t const index = jass_popinteger(j);
        jassVar_t *dest = frame->assign.dest;
        frame->assign.dest = dest && index >= 0 ? ensure_array_value(j, dest, (uint32_t)index) : NULL;
        frame->next = frame->next->body;
    }
    if (frame->next) {
        frame->phase = ASSIGN_INDEX;
        jass_requestexpr(j, frame, frame->next->index);
    } else {
        frame->phase = ASSIGN_VALUE;
        jass_startassign_value(j, frame);
    }
}

static void jass_stepif(jass_t *j, jassEvalFrame_t *frame) {
    enum { IF_SETUP, IF_CONDITION, IF_BODY, IF_LANE, IF_LANE_CONDITION, IF_LANE_BODY };
    if (frame->phase == IF_BODY) {
        /* Returning from the branch skips the join at endif. */
        if (frame->next->body && !jass_mustreturn(j)) jass_charge(j, 1);
        jass_popeval(j);
        return;
    }
    if (frame->phase == IF_SETUP) frame->next = frame->token;
    if (frame->phase == IF_CONDITION) {
        if (j->num_stack == frame->operand) jass_pushnull(j);
        frame->mask = jass_popmask(j);
        if (!frame->mask) {
            if (frame->next->body) jass_charge(j, 1);
            frame->next = frame->next->elseblock;
        } else if (frame->mask == BZ_JASS_ALL_LANES) {
            frame->phase = IF_BODY;
            jass_startblock(j, frame->next->body);
            return;
        } else {
            frame->token = frame->next;
            frame->phase = IF_LANE;
            frame->lane_context = true;
            frame->previous_player = currentplayer;
        }
    }
    if (frame->phase <= IF_CONDITION) {
        if (!frame->next) { jass_popeval(j); return; }
        if (!frame->next->condition) {
            frame->phase = IF_BODY;
            jass_startblock(j, frame->next->body);
        } else {
            frame->phase = IF_CONDITION;
            if (frame->next->body || frame->next->elseblock) jass_charge(j, 1);
            jass_requestexpr(j, frame, frame->next->condition);
        }
        return;
    }
    if (frame->phase == IF_LANE_BODY) {
        if (jass_yielded(j) || jass_mustreturn(j)) {
            if (!jass_yielded(j) && frame->count < BZ_JASS_LANES)
                jass_perplayerlimit("return", "inside a per-player branch ends the function for every player");
            jass_popeval(j);
            return;
        }
        frame->phase = IF_LANE;
    } else if (frame->phase == IF_LANE_CONDITION) {
        if (j->num_stack > frame->operand && jass_popboolean(j)) {
            frame->phase = IF_LANE_BODY;
            jass_startblock(j, frame->next->body);
            return;
        }
        frame->next = frame->next->elseblock;
    }
    for (;;) {
        if (frame->phase == IF_LANE) {
            if (frame->count == BZ_JASS_LANES) { jass_popeval(j); return; }
            uint32_t const lane = frame->count++;
            if (!jass_enterlane(lane)) continue;
            if (frame->mask >> lane & 1u) {
                frame->phase = IF_LANE_BODY;
                jass_startblock(j, frame->token->body);
                return;
            }
            frame->next = frame->token->elseblock;
        }
        if (frame->next) {
            if (!frame->next->condition) {
                frame->phase = IF_LANE_BODY;
                jass_startblock(j, frame->next->body);
            } else {
                frame->phase = IF_LANE_CONDITION;
                jass_requestexpr(j, frame, frame->next->condition);
            }
            return;
        }
        frame->phase = IF_LANE_BODY;
        return;
    }
}

static void jass_startstatement(jass_t *j, token_t const *token) {
    switch (token->type) {
        case TT_TYPEDEF: eval_TYPEDEF(j, token); break;
        case TT_FUNCTION: eval_FUNCTION(j, token); break;
        case TT_IF: jass_pusheval(j, EXEC_IF, token); break;
        case TT_LOOP: jass_pusheval(j, EXEC_LOOP, token); break;
        case TT_SET: case TT_VARDECL: case TT_GLOBAL: jass_pusheval(j, EXEC_ASSIGN, token); break;
        case TT_RETURN: jass_pusheval(j, EXEC_RETURN, token); break;
        case TT_EXITWHEN: jass_pusheval(j, EXEC_EXITWHEN, token); break;
        case TT_CALL: jass_pusheval(j, EXEC_CALL, token)->writes = true; break;
        default: fprintf(stderr, "Can't evaluate token of type %d\n", token->type); break;
    }
}

static void jass_step_control(jass_t *j, jassEvalFrame_t *frame) {
    jassVar_t *env = jass_stackvalue(j, 0);
    switch (frame->kind) {
        case EXEC_BLOCK:
            if (!frame->token || env->env.done || env->env.break_pending || jass_yielded(j)) jass_popeval(j);
            else {
                token_t const *token = frame->token;
                frame->token = token->next;
                jass_startstatement(j, token);
            }
            break;
        case EXEC_LOOP:
            if (env->env.done || env->env.break_pending || jass_yielded(j)) {
                if (!env->env.done && !jass_yielded(j)) env->env.break_pending = false;
                jass_popeval(j);
            } else {
                if (frame->count++ > INF_LOOP_PROTECTION) jass_looplimit(j);
                if (frame->count > 1) jass_charge(j, 1);
                jass_startblock(j, frame->token->body);
            }
            break;
        case EXEC_RETURN:
            if (!frame->phase) {
                jass_setreturn(j);
                frame->phase = 1;
                jass_requestexpr(j, frame, frame->token->body);
            } else {
                jass_finishreturn(j, j->num_stack - frame->operand, jass_root(j)->calling_function);
                jass_popeval(j);
            }
            break;
        case EXEC_EXITWHEN:
            if (!frame->phase) {
                frame->phase = 1;
                jass_requestexpr(j, frame, frame->token->condition);
            } else {
                jass_charge(j, 1);
                if (jass_popboolean(j)) env->env.break_pending = true;
                jass_popeval(j);
            }
            break;
        default: assert(false); break;
    }
}

static void jass_runeval(jass_t *j, uint32_t depth) {
    while (j->eval_depth > depth) {
        jassEvalFrame_t *frame = jass_evaltop(j);
        switch (frame->kind) {
            case EXEC_CALL: jass_stepcall(j, frame); break;
            case EXEC_FUNCTION: {
                uint32_t const returned = jass_slot(j, frame->base)->env.returnstack;
                jass_root(j)->calling_function = frame->func;
                jass_finishcall(j, frame->base, frame->operand, returned == UINT32_MAX ? 0 : j->num_stack - returned);
                jass_popeval(j);
                break;
            }
            case EXEC_LOGIC: jass_steplogic(j, frame); break;
            case EXEC_IF: jass_stepif(j, frame); break;
            case EXEC_LANES: jass_step_lanes(j, frame); break;
            case EXEC_ARRAY_READ: jass_step_array_read(j, frame); break;
            case EXEC_ASSIGN: jass_stepassign(j, frame); break;
            default: jass_step_control(j, frame); break;
        }
    }
}

static uint32_t jass_execute_function(jass_t *j, uint32_t args, jassFunc_t const *func) {
    uint32_t const depth = j->eval_depth, base = j->num_stack - args - 1;
    jass_startfunction(j, args, func);
    jass_runeval(j, depth);
    return j->num_stack - base;
}

static uint32_t jass_dotoken(jass_t *j, token_t const *token) {
    uint32_t const depth = j->eval_depth, base = j->num_stack;
    jass_startexpr(j, token);
    jass_runeval(j, depth);
    return j->num_stack - base;
}

static void eval_SINGLETOKEN(jass_t *j, token_t const *token) {
    uint32_t const depth = j->eval_depth;
    jass_startstatement(j, token);
    jass_runeval(j, depth);
}

static void eval_VARDECL(jass_t *j, token_t const *token) { eval_SINGLETOKEN(j, token); }

static void eval_TOKENS(jass_t *j, token_t const *token) {
    uint32_t const depth = j->eval_depth;
    jass_startblock(j, token);
    jass_runeval(j, depth);
}
