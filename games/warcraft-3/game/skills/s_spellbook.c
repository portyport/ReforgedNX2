#include "s_skills.h"
#include "../hud/hud_local.h"
#include "../hud/command_card_refresh.h"
#include "../world/g_day_night.h"

/* Spell Book (Aspb) runtime container, passive ownership, shared cooldowns, and
 * command-card submenu (issue #2823, docs/games/warcraft-3/spell-book.md).
 *
 * Retail 1.29.2 rules measured via oww retail:
 * - DataA (spb1) lists contained abilities; DataB (spb2) enables shared cooldown;
 *   DataC/DataD (spb3/spb4) bound min/max selected spells (deterministic prefix
 *   when min >= max, random subset preserving order when min < max); DataE (spb5)
 *   sets the Base Order ID (default "spellbook").
 * - Owned Spell Books (unit abilList, UnitAddAbility, learned Hero skill, or
 *   carried item) activate every selected contained ability on the unit — even
 *   when disabled via SetPlayerAbilityAvailable — while hiding contained spells
 *   from the root card. Level changes and removals swap/revert contained passives.
 * - Submenus are keyed by Base Order ID (merging enabled and disabled books on
 *   the unit that share DataE), lay out spells sequentially in slots 0..10
 *   (ignoring contained Buttonpos, preserving blank cells for disabled spells,
 *   showing passive indicators), and place CmdCancel at (3,2).
 * - Casting with spb2=1 puts the book (and same-DataE spb2=1 peers) on the cast
 *   spell's cooldown (not the book's Cool) and closes back to root; spb2=0 (or a
 *   0s-cooldown spell) keeps the submenu open. Cancelling target mode returns to
 *   the open Spell Book submenu. */

#define SB_CODE MAKEFOURCC('A','s','p','b') // rawcode; Spell Book base class
#define SB_MAX_SPELLS 11u // cells; 12 command-card slots minus Cancel at (3,2)
#define SB_MAX_BOOKS_PER_UNIT 16u // cap; distinct owned Spell Books per unit, one per MAX_ABILITIES (a Custom Hero Line War Hero has nine)
#define SB_CLIENT_SLOTS (sizeof(uint32_t) * CHAR_BIT) // per-view slots indexed by G_ClientViewBit

typedef struct {
    uint32_t book_code;
    uint32_t book_level;
    edict_t *source_item;
    uint32_t source_item_spawn_time;
    uint32_t selected[SB_MAX_SPELLS];
    uint8_t count;
    uint16_t enabled_mask;
} spellBookEntry_t;

typedef struct {
    uint32_t edict_num;
    uint32_t spawn_time;
    spellBookEntry_t books[SB_MAX_BOOKS_PER_UNIT];
    uint8_t book_count;
} spellBookUnit_t;

typedef struct {
    bool active;
    bool in_target_mode;
    char base_order[32];
    uint32_t book_code;
    edict_t *source_item;
    uint32_t source_item_spawn_time;
} spellBookClient_t;

static spellBookUnit_t *sb_units;
static uint32_t sb_unit_count;
static uint32_t sb_unit_cap;
static spellBookClient_t sb_clients[SB_CLIENT_SLOTS];

/* Pure re-entrant comma-separated FOURCC reader (never uses parse_segment's static buffer). */
static bool sb_next_fourcc(cstring_t *cursor, uint32_t *out) {
    cstring_t p = *cursor;
    while (p && *p) {
        cstring_t start, end;
        while (*p == ',' || isspace((unsigned char)*p)) p++;
        if (!*p) break;
        start = p;
        while (*p && *p != ',') p++;
        end = p;
        while (end > start && isspace((unsigned char)end[-1])) end--;
        if (*p == ',') p++;
        if (end - start == 4) {
            uint32_t id = 0;
            memcpy(&id, start, 4);
            *cursor = p;
            *out = id;
            return true;
        }
    }
    *cursor = p;
    return false;
}

bool S_IsSpellBook(uint32_t code) {
    return code != 0 && G_AbilityCode(code) == SB_CODE;
}

static uint32_t sb_runtime_rank(edict_t const *unit, uint32_t code) {
    FOR_LOOP(i, unit && unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (ha->level && ha->code == code) return ha->level;
    }
    return 0;
}

static uint32_t sb_book_level(edict_t const *unit, uint32_t book_code, edict_t const *source_item) {
    uint32_t rank;
    if (source_item) return 1u;
    rank = sb_runtime_rank(unit, book_code);
    return rank ? rank : 1u;
}

cstring_t S_SpellBookOrder(edict_t const *unit, uint32_t book_code) {
    uint32_t const lvl = unit ? sb_book_level(unit, book_code, NULL) : 1u;
    cstring_t text = book_code ? G_AbilityLevel(book_code, lvl)->data[4].text : NULL; /* spb5 / DataE */
    if (!text || !*text || !strcmp(text, "-") || !strcmp(text, "_")) return "spellbook";
    return text;
}

