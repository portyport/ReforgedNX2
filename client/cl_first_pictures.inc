/* The first pictures of the menu and of a map load what they are the first to show: a few hundred milliseconds of it on a
 * console, spread over half a dozen of them. They are drawn behind what the screen shows already (nothing yet, or the
 * loading screen) until two in a row have loaded nothing, and their time is not the game's: counted, the menu's opening
 * and the map's units jumped on by as much. The local server is given the same time; a remote one sets the clock with
 * each snapshot. */
#define HELD_PICTURES 12 // the most of them, whatever they load
#define HELD_MS 1500 // milliseconds; no further one is held after it
#define HELD_STEP_MS 16 // milliseconds; the most that one of them moves the clocks

typedef enum { SHOWN_NOTHING, SHOWN_MENU, SHOWN_MAP } shownScene_t;

static struct {
    shownScene_t scene;
    uint32_t pictures, quiet, start;
    bool held; /* the last picture was drawn and not shown */
} first_pictures;

static shownScene_t CL_ShownScene(void) {
    if (cls.state == ca_active) return SHOWN_MAP;
    return cls.state == ca_disconnected && CL_MenuActive() ? SHOWN_MENU : SHOWN_NOTHING;
}

uint32_t CL_FrameTime(uint32_t msec) { return first_pictures.held ? MIN(msec, HELD_STEP_MS) : msec; }

/* Before a picture: whether it stays behind the last one shown. */
static bool CL_HoldPicture(shownScene_t scene, uint32_t now) {
    if (scene != first_pictures.scene) {
        memset(&first_pictures, 0, sizeof(first_pictures));
        first_pictures.scene = scene, first_pictures.start = now, first_pictures.held = scene != SHOWN_NOTHING;
    }
    if (first_pictures.quiet >= 2 || first_pictures.pictures >= HELD_PICTURES || now - first_pictures.start >= HELD_MS)
        first_pictures.held = false;
    return first_pictures.held;
}

/* After it, with what it loaded. */
static void CL_PictureDrawn(uint32_t loads) {
    if (!first_pictures.held) return;
    first_pictures.pictures++;
    first_pictures.quiet = loads ? 0 : first_pictures.quiet + 1;
}

#ifdef BZ_TESTS
#include "shared/test.h"
TEST(client, first_pictures_are_held_until_they_load_nothing) {
    memset(&first_pictures, 0, sizeof(first_pictures));
    T_ASSERT(!CL_HoldPicture(SHOWN_NOTHING, 10));
    T_EQ(CL_FrameTime(400), 400);
    T_ASSERT(CL_HoldPicture(SHOWN_MENU, 20)); CL_PictureDrawn(7);
    T_EQ(CL_FrameTime(400), HELD_STEP_MS); T_EQ(CL_FrameTime(5), 5);
    T_ASSERT(CL_HoldPicture(SHOWN_MENU, 420)); CL_PictureDrawn(0);
    T_ASSERT(CL_HoldPicture(SHOWN_MENU, 430)); CL_PictureDrawn(0);
    T_ASSERT(!CL_HoldPicture(SHOWN_MENU, 440)); CL_PictureDrawn(3);
    T_EQ(CL_FrameTime(400), 400); /* later loads are part of the game */
    T_ASSERT(!CL_HoldPicture(SHOWN_MENU, 450));

    /* a map that never stops loading is shown all the same */
    FOR_LOOP(i, HELD_PICTURES) { T_ASSERT(CL_HoldPicture(SHOWN_MAP, 500 + i)); CL_PictureDrawn(1); }
    T_ASSERT(!CL_HoldPicture(SHOWN_MAP, 600));
    T_ASSERT(CL_HoldPicture(SHOWN_MENU, 700)); CL_PictureDrawn(1);
    T_ASSERT(!CL_HoldPicture(SHOWN_MENU, 700 + HELD_MS));
    memset(&first_pictures, 0, sizeof(first_pictures));
}
#endif
