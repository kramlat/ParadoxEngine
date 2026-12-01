#include "Sst.h"
#include "EditorLive.h"

#include <string.h>

#include "EngineObject.h"
#include "Backend/Joypad.h"
#include "Backend/VDP.h"
#include "EnginePalette.h"
#include "GameInterface.h"
#include "LevelData.h"
#include "LevelLayout.h"
#include "ScrollEngine.h"
#include "Rings.h"
#include "EngineConstants.h"

EditorSession editor_session;
bool editor_open;
bool editor_present;
bool editor_playtest;

static uint8_t live_objects[EDITOR_MAX_OBJECTS * 6 + 6];
static uint8_t live_rings[EDITOR_MAX_RINGS * 4 + 4];
static bool reload_pending;
static uint16_t colour[4][16];
static bool colour_set[4][16];
// The water palette (the level's wet palette): the editor's own colours kept as the dry ones are, and whether the editor's panes show it instead of the dry one
static uint16_t wet_colour[4][16];
static bool wet_colour_set[4][16];
static bool water_view;
static bool target_set;
static int target_zone, target_act;
static char target_code[16];

static void WriteLive(void) {
    EditorLevel_WriteObjects(&editor_session.level, live_objects, sizeof(live_objects));
    EditorLevel_WriteRings(&editor_session.level, live_rings, sizeof(live_rings));
}

static int cursor_x, cursor_y;
static uint8_t pad_before, ext_before;
static uint16_t pad_actions;
static int move_speed;

uint16_t Editor_TakePadActions(void) {
    const uint16_t actions = pad_actions;
    pad_actions = 0;
    return actions;
}

// The lowest the cursor and the camera go: the bottom of the level's layout (its rows of 128 pixels: a tall level is more than $800 pixels), $7FF for a level that is not that tall; an object's Y has 12 bits
int Editor_LevelBottom(void) {
    int rows = level_layout_fg.rows > level_layout_bg.rows ? level_layout_fg.rows : level_layout_bg.rows;
    if (rows < LEVEL_LAYOUT_ROWS) rows = LEVEL_LAYOUT_ROWS;
    const int bottom = rows * 128 - 1;
    return bottom > 0xFFF ? 0xFFF : bottom;
}

void Editor_SetCursor(int x, int y) {
    cursor_x = x < 0 ? 0 : x;
    cursor_y = y < 0 ? 0 : y;
}

bool Editor_CentreCamera(int16_t *camera_x, int16_t *camera_y, int min_x, int max_x, int min_y, int max_y) {
    if (!Editor_Editing())
        return false;
    (void)max_y;
    int tx = cursor_x - screen_width / 2, ty = cursor_y - screen_height / 2;
    if (tx > max_x) tx = max_x;
    if (tx < min_x) tx = min_x;
    // (down, the camera goes as far as the layout does, as debug mode does: the level's own bottom limit may be $7xx and the layout taller)
    const int bottom = Editor_LevelBottom() + 1 - screen_height;
    if (ty > bottom) ty = bottom;
    if (ty < min_y) ty = min_y;
    *camera_x = (int16_t)tx;
    *camera_y = (int16_t)ty;
    return true;
}

// ---- The ghost: what a click would place, drawn where it would go ----
static struct { bool on, ring, x_flip, y_flip, vertical; int id, subtype, count; } ghost;
static Sst *ghost_sst;
static struct { int id, subtype; bool x_flip, y_flip; } ghost_made;

void Editor_SetGhost(bool on, bool ring, int id, int subtype, bool x_flip, bool y_flip, int ring_count, bool ring_vertical) {
    ghost.on = on; ghost.ring = ring; ghost.id = id; ghost.subtype = subtype; ghost.x_flip = x_flip; ghost.y_flip = y_flip;
    ghost.count = ring_count; ghost.vertical = ring_vertical;
}

