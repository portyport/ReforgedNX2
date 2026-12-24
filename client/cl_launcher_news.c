/* The launcher's release reader. The updater publishes plain text. Screenshots come exclusively from the
 * installed release, so a newer feed can be read without loading remote media or showing last release's art. */
#include "client/cl_launcher.h"

#define NR_PAD SETUP_PX(24) // FDF units; space around the reader and between its two columns
#define NR_BTN SETUP_PX(36) // FDF units; same height as the launcher's other actions
#define NR_GAP SETUP_PX(12) // FDF units; breathing room between successive rows of wrapped text
#define NR_SIDE_MIN 36 // hundredths of the reader; the narrowest picture column, 305 pixels at 1280x720: its HUD reads
#define NR_SIDE_STEP 4 // hundredths of the reader; how far a picture column narrows at a time to leave its text a line more

/* Keyboard order follows the two columns, then the reader's footer. The left column holds a picture, links to
 * upcoming highlights or the topic index. Hidden controls have empty hit boxes. */
enum {
    NR_PICTURE, NR_TOPIC, NR_PREV = NR_TOPIC + UPD_NEWS_GROUPS, NR_NEXT, NR_MORE, NR_NOTES, NR_COFFEE, NR_COUNT
};

/* One launcher session. The selected highlight survives a trip through the other changes. Pages refer only to
 * the current topic and window metrics. Refreshing to another release resets both selections. */
static struct {
    updNews_t notes;
    uint32_t id, slide, page, pages, first[UPD_NEWS_ROWS + 1];
    int topic, focus, hover;
    bool featured, zoom, keys;
    rect_t buttons[NR_COUNT], list;
    uint32_t font_h;
} nr;

static color32_t const nr_body = { 209, 216, 228, 255 };
static color32_t const nr_rule = { 151, 174, 215, 54 };

void CL_NewsReset(void) {
    memset(&nr, 0, sizeof(nr));
    nr.topic = nr.hover = -1;
    nr.focus = NR_NOTES;
}

bool CL_NewsZoomed(void) { return nr.zoom; }
bool CL_NewsHovering(void) { return nr.zoom || nr.hover >= 0; }
static bool nr_visible(int item) { return item >= 0 && item < NR_COUNT && nr.buttons[item].w > 0; }

void CL_NewsHover(float x, float y) {
    nr.hover = -1;
    for (int i = 0; i < NR_COUNT; i++)
        if (CL_SetupInside(&nr.buttons[i], x, y)) {
            nr.hover = i;
            break;
        }
}

bool CL_NewsPoint(void) {
    if (nr.hover < 0) return false;
    nr.focus = nr.hover;
    return true;
}

/* Tab out of the reader at either end so Play and the rest of the launcher remain reachable. */
bool CL_NewsTab(int dir, bool entering) {
    int const start = entering ? (dir > 0 ? 0 : NR_COUNT - 1) : nr.focus + dir;
    for (int i = start; i >= 0 && i < NR_COUNT; i += dir)
        if (nr_visible(i)) {
            nr.focus = i;
            return true;
        }
    return false;
}

static void nr_select(int topic) {
    /* A queued D-pad event after Back used to walk through the old pager to Play. Retire hit boxes
     * when switching views. Navigation resumes when the new controls have actually been presented. */
    if ((nr.topic < 0) != (topic < 0)) {
        memset(nr.buttons, 0, sizeof(nr.buttons));
        nr.hover = -1;
    }
    nr.topic = topic;
    nr.page = nr.pages = 0;
    nr.focus = topic < 0 ? NR_MORE : NR_TOPIC + topic;
}

bool CL_NewsBack(void) {
    if (nr.zoom) nr.zoom = false;
    else if (nr.topic >= 0) nr_select(-1);
    else return false;
    return true;
}