static bool sb_book_shared_cd(edict_t const *unit, uint32_t book_code, edict_t const *source_item) {
    uint32_t const lvl = sb_book_level(unit, book_code, source_item);
    return G_AbilityLevel(book_code, lvl)->data[1].number != 0.0f; /* spb2 / DataB */
}

static bool sb_same_order(cstring_t a, cstring_t b) {
    uint32_t const id_a = G_OrderId(a), id_b = G_OrderId(b);
    if (id_a && id_b) return id_a == id_b;
    return a && b && !strcasecmp(a, b);
}

static uint8_t sb_select_spells(uint32_t book_code, uint32_t level, uint32_t out[SB_MAX_SPELLS]) {
    abilityLevel_t const *row = G_AbilityLevel(book_code, level);
    cstring_t cur = row->data[0].text; /* spb1 / DataA */
    uint32_t all[SB_MAX_SPELLS];
    uint8_t total = 0;
    uint32_t raw = 0;
    int32_t min_s, max_s, chosen;
    uint8_t keep[SB_MAX_SPELLS], remain, out_n = 0;

    if (!cur || !*cur || !strcmp(cur, "-") || !strcmp(cur, "_")) return 0;
    while (total < SB_MAX_SPELLS && sb_next_fourcc(&cur, &raw)) {
        if (!raw || raw == book_code) continue;
        all[total++] = raw;
    }
    if (!total) return 0;
    min_s = MAX(0, (int32_t)row->data[2].number); /* spb3 / DataC */
    max_s = MIN((int32_t)total, (int32_t)row->data[3].number); /* spb4 / DataD */
    if (max_s <= 0) return 0;
    /* Fix (#3238): a maximum at or below the minimum holds the first spells of the list, as many as the maximum; a
     * higher one a random count above the minimum, up to the maximum, in list order (input-book-picks.j, 60 units per
     * book). The minimum itself was one of the counts, so the one-spell books of Custom Hero Line War, 0 to 5, came up
     * empty for every second Hero, and a book of 0 to 0 held its whole list instead of nothing. */
    chosen = min_s < max_s ? min_s + 1 + (int32_t)(G_Rand() % (uint32_t)(max_s - min_s)) : max_s;
    if (min_s >= max_s || chosen == total) {
        memcpy(out, all, (size_t)chosen * sizeof(*out));
        return (uint8_t)chosen;
    }
    FOR_LOOP(i, total) keep[i] = 1;
    for (remain = total; remain > (uint8_t)chosen; remain--) {
        uint8_t pick = (uint8_t)(G_Rand() % remain), seen = 0;
        FOR_LOOP(i, total) {
            if (!keep[i]) continue;
            if (seen++ == pick) { keep[i] = 0; break; }
        }
    }
    FOR_LOOP(i, total) if (keep[i]) out[out_n++] = all[i];
    return out_n;
}

static spellBookUnit_t *sb_find_unit(edict_t const *unit) {
    if (!unit || !sb_unit_count) return NULL;
    uint32_t const num = (uint32_t)(unit - g_edicts);
    FOR_LOOP(i, sb_unit_count) {
        if (sb_units[i].edict_num == num && sb_units[i].spawn_time == unit->spawn_time)
            return sb_units + i;
    }
    return NULL;
}

static spellBookUnit_t *sb_get_or_add_unit(edict_t const *unit) {
    spellBookUnit_t *u = sb_find_unit(unit);
    if (u) return u;
    if (sb_unit_count == sb_unit_cap) {
        uint32_t const next_cap = sb_unit_cap ? sb_unit_cap * 2u : 16u;
        spellBookUnit_t *grown = realloc(sb_units, next_cap * sizeof(*grown));
        if (!grown) return NULL;
        sb_units = grown;
        sb_unit_cap = next_cap;
    }
    u = sb_units + sb_unit_count++;
    memset(u, 0, sizeof(*u));
    u->edict_num = (uint32_t)(unit - g_edicts);
    u->spawn_time = unit->spawn_time;
    return u;
}

static spellBookEntry_t *sb_find_entry(spellBookUnit_t *u, uint32_t book_code, edict_t const *source_item) {
    uint32_t const item_spawn = source_item ? source_item->spawn_time : 0;
    if (!u) return NULL;
    FOR_LOOP(i, u->book_count) {
        spellBookEntry_t *e = u->books + i;
        if (e->book_code == book_code && e->source_item == source_item &&
            e->source_item_spawn_time == item_spawn)
            return e;
    }
    return NULL;
}