// (the ghost: the object as its own first runs left it, and what it made beside itself (a monitor's icon, the parts of a bridge) kept to stand where they stood against it; none of them run, they are drawn)
#define GHOST_PARTS 8
static struct { Sst *sst; int dx, dy; } ghost_part[GHOST_PARTS];
static int ghost_part_count;
// An object drawn from a list of children (a chain, a bridge) holds their places in the level, not against itself: they are kept as they were made and carried by how far the cursor has gone since
static int ghost_base_x, ghost_base_y;
static SstChild ghost_main_kids[SST_CHILDREN], ghost_part_kids[GHOST_PARTS][SST_CHILDREN];
static void GhostCarryChildren(Sst *o, const SstChild *kept) {
    if (!(o->render_flags & SST_RENDER_MULTI_DRAW))
        return;
    for (int c = 0; c < o->child_count && c < SST_CHILDREN; c++) {
        o->children[c].x = (int16_t)(kept[c].x + cursor_x - ghost_base_x);
        o->children[c].y = (int16_t)(kept[c].y + cursor_y - ghost_base_y);
    }
}
static bool ghost_x_ok, ghost_y_ok, ghost_dead; // (ghost_dead: the object deleted itself when made: it is not tried again until something changes)

static void GhostPartDisplay(Sst *o) {
    for (int i = 0; i < ghost_part_count; i++)
        if (ghost_part[i].sst == o) {
            o->x_pos.f.u = (int16_t)(cursor_x + ghost_part[i].dx);
            o->y_pos.f.u = (int16_t)(cursor_y + ghost_part[i].dy);
            GhostCarryChildren(o, ghost_part_kids[i]);
            break;
        }
    Sst_Draw(o);
}

static void GhostDisplay(Sst *o) {
    o->x_pos.f.u = (int16_t)cursor_x;
    o->y_pos.f.u = (int16_t)cursor_y;
    GhostCarryChildren(o, ghost_main_kids);
    Sst_Draw(o);
}

static void GhostRemove(void) {
    if (ghost_sst != NULL && ghost_sst->code == GhostDisplay)
        Sst_Delete(ghost_sst);
    for (int i = 0; i < ghost_part_count; i++)
        if (ghost_part[i].sst->code == GhostPartDisplay)
            Sst_Delete(ghost_part[i].sst);
    ghost_sst = NULL;
    ghost_part_count = 0;
}

// Makes the ghost with the given flips; `kept` says which of the flips the object left standing after its first runs (an object that takes them keeps the bits)
static Sst *GhostMake(uint8_t flags, uint8_t *kept) {
    bool used[SST_COUNT];
    for (int i = 0; i < SST_COUNT; i++)
        used[i] = sst[i].code != NULL;
    Sst *o = Sst_Allocate();
    if (o == NULL)
        return NULL;
    used[o - sst] = true;
    o->code = sst_object_codes[ghost.id & 0xFF];
    o->subtype = (uint8_t)ghost.subtype;
    o->x_pos.f.u = (int16_t)cursor_x;
    o->y_pos.f.u = (int16_t)cursor_y;
    o->render_flags = o->status = flags;
    for (int run = 0; run < 4 && o->code != NULL; run++) // (the first runs set its picture and make what it is made of; an object that adds a part after its first frame has had four)
        o->code(o);
    if (o->code == NULL) { // (it deleted itself: nothing to show; what it made goes too)
        for (int i = 0; i < SST_COUNT; i++)
            if (!used[i] && sst[i].code != NULL)
                Sst_Delete(&sst[i]);
        return NULL;
    }
    *kept = (uint8_t)(o->render_flags & flags & 3);
    ghost_base_x = cursor_x;
    ghost_base_y = cursor_y;
    memcpy(ghost_main_kids, o->children, sizeof(ghost_main_kids));
    ghost_part_count = 0;
    for (int i = 0; i < SST_COUNT; i++)
        if (!used[i] && sst[i].code != NULL) {
            if (ghost_part_count < GHOST_PARTS) {
                ghost_part[ghost_part_count].sst = &sst[i];
                ghost_part[ghost_part_count].dx = sst[i].x_pos.f.u - o->x_pos.f.u;
                ghost_part[ghost_part_count].dy = sst[i].y_pos.f.u - o->y_pos.f.u;
                memcpy(ghost_part_kids[ghost_part_count], sst[i].children, sizeof(ghost_part_kids[0]));
                sst[i].code = GhostPartDisplay;
                ghost_part_count++;
            } else {
                Sst_Delete(&sst[i]);
            }
        }
    o->code = GhostDisplay;
    return o;
}

void Editor_GhostFlips(bool *x_flip_ok, bool *y_flip_ok) {
    *x_flip_ok = ghost_sst != NULL && ghost_x_ok;
    *y_flip_ok = ghost_sst != NULL && ghost_y_ok;
}

