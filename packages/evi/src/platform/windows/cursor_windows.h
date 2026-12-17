#ifndef _EVI_CURSOR_WINDOWS_H_
#define _EVI_CURSOR_WINDOWS_H_

namespace evi
{
// Answers WM_SETCURSOR for the client area with the shape last asked for;
// DefWindowProc would put the class arrow back on every move.
void applyClientCursor();
} // namespace evi

#endif