static void sb_notify_unit_changed(edict_t *unit, bool touched_eng) {
    if (!unit) return;
    if (touched_eng) S_EngineeringOnChanged(unit);
    else {
        S_AuraProviderOwnershipChanged(unit);
        G_ResetHeroPassiveCaches();
        G_InvalidateUnitInfoPanel(unit);
        G_InvalidateUnitCommands(unit);
    }
}

static void sb_enable_book(edict_t *unit, uint32_t book_code, uint32_t level, edict_t *source_item) {
    spellBookUnit_t *u;
    spellBookEntry_t *entry;
    bool touched_eng = false;

    if (!unit || !book_code || !level) return;
    u = sb_get_or_add_unit(unit);
    if (!u) return;
    entry = sb_find_entry(u, book_code, source_item);
    if (entry && entry->book_level == level) return;
    if (!entry) {
        if (u->book_count >= SB_MAX_BOOKS_PER_UNIT) {
            fprintf(stderr, "Spell Book: '%.4s' is past the %u a unit may have\n", (cstring_t)&book_code, SB_MAX_BOOKS_PER_UNIT);
            return;
        }
        entry = u->books + u->book_count++;
        memset(entry, 0, sizeof(*entry));
        entry->book_code = book_code;
        entry->source_item = source_item;
        entry->source_item_spawn_time = source_item ? source_item->spawn_time : 0;
    }
    entry->book_level = level;
    entry->count = sb_select_spells(book_code, level, entry->selected);
    entry->enabled_mask = 0;
    FOR_LOOP(i, entry->count) {
        uint32_t const child = entry->selected[i];
        if (!child || G_ActorSkillRemoved(unit, child)) continue;
        entry->enabled_mask |= (uint16_t)(1u << i);
        S_EnableAbility(unit, child);
        if (S_EngineeringIsContainerOrUpgrade(child)) touched_eng = true;
    }
    sb_notify_unit_changed(unit, touched_eng);
}

static void sb_clear_contained_rank(edict_t *unit, uint32_t child) {
    char id[5] = { 0 };
    if (!unit || !unit->unit_state || !child || G_HeroHasCandidateSkill(unit, child)) return;
    memcpy(id, &child, 4);
    if (G_ActorHasSkill(unit, id)) return;
    FOR_LOOP(i, MAX_HERO_ABILITIES) {
        if (unit->unit_state->ranks[i].code == child) {
            unit->unit_state->ranks[i].code = 0;
            unit->unit_state->ranks[i].level = 0;
        }
    }
}

static void sb_disable_entry(edict_t *unit, spellBookUnit_t *u, uint32_t idx,
                             uint32_t const *keep, uint32_t keep_count) {
    spellBookEntry_t entry = u->books[idx];
    bool touched_eng = false;

    u->books[idx] = u->books[--u->book_count];
    FOR_LOOP(i, entry.count) {
        uint32_t const child = entry.selected[i];
        bool kept = false;
        if (!(entry.enabled_mask & (uint16_t)(1u << i))) continue;
        FOR_LOOP(k, keep_count) if (keep[k] == child) { kept = true; break; }
        S_DisableAbility(unit, child);
        if (!kept) {
            S_SpellForgetUnitCooldowns(unit, child);
            sb_clear_contained_rank(unit, child);
        }
        if (S_EngineeringIsContainerOrUpgrade(child)) touched_eng = true;
    }
    sb_notify_unit_changed(unit, touched_eng);
}

static void sb_disable_book(edict_t *unit, uint32_t book_code, edict_t const *source_item) {
    spellBookUnit_t *u = sb_find_unit(unit);
    uint32_t const item_spawn = source_item ? source_item->spawn_time : 0;
    if (!u) return;
    FOR_LOOP(i, u->book_count) {
        spellBookEntry_t const *e = u->books + i;
        if (e->book_code == book_code && e->source_item == source_item &&
            e->source_item_spawn_time == item_spawn) {
            sb_disable_entry(unit, u, i, NULL, 0);
            return;
        }
    }
}

void S_SpellBookOnLevelChanged(edict_t *unit, uint32_t book_code, uint32_t new_level) {
    spellBookUnit_t *u;
    uint32_t next_spells[SB_MAX_SPELLS];
    uint8_t next_count;
    if (!unit || !S_IsSpellBook(book_code)) return;
    next_count = new_level ? sb_select_spells(book_code, new_level, next_spells) : 0;
    u = sb_find_unit(unit);
    if (u) {
        FOR_LOOP(i, u->book_count) {
            if (u->books[i].book_code == book_code && !u->books[i].source_item) {
                sb_disable_entry(unit, u, i, next_spells, next_count);
                break;
            }
        }
    }
    if (new_level) sb_enable_book(unit, book_code, new_level, NULL);
}

