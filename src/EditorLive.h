#pragma once

#include <stdint.h>
#include <stdbool.h>

#include <stddef.h>

#include "EditorModel.h"

#ifdef __cplusplus
extern "C" {
#endif

/// The built-in level editor's hold on the running game. The level the editor changes is a copy of the level's object and ring layouts (EditorModel.h) that the game's object and ring managers read in place of the
/// layouts in its tables while the editor has the level; when something changes, the layouts are written again and the game starts its managers over (it clears the level's objects and loads them afresh).
///
/// A game cooperates in two places, both in its object loading: it asks Editor_ObjectLayout / Editor_RingLayout for the layout it hands the managers (they return what it passed unless the editor has this level), and
/// it asks Editor_TakeReload once a frame, starting its managers over when it says so.

typedef struct {
    int zone;
    int act;
    EditorLevel level;
} EditorSession;

extern EditorSession editor_session; ///< the level being edited (valid while editor_open)
extern bool editor_open;
extern bool editor_playtest; ///< the players are in the level again (the editor's cursor is where the first player was left): the level is played as edited
extern bool editor_present; ///< ... and its level is the one running (the editor's window keeps this up to date): only then do the players hold still and the layouts apply

/// Keymaker mode (a level made from nothing, in a zone the game does not have): the zone, act and code ('WNT') its saved files and C code are named by. The game itself keeps running the level the editor was opened in, so
/// the layouts the editor hands the managers are still asked for by that level's own zone and act (editor_session). Cleared when the editor opens a level or closes.
void Editor_SetTarget(int zone, int act, const char *code);
bool Editor_HasTarget(void);
int Editor_TargetZone(void);
int Editor_TargetAct(void);
const char *Editor_TargetCode(void);

/// Takes the level a game is in: copies its layouts (either may be NULL) into the model and the live buffers, and starts using them
void Editor_Open(int zone, int act, const uint8_t *objects, const uint8_t *rings);
/// Hands the game's own layouts back (the live ones are dropped); asks for a reload so the level is as the tables have it
void Editor_Close(void);
void Editor_Left(void); ///< the level being edited is not the one running any more (another level, a game over...): the checkpoints the playtest left are put back
/// The model has changed: writes it to the live buffers and asks the game to reload
void Editor_Apply(void);

/// The editor's cursor: where it is looking in the level. While the editor has the level the players neither run nor show (the game says which objects they are: Game_EditorSkipObject), and the first player's place
/// is the cursor's, so the camera follows it as it follows the player in play. Editor_Hold keeps that place up to date once a frame.
void Editor_SetCursor(int x, int y);
void Editor_GetCursor(int *x, int *y);
void Editor_Hold(void);
/// Object placement mode on the pad (the keys that stand for it): what was pressed since the last call, as EDITOR_PAD_ bits, for the window to act on with what it has chosen
#define EDITOR_PAD_PLACE      (1 << 0) ///< A (or C on the keyboard): place the chosen object (or ring) at the cursor
#define EDITOR_PAD_NEXT       (1 << 1) ///< X (the pad's X, ' on the keyboard): the next object in the list
#define EDITOR_PAD_PREVIOUS   (1 << 2) ///< Y (the gamepad's Y): the one before
#define EDITOR_PAD_SUBTYPE_DEC (1 << 3) ///< right stick left, [
#define EDITOR_PAD_SUBTYPE_INC (1 << 4) ///< right stick right, ]
#define EDITOR_PAD_DELETE     (1 << 5) ///< B: delete the object (or ring) under the cursor, and nothing when there is none
#define EDITOR_PAD_VFLIP      (1 << 6) ///< left trigger (-): turn the chosen object upside down, if it takes it
#define EDITOR_PAD_HFLIP      (1 << 7) ///< right trigger (=): turn it to face the other way, if it takes it
#define EDITOR_PAD_ALIGN      (1 << 9) ///< right stick up or down (\): rings across or down (ring mode)
#define EDITOR_PAD_TOGGLE     (1 << 8) ///< Select (Tab): switch between placing objects and placing rings
uint16_t Editor_TakePadActions(void);
int Editor_LevelBottom(void); ///< the lowest Y the cursor goes to: the level's own height (at least $7FF)
/// The camera follows the cursor, not the player: around the game's camera scroll the cursor stands in for the first player (so nothing else sees it: the signpost, the checkpoints and the other things that wait for
/// the player to come near are triggered by the player alone). Editor_Editing: the level is being edited, not played (the game's dynamic level events do not run then).
void Editor_CameraBegin(void);
void Editor_CameraEnd(void);
bool Editor_Editing(void);
void Editor_SetPlaytest(bool on); ///< on: the players run and show from the cursor; off: the cursor is where the first player is, and they hold still again

/// What a game passes its managers: the live layout when the editor is open on this zone and act, else `original`
const uint8_t *Editor_ObjectLayout(int zone, int act, const uint8_t *original);
const uint8_t *Editor_RingLayout(int zone, int act, const uint8_t *original);

/// True once after Editor_Apply / Editor_Close: the game clears the level's objects (Editor_ClearLevelObjects) and restarts its managers
bool Editor_TakeReload(void);
void Editor_ClearLevelObjects(void);

/// ---- The terrain: the level's tiles, blocks, chunks, collision indices and palette, as they are loaded (the editor changes them in place and the level shows it) ----
/// The game's level loaders say how much they loaded (the data is what was decompressed: its size is where the original ends), for the editor's lists and its saved files.
void Editor_NoteArt(uint8_t *art, size_t bytes); ///< the level's tiles, 32 bytes each, in the game's own buffer (the level's art is also in the video memory from tile 0)
void Editor_NoteArtCapacity(size_t bytes); ///< how big that buffer is (how many tiles the editor can make room for)
size_t Editor_ArtCapacity(void);
void Editor_NoteBlocks(size_t bytes); ///< level_map16: 8 bytes a block (four tile words)
void Editor_NoteChunks(size_t bytes); ///< level_map128: 128 bytes a chunk (8 x 8 words: block, flips, solidity)
void Editor_NoteSolids(int path, size_t bytes); ///< coll_index[path]: a collision curve for each block

/// The level's own animated art runs over the tiles the editor loaded from another zone: an import (Game_EditorImportTerrain) turns it off, until the editor closes. The games ask before they animate.
void Editor_SetAnimationOff(bool off);
bool Editor_AnimationOff(void);

uint8_t *Editor_Art(size_t *bytes);
uint8_t *Editor_Blocks(size_t *bytes);
// The block table as the level draws from it, the animated blocks that are written past the file's included (for drawing only: the tools' counts are Editor_Blocks')
const uint8_t *Editor_BlocksView(size_t *bytes);
uint8_t *Editor_Chunks(size_t *bytes);
uint8_t *Editor_Solids(int path, size_t *bytes);
uint8_t *Editor_Layout(size_t *bytes); ///< level_layout: 32 (LEVEL_LAYOUT_MAX_ROWS) rows of 256 bytes, the foreground's 128 chunks and then the background's, each a chunk number (0: empty); only the first Editor_LayoutRows() are the level's
int Editor_LayoutRows(int plane); ///< how tall a plane is (0 the foreground, 1 the background): 1 to 32 rows, what the layout file says
int Editor_LayoutCols(int plane); ///< how wide a plane is (1 to 128 chunks)
void Editor_SetLayoutCols(int plane, int cols);
bool Editor_BgWraps(void); ///< the background wraps sideways at its own width (a narrow one repeats): saved in the layout file, bit 15 of the background's width word
void Editor_SetBgWraps(bool wraps);
bool Editor_BgWrapsY(void); ///< the same up and down: bit 15 of the background's height word (each axis wraps on its own)
void Editor_SetBgWrapsY(bool wraps);
void Editor_SetLayoutRows(int plane, int rows); ///< makes a plane taller or shorter (1 to 32): a background is often shorter than 16 rows
const uint8_t *Editor_HeightMap(void); ///< 16 heights for each of the 256 collision curves, and the angle of each
const uint8_t *Editor_CurveAngles(void);

/// After changing tile `tile` of the art, its picture in the video memory; after changing blocks or chunks, the level's planes drawn again from them
void Editor_CommitArt(int tile);
void Editor_RedrawLevel(void);

/// The editor's cursor (the one the pad moves) as the thing C would place: an object (its id, subtype and flips: made as the game makes it, drawn at the cursor and not run) or a line of rings from the cursor. `on` false hides it.
/// Which flips the chosen object takes (what its own first runs leave of them): false for an object that ignores them, or while there is none
void Editor_GhostFlips(bool *x_flip_ok, bool *y_flip_ok);
void Editor_SetGhost(bool on, bool ring, int id, int subtype, bool x_flip, bool y_flip, int ring_count, bool ring_vertical);
/// While the level is edited the camera looks with the cursor in the middle of the picture: after the game's own scroll, this moves the camera (x, y in pixels) there, kept inside the level's left and right limits and the layout's own bottom. True when it moved it.
bool Editor_CentreCamera(int16_t *camera_x, int16_t *camera_y, int min_x, int max_x, int min_y, int max_y);

/// The palette: a colour as the Mega Drive has it ($0BGR, 3 bits each, the low bit of each unused). A colour the editor sets is kept as set (the game's cycles and fades do not take it back) until the editor closes.
uint16_t Editor_GetColour(int line, int index);
void Editor_SetColour(int line, int index, uint16_t colour);
/// A colour as the level's palette has it, for the saved file: the editor's own if it set one, else the palette as it was loaded (the target of fades), not what a palette cycle has put on the screen
uint16_t Editor_GetBaseColour(int line, int index);

/// The water palette (the level's wet palette: four lines, as its file has them). While the water view is on, the three colour calls above read and write the water palette instead of the dry one, so the editor's panes show the level underwater.
void Editor_SetWaterView(bool on);
bool Editor_WaterView(void);
/// True when the level has a water palette, or the editor has made one: the terrain's save writes it
bool Editor_WaterPaletteInUse(void);
/// The tint the level's own water palette has (its colours' average, brightest channel full); false when the level has none
bool Editor_WaterTint(int *r, int *g, int *b);
/// Makes the water palette from the dry one with a tint colour (0 to 255 each; a sea blue is about 60, 140, 255): a start to draw over
void Editor_WaterFromDry(int tint_r, int tint_g, int tint_b);

#ifdef __cplusplus
}
#endif