static void GhostUpdate(void) {
    Rings_SetGhost(Editor_Editing() && ghost.on && ghost.ring, cursor_x, cursor_y, ghost.count, ghost.vertical);
    const bool want = Editor_Editing() && ghost.on && !ghost.ring && sst_object_codes[ghost.id & 0xFF] != NULL;
    const bool alive = ghost_sst != NULL && ghost_sst->code == GhostDisplay;
    const bool same = (alive || ghost_dead) && ghost_made.id == ghost.id && ghost_made.subtype == ghost.subtype && ghost_made.x_flip == ghost.x_flip && ghost_made.y_flip == ghost.y_flip;
    if (!want) {
        if (alive)
            GhostRemove();
        ghost_dead = false;
        return;
    }
    if (alive && !same)
        GhostRemove();
    if (same)
        return;
    GhostRemove();
    uint8_t kept = 0;
    if (ghost_made.id != ghost.id || ghost_made.subtype != ghost.subtype || (!alive && !ghost_dead)) { // (what flips this object takes: made once with both flips on, and what stayed of them)
        Sst *probe = GhostMake(3, &kept);
        ghost_x_ok = probe != NULL && (kept & 1);
        ghost_y_ok = probe != NULL && (kept & 2);
        if (probe != NULL) {
            ghost_sst = probe;
            GhostRemove();
        }
    }
    const uint8_t flags = (uint8_t)((ghost.x_flip && ghost_x_ok ? 1 : 0) | (ghost.y_flip && ghost_y_ok ? 2 : 0));
    ghost_sst = GhostMake(flags, &kept);
    ghost_dead = ghost_sst == NULL;
    ghost_made.id = ghost.id;
    ghost_made.subtype = ghost.subtype;
    ghost_made.x_flip = ghost.x_flip;
    ghost_made.y_flip = ghost.y_flip;
}

void Editor_GetCursor(int *x, int *y) {
    *x = cursor_x;
    *y = cursor_y;
}

#define EDITOR_PARK 0x7000 // (past the end of any level)

static void HoldColours(void);

void Editor_SetPlaytest(bool on) {
    if (on == editor_playtest || !editor_present)
        return;
    if (on) { // (the player comes to the cursor)
        player->x_pos.f.u = (int16_t)cursor_x;
        player->y_pos.f.u = (int16_t)cursor_y;
        player->x_vel = player->y_vel = player->ground_vel = 0;
    } else { // (back to editing: the cursor is where the player was left, and the player is parked again at the next frame)
        cursor_x = player->x_pos.f.u;
        cursor_y = player->y_pos.f.u;
    }
    editor_playtest = on;
    Game_EditorSetMode(!on);
}