bool S_SpellBookRemoveContained(edict_t *unit, uint32_t child_code) {
    spellBookUnit_t *u = sb_find_unit(unit);
    bool removed = false, touched_eng = false;
    if (!u || !child_code) return false;
    FOR_LOOP(i, u->book_count) {
        spellBookEntry_t *e = u->books + i;
        FOR_LOOP(j, e->count) {
            if (e->selected[j] != child_code) continue;
            if (e->enabled_mask & (uint16_t)(1u << j)) {
                e->enabled_mask &= (uint16_t)~(1u << j);
                S_DisableAbility(unit, child_code);
                sb_clear_contained_rank(unit, child_code);
                if (S_EngineeringIsContainerOrUpgrade(child_code)) touched_eng = true;
            }
            removed = true;
        }
    }
    if (removed) sb_notify_unit_changed(unit, touched_eng);
    return removed;
}

void S_SpellBookFreeEdict(edict_t const *unit) {
    if (!unit || !sb_unit_count) return;
    uint32_t const num = (uint32_t)(unit - g_edicts);
    FOR_LOOP(i, sb_unit_count) {
        if (sb_units[i].edict_num == num) {
            sb_units[i] = sb_units[--sb_unit_count];
            return;
        }
    }
}

void S_SpellBookReset(void) {
    free(sb_units);
    sb_units = NULL;
    sb_unit_count = sb_unit_cap = 0;
    memset(sb_clients, 0, sizeof(sb_clients));
}

/* Collect owned Spell Books on unit in canonical ownership order:
 * 1. Learned Hero ranks (not in overrides.added)
 * 2. UnitAbilities::abilList (non-hero, not removed)
 * 3. overrides.added[]
 * 4. Usable carried items (e.g. sbok / custom Spell Book items) */
typedef struct {
    uint32_t book_code;
    uint32_t level;
    edict_t *source_item;
} sbOwnedBook_t;

static bool sb_in_added(edict_t const *unit, uint32_t code) {
    FOR_LOOP(i, unit && unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0)
        if (unit->unit_state->overrides.added[i] == code) return true;
    return false;
}

static uint32_t sb_collect_owned_books(edict_t const *unit, sbOwnedBook_t *out, uint32_t cap) {
    uint32_t count = 0;
    if (!unit || !cap) return 0;
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (!ha->level || !S_IsSpellBook(ha->code) || sb_in_added(unit, ha->code)) continue;
        if (count < cap) out[count++] = MAKE(sbOwnedBook_t, .book_code = ha->code, .level = ha->level);
    }
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        cstring_t cur = unit->data.UnitAbilities->abilList;
        uint32_t code = 0;
        while (sb_next_fourcc(&cur, &code) && count < cap) {
            if (!S_IsSpellBook(code) || G_ActorSkillRemoved(unit, code) || G_AbilityData(code)->hero) continue;
            uint32_t const rank = sb_runtime_rank(unit, code);
            out[count++] = MAKE(sbOwnedBook_t, .book_code = code, .level = rank ? rank : 1u);
        }
    }
    FOR_LOOP(i, unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        if (!S_IsSpellBook(code) || count >= cap) continue;
        uint32_t const rank = sb_runtime_rank(unit, code);
        out[count++] = MAKE(sbOwnedBook_t, .book_code = code, .level = rank ? rank : 1u);
    }
    if (unit->inventory && G_InventoryCanUseItems((edict_t *)unit)) {
        FOR_LOOP(slot, G_EffectSlots(unit)) {
            edict_t *item = G_InventoryItem((edict_t *)unit, slot);
            cstring_t cur = item ? G_ItemAbilityList(item) : NULL;
            uint32_t code = 0;
            while (cur && sb_next_fourcc(&cur, &code) && count < cap) {
                if (S_IsSpellBook(code))
                    out[count++] = MAKE(sbOwnedBook_t, .book_code = code, .level = 1u, .source_item = item);
            }
        }
    }
    return count;
}

static uint8_t sb_entry_spells(edict_t const *unit, sbOwnedBook_t const *book, uint32_t out[SB_MAX_SPELLS]) {
    spellBookUnit_t *u = sb_find_unit(unit);
    spellBookEntry_t const *e = sb_find_entry(u, book->book_code, book->source_item);
    if (e && e->book_level == book->level) {
        memcpy(out, e->selected, e->count * sizeof(*out));
        return e->count;
    }
    return sb_select_spells(book->book_code, book->level, out);
}

