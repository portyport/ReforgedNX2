/*
 * cl_launcher_share.c - the launcher's side of copying the game files between the player's own computers
 * (common/lan_share.c, docs/launcher-lan-share.md).
 *
 * On the computer with the files: sharing the install in use while Settings says so, and the prompt that asks the
 * player before another computer copies them. On the computer without: the search behind the chooser's "on your
 * network" rows, and the copy view one of them opens, from the request to the verified folder the chooser then uses.
 * Friction follows the stakes (game-design skill, guidance-and-feedback): files leaving a computer are asked for there,
 * focus on Decline; the copy only adds a folder, so the receiving side asks nothing.
 */

#include <time.h>

#include "client.h"
#include "client/cl_launcher.h"
#include "common/net.h"

#define SHARE_RATE_MS 1000 // ms between two samples of the copy's speed; one second reads steadily

enum { SA_ALWAYS, SA_DECLINE, SA_ALLOW, NUM_SA }; /* the prompt's controls, in focus order */
enum { SC_GO, SC_FOLDER, SC_BACK, NUM_SC };       /* the copy view's buttons */

static struct {
    lanShareSelf_t self;
    PATHSTR hosting;            /* the install offered; empty while sharing is off */
    bool failed;                /* sharing would not start for `hosting` (its port in use): not tried each frame */
    bool asking;                /* the prompt is up for `request` */
    lanShareRequest_t request;
    bool always;                /* the prompt's "Always allow this computer" */
    int afocus, ahover;
    rect_t adialog, arects[NUM_SA];
    bool view;                  /* the copy view is open over the chooser */
    lanSharePeer_t peer;
    PATHSTR dest;
    int cfocus, chover;
    rect_t crects[NUM_SC];
    uint32_t rate_ms;           /* the speed's last sample: its time and the bytes done then */
    uint64_t rate_done;
    double rate;                /* bytes per second, smoothed; 0 until two samples */
} share;

/* ------------------------------------------------------------------------------------------------ this launcher */

/* The cvars, and this launcher's id made once; true when the id is new, so config.cfg keeps it. */
bool CL_ShareInit(void) {
    cstring_t id;
    Cvar_GetD("cl_share", "0", CVAR_ARCHIVE, "share this computer's Warcraft III files with the player's other "
                                              "computers on the local network while the launcher is open "
                                              "(docs/launcher-lan-share.md): 1=on");
    Cvar_GetD("cl_share_id", "", CVAR_ARCHIVE, "this launcher's id for sharing, made once: 16 hex digits");
    Cvar_GetD("cl_share_allow", "", CVAR_ARCHIVE, "ids of the computers that copy the files without asking, "
                                                  "separated by spaces");
    Cvar_GetD("cl_share_port", BZ_XSTR(LS_PORT), CVAR_ARCHIVE, "the UDP and TCP port sharing searches and copies on: "
                                                               "the same on each computer; another one only when "
                                                               "another program has 27912");
    id = Cvar_String("cl_share_id", "");
    LS_ComputerName(share.self.name, sizeof(share.self.name));
    if (strlen(id) == LS_ID_SIZE - 1 && strspn(id, "0123456789abcdef") == LS_ID_SIZE - 1) {
        strlcpy(share.self.id, id, sizeof(share.self.id));
        return false;
    }
    /* splitmix64 over the clock, the time and an address: two computers set up the same second still differ */
    uint64_t h = SDL_GetPerformanceCounter() ^ ((uint64_t)time(NULL) << 20) ^ (uint64_t)(uintptr_t)&share;
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull, h = (h ^ (h >> 27)) * 0x94d049bb133111ebull, h ^= h >> 31;
    snprintf(share.self.id, sizeof(share.self.id), "%016llx", (unsigned long long)h);
    Cvar_Set("cl_share_id", share.self.id);
    return true;
}

static uint16_t CL_SharePort(void) {
    int const port = Cvar_Integer("cl_share_port", LS_PORT);
    return (uint16_t)(port > 0 && port < 65536 ? port : LS_PORT);
}