/* Leave the region at the top or left. Moving along the topic column previews each group immediately. */
bool CL_NewsMove(int dir) {
    int const at = nr.focus;
    if (!nr_visible(at)) return true;
    bool const topic = at >= NR_TOPIC && at < NR_PREV;
    int next = -1;
    if (topic && (dir == MOVE_UP || dir == MOVE_DOWN)) {
        int const item = at + (dir == MOVE_DOWN ? 1 : -1);
        if (item >= NR_TOPIC && item < NR_PREV && nr_visible(item)) {
            if (nr.topic >= 0) nr_select(item - NR_TOPIC);
            else nr.focus = item;
            return true;
        }
    }
    if (dir == MOVE_UP && at >= NR_MORE) {
        if (nr.topic >= 0) next = NR_TOPIC + nr.topic;
        else next = nr_visible(NR_NEXT) ? NR_NEXT : NR_PICTURE;
    } else if (dir == MOVE_DOWN && at < NR_MORE) next = nr_visible(NR_MORE) ? NR_MORE : NR_NOTES;
    else if (dir == MOVE_RIGHT && at != NR_NEXT) {
        if (topic || at == NR_PICTURE) next = nr_visible(NR_PREV) ? NR_PREV : NR_MORE;
        else next = at + 1;
    } else if (dir == MOVE_LEFT && !topic) {
        if (at == NR_PREV) next = nr_visible(NR_PICTURE) ? NR_PICTURE : NR_TOPIC + MAX(nr.topic, 0);
        else if (at != NR_MORE) next = at - 1;
    }
    if (!nr_visible(next)) return false;
    nr.focus = next;
    return true;
}

/* No timer: the reader stays on a picture or page until the player advances it. */
void CL_NewsStep(int dir) {
    if (nr.topic < 0 && nr.featured) {
        uint32_t const n = nr.notes.num_entries;
        nr.slide = (nr.slide + n + dir) % n;
    } else if (nr.pages) nr.page = (nr.page + nr.pages + dir) % nr.pages;
}

void CL_NewsActivate(void) {
    char url[UPD_URL_MAX];
    if (!nr_visible(nr.focus)) return;
    switch (nr.focus) {
    case NR_PICTURE: nr.zoom = true; break;
    case NR_PREV: CL_NewsStep(-1); break;
    case NR_NEXT: CL_NewsStep(1); break;
    case NR_MORE: nr_select(nr.topic < 0 ? 0 : -1); break;
    case NR_COFFEE: Sys_OpenURL("https://buymeacoffee.com/saschb2b"); break;
    case NR_NOTES:
        if (nr.id) UPD_NotesUrl(nr.notes.tag, url, sizeof(url));
        Sys_OpenURL(nr.id ? url : UPD_RELEASES);
        break;
    default:
        if (nr.topic >= 0) nr_select(nr.focus - NR_TOPIC);
        else CL_NewsStep(1 + nr.focus - NR_TOPIC);
        break;
    }
}

static uint32_t nr_state(int item) {
    return SB_ON | (nr.keys && nr.focus == item ? SB_FOCUS : 0) | (nr.hover == item ? SB_HOVER : 0);
}

static void nr_button(int item, rect_t box, cstring_t label) {
    nr.buttons[item] = box;
    CL_SetupButton(&box, label, nr_state(item));
}

/* Both the carousel and long topic lists use the same buttons. The segments also show position without colour. */
static void nr_pager(rect_t r, uint32_t pos, uint32_t count) {
    if (count < 2) return;
    float const bw = SETUP_PX(94), y = r.y + r.h - NR_BTN;
    nr_button(NR_PREV, (rect_t){ r.x, y, bw, NR_BTN }, "Previous");
    nr_button(NR_NEXT, (rect_t){ r.x + r.w - bw, y, bw, NR_BTN }, "Next");
    float const x = r.x + bw + NR_GAP, w = r.w - 2 * (bw + NR_GAP);
    if (nr.topic >= 0 || !nr.featured) {
        char line[48];
        snprintf(line, sizeof(line), "Page %u of %u", pos + 1, count);
        CL_SetupText(&(setupText_t){ look.small, line, x, y + NR_BTN / 2 - CL_SetupLineMid(look.small), w, nr_body, FONT_JUSTIFYCENTER });
        return;
    }
    FOR_LOOP(i, count) {
        float const h = SETUP_PX(i == pos ? 5 : 2);
        color32_t const col = i == pos ? CL_SetupMix(CL_SkinLiveAccent(), SETUP_WHITE, 0.4f) : nr_rule;
        CL_SetupFill(x + i * w / count, y + (NR_BTN - h) / 2, w / count - SETUP_PX(3), h, col);
    }
}