uint32_t S_SpellBookCollectContained(edict_t const *unit, uint32_t *codes, uint32_t capacity) {
    sbOwnedBook_t books[SB_MAX_BOOKS_PER_UNIT];
    uint32_t book_count, out_count = 0;
    if (!unit || !codes || !capacity) return 0;
    /* Fast path: skip units that cannot own any Spell Book. */
    if (!sb_unit_count && !unit->inventory && !unit->unit_state &&
        (!unit->data.UnitAbilities || !unit->data.UnitAbilities->abilList))
        return 0;
    book_count = sb_collect_owned_books(unit, books, SB_MAX_BOOKS_PER_UNIT);
    FOR_LOOP(b, book_count) {
        uint32_t spells[SB_MAX_SPELLS];
        uint8_t const n = sb_entry_spells(unit, books + b, spells);
        FOR_LOOP(i, n) {
            uint32_t const child = spells[i];
            if (!child || G_ActorSkillRemoved(unit, child) || out_count >= capacity) continue;
            codes[out_count++] = child;
        }
    }
    return out_count;
}

bool S_SpellBookOwnsContained(edict_t const *unit, uint32_t abilcode) {
    uint32_t contained[SB_MAX_BOOKS_PER_UNIT * SB_MAX_SPELLS];
    uint32_t count;
    if (!unit || !abilcode) return false;
    count = S_SpellBookCollectContained(unit, contained, sizeof(contained) / sizeof(contained[0]));
    FOR_LOOP(i, count) if (contained[i] == abilcode) return true;
    return false;
}

/* Whether a level the unit keeps is that of an ability it has only inside its Spell Books. Such an ability has no
 * button on the card and takes no order from a script, also after SetUnitAbilityLevel gave it one (#3238). */
bool S_SpellBookHoldsRank(edict_t const *unit, uint32_t code) {
    char id[5] = { 0 };
    memcpy(id, &code, 4);
    return code && !G_HeroHasCandidateSkill(unit, code) && !G_ActorHasSkill(unit, id) && S_SpellBookOwnsContained(unit, code);
}

uint32_t S_SpellBookAbilityLevel(edict_t const *unit, uint32_t abilcode) {
    sbOwnedBook_t books[SB_MAX_BOOKS_PER_UNIT];
    uint32_t book_count;
    if (!unit || !abilcode) return 0;
    if (!sb_unit_count && !unit->inventory && !unit->unit_state &&
        (!unit->data.UnitAbilities || !unit->data.UnitAbilities->abilList))
        return 0;
    book_count = sb_collect_owned_books(unit, books, SB_MAX_BOOKS_PER_UNIT);
    FOR_LOOP(b, book_count) {
        if (books[b].book_code == abilcode) return books[b].level;
        uint32_t spells[SB_MAX_SPELLS];
        uint8_t const n = sb_entry_spells(unit, books + b, spells);
        FOR_LOOP(i, n) {
            if (spells[i] == abilcode && !G_ActorSkillRemoved(unit, abilcode)) {
                uint32_t const rank = sb_runtime_rank(unit, abilcode);
                return rank ? rank : 1u;
            }
        }
    }
    return 0;
}

/* ---- Per-Client Submenu State, Shared Cooldowns, and UI ---- */

static spellBookClient_t *sb_client_state(gameClient_t const *client) {
    if (!client) return NULL;
    return sb_clients + __builtin_ctz(G_ClientViewBit(client));
}

void S_SpellBookClearClient(edict_t *clent) {
    spellBookClient_t *st = clent && clent->client ? sb_client_state(clent->client) : NULL;
    if (st) memset(st, 0, sizeof(*st));
}

static bool sb_source_item_valid(edict_t const *unit, edict_t const *item, uint32_t spawn_time) {
    item_t const *rec;
    if (!item) return true;
    rec = G_ItemState(item);
    return rec && !rec->in_world && rec->carrier == unit && item->spawn_time == spawn_time;
}

static bool sb_book_matches_view(edict_t const *unit, sbOwnedBook_t const *book,
                                 cstring_t order, edict_t const *source_item) {
    if (source_item) return book->source_item == source_item &&
                            sb_same_order(S_SpellBookOrder(unit, book->book_code), order);
    if (book->source_item) return false;
    return sb_same_order(S_SpellBookOrder(unit, book->book_code), order);
}

static bool sb_order_is_on_shared_cooldown(edict_t *unit, cstring_t order, edict_t const *source_item) {
    sbOwnedBook_t books[SB_MAX_BOOKS_PER_UNIT];
    uint32_t const book_count = sb_collect_owned_books(unit, books, SB_MAX_BOOKS_PER_UNIT);
    FOR_LOOP(b, book_count) {
        if (!sb_book_matches_view(unit, books + b, order, source_item)) continue;
        if (sb_book_shared_cd(unit, books[b].book_code, books[b].source_item) &&
            !S_SpellCooldownReady(unit, books[b].book_code))
            return true;
    }
    return false;
}