void Editor_Hold(void) {
    if (!editor_present)
        return;
    HoldColours();
    if (editor_playtest) {
        GhostUpdate();
        return; // (the player is playing)
    }
    // The pad (or the keys that stand for it) is object placement mode's: the D-pad moves the cursor, and the camera with it, faster the longer it is held (debug mode's own ramp); C places, A and Y choose the next and the
    // previous object, the right stick or [ ] the subtype, B deletes what is under the cursor. The window (Qt side) takes the actions with Editor_TakePadActions: it knows what is chosen
    const uint8_t pad = Joypad_GetState1(), ext = Joypad_GetExtState1();
    const uint8_t pressed = (uint8_t)(pad & ~pad_before);
    const uint8_t ext_pressed = (uint8_t)(ext & ~ext_before);
    pad_before = pad;
    ext_before = ext;
    if (pressed & (JPAD_A | JPAD_C)) pad_actions |= EDITOR_PAD_PLACE;
    if (pressed & JPAD_B) pad_actions |= EDITOR_PAD_DELETE;
    if (ext_pressed & JPAD_EXT_Y) pad_actions |= EDITOR_PAD_PREVIOUS;
    else if (ext_pressed & JPAD_EXT_X) pad_actions |= EDITOR_PAD_NEXT;
    if (ext_pressed & JPAD_EXT_SELECT) pad_actions |= EDITOR_PAD_TOGGLE;
    if (ext_pressed & JPAD_EXT_RS_VERT) pad_actions |= EDITOR_PAD_ALIGN;
    if (ext_pressed & JPAD_EXT_VFLIP) pad_actions |= EDITOR_PAD_VFLIP;
    if (ext_pressed & JPAD_EXT_HFLIP) pad_actions |= EDITOR_PAD_HFLIP;
    if (ext_pressed & JPAD_EXT_SUBTYPE_DEC) pad_actions |= EDITOR_PAD_SUBTYPE_DEC;
    if (ext_pressed & JPAD_EXT_SUBTYPE_INC) pad_actions |= EDITOR_PAD_SUBTYPE_INC;
    // The left stick (or Shift and the arrows) moves the cursor coarsely, faster the longer it is held; the D-pad moves it a pixel for each press, with no repeat
    const uint8_t dirs = JPAD_UP | JPAD_DOWN | JPAD_LEFT | JPAD_RIGHT;
    const uint8_t stick = Joypad_GetStickState1() & dirs, dpad = pad & dirs & (uint8_t)~stick;
    static uint8_t dpad_before;
    const uint8_t dpad_pressed = (uint8_t)(dpad & ~dpad_before);
    dpad_before = dpad;
    const bool moving = stick != 0;
    if (moving) {
        if (move_speed < 16) move_speed++; // (4 pixels a frame at first, 16 after a quarter of a second)
    } else {
        move_speed = 0;
    }
    const int step = moving ? 4 + (move_speed * 12) / 16 : 0;
    int nx = cursor_x + ((stick & JPAD_RIGHT) ? step : 0) - ((stick & JPAD_LEFT) ? step : 0) + ((dpad_pressed & JPAD_RIGHT) ? 1 : 0) - ((dpad_pressed & JPAD_LEFT) ? 1 : 0);
    int ny = cursor_y + ((stick & JPAD_DOWN) ? step : 0) - ((stick & JPAD_UP) ? step : 0) + ((dpad_pressed & JPAD_DOWN) ? 1 : 0) - ((dpad_pressed & JPAD_UP) ? 1 : 0);
    nx = nx < 0 ? 0 : (nx > 0x3FFF ? 0x3FFF : nx);
    const int bottom = Editor_LevelBottom();
    ny = ny < 0 ? 0 : (ny > bottom ? bottom : ny);
    cursor_x = nx;
    cursor_y = ny;
    // While the level is edited the player is parked far outside it, so nothing that waits for him to come near (the signpost, the checkpoints, the path swappers, the badniks that go for him...) can be triggered;
    // the cursor is where the editor looks, and a playtest starts from it
    player->x_pos.f.u = EDITOR_PARK;
    player->y_pos.f.u = EDITOR_PARK;
    player->x_vel = player->y_vel = player->ground_vel = 0;
    GhostUpdate(); // (after the cursor has moved: the ghost is where the cursor is)
}

static int16_t saved_x, saved_y;
static bool standing_in;

bool Editor_Editing(void) {
    return editor_present && !editor_playtest;
}

void Editor_CameraBegin(void) {
    if (!Editor_Editing())
        return;
    saved_x = player->x_pos.f.u;
    saved_y = player->y_pos.f.u;
    player->x_pos.f.u = (int16_t)cursor_x;
    player->y_pos.f.u = (int16_t)cursor_y;
    standing_in = true;
}

void Editor_CameraEnd(void) {
    if (!standing_in)
        return;
    standing_in = false;
    player->x_pos.f.u = saved_x;
    player->y_pos.f.u = saved_y;
}

void Editor_Open(int zone, int act, const uint8_t *objects, const uint8_t *rings) {
    target_set = false;
    EditorLevel_Clear(&editor_session.level);
    EditorLevel_LoadObjects(&editor_session.level, objects);
    EditorLevel_LoadRings(&editor_session.level, rings);
    editor_session.level.dirty = false;
    editor_session.zone = zone;
    editor_session.act = act;
    editor_open = true;
    WriteLive();
    Game_EditorLamp(0); // (what the playtest leaves of the checkpoints is not the level's)
    Game_EditorSetMode(true); // (the level is edited, not played: a game mode of its own)
}

void Editor_SetTarget(int zone, int act, const char *code) {
    target_set = code != NULL;
    target_zone = zone;
    target_act = act;
    target_code[0] = 0;
    if (code != NULL)
        strncat(target_code, code, sizeof(target_code) - 1);
}
bool Editor_HasTarget(void) { return editor_open && target_set; }
int Editor_TargetZone(void) { return target_zone; }
int Editor_TargetAct(void) { return target_act; }
const char *Editor_TargetCode(void) { return target_code; }