/* Preserve the entire screenshot, especially the HUD at the edges. The large view uses the same cached texture. */
static rect_t nr_picture(rect_t r) {
    char path[64];
    snprintf(path, sizeof(path), BZ_GAME "/release/%u.jpg", nr.slide);
    texture_t const *texture = re.LoadTexture(path);
    size2_t const size = re.GetTextureSize(texture);
    float const scale = MIN(r.w / MAX(1u, size.width), r.h / MAX(1u, size.height));
    float const w = size.width * scale, h = size.height * scale;
    rect_t const box = { r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h };
    re.DrawImageEx(&(drawImage_t){ .texture = texture, .shader = SHADER_UI, .screen = box,
                                   .uv = { 0, 0, 1, 1 }, .color = { 255, 255, 255, 255 } });
    bool const active = nr_state(NR_PICTURE) & (SB_FOCUS | SB_HOVER);
    CL_SetupFrame(&box, active ? SETUP_PX(2) : look.px, active ? SETUP_WHITE : nr_rule);
    if (!nr.zoom) {
        float const x = box.x + box.w - SETUP_PX(24), y = box.y + SETUP_PX(26);
        rect_t const icon = { x - NR_GAP, y - NR_GAP, 2 * NR_GAP, 2 * NR_GAP };
        CL_SetupRoundFill(&icon, SETUP_PX(4), (color32_t){ 5, 7, 11, 196 });
        float const t = SETUP_PX(2), arm = SETUP_PX(5);
        for (int i = -1; i <= 1; i += 2)
            for (int j = -1; j <= 1; j += 2) {
                float const cx = x + i * SETUP_PX(6), cy = y + j * SETUP_PX(6);
                CL_SetupFill(i > 0 ? cx - t : cx, j > 0 ? cy - arm : cy, t, arm, SETUP_WHITE);
                CL_SetupFill(i > 0 ? cx - arm : cx, j > 0 ? cy - t : cy, arm, t, SETUP_WHITE);
            }
        if (active) CL_SetupTip(&box, "Enlarge screenshot", true);
    }
    return box;
}

static void nr_enlarge(void) {
    CL_SetupFill(0, 0, look.wf, 0.6f, (color32_t){ 5, 7, 11, 249 });
    nr_picture((rect_t){ NR_PAD, SETUP_PX(52), look.wf - 2 * NR_PAD, SETUP_PX(596) });
    rect_t const close = { look.wf - NR_PAD - SETUP_PX(96), SETUP_PX(658), SETUP_PX(96), NR_BTN };
    CL_SetupButton(&close, "Close", SB_ON | SB_FOCUS);
    CL_SetupText(&(setupText_t){ look.title, nr.notes.entries[nr.slide], NR_PAD, close.y, close.x - NR_PAD * 2, SETUP_WHITE, FONT_JUSTIFYLEFT, true });
}

/* Keep long older summaries inside their own band. Cut only at a space, and always indicate omitted text. */
static float nr_paragraph(setupText_t text, float height) {
    char copy[UPD_NEWS_BODY + 4];
    if (CL_SetupMeasure(text.font, text.text, text.w) > height) {
        strlcpy(copy, text.text, sizeof(copy));
        char *end = copy + strlen(copy);
        do {
            while (end > copy && *--end != ' ') {}
            if (end == copy) return 0;
            strcpy(end, "...");
        } while (CL_SetupMeasure(text.font, copy, text.w) > height);
        text.text = copy;
    }
    return CL_SetupText(&text);
}

/* The release's own title and lead sit over the install's painting. In topic view give the space to the rows. */
static void nr_header(rect_t card, float height) {
    char badge[64] = "WHAT'S NEW";
    float const x = card.x + NR_PAD, w = card.w - 2 * NR_PAD;
    bool const compact = nr.topic >= 0;
    CL_SetupCardArt(&card, height - SETUP_PX(8));
    rect_t const band = { card.x + SETUP_PX(8), card.y + SETUP_PX(8), card.w - SETUP_PX(16), height - SETUP_PX(8) };
    CL_SetupShadeH(&band, SETUP_BAR, 0.78f, 0.06f);
    if (nr.id) snprintf(badge, sizeof(badge), "OPEN WORK WORK %.30s", nr.notes.tag + 1);
    float y = CL_SetupBadge(badge, x, card.y + SETUP_PX(20)) - SETUP_PX(6);
    font_t const *font = compact || CL_SetupWidth(look.big, nr.notes.title) > w ? look.title : look.big;
    float const end = card.y + height - NR_GAP;
    if (*nr.notes.title)
        y += nr_paragraph((setupText_t){ font, nr.notes.title, x, y, w, SETUP_WHITE, FONT_JUSTIFYLEFT, true, true }, end - y) + SETUP_PX(6);
    if (!compact && *nr.notes.intro)
        nr_paragraph((setupText_t){ look.body, nr.notes.intro, x, y, w, nr_body, FONT_JUSTIFYLEFT, true, true }, end - y);
}