static bool sb_unit_has_order_book(edict_t const *unit, cstring_t order, edict_t const *source_item,
                                   uint32_t source_item_spawn_time) {
    sbOwnedBook_t books[SB_MAX_BOOKS_PER_UNIT];
    uint32_t const book_count = sb_collect_owned_books(unit, books, SB_MAX_BOOKS_PER_UNIT);
    if (source_item && !sb_source_item_valid(unit, source_item, source_item_spawn_time)) return false;
    FOR_LOOP(b, book_count) {
        if (!sb_book_matches_view(unit, books + b, order, source_item)) continue;
        if (books[b].source_item || G_IsUnitAbilityAvailable(unit, books[b].book_code)) return true;
    }
    return false;
}

/* Shared cooldown (DataB / spb2 = 1): casting any spell inside a shared-CD Spell Book
 * puts that book (and same-DataE spb2=1 peers) on the cast spell's cooldown and closes
 * any client currently viewing that Spell Book submenu. */
void S_SpellBookOnSpellCooldown(edict_t *caster, uint32_t spell_code, float duration) {
    sbOwnedBook_t books[SB_MAX_BOOKS_PER_UNIT];
    uint32_t book_count;
    bool triggered_order[SB_MAX_BOOKS_PER_UNIT] = { 0 };

    if (!caster || !spell_code || duration <= 0.0f || S_IsSpellBook(spell_code)) return;
    book_count = sb_collect_owned_books(caster, books, SB_MAX_BOOKS_PER_UNIT);
    FOR_LOOP(b, book_count) {
        uint32_t spells[SB_MAX_SPELLS];
        uint8_t n;
        if (!sb_book_shared_cd(caster, books[b].book_code, books[b].source_item)) continue;
        n = sb_entry_spells(caster, books + b, spells);
        FOR_LOOP(i, n) {
            if (spells[i] == spell_code || S_EngineeringResolve(caster, spells[i]) == spell_code) {
                triggered_order[b] = true;
                break;
            }
        }
    }
    FOR_LOOP(b, book_count) {
        if (!triggered_order[b]) continue;
        cstring_t const order = S_SpellBookOrder(caster, books[b].book_code);
        FOR_LOOP(p, book_count) {
            if (!sb_book_shared_cd(caster, books[p].book_code, books[p].source_item)) continue;
            if (!sb_book_matches_view(caster, books + p, order, books[b].source_item)) continue;
            S_SpellStartCooldownDuration(caster, books[p].book_code, duration);
            if (books[p].source_item) {
                uint32_t const item_cd = G_ItemCooldownCode(books[p].source_item, books[p].book_code);
                if (item_cd && item_cd != books[p].book_code)
                    S_SpellStartCooldownDuration(caster, item_cd, duration);
            }
        }
        FOR_LOOP(c, game.max_clients) FOR_CLIENT_VIEWS(game.clients + c) {
            gameClient_t *client = game.clients + c;
            spellBookClient_t *st = sb_client_state(client);
            if (!st || !st->active || G_GetMainSelectedUnit(client) != caster) continue;
            if (st->source_item != books[b].source_item || !sb_same_order(st->base_order, order)) continue;
            edict_t *clent = G_GetPlayerEntityByNumber(client->ps.number);
            if (clent && clent->client == client && !st->in_target_mode)
                Get_Commands_f(clent);
        }
    }
}

static uint8_t sb_collect_submenu_spells(edict_t const *unit, cstring_t order,
                                         edict_t const *source_item, uint32_t out[SB_MAX_SPELLS]) {
    sbOwnedBook_t books[SB_MAX_BOOKS_PER_UNIT];
    uint32_t const book_count = sb_collect_owned_books(unit, books, SB_MAX_BOOKS_PER_UNIT);
    uint8_t count = 0;

    FOR_LOOP(b, book_count) {
        uint32_t spells[SB_MAX_SPELLS];
        uint8_t n;
        if (!sb_book_matches_view(unit, books + b, order, source_item)) continue;
        n = sb_entry_spells(unit, books + b, spells);
        FOR_LOOP(i, n) {
            uint32_t const child = spells[i];
            bool dup = false;
            if (!child || G_ActorSkillRemoved(unit, child)) continue;
            FOR_LOOP(k, count) if (out[k] == child) { dup = true; break; }
            if (!dup && count < SB_MAX_SPELLS) out[count++] = child;
        }
    }
    return count;
}