static bool animation_off;
void Editor_SetAnimationOff(bool off) { animation_off = off; }
bool Editor_AnimationOff(void) { return editor_open && animation_off; }

void Editor_Close(void) {
    if (!editor_open)
        return;
    animation_off = false;
    target_set = false;
    if (Editor_Editing()) { // (the player is where the cursor is when the level is played again)
        player->x_pos.f.u = (int16_t)cursor_x;
        player->y_pos.f.u = (int16_t)cursor_y;
    }
    editor_open = false;
    editor_present = false;
    editor_playtest = false;
    Game_EditorSetMode(false); // (the level is played again, from the game's own data)
    memset(wet_colour_set, 0, sizeof(wet_colour_set));
    water_view = false;
    memset(colour_set, 0, sizeof(colour_set)); // (what the editor set is the editor's: the level's own palette comes back)
    reload_pending = true;
}

void Editor_Left(void) {
    editor_playtest = false;
    Game_EditorLamp(1);
}

void Editor_Apply(void) {
    if (!editor_open)
        return;
    WriteLive();
    reload_pending = true;
}

const uint8_t *Editor_ObjectLayout(int zone, int act, const uint8_t *original) {
    return editor_open && zone == editor_session.zone && act == editor_session.act ? live_objects : original;
}

const uint8_t *Editor_RingLayout(int zone, int act, const uint8_t *original) {
    return editor_open && zone == editor_session.zone && act == editor_session.act ? live_rings : original;
}

bool Editor_TakeReload(void) {
    const bool pending = reload_pending;
    reload_pending = false;
    return pending;
}

void Editor_ClearLevelObjects(void) {
    Sst_Reset(); // (the dynamic objects and the level's go; the characters stay)
}

// ---- The terrain ----
static uint8_t *art_buffer;
static size_t art_bytes, block_bytes, chunk_bytes, solid_bytes[2];

void Editor_NoteArt(uint8_t *art, size_t bytes) { art_buffer = art; art_bytes = bytes; }
static size_t art_capacity;
void Editor_NoteArtCapacity(size_t bytes) { art_capacity = bytes; }
size_t Editor_ArtCapacity(void) { return art_capacity > art_bytes ? art_capacity : art_bytes; }
void Editor_NoteBlocks(size_t bytes) { block_bytes = bytes; }
void Editor_NoteChunks(size_t bytes) { chunk_bytes = bytes; }
void Editor_NoteSolids(int path, size_t bytes) { solid_bytes[path & 1] = bytes; }