/* A newer release preview has no local pictures yet. Offer direct jumps to its next stories in that space. */
static void nr_upcoming(rect_t r) {
    uint32_t const count = MIN(3u, nr.notes.num_entries - 1);
    float const step = MIN(SETUP_PX(70), (r.h - NR_PAD) / count);
    CL_SetupText(&(setupText_t){ look.label, "UP NEXT", r.x, r.y, r.w, SETUP_GREY, FONT_JUSTIFYLEFT });
    FOR_LOOP(i, count) {
        int const item = NR_TOPIC + i;
        uint32_t const slide = (nr.slide + 1 + i) % nr.notes.num_entries;
        rect_t const box = { r.x, r.y + NR_PAD + step * i, r.w, step - SETUP_PX(6) };
        nr.buttons[item] = box;
        CL_SetupButton(&box, "", nr_state(item) | SB_SEGMENT);
        char number[16];
        snprintf(number, sizeof(number), "%02u", slide + 1);
        float const x = r.x + SETUP_PX(44), w = r.w - SETUP_PX(56);
        cstring_t const title = nr.notes.entries[slide];
        float const h = MIN(box.h, CL_SetupMeasure(look.body, title, w)), y = box.y + (box.h - h) / 2;
        CL_SetupText(&(setupText_t){ look.label, number, r.x + NR_GAP, y, NR_PAD, SETUP_GREY, FONT_JUSTIFYLEFT });
        nr_paragraph((setupText_t){ look.body, title, x, y, w, nr_body, FONT_JUSTIFYLEFT, true }, h);
    }
}

/* The width of the column beside a highlight's text, from `most` hundredths of r's down to NR_SIDE_MIN: the widest that
 * leaves the whole text room `height` high, 0 when none does. A text one line too long for the widest column used to
 * lose its picture altogether. */
static float nr_side_width(rect_t const *r, cstring_t title, cstring_t body, int most, float height) {
    for (int share = most; share >= NR_SIDE_MIN; share -= NR_SIDE_STEP) {
        float const pw = MIN(r->w * share / 100, r->h * 16 / 9), tw = r->w - pw - NR_PAD;
        if (tw < SETUP_PX(290)) continue;
        if (CL_SetupMeasure(look.title, title, tw) + CL_SetupMeasure(look.body, body, tw) <= height) return pw;
    }
    return 0;
}

/* A selected highlight gets its full explanation. At smaller widths prefer an unbroken paragraph over a thumbnail. */
static void nr_feature(rect_t r) {
    char label[48];
    uint32_t const i = nr.slide, count = nr.notes.num_entries;
    cstring_t const title = nr.notes.entries[i], body = nr.notes.details[i];
    bool const picture = nr.notes.pictures & (1u << i);
    float const reserve = count > 1 ? NR_BTN + NR_GAP : 0, room = r.h - SETUP_PX(44) - reserve;
    float const pw = picture || count > 1 ? nr_side_width(&r, title, body, picture ? 52 : 40, room) : 0;
    if (pw > 0) {
        rect_t const side = { r.x, r.y, pw, r.h };
        if (picture) nr.buttons[NR_PICTURE] = nr_picture(side);
        else nr_upcoming(side);
        r.x += pw + NR_PAD;
        r.w -= pw + NR_PAD;
    }
    snprintf(label, sizeof(label), "HIGHLIGHT  %02u / %02u", i + 1, count);
    color32_t const tint = CL_SetupMix(CL_SkinLiveAccent(), SETUP_WHITE, 0.58f);
    float y = r.y + CL_SetupText(&(setupText_t){ look.label, label, r.x, r.y, r.w, tint, FONT_JUSTIFYLEFT }) + NR_GAP;
    float const end = r.y + r.h - reserve;
    y += nr_paragraph((setupText_t){ look.title, title, r.x, y, r.w, SETUP_WHITE, FONT_JUSTIFYLEFT, true }, end - y) + NR_GAP;
    nr_paragraph((setupText_t){ look.body, body, r.x, y, r.w, nr_body, FONT_JUSTIFYLEFT, true }, end - y);
    nr_pager(r, i, count);
    if (nr.hover == NR_PREV || nr.hover == NR_NEXT) {
        uint32_t const target = (i + (nr.hover == NR_PREV ? count - 1 : 1)) % count;
        CL_SetupTip(&nr.buttons[nr.hover], nr.notes.entries[target], true);
    }
}

