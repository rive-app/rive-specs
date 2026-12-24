#ifndef _EVI_CURSOR_WINDOWS_H_
#define _EVI_CURSOR_WINDOWS_H_

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace evi
{
// Answers WM_SETCURSOR for the client area with the shape last asked for;
// DefWindowProc would put the class arrow back on every move.
void applyClientCursor();

// Puts a locked pointer's client position where it froze.
void lockedPointerPosition(HWND hwnd, POINT* at);

// As lockedPointerPosition, with how far the mouse went. False for the move
// our own recentering sends, and for every move of an unadjusted lock.
bool lockedPointerMove(HWND hwnd, POINT* at, POINT* movement);

// Adds what a WM_INPUT says the mouse did to an unadjusted lock's movement.
void addLockedMovement(HRAWINPUT input);

// How far an unadjusted lock's pointer went since last asked, with where it
// froze. False when it has not moved.
bool takeLockedMovement(HWND hwnd, POINT* at, POINT* movement);
} // namespace evi

#endif