/* Each frame: share the install in use while cl_share is on, take a request to the prompt, and search for the other
 * launchers while the chooser is open. A host this file did not start (`hosting` empty) is left alone. */
void CL_ShareFrame(wc3Data_t const *install, bool chooser) {
    bool const want = Cvar_Integer("cl_share", 0) && install->roc;
    lanShareRequest_t request;
    lanShareCopyStatus_t status;
    if (share.hosting[0] && (!want || strcmp(share.hosting, install->path))) {
        if (LS_HostRunning()) LS_HostStop(), share.asking = false;
        share.hosting[0] = '\0', share.failed = false;
    }
    if (want && !share.hosting[0]) {
        char desc[LS_DESC_SIZE];
        WC3Data_Describe(install, desc, sizeof(desc));
        strlcpy(share.hosting, install->path, sizeof(share.hosting));
        share.failed = !LS_HostStart(&share.self, install->path, desc, Cvar_String("cl_share_allow", ""),
                                     CL_SharePort());
    }
    LS_HostFrame();
    bool const waits = LS_HostPending(&request);
    /* A new question starts over, also one that took the place of another within a frame: the name shown is the one
     * answered. */
    if (waits && (!share.asking || request.addr != share.request.addr || strcmp(request.id, share.request.id)))
        share.request = request, share.asking = true, share.always = false, share.afocus = SA_DECLINE, share.ahover = -1;
    else if (!waits) share.asking = false; /* LS_ASK_MS went by, or the other computer cancelled */
    if (!chooser && share.view) LS_CopyCancel(), share.view = false; /* a folder dropped or picked over a copy */
    if (!chooser) LS_SearchStop();
    LS_CopyStatus(&status);
    if (!share.view && status.state >= LSC_DONE) LS_CopyForget(); /* a copy the chooser closed over, once it stopped */
}

/* The launcher closed. Fix: `hosting` stayed set, so the next launcher of this process, in the tests, took the host it
 * found running for its own and stopped it (TEST_ORDER=reverse). */
void CL_ShareShutdown(void) {
    LS_Shutdown();
    share.asking = share.view = share.failed = false, share.hosting[0] = '\0';
}

uint32_t CL_ShareSearch(lanSharePeer_t *out, uint32_t max) {
    LS_Search(&share.self, CL_SharePort(), SDL_GetTicks());
    return LS_Peers(out, max);
}

/* The status line while another computer copies from this one. Short: the line is as wide as the Play button, and a
 * computer's name in it was cut out with the words around it. The settings say to whom. */
bool CL_ShareHostLine(string_t out, size_t size) {
    lanShareHostStatus_t status;
    LS_HostStatus(&status);
    if (!status.active) return false;
    if (!status.sent) snprintf(out, size, "Checking shared files...");
    else snprintf(out, size, "Sending files: %llu MB", (unsigned long long)(status.sent / 1000000));
    return true;
}

/* The settings dialog's hint while its sharing row has the focus. */
cstring_t CL_ShareSettingHint(void) {
    static char sending[LS_NAME_SIZE + 96];
    lanShareHostStatus_t status;
    LS_HostStatus(&status);
    if (status.active) {
        snprintf(sending, sizeof(sending), "%s is copying your Warcraft III files. Switching this off stops the copy.",
                 status.to);
        return sending;
    }
    return share.failed ? "Sharing could not start: another program uses its port (cl_share_port, 27912 at first, UDP "
                          "and TCP). Close that program, then switch sharing off and on."
                        : "While this launcher is open, your other computers at home can copy its Warcraft III files "
                          "from their install chooser. Each one asks here first. Windows asks once to let it through "
                          "the firewall.";
}

/* ------------------------------------------------------------------------------------------------ the prompt */

bool CL_ShareAsking(void) { return share.asking; }

static void CL_ShareAnswer(bool allow) {
    if (LS_HostAnswer(&share.request, allow, share.always) && allow && share.always) {
        cstring_t const allowed = Cvar_String("cl_share_allow", "");
        char list[1024];
        snprintf(list, sizeof(list), "%s%s%s", allowed, *allowed ? " " : "", share.request.id);
        Cvar_Set("cl_share_allow", list);
        Cmd_ExecuteString("writeconfig");
    }
    share.asking = false;
}

