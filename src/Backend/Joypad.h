#pragma once

#include <stdbool.h>
#include <stdint.h>

//Joypad bitmask
#define JPAD_START (1 << 7)
#define JPAD_A     (1 << 6)
#define JPAD_C     (1 << 5)
#define JPAD_B     (1 << 4)
#define JPAD_RIGHT (1 << 3)
#define JPAD_LEFT  (1 << 2)
#define JPAD_DOWN  (1 << 1)
#define JPAD_UP    (1 << 0)

// Extended (non-Genesis) bindings -- real Genesis pads only ever had the 8
// buttons above, all of which are already spoken for in that one byte, so
// anything with no Genesis equivalent (e.g. a modern controller's Y button,
// used for debug mode's "cycle item backward") lives in this separate
// bitmask instead of trying to steal a bit from JPAD_*.
#define JPAD_EXT_Y (1 << 0)
// Debug mode's "adjust selected item's subtype" -- right stick left/right
// (a physical gamepad's right stick specifically, not the D-pad-driven
// movement stick), edge-detected the same way as every other JPAD_* bit
// (Game.c's ReadJoypads already does `state & ~prev_held` generically for
// this whole byte, so reporting "past deadzone" as a held level here is
// enough to get a one-shot bump per deflection, no extra edge-tracking
// needed in the backend itself).
#define JPAD_EXT_SUBTYPE_DEC (1 << 1)
#define JPAD_EXT_SUBTYPE_INC (1 << 2)
// The level editor's object flips: the left trigger flips the object upside down, the right trigger turns it to face the other way (- and = on the keyboard)
#define JPAD_EXT_VFLIP (1 << 3)
#define JPAD_EXT_HFLIP (1 << 4)
// Select (the pad's Back button, Tab): in the level editor it switches between placing objects and rings (debug mode does not use it)
#define JPAD_EXT_SELECT (1 << 5)
// The pad's X while debug placement or the level editor is on (next item; it is a jump button, the Genesis C, the rest of the time). ' on the keyboard
#define JPAD_EXT_X (1 << 6)
// The right stick up or down (\ on the keyboard): in the editor's ring mode, across or down
#define JPAD_EXT_RS_VERT (1 << 7)

// While debug mode's object placement is on (or the level editor), the pad's A, B, X and Y are the placement's (place, erase/enter and leave, next, previous item); at any other time the pad reads by its letters:
// A is the Genesis A, B is B, and X and Y both C. The game sets this every frame (the level editor's own mode is known to the engine: EditorLive.h)
extern bool joypad_placement_mode;

//Joupad interface
uint8_t Joypad_GetState1(void);
uint8_t Joypad_GetState2(void);
uint8_t Joypad_GetExtState1(void);
// Which of the directions come from the left stick (or the arrows with Shift): coarse movement, the kind that repeats; the D-pad's are fine, one pixel for each press (JPAD_UP, DOWN, LEFT, RIGHT)
uint8_t Joypad_GetStickState1(void);

// Debug console only (Console.c) -- toggles the backend's text-input mode
// (SDL_StartTextInput/StopTextInput on the SDL2 backend) so typed
// characters arrive as proper SDL_TEXTINPUT events instead of having to
// hand-decode raw scancodes/shift state.
void Joypad_SetTextInputMode(bool enable);
