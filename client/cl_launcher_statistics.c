/* The first launcher question and Settings > Usage statistics share the same explanation and controls. */
#include "client/cl_launcher.h"
#include "client/cl_statistics.h"

static struct {
    statsChoice_t choice;
    bool open, failed, pending;
    int focus, hover;
    rect_t buttons[2];
} question;

bool CL_StatsVisible(void) { return question.open; }
bool CL_StatsEnabled(void) { return question.choice == STATS_ON; }
bool CL_StatsHover(void) { return question.hover >= 0; }

void CL_StatsOpen(bool startup) {
    question.choice = CL_StatisticsChoice();
    question.open = !startup || question.choice == STATS_UNASKED;
    question.failed = false;
    question.hover = -1;
    question.focus = CL_StatsEnabled();
    if (startup) question.pending = CL_StatsEnabled();
}

void CL_StatsStartPending(void) {
    if (!question.pending) return;
    question.pending = false;
    CL_StatisticsEvent(STATS_LAUNCHER);
}

void CL_StatsDraw(float width) {
    static cstring_t const labels[] = { "No thanks", "Allow" };
    cstring_t const what = "Help improve Open Work Work by sharing when you open the launcher, game or editor, "
                           "start a local game, join a host or watch a replay.";
    cstring_t const where = "We send these events, your operating system and app version to " BZ_STATS_HOST
                            ". Like any website, it receives your IP address. We leave out player names, "
                            "chat, map names and file paths.";
    cstring_t hint = "You can change this anytime in launcher Settings.";
    if (question.failed)
        hint = CL_StatsEnabled() ? "Could not save. Sharing is still on. Check your user folder permissions."
                                 : "Could not save. Sharing is off. Check your user folder permissions.";
    float const w = MIN(0.45f, width - 0.1f), pad = 0.03f, gap = 0.014f;
    float const h = CL_SetupMeasure(look.body, what, w) + CL_SetupMeasure(look.body, where, w) +
                    CL_SetupMeasure(look.small, hint, w) + 0.19f;
    rect_t const box = { (width - w) / 2 - pad, (0.62f - h) / 2, w + pad * 2, h };
    float const x = box.x + pad;
    float y = box.y + pad;
    CL_SetupPanel(&box, PANEL_DIALOG);
    y += CL_SetupText(&(setupText_t){ look.title, "Share usage statistics?", x, y, w, SETUP_WHITE,
                                      FONT_JUSTIFYLEFT }) + gap;
    y += CL_SetupText(&(setupText_t){ look.body, what, x, y, w, SETUP_WHITE, FONT_JUSTIFYLEFT, true }) + gap;
    y += CL_SetupText(&(setupText_t){ look.body, where, x, y, w, SETUP_WHITE, FONT_JUSTIFYLEFT, true }) + gap;
    CL_SetupText(&(setupText_t){ look.small, hint, x, y, w, question.failed ? SETUP_RED : SETUP_GREY,
                                 FONT_JUSTIFYLEFT, true });
    for (int i = 0; i < 2; i++) {
        float const bw = (w - gap) / 2;
        question.buttons[i] = (rect_t){ x + i * (bw + gap), box.y + h - pad - 0.036f, bw, 0.036f };
        uint32_t const flags = (question.focus == i ? SB_FOCUS : 0) | (question.hover == i ? SB_HOVER : 0);
        cstring_t const label = question.failed && !i ? "Continue" : labels[i];
        CL_SetupButton(&question.buttons[i], label, SB_ON | flags);
    }
}

static void stats_answer(bool allow) {
    CL_SkinClick();
    if (question.failed && !allow) {
        question.open = false;
        return;
    }
    if (!CL_StatisticsSave(allow)) {
        question.failed = true;
        question.choice = CL_StatisticsChoice();
        question.focus = 0;
        return;
    }
    if (allow && question.choice == STATS_UNASKED) question.pending = true;
    question.choice = allow ? STATS_ON : STATS_OFF;
    question.open = false;
}

static void stats_back(void) {
    if (question.choice == STATS_UNASKED && !question.failed) stats_answer(false);
    else question.open = false;
}

static int stats_hit(int x, int y) {
    for (int i = 0; i < 2; i++)
        if (CL_SetupInside(&question.buttons[i], x * look.px, y * look.px)) return i;
    return -1;
}

void CL_StatsInput(SDL_Event const *event) {
    switch (event->type) {
    case SDL_MOUSEMOTION:
        question.hover = stats_hit(event->motion.x, event->motion.y);
        break;
    case SDL_MOUSEBUTTONDOWN:
        if (event->button.button != SDL_BUTTON_LEFT) break;
        question.hover = stats_hit(event->button.x, event->button.y);
        if (question.hover >= 0) stats_answer(question.hover);
        break;
    case SDL_KEYDOWN:
        if (event->key.repeat) break;
        switch (event->key.keysym.sym) {
        case SDLK_LEFT: case SDLK_RIGHT: case SDLK_TAB: question.focus ^= 1; break;
        case SDLK_ESCAPE: stats_back(); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: stats_answer(question.focus); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: question.focus ^= 1; break;
        case SDL_CONTROLLER_BUTTON_B: stats_back(); break;
        case SDL_CONTROLLER_BUTTON_A: stats_answer(question.focus); break;
        default: break;
        }
        break;
    default: break;
    }
}