uint8_t *Editor_Art(size_t *bytes) { *bytes = art_bytes; return art_buffer; }
uint8_t *Editor_Blocks(size_t *bytes) { *bytes = block_bytes; return level_map16; }
const uint8_t *Editor_BlocksView(size_t *bytes) { *bytes = sizeof(level_map16); return level_map16; } // (the whole table: the animated blocks that the level writes past the file's are there too)
uint8_t *Editor_Chunks(size_t *bytes) { *bytes = chunk_bytes; return level_map128; }
uint8_t *Editor_Solids(int path, size_t *bytes) { *bytes = solid_bytes[path & 1]; return coll_index[path & 1]; }
// The layout as the editor handles it: a fixed buffer of both planes (LEVEL_LAYOUT_MAX_ROWS rows of $100 bytes), made from the level's planes when the editor first looks at a layout, and put back into them (each
// plane at the size that holds it) when the picture is redrawn. The planes themselves are only as big as the level. editor_rows is how tall the level is (16 to 32): a layout of more rows than 16 wraps by its own masks.
static uint8_t editor_layout[LEVEL_LAYOUT_MAX_ROWS * 0x100];
static unsigned editor_layout_generation = ~0u;
static bool editor_layout_changed;
static int editor_cols[2] = { LEVEL_LAYOUT_COLS, LEVEL_LAYOUT_COLS };
static bool editor_bg_wraps, editor_bg_wraps_y;
static int editor_rows[2] = { LEVEL_LAYOUT_ROWS, LEVEL_LAYOUT_ROWS }; // each plane's height: the foreground's and the background's (a background is often shorter than 16 rows)
static void SyncLayout(void) {
    if (editor_layout_generation != level_layout_generation) { // (another layout has been loaded since)
        LevelLayout_ToInterleaved(editor_layout);
        editor_layout_generation = level_layout_generation;
        editor_layout_changed = false;
        editor_rows[0] = level_layout_fg.rows > 0 ? level_layout_fg.rows : LEVEL_LAYOUT_ROWS; // (the layout's own heights, whatever they are)
        editor_rows[1] = level_layout_bg.rows > 0 ? level_layout_bg.rows : LEVEL_LAYOUT_ROWS;
        for (int k = 0; k < 2; k++)
            if (editor_rows[k] > LEVEL_LAYOUT_MAX_ROWS) editor_rows[k] = LEVEL_LAYOUT_MAX_ROWS;
        editor_cols[0] = level_layout_fg.width > 0 ? level_layout_fg.width : LEVEL_LAYOUT_COLS;
        editor_cols[1] = level_layout_bg.width > 0 ? level_layout_bg.width : LEVEL_LAYOUT_COLS;
        editor_bg_wraps = level_layout_bg.wraps_x;
        editor_bg_wraps_y = level_layout_bg.wraps_y;
    }
}
uint8_t *Editor_Layout(size_t *bytes) {
    SyncLayout();
    *bytes = sizeof(editor_layout);
    editor_layout_changed = true; // (the caller may write it)
    return editor_layout;
}
int Editor_LayoutCols(int plane) {
    SyncLayout();
    return editor_cols[plane & 1];
}
void Editor_SetLayoutCols(int plane, int cols) {
    SyncLayout();
    if (cols < 1) cols = 1;
    if (cols > LEVEL_LAYOUT_COLS) cols = LEVEL_LAYOUT_COLS;
    editor_cols[plane & 1] = cols;
}
bool Editor_BgWraps(void) {
    SyncLayout();
    return editor_bg_wraps;
}
void Editor_SetBgWraps(bool wraps) {
    SyncLayout();
    editor_bg_wraps = wraps;
    editor_layout_changed = true; // (the planes take it when the picture is redrawn)
}
bool Editor_BgWrapsY(void) {
    SyncLayout();
    return editor_bg_wraps_y;
}
void Editor_SetBgWrapsY(bool wraps) {
    SyncLayout();
    editor_bg_wraps_y = wraps;
    editor_layout_changed = true;
}
int Editor_LayoutRows(int plane) {
    SyncLayout();
    return editor_rows[plane & 1];
}
void Editor_SetLayoutRows(int plane, int rows) {
    SyncLayout();
    if (rows < 1) rows = 1;
    if (rows > LEVEL_LAYOUT_MAX_ROWS) rows = LEVEL_LAYOUT_MAX_ROWS;
    editor_rows[plane & 1] = rows;
    // the level wraps by its height, 32 rows at the least (LevelLayout_Load)
    LevelLayoutSize wrap = { LEVEL_LAYOUT_COLS, LEVEL_LAYOUT_COLS, LEVEL_LAYOUT_MAX_ROWS, LEVEL_LAYOUT_MAX_ROWS };
    ScrollEngine_SetLevelMasksForLayout(&wrap, level_layout_loops);
}
const uint8_t *Editor_HeightMap(void) { return Collision_HeightMap; }
const uint8_t *Editor_CurveAngles(void) { return Collision_Angle; }

void Editor_CommitArt(int tile) {
    if (art_buffer == NULL || tile < 0 || (size_t)(tile + 1) * 32 > art_bytes)
        return;
    VDP_SeekVRAM((size_t)tile * 32);
    VDP_WriteVRAM(art_buffer + (size_t)tile * 32, 32);
}

void Editor_RedrawLevel(void) {
    if (editor_layout_changed && editor_layout_generation == level_layout_generation) {
        const LevelLayoutSize wanted = { (uint16_t)editor_cols[0], (uint16_t)editor_cols[1], (uint16_t)editor_rows[0], (uint16_t)editor_rows[1], editor_bg_wraps, editor_bg_wraps_y };
        LevelLayout_FromInterleavedSized(editor_layout, &wanted); // (the planes take what the editor changed)
        editor_layout_changed = false;
    }
    Game_EditorRedraw();
}

