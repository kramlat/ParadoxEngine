#pragma once

#include "Backend/VDP.h"
#include "Viewport.h"

#include <stdbool.h>

/// Video constants
/// Real Genesis hardware caps this at 0x50 (80, the true VDP sprite-table
/// size) -- deliberately raised here as a conscious accuracy trade-off, not
/// a bug fix: sprite dropout at the real hardware limit doesn't affect
/// gameplay physics/logic, only rendering, and this is a PC port with no
/// actual VDP to constrain it.
///
/// The sprite table is a struct of its own (VDP_SetSpriteBuffer registers it as a dedicated buffer; Video.c's VDPSetupGame), not the hardware's 80 entries in video memory with a 7-bit link, so it is not held to
/// them: a viewport's table holds VIEWPORT_SPRITES, each entry's link is a word of its own (`link`), and the line limits of the hardware are not emulated. (The table used to be 120: the Hidden Palace waterfalls and
/// a block of one-tile pieces used it up and the block lost its lower rows.)
#define BUFFER_SPRITES VIEWPORT_SPRITES

/// Video globals
extern uint8_t vbla_routine;

extern uint16_t sprite_count;

extern uint8_t hbla_pal;
extern int16_t hbla_pos; ///< Last scanline actually drawn by VDP_Render (rendering progress)
extern int16_t hbla_counter; ///< v_hblank_line: the scanline the HBlank H-int is currently set to trigger on.
                              /// Only meaningfully driven by LZ's water surface tracking (not yet
                              /// implemented -- see GM_Level_Branch); stays at the dormant position
                              /// (223) for every other zone.

extern int16_t vid_scrpos_y_dup, vid_bg_scrpos_y_dup, vid_scrpos_x_dup, vid_bg_scrpos_x_dup, vid_bg3_scrpos_y_dup, vid_bg3_scrpos_x_dup;

/// (The sprite tables are the viewports': screen1p.sprite_table and screen2p.sprite_table, the second being the split screen's second player's, Sonic 2's Sprite_Table_P2)
extern int16_t hscroll_buffer[SCREEN_MAX_HEIGHT][2];

/// The split screen's second view (see VDP_SetSplitScreen) is screen2p (Viewport.h). Its horizontal scroll (a foreground and a background X for each line, as hscroll_buffer's) is built in hscroll_buffer_p2 and copied
/// to it by Video_UploadHScrollP2 where the game uploads hscroll_buffer; its vertical scroll is screen2p.vsram, set each frame.
extern int16_t hscroll_buffer_p2[SCREEN_MAX_HEIGHT][2];
void Video_UploadHScrollP2(void);

/// Picture size (Video > Resolution): the aspect ratio picks the width or the height of the picture
typedef enum {
	RESOLUTION_ORIGINAL, ///< 320x224 (10:7)
	RESOLUTION_16_9,
	RESOLUTION_8_5,
	RESOLUTION_5_4,
	RESOLUTION_4_3,
	RESOLUTION_COUNT,
} ResolutionMode;

const char *Video_ResolutionName(int mode);
int Video_GetResolution(void);
void Video_SelectResolution(int mode); ///< Just picks it (start-up, before there is a window)
void Video_RequestResolution(int mode); ///< Menu: pick it; it takes hold at the next safe point
bool Video_ResolutionPending(void);
bool Video_ApplyPendingResolution(void); ///< Called as each game mode starts, and by the level's loop; true if the size changed

/// The water palette split (Labyrinth Zone, and any other zone that has a water line: the VDP swaps the palette at a scanline)
extern uint8_t wtr_state; ///< Nonzero while the whole screen is under water
extern bool hblank_pal; ///< Set every VBlank; tells HBlank() to swap CRAM to the water palette
extern bool doupdatesinhblank; ///< Set when VBlank ran out of time; defers standard transfers to HBlank

/// Video interface
void VDPSetupGame(void);
void VDPDisableWaterSplit(void);
void WaitForVBla(void);
void ClearScreen(void);
/// Copies a tile map (rows of 16-bit entries, big-endian) into a plane: `offset` is the byte offset in the plane of its first entry
void CopyTilemap(const uint8_t *tilemap, plane_t *plane, size_t offset, size_t width, size_t height);
