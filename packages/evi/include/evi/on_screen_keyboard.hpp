#ifndef _EVI_ON_SCREEN_KEYBOARD_HPP_
#define _EVI_ON_SCREEN_KEYBOARD_HPP_

namespace evi
{
// Shows or hides a phone's on-screen keyboard. Show it while a text field has
// focus; what it types arrives as onKeyDown, onKeyUp and onTextInput, like a
// hardware keyboard. Does nothing on platforms without one.
void setOnScreenKeyboardVisible(bool visible);
} // namespace evi

#endif