/* The left column uses the release's own topic names and counts. */
static void nr_topics(rect_t r) {
    float const step = MIN(SETUP_PX(44), r.h / nr.notes.num_topics);
    FOR_LOOP(i, nr.notes.num_topics) {
        int const item = NR_TOPIC + i;
        updTopic_t const *group = &nr.notes.topics[i];
        rect_t const box = { r.x, r.y + step * i, r.w, step - SETUP_PX(4) };
        nr.buttons[item] = box;
        bool const current = i == (uint32_t)nr.topic;
        CL_SetupButton(&box, "", nr_state(item) | SB_SEGMENT | (current ? SB_DOWN : 0));
        color32_t const ink = current ? SETUP_WHITE : nr_body;
        float const y = box.y + box.h / 2 - CL_SetupLineMid(look.body);
        char count[16];
        snprintf(count, sizeof(count), "%u", group->count);
        nr_paragraph((setupText_t){ look.body, group->title, box.x + NR_GAP, y, r.w - SETUP_PX(54), ink, FONT_JUSTIFYLEFT, true }, step * 0.75f);
        CL_SetupText(&(setupText_t){ look.small, count, box.x, y, r.w - NR_GAP, ink, FONT_JUSTIFYRIGHT });
    }
}

/* Cache measured page breaks. A resize or banner appearing invalidates them; no row straddles the footer. */
static void nr_list(rect_t r, char const rows[][UPD_NEWS_TEXT], uint32_t count) {
    float const num = SETUP_PX(36), w = r.w - num;
    if (!nr.pages || nr.list.w != r.w || nr.list.h != r.h || nr.font_h != look.font_height) {
        float const height = r.h - NR_BTN - NR_GAP;
        float y = 0;
        nr.list = r;
        nr.font_h = look.font_height;
        nr.pages = 1;
        FOR_LOOP(i, count) {
            float const h = CL_SetupMeasure(look.body, rows[i], w);
            if (y && y + h > height) {
                nr.first[nr.pages++] = i;
                y = 0;
            }
            y += h + SETUP_PX(18);
        }
        nr.first[nr.pages] = count;
        nr.page = MIN(nr.page, nr.pages - 1);
    }
    float y = r.y;
    for (uint32_t i = nr.first[nr.page]; i < nr.first[nr.page + 1]; i++) {
        char number[16];
        snprintf(number, sizeof(number), "%02u", i + 1);
        CL_SetupText(&(setupText_t){ look.label, number, r.x, y, num, SETUP_GREY, FONT_JUSTIFYLEFT });
        y += CL_SetupText(&(setupText_t){ look.body, rows[i], r.x + num, y, w, nr_body, FONT_JUSTIFYLEFT, true });
        y += SETUP_PX(9);
        CL_SetupFill(r.x, y, r.w, look.px, nr_rule);
        y += SETUP_PX(9);
    }
    nr_pager(r, nr.page, nr.pages);
}

/* Older feeds still have a browsable contents list. A tag without news keeps its own release link. */
static cstring_t nr_empty(updateStatus_t const *st) {
    if (nr.id) return "This release's notes are on GitHub.";
    if (st->looking) return "Looking for the newest release...";
    if (!strcmp(st->skipped, "cl_update_check is 0")) return "Automatic update checks are off. Turn them on in Settings or view every release on GitHub.";
    if (*st->skipped) return "Release notes are not loaded at this start. Every release's notes are on GitHub.";
    return "Release notes could not be loaded right now. Every release's notes are on GitHub.";
}

static void nr_content(rect_t r, updateStatus_t const *status) {
    if (nr.topic >= 0) {
        updTopic_t const *topic = &nr.notes.topics[nr.topic];
        float const w = MIN(SETUP_PX(288), r.w * 0.4f);
        nr_topics((rect_t){ r.x, r.y, w, r.h });
        r.x += w + NR_PAD;
        r.w -= w + NR_PAD;
        nr_list(r, nr.notes.rows + topic->first, topic->count);
    } else if (nr.featured) nr_feature(r);
    else if (nr.notes.num_entries) nr_list(r, nr.notes.entries, nr.notes.num_entries);
    else CL_SetupText(&(setupText_t){ look.body, nr_empty(status), r.x, r.y, r.w, nr_body, FONT_JUSTIFYLEFT, true });
}