uint16_t Editor_GetColour(int line, int index) {
    line &= 3;
    index &= 15;
    if (water_view)
        return wet_colour_set[line][index] ? wet_colour[line][index] : wet_palette[line][index];
    return colour_set[line][index] ? colour[line][index] : dry_palette[line][index];
}

uint16_t Editor_GetBaseColour(int line, int index) {
    line &= 3;
    index &= 15;
    if (water_view)
        return wet_colour_set[line][index] ? wet_colour[line][index] : wet_palette_dup[line][index];
    return colour_set[line][index] ? colour[line][index] : dry_palette_dup[line][index];
}

void Editor_SetColour(int line, int index, uint16_t value) {
    line &= 3;
    index &= 15;
    if (water_view) {
        wet_colour[line][index] = value & 0x0EEE;
        wet_colour_set[line][index] = true;
        wet_palette[line][index] = wet_colour[line][index];
        return;
    }
    colour[line][index] = value & 0x0EEE;
    colour_set[line][index] = true;
    dry_palette[line][index] = colour[line][index];
}

void Editor_SetWaterView(bool on) { water_view = on; }
bool Editor_WaterView(void) { return water_view; }

bool Editor_WaterPaletteInUse(void) {
    for (int line = 0; line < 4; line++)
        for (int i = 0; i < 16; i++)
            if (wet_colour_set[line][i] || wet_palette_dup[line][i] != 0)
                return true;
    return false;
}

// The colour the level's existing water palette leans to: the average of its colours (the loaded palette, not the editor's changes), scaled so its brightest channel is full. False when the level has no water palette.
bool Editor_WaterTint(int *r, int *g, int *b) {
    long sum[3] = { 0, 0, 0 };
    int n = 0;
    for (int line = 0; line < 4; line++)
        for (int i = 1; i < 16; i++) {
            const uint16_t w = wet_palette_dup[line][i];
            if (w == 0)
                continue;
            sum[0] += (w >> 1) & 7;
            sum[1] += (w >> 5) & 7;
            sum[2] += (w >> 9) & 7;
            n++;
        }
    if (n == 0)
        return false;
    int top = 0;
    for (int c = 0; c < 3; c++)
        if (sum[c] > top)
            top = (int)sum[c];
    if (top == 0)
        return false;
    *r = (int)(sum[0] * 255 / top);
    *g = (int)(sum[1] * 255 / top);
    *b = (int)(sum[2] * 255 / top);
    return true;
}

// The water palette made from the dry one with a tint (the colour the water takes, 0 to 255 each): each colour is dimmed (the reds most) and mixed with its own brightness in the tint's colour, so the greys of the level take the tint and the colours that match it stay strong
void Editor_WaterFromDry(int tint_r, int tint_g, int tint_b) {
    static const float dim[3] = { 0.35f, 0.65f, 0.85f };
    const float tint[3] = { tint_r / 255.0f, tint_g / 255.0f, tint_b / 255.0f };
    for (int line = 0; line < 4; line++)
        for (int i = 0; i < 16; i++) {
            const uint16_t w = colour_set[line][i] ? colour[line][i] : dry_palette_dup[line][i];
            const float in[3] = { (float)((w >> 1) & 7), (float)((w >> 5) & 7), (float)((w >> 9) & 7) };
            const float luma = 0.30f * in[0] + 0.59f * in[1] + 0.11f * in[2];
            int out[3];
            for (int c = 0; c < 3; c++) {
                float v = 0.4f * in[c] * dim[c] + 0.6f * luma * tint[c] * 1.4f;
                out[c] = (int)(v + 0.5f);
                if (out[c] > 7) out[c] = 7;
                if (out[c] < 0) out[c] = 0;
            }
            wet_colour[line][i] = (uint16_t)((out[0] << 1) | (out[1] << 5) | (out[2] << 9));
            wet_colour_set[line][i] = true;
            wet_palette[line][i] = wet_colour[line][i];
        }
}

// (the colours the editor has set, put back every frame over what a palette cycle or a fade writes)
static void HoldColours(void) {
    for (int line = 0; line < 4; line++)
        for (int i = 0; i < 16; i++)
            if (colour_set[line][i])
                dry_palette[line][i] = colour[line][i];
    for (int line = 0; line < 4; line++)
        for (int i = 0; i < 16; i++)
            if (wet_colour_set[line][i])
                wet_palette[line][i] = wet_colour[line][i];
}
