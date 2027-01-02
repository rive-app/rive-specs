#ifndef _EVI_FILE_DROP_WINDOWS_H_
#define _EVI_FILE_DROP_WINDOWS_H_

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ole2.h>

namespace evi
{
class App;
class Window;

// Hands the app the files dragged over the window, for as long as it lives.
class FileDrops
{
public:
  FileDrops(HWND hwnd, App* app, Window* window);
  ~FileDrops();
  FileDrops(const FileDrops&) = delete;
  FileDrops& operator=(const FileDrops&) = delete;

private:
  HWND m_hwnd;
};
} // namespace evi

#endif