static void sb_write_submenu_button(edict_t *ent, uint32_t code, uint8_t slot,
                                    gameCommandButton_t *emitted, uint8_t *emitted_count) {
    char raw_str[5] = { 0 };
    ability_t const *ability;
    abilityCooldownWindow_t win;
    gameCommandButton_t button;
    uint32_t level;
    bool active_cmd;

    memcpy(raw_str, &code, 4);
    ability = FindAbilityForCommand(raw_str);
    active_cmd = S_AbilityHasCommand(ability);
    /* Retail 1.29.2 leaves a blank cell for pure powerup/passive-stat item abilities (AIgo, AIde)
     * inside a Spell Book rather than drawing a passive indicator (#2836). */
    if (!active_cmd && (!ability || !(ability->flags & AB_PASSIVE))) return;
    level = MAX(1u, G_UnitAbilityLevel(ent, code));
    if (!G_UnitAbilityResearchVisible(ent, code)) return;
    if (!G_BuildCommandButton(ent, raw_str, false, level, &button)) return;
    /* Retail 1.29.2 ignores contained spells' authored Buttonpos and packs slots 0..10 sequentially. */
    button.x = slot % COMMAND_CARD_COLUMNS;
    button.y = slot / COMMAND_CARD_COLUMNS;
    if (!active_cmd) {
        button.disabled = 1;
        button.indicator = 1;
        if (!G_UnitAbilityResearchAvailable(ent, code)) {
            uint32_t req_id = 0;
            int32_t req_lvl = 0;
            button.indicator_dimmed = 1;
            if (G_UnitAbilityResearchRequirement(ent, code, &req_id, &req_lvl))
                G_AddResearchRequirementTooltip(&button, req_id, req_lvl);
        }
    } else {
        if (!G_UnitAbilityResearchAvailable(ent, code)) {
            uint32_t req_id = 0;
            int32_t req_lvl = 0;
            button.disabled = 1;
            if (G_UnitAbilityResearchRequirement(ent, code, &req_id, &req_lvl))
                G_AddResearchRequirementTooltip(&button, req_id, req_lvl);
        }
        if (UI_CommandUsesNight(code) && !G_IsNight()) button.disabled = 1;
        button.cooldown = S_SpellCooldownFraction(ent, code, level);
        if (S_SpellCooldownWindow(ent, code, &win)) {
            button.cooldown_start_time = win.start_time;
            button.cooldown_end_time = win.end_time;
        }
    }
    UI_WriteCommandButtonFrame(&button);
    if (*emitted_count < COMMAND_CARD_CELLS) emitted[(*emitted_count)++] = button;
}

static void ui_spellbook(gameClient_t *client) {
    edict_t *ent = G_GetMainSelectedUnit(client);
    spellBookClient_t const *st = sb_client_state(client);
    gameCommandButton_t emitted[COMMAND_CARD_CELLS];
    uint32_t spells[SB_MAX_SPELLS];
    uint8_t count, emitted_count = 0;

    if (!ent || !st || !st->active) return;
    count = sb_collect_submenu_spells(ent, st->base_order, st->source_item, spells);
    FOR_LOOP(i, count) {
        uint32_t const eff = S_EngineeringResolve(ent, spells[i]);
        /* Disabled contained spell leaves its slot blank while preserving sibling positions. */
        if (!G_IsUnitAbilityAvailable(ent, eff)) continue;
        sb_write_submenu_button(ent, eff, (uint8_t)i, emitted, &emitted_count);
    }
    UI_AddCommandButton(STR_CmdCancel);
    UI_WriteTooltipFrame();
    UI_TrackCommandAvailability(client, ent, emitted, emitted_count);
}

void S_SpellBookRefresh(edict_t *clent) {
    gameClient_t *client = clent ? clent->client : NULL;
    spellBookClient_t *st = sb_client_state(client);
    edict_t *ent = client ? G_GetMainSelectedUnit(client) : NULL;

    if (!client || !st || !st->active) return;
    if (!ent || !G_UnitCanControl(client, ent) || G_UnitHasFlag(ent, UNIT_FLAG_SCRIPT_PAUSED) ||
        !sb_unit_has_order_book(ent, st->base_order, st->source_item, st->source_item_spawn_time) ||
        sb_order_is_on_shared_cooldown(ent, st->base_order, st->source_item)) {
        Get_Commands_f(clent);
        return;
    }
    client->menu.cmdbutton = S_SpellBookButton;
    client->menu.refresh = S_SpellBookRefresh;
    if (client->connected) UI_WRITE_LAYER(clent, ui_spellbook, LAYER_COMMANDBAR);
}

void S_SpellBookButton(edict_t *clent, uint32_t code) {
    (void)clent; (void)code;
}

bool S_SpellBookIsOpen(gameClient_t const *client) {
    return client && client->menu.cmdbutton == S_SpellBookButton;
}

static bool sb_contains_command(edict_t const *unit, cstring_t order,
                                edict_t const *source_item, uint32_t code) {
    uint32_t spells[SB_MAX_SPELLS];
    uint8_t const count = sb_collect_submenu_spells(unit, order, source_item, spells);
    FOR_LOOP(i, count) {
        if (spells[i] == code || S_EngineeringResolve(unit, spells[i]) == code) return true;
    }
    return false;
}

