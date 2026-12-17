#ifndef _EVI_MENU_HPP_
#define _EVI_MENU_HPP_

#include <cstdint>
#include <string>
#include <vector>

namespace evi
{

/// One native menu item. Top-level items (with a non-empty submenu) become
/// menu-bar entries; leaf items with a commandId become actionable entries
/// delivered to App::onMenu(commandId).
///
/// Shortcuts are platform-neutral strings: modifiers joined with '+', e.g.
/// "Cmd+E", "Cmd+Shift+O", "Space", "Tab". Recognized modifiers: Cmd (maps
/// to Ctrl on Windows/Linux), Shift, Alt, Ctrl. Recognized keys: Space,
/// Enter, Tab, Left, Right, Up, Down, Escape, and any single character
/// other than '+', such as a, 0, ',' or '='.
struct MenuItem
{
  uint32_t commandId = 0;
  std::string label;
  std::string shortcut;
  bool checked = false;
  bool enabled = true;
  bool separatorAfter = false;
  std::vector<MenuItem> submenu;
  // macOS: register this submenu as AppKit's Window menu, including the
  // native list of open windows. Ignored by other backends.
  bool windowMenu = false;
  // macOS: place this group's submenu in the application menu, before Quit.
  bool applicationMenu = false;
};

} // namespace evi
#endif