/* Only the two external actions leave the launcher. Keep the compatibility line visible before an update. */
static float nr_footer(rect_t card) {
    float const x = card.x + NR_PAD, w = card.w - 2 * NR_PAD, y = card.y + card.h - NR_BTN - SETUP_PX(18);
    float start = x;
    if (nr.notes.num_topics) {
        char label[48];
        snprintf(label, sizeof(label), "%u more change%s", nr.notes.num_rows, nr.notes.num_rows == 1 ? "" : "s");
        start = CL_SetupPillIcon(&(launcherPill_t){
            .label = nr.topic < 0 ? label : "Back to highlights", .x = x, .y = y, .state = nr_state(NR_MORE) | SB_ACCENT,
            .hover = nr.hover == NR_MORE, .out_rect = &nr.buttons[NR_MORE],
        }) + NR_GAP;
    }
    float const right = CL_SetupPillIcon(&(launcherPill_t){
        .label = nr.id ? "Release Notes" : "All Releases", .x = start, .y = y, .state = nr_state(NR_NOTES),
        .has_icon = true, .icon_right = true, .icon = LUI_ICON_LINK,
        .hover = nr.hover == NR_NOTES, .out_rect = &nr.buttons[NR_NOTES],
    });
    float const cw = SETUP_PX(132);
    nr.buttons[NR_COFFEE] = (rect_t){ MAX(right + SETUP_PX(6), x + w - cw), y, cw, NR_BTN };
    CL_SetupButton(&nr.buttons[NR_COFFEE], "Buy me a coffee", nr_state(NR_COFFEE) | SB_GHOST);
    float top = y - SETUP_PX(16);
    CL_SetupFill(x, top, w, look.px, nr_rule);
    if (nr.topic < 0 && nr.notes.total_entries > nr.notes.num_entries) {
        char more[72];
        unsigned const n = nr.notes.total_entries - nr.notes.num_entries;
        snprintf(more, sizeof(more), "%u more in the release notes", n);
        top -= NR_GAP + CL_SetupMeasure(look.small, more, w);
        CL_SetupText(&(setupText_t){ look.small, more, x, top, w, nr_body, FONT_JUSTIFYLEFT });
    }
    if (nr.topic < 0 && *nr.notes.notice) {
        float const h = MIN(SETUP_PX(44), CL_SetupMeasure(look.small, nr.notes.notice, w - NR_GAP));
        top -= h + NR_GAP;
        CL_SetupFill(x, top, SETUP_PX(2), h, SETUP_YELLOW);
        nr_paragraph((setupText_t){ look.small, nr.notes.notice, x + NR_GAP, top, w - NR_GAP, nr_body, FONT_JUSTIFYLEFT, true }, h);
    }
    return top - SETUP_PX(18);
}

void CL_NewsDraw(rect_t const *card, updateStatus_t const *status, bool focus) {
    if (CL_UpdateNews(&nr.notes, &nr.id)) {
        /* Checking for updates can finish between two inputs on a persistent footer control. */
        int const previous = nr.focus;
        nr_select(-1);
        nr.slide = 0;
        nr.zoom = false;
        nr.featured = false;
        FOR_LOOP(i, nr.notes.num_entries)
            if (*nr.notes.details[i]) nr.featured = true;
        if (previous == NR_COFFEE || (focus && previous == NR_NOTES)) nr.focus = previous;
        else nr.focus = nr.featured && nr.notes.num_entries > 1 ? NR_NEXT : NR_NOTES;
    }
    memset(nr.buttons, 0, sizeof(nr.buttons));
    nr.keys = focus;
    CL_SetupPanel(card, PANEL_CARD);
    /* A proportional band lost a whole line of the introduction when an update banner arrived. */
    float const band = nr.topic >= 0 ? SETUP_PX(86) : SETUP_PX(166);
    nr_header(*card, band);
    float const y = card->y + band + SETUP_PX(18), end = nr_footer(*card);
    nr_content((rect_t){ card->x + NR_PAD, y, card->w - 2 * NR_PAD, end - y }, status);
    if (!nr_visible(nr.focus)) nr.focus = nr_visible(NR_MORE) ? NR_MORE : NR_NOTES;
    if (nr.zoom) nr_enlarge();
}