bool S_SpellBookDispatchCommand(edict_t *clent, cstring_t classname, bool ability_off, bool queued) {
    gameClient_t *client = clent ? clent->client : NULL;
    spellBookClient_t *st = sb_client_state(client);
    edict_t *caster = client ? G_GetMainSelectedUnit(client) : NULL;
    ability_t const *ability;
    uint32_t code = 0;

    if (!client || !st || !st->active || client->menu.cmdbutton != S_SpellBookButton || !caster)
        return false;
    if (!classname || strlen(classname) != 4) return true;
    memcpy(&code, classname, 4);
    if (!sb_contains_command(caster, st->base_order, st->source_item, code)) return true;
    ability = FindAbilityForCommand(classname);
    if (!S_AbilityHasCommand(ability)) return true;

    client->menu.ability_item = NULL;
    client->menu.ability_item_spawn_time = 0;
    bool const old_queued = client->menu.order_queued;
    client->menu.ability_code = code;
    client->menu.ability_off = ability_off;
    client->menu.order_queued = queued;
    S_AbilityCommand(clent, ability);
    client->menu.order_queued = old_queued;
    client->menu.ability_off = false;

    if (client->menu.on_entity_selected || client->menu.on_location_selected) {
        client->menu.cmdbutton = NULL;
        client->menu.refresh = NULL;
        st->in_target_mode = true;
        return true;
    }
    if (!st->active || sb_order_is_on_shared_cooldown(caster, st->base_order, st->source_item))
        Get_Commands_f(clent);
    else
        S_SpellBookRefresh(clent);
    return true;
}

bool S_SpellBookResumeFromTargetMode(edict_t *clent) {
    spellBookClient_t *st = clent && clent->client ? sb_client_state(clent->client) : NULL;
    if (!st || !st->active || !st->in_target_mode) return false;
    st->in_target_mode = false;
    S_SpellBookRefresh(clent);
    return true;
}

void S_SpellBookAfterTargetCast(edict_t *clent) {
    gameClient_t *client = clent ? clent->client : NULL;
    spellBookClient_t *st = sb_client_state(client);
    edict_t *caster = client ? G_GetMainSelectedUnit(client) : NULL;

    if (st && st->active && st->in_target_mode) {
        st->in_target_mode = false;
        memset(&client->menu, 0, sizeof(client->menu));
        if (caster && !sb_order_is_on_shared_cooldown(caster, st->base_order, st->source_item)) {
            S_SpellBookRefresh(clent);
            return;
        }
    }
    Get_Commands_f(clent);
}

static void sb_open(edict_t *clent, edict_t *caster, uint32_t book_code, edict_t *source_item) {
    gameClient_t *client = clent ? clent->client : NULL;
    spellBookClient_t *st = sb_client_state(client);
    cstring_t order;

    if (!client || !st || !caster || !book_code) return;
    order = S_SpellBookOrder(caster, book_code);
    if (!S_SpellCooldownReady(caster, book_code) || sb_order_is_on_shared_cooldown(caster, order, source_item)) {
        G_ShowCommandErrorKey(clent, "Cooldown", NULL);
        return;
    }
    st->active = true;
    st->in_target_mode = false;
    strlcpy(st->base_order, order, sizeof(st->base_order));
    st->book_code = book_code;
    st->source_item = source_item;
    st->source_item_spawn_time = source_item ? source_item->spawn_time : 0;
    S_SpellBookRefresh(clent);
}

BZ_ABILITY_PROC(CAbilitySpellBook) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_UNIT_INIT:
    case A_ENABLE:
        if (ent && code && (!G_AbilityData(code)->hero || sb_runtime_rank(ent, code)))
            sb_enable_book(ent, code, sb_book_level(ent, code, NULL), NULL);
        return true;
    case A_DISABLE:
        if (ent && code) sb_disable_book(ent, code, NULL);
        return true;
    case A_UNIT_REMOVE:
        if (ent) S_SpellBookFreeEdict(ent);
        return true;
    case A_ITEM_ADD:
        if (ent && code && call->source_item) sb_enable_book(ent, code, 1u, call->source_item);
        return true;
    case A_ITEM_REMOVE:
        if (ent && code && call->source_item) sb_disable_book(ent, code, call->source_item);
        return true;
    case A_BASE_ORDER:
        return code ? (intptr_t)S_SpellBookOrder(ent, code) : 0;
    case A_COMMAND:
        if (!call || !call->entity || !ent || !code) return false;
        sb_open(call->entity, ent, code, call->entity->client ? call->entity->client->menu.ability_item : NULL);
        return true;
    case A_EXECUTE:
        return true;
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}