/* The request over everything else: who asks, how much, Always allow, and Decline with the focus. */
bool CL_ShareAskDraw(float W) {
    static cstring_t const labels[NUM_SA] = { "", "Decline", "Allow" };
    lanShareHostStatus_t status;
    uint8_t const *ip = (uint8_t const *)&share.request.addr; /* network order: the first byte is the first number */
    char text[256];
    float const dw = 0.46f, dh = 0.26f, pad = 0.036f, bh = 0.032f, bw = 0.13f;
    rect_t const dialog = share.adialog = (rect_t){ (W - dw) / 2, (0.6f - dh) / 2, dw, dh };
    float y = dialog.y + pad;
    if (!share.asking) return false;
    LS_HostStatus(&status);
    CL_SetupPanel(&dialog, PANEL_DIALOG);
    y += CL_SetupText(&(setupText_t){ look.title, "Copy request", dialog.x, y, dialog.w, SETUP_WHITE,
                                      FONT_JUSTIFYCENTER, false, true }) + 0.014f;
    snprintf(text, sizeof(text), "%s (%u.%u.%u.%u) wants to copy your Warcraft III files (%.2f GB).",
             share.request.name, ip[0], ip[1], ip[2], ip[3], status.total / 1e9);
    y += CL_SetupText(&(setupText_t){ look.body, text, dialog.x + pad, y, dialog.w - 2 * pad, SETUP_WHITE,
                                      FONT_JUSTIFYLEFT, true }) + 0.014f;
    share.arects[SA_ALWAYS] = (rect_t){ dialog.x + pad, y, dialog.w - 2 * pad, 0.034f };
    {
        rect_t const *r = &share.arects[SA_ALWAYS];
        float const cy = r->y + r->h * 0.5f;
        if (share.afocus == SA_ALWAYS) CL_SetupHighlight(r, true);
        else if (share.ahover == SA_ALWAYS) CL_SetupHighlight(r, false);
        CL_SetupToggle(r->x + SETUP_PX(8), cy - SETUP_PX(10), share.always, CL_SkinLiveAccent());
        CL_SetupText(&(setupText_t){ look.body, "Always allow this computer", r->x + SETUP_PX(60),
                                     cy - CL_SetupLineMid(look.body), r->w - SETUP_PX(60), SETUP_WHITE,
                                     FONT_JUSTIFYLEFT });
    }
    for (int b = SA_DECLINE; b <= SA_ALLOW; b++) {
        rect_t const rect = share.arects[b] = (rect_t){ dialog.x + dialog.w - pad - (SA_ALLOW - b + 1) * bw -
                                                        (SA_ALLOW - b) * 0.01f, dialog.y + dh - pad - bh, bw, bh };
        CL_SetupButton(&rect, labels[b], SB_ON | (b == SA_ALLOW ? SB_ACCENT : 0) | (share.afocus == b ? SB_FOCUS : 0) |
                                         (share.ahover == b ? SB_HOVER : 0));
    }
    return true;
}

static void CL_ShareAskActivate(int target) {
    CL_SkinClick();
    if (target == SA_ALWAYS) share.always = !share.always;
    else if (target == SA_DECLINE || target == SA_ALLOW) CL_ShareAnswer(target == SA_ALLOW);
}

static int CL_ShareHit(rect_t const *rects, int count, float x, float y) {
    for (int i = 0; i < count; i++)
        if (rects[i].w > 0 && CL_SetupInside(&rects[i], x, y)) return i;
    return -1;
}

