#ifndef UI_CONSTANTS_H
#define UI_CONSTANTS_H


/* The 4:3 HUD stays undistorted at every aspect: centred, with side chrome beside it (docs/architecture/ui-canvas.md). */
#define UI_CANVAS_POLICY UI_CANVAS_EXPAND_CENTER // UICANVASPOLICY; for retail 1.29+ and classic data alike

#define UI_BASE_WIDTH  0.8f // FDF units; retail WC3 virtual-canvas width; used by all horizontal UI geometry
#define UI_BASE_HEIGHT 0.6f // FDF units; retail WC3 virtual-canvas height; used by all vertical UI geometry
#define UI_MIN_ASPECT  (4.0f / 3.0f) // ratio; authored WC3 canvas aspect
#define UI_FRAMEPOINT_SCALE 32767.0 // signed wire units per FDF unit; packs layout anchor offsets
#define UI_FONT_COORD_SCALE 1000.0f // font coordinates per FDF unit; converts authored font heights
#define UI_TEXTTAG_INDENT 0.1f // share of what the canvas is wider than 4:3's; 1.29.2 drew a world text's left edge on
                               // its position at 1024x768 and 32 px right of it at 1280x720, anywhere on the screen
                               // (input-gain-place.j, #2139); CL_FloatingTextLayout's indent
#define UI_TEXTTAG_WRAP 0.197f // FDF units; 1.29.2 kept a 222 px line of words and wrapped a 238 px one, and began no
                              // glyph past 235 px, at 720 lines (issue #781); CL_FloatingTextLayout's wrap
#define UI_VIEW_BLEND_TOP 0.02f // FDF units from the top; 1.29.2's cine filter starts under the top bar (#949):
                                // BSCFX.blp's rows at v 0.092 and 0.893 drew at y 61 and 422 of 600, a span of 19.5-470
#define UI_VIEW_BLEND_BOTTOM 0.47f // FDF units from the top; it ends at the console's top, 0.13 above the bottom, full
                                   // width, at 800x600 and 1280x720 (cinefilter-rect.j, #949)
#define UI_PIXEL_ASPECT (UI_MIN_ASPECT * UI_BASE_HEIGHT / UI_BASE_WIDTH) // y/x; square authored pixels in UI coordinates
#define BZ_WC3_WINDOW_QUEST MAKEFOURCC('Q','U','S','T') // opaque class/instance ID; identifies the singleton Quest window
#define BZ_WC3_WINDOW_LOG   MAKEFOURCC('L','O','G',' ') // opaque class/instance ID; identifies the singleton Message Log window
#define BZ_WC3_WINDOW_MENU  MAKEFOURCC('M','E','N','U') // opaque class/instance ID; identifies the singleton pause menu window
#define BZ_WC3_WINDOW_ALLIES MAKEFOURCC('A','L','L','Y') // opaque class/instance ID; identifies the singleton Allies window
#define BZ_WC3_WINDOW_CHAT MAKEFOURCC('C','H','A','T') // opaque class/instance ID; identifies the singleton Messaging window
#define BZ_WC3_WINDOW_RESULT MAKEFOURCC('R','S','L','T') // opaque class/instance ID; identifies the singleton victory/defeat result window
#define BZ_WC3_WINDOW_SCORE MAKEFOURCC('S','C','O','R') // opaque WC3 score-screen modal; no client WC3 policy
#define BZ_WC3_WINDOW_SAVE_SPLASH MAKEFOURCC('S','A','V','E') // opaque class/instance ID; the "Saving Game..." box
#define BZ_WC3_WINDOW_SAVE_REPLAY MAKEFOURCC('R','P','L','Y') // opaque class/instance ID; the score screen's Save Replay panel
#define BZ_WC3_WINDOW_REPLAY_ASK MAKEFOURCC('R','P','L','Q') // opaque class/instance ID; its overwrite/delete Yes/No box
#define WC3_MODAL_QUEST  (1u << 0) // modal owner bit; retained for the Quest/JASS ownership compatibility path
#define WC3_MODAL_CLIENT (1u << 1) // modal owner bit; tracks whether the client has any open modal window
#define WC3_MODAL_DIALOG (1u << 2) // modal owner bit; a script dialog is shown to this player (g_dialog.c)
#define WC3_DIALOG_DIM_ALPHA 157 // 0-255; black over the world behind a script dialog, 1.29.2 kept 0.38 of it (#835)
#define WC3_DIALOG_LIGHT_HOURS 12.0f // hours; 1.29.2 lit the world under that dim as at noon, its clock unchanged
#define WC3_LAYER_COMMAND_ERROR LAYER_GAME_2 // command-failure overlay; independent of ordinary messages/transmissions
#define WC3_CAMERA_VERTICAL_SHARE 0.49f // angle fraction; 1.29.2's 800x450 world height over its diagonal (#1058)
#define WC3_CAMERA_DEFAULT_FOV (70.0f * WC3_CAMERA_VERTICAL_SHARE) // degrees; reset reads 70 in JASS (#618)
#define WC3_CAMERA_MIN_DISTANCE 1250.0f // world units; Reforged interactive zoom lower bound unless map-forced
#define WC3_CAMERA_DEFAULT_DISTANCE 1650.0f // world units; orbit distance; spawn, ResetToGameCamera, CL_GameDefaultCamera
#define WC3_CAMERA_MAX_DISTANCE 3000.0f // world units; Reforged interactive zoom upper bound unless map-forced
#define WC3_CAMERA_DEFAULT_PITCH 326.0f // Euler degrees; JASS AoA 304 wraps via -90-AoA; spawn, ResetToGameCamera
#define WC3_CAMERA_DEFAULT_YAW 0.0f // Euler degrees; JASS rotation 90 stores as 90-rotation; spawn, ResetToGameCamera
#define WC3_CAMERA_DEFAULT_NEAR_Z 100.0f // world units; retail default near clip; spawn, ResetToGameCamera, CameraSetupCreate
#define WC3_CAMERA_DEFAULT_FAR_Z 5000.0f // world units; retail default far clip; spawn, ResetToGameCamera, CameraSetupCreate
#define WC3_GOLD_MINE_MIN_DISTANCE 768.0f // world units, centre to centre; a building that takes gold back closer to a
                                          // Gold Mine is "too close to the gold mine". 1.29.2 refused a Town Hall 749
                                          // from one ((704,256)) and took it 770.7 away ((576,512)) (#1605); 512 was
                                          // a guess. The server's placement and the client's build cursor both read it

#endif