/* Arrows and Tab walk Always allow, Decline and Allow; Escape and B decline. */
bool CL_ShareAskEvent(SDL_Event const *event) {
    if (!share.asking) return false;
    switch (event->type) {
    case SDL_MOUSEMOTION:
        share.ahover = CL_ShareHit(share.arects, NUM_SA, event->motion.x * look.px, event->motion.y * look.px);
        break;
    case SDL_MOUSEBUTTONDOWN: {
        int const hit = CL_ShareHit(share.arects, NUM_SA, event->button.x * look.px, event->button.y * look.px);
        if (event->button.button == SDL_BUTTON_LEFT && hit >= 0) share.afocus = hit, CL_ShareAskActivate(hit);
        break;
    }
    case SDL_KEYDOWN:
        switch (event->key.keysym.sym) {
        case SDLK_UP: share.afocus = SA_ALWAYS; break;
        case SDLK_DOWN: if (share.afocus == SA_ALWAYS) share.afocus = SA_DECLINE; break;
        case SDLK_LEFT: share.afocus = MAX(SA_ALWAYS, share.afocus - 1); break;
        case SDLK_RIGHT: share.afocus = MIN(SA_ALLOW, share.afocus + 1); break;
        case SDLK_TAB: share.afocus = (share.afocus + (event->key.keysym.mod & KMOD_SHIFT ? NUM_SA - 1 : 1)) % NUM_SA; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: CL_ShareAskActivate(share.afocus); break;
        case SDLK_ESCAPE: CL_ShareAnswer(false); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: share.afocus = SA_ALWAYS; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: if (share.afocus == SA_ALWAYS) share.afocus = SA_DECLINE; break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: share.afocus = MAX(SA_ALWAYS, share.afocus - 1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: share.afocus = MIN(SA_ALLOW, share.afocus + 1); break;
        case SDL_CONTROLLER_BUTTON_A: CL_ShareAskActivate(share.afocus); break;
        case SDL_CONTROLLER_BUTTON_B: CL_ShareAnswer(false); break;
        default: break;
        }
        break;
    default:
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------------------------------------ the copy view */

/* A chosen folder takes the files in a "Warcraft III" folder of its own, unless it is one already: picking a drive or
 * Games does not spread them over it, and the chooser's search finds the result there. */
void CL_ShareSetDest(cstring_t folder) {
    size_t start = 0; /* where the folder's own name starts */
    for (size_t i = 0; folder[i]; i++)
        if ((folder[i] == '/' || folder[i] == '\\') && folder[i + 1]) start = i + 1;
    snprintf(share.dest, sizeof(share.dest), strncasecmp(folder + start, "Warcraft", 8) ? "%s/Warcraft III" : "%s",
             folder);
}

void CL_ShareCopyOpen(lanSharePeer_t const *peer) {
    cstring_t home = getenv(
#ifdef _WIN32
        "USERPROFILE"
#else
        "HOME"
#endif
    );
    CL_ShareSetDest(home && *home ? home : ".");
    LS_CopyForget();
    share.peer = *peer, share.view = true, share.cfocus = SC_GO, share.chover = -1;
}

static bool CL_ShareRunning(lanShareCopyState_t state) { return state >= LSC_CONNECTING && state <= LSC_COPYING; }

static void CL_ShareCopyActivate(int target, lanShareCopyState_t state) {
    CL_SkinClick();
    if (CL_ShareRunning(state)) {
        if (target == SC_GO) LS_CopyCancel(); /* Cancel; Copy again goes on from where it stopped */
        return;
    }
    switch (target) {
    case SC_GO:
        LS_CopyForget();
        share.rate = 0, share.rate_ms = 0;
        if (!LS_CopyStart(&share.self, &share.peer, share.dest)) fprintf(stderr, "LAN share: the copy did not start\n");
        break;
    case SC_FOLDER: CL_SetupPickDest(); break;
    case SC_BACK: share.view = false, LS_CopyForget(); break;
    }
}

/* What the copy is doing, in words. */
static void CL_ShareCopyText(lanShareCopyStatus_t const *status, string_t out, size_t size, color32_t *color) {
    uint64_t const left = status->total > status->done ? status->total - status->done : 0;
    *color = SETUP_GREY;
    switch (status->state) {
    case LSC_IDLE:
        snprintf(out, size, "The files go into this folder. %s's launcher asks its player before it sends them.",
                 share.peer.name);
        break;
    case LSC_CONNECTING: snprintf(out, size, "Connecting to %s...", share.peer.name); break;
    case LSC_WAITING:
        snprintf(out, size, "Waiting for %s to allow it: answer the request on that computer.", share.peer.name);
        *color = SETUP_YELLOW;
        break;
    case LSC_CHECKING:
        snprintf(out, size, "Allowed. %s checks its files first, which can take a minute.", share.peer.name);
        *color = SETUP_WHITE;
        break;
    case LSC_COPYING:
        if (share.rate > 0)
            snprintf(out, size, "%llu of %llu MB, %.0f MB/s, about %.0f s left. Copying %s.",
                     (unsigned long long)(status->done / 1000000), (unsigned long long)(status->total / 1000000),
                     share.rate / 1e6, left / share.rate + 0.5, status->file);
        else
            snprintf(out, size, "%llu of %llu MB. Copying %s.", (unsigned long long)(status->done / 1000000),
                     (unsigned long long)(status->total / 1000000), status->file);
        *color = SETUP_WHITE;
        break;
    case LSC_DONE: snprintf(out, size, "Copied. Checking the folder..."); break;
    case LSC_DECLINED:
        snprintf(out, size, "%s declined, or nobody answered there in time.", share.peer.name);
        *color = SETUP_YELLOW;
        break;
    case LSC_FAILED: snprintf(out, size, "%s", status->error), *color = SETUP_RED; break;
    case LSC_CANCELLED: snprintf(out, size, "Stopped. Copy again goes on from where it stopped."); break;
    }
}

/* The speed, sampled once a second and smoothed, so the time left does not jump with each block. */
static void CL_ShareRate(lanShareCopyStatus_t const *status) {
    uint32_t const now = SDL_GetTicks();
    if (status->state != LSC_COPYING) return;
    if (!share.rate_ms) share.rate_ms = now, share.rate_done = status->done;
    if (now - share.rate_ms < SHARE_RATE_MS) return;
    double const rate = (double)(status->done - MIN(status->done, share.rate_done)) * 1000.0 / (now - share.rate_ms);
    share.rate = share.rate > 0 ? share.rate * 0.6 + rate * 0.4 : rate;
    share.rate_ms = now, share.rate_done = status->done;
}

/* The copy view in the chooser's dialog; a finished copy goes to the chooser as a picked folder does. */
bool CL_ShareCopyDraw(float W) {
    lanShareCopyStatus_t status;
    char title[LS_NAME_SIZE + 16], subtitle[LS_DESC_SIZE + 32], text[MAX_PATHLEN + 128], shown[MAX_PATHLEN];
    float const pad = 0.035f, bh = 0.031f, gap = 0.008f;
    color32_t color;
    float y;
    (void)W;
    if (!share.view) return false;
    LS_CopyStatus(&status);
    if (status.state == LSC_DONE) {
        LS_CopyForget(), share.view = false;
        CL_SetupUseFolder(share.dest); /* WC3Data_Probe as for any folder; the chooser says what is wrong */
        return false;
    }
    CL_ShareRate(&status);
    snprintf(title, sizeof(title), "Copy from %s", share.peer.name);
    snprintf(subtitle, sizeof(subtitle), "%s, %.2f GB", share.peer.desc, share.peer.size / 1e9);
    rect_t const dialog = CL_SetupDialog(&(setupDialog_t){ title, subtitle, SETUP_GREY }, &y);
    float const by = dialog.y + dialog.h - pad - bh;
    rect_t const box = { dialog.x + pad, y, dialog.w - 2 * pad, by - 0.03f - y };
    float const tx = box.x + 0.02f, tw = box.w - 0.04f;
    CL_SetupPanel(&box, PANEL_BOX);
    y = box.y + 0.02f;
    CL_SetupText(&(setupText_t){ look.heading, "To", tx, y, 0.06f, SETUP_WHITE, FONT_JUSTIFYLEFT });
    y += CL_SetupText(&(setupText_t){ look.body, CL_SetupFit(look.body, share.dest, tw - 0.06f, shown, sizeof(shown)),
                                      tx + 0.06f, y, tw - 0.06f, SETUP_WHITE, FONT_JUSTIFYLEFT }) + 0.03f;
    if (status.state == LSC_COPYING || status.state == LSC_CANCELLED || status.state == LSC_FAILED) {
        rect_t const bar = { tx, y, tw, SETUP_PX(10) };
        CL_SetupProgressBar(&bar, status.total ? (float)((double)status.done / status.total) : 0, CL_SkinLiveAccent(),
                            SDL_GetTicks());
        y += bar.h + 0.02f;
    }
    CL_ShareCopyText(&status, text, sizeof(text), &color);
    CL_SetupText(&(setupText_t){ look.body, text, tx, y, tw, color, FONT_JUSTIFYLEFT, true });

    bool const running = CL_ShareRunning(status.state);
    float const bw = (box.w - gap * (NUM_SC - 1)) / NUM_SC;
    for (int b = 0; b < NUM_SC; b++) {
        static cstring_t const labels[NUM_SC] = { "Copy", "Change Folder...", "Back" };
        cstring_t const label = running ? "Cancel" : b == SC_GO && status.state != LSC_IDLE ? "Copy Again" : labels[b];
        rect_t const rect = share.crects[b] = running && b ? (rect_t){ 0 } : (rect_t){ box.x + b * (bw + gap), by, bw, bh };
        if (!rect.w) continue;
        CL_SetupButton(&rect, label, SB_ON | (b == SC_GO && !running ? SB_ACCENT : 0) |
                                     (share.cfocus == b ? SB_FOCUS : 0) | (share.chover == b ? SB_HOVER : 0));
    }
    return true;
}

/* Left and right walk the buttons (only Cancel while the copy runs); Escape and B stop a running copy, then go back. */
bool CL_ShareCopyEvent(SDL_Event const *event) {
    lanShareCopyStatus_t status;
    if (!share.view) return false;
    LS_CopyStatus(&status);
    bool const running = CL_ShareRunning(status.state);
    int const last = running ? SC_GO : SC_BACK;
    if (running) share.cfocus = SC_GO;
    switch (event->type) {
    case SDL_MOUSEMOTION:
        share.chover = CL_ShareHit(share.crects, NUM_SC, event->motion.x * look.px, event->motion.y * look.px);
        break;
    case SDL_MOUSEBUTTONDOWN: {
        int const hit = CL_ShareHit(share.crects, NUM_SC, event->button.x * look.px, event->button.y * look.px);
        if (event->button.button == SDL_BUTTON_LEFT && hit >= 0) share.cfocus = hit, CL_ShareCopyActivate(hit, status.state);
        break;
    }
    case SDL_KEYDOWN:
        switch (event->key.keysym.sym) {
        case SDLK_LEFT: share.cfocus = MAX(SC_GO, share.cfocus - 1); break;
        case SDLK_RIGHT: share.cfocus = MIN(last, share.cfocus + 1); break;
        case SDLK_TAB: share.cfocus = (share.cfocus + (event->key.keysym.mod & KMOD_SHIFT ? last : 1)) % (last + 1); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: CL_ShareCopyActivate(share.cfocus, status.state); break;
        case SDLK_ESCAPE: CL_ShareCopyActivate(running ? SC_GO : SC_BACK, status.state); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: share.cfocus = MAX(SC_GO, share.cfocus - 1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: share.cfocus = MIN(last, share.cfocus + 1); break;
        case SDL_CONTROLLER_BUTTON_A: CL_ShareCopyActivate(share.cfocus, status.state); break;
        case SDL_CONTROLLER_BUTTON_X: if (!running) CL_ShareCopyActivate(SC_FOLDER, status.state); break;
        case SDL_CONTROLLER_BUTTON_B: CL_ShareCopyActivate(running ? SC_GO : SC_BACK, status.state); break;
        default: break;
        }
        break;
    default:
        break;
    }
    return true;
}

bool CL_ShareHovering(void) { return (share.asking && share.ahover >= 0) || (share.view && share.chover >= 0); }

void CL_ShareClearHover(void) { share.ahover = share.chover = -1; }
