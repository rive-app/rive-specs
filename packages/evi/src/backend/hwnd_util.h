#ifndef _EVI_HWND_UTIL_H_
#define _EVI_HWND_UTIL_H_

#include <windows.h>
#include <cstdint>
#include <string>

namespace evi
{

// HWND helpers shared by the D3D11 and D3D12 windows.

// The title as UTF-8, since the ANSI entry point reads the system code page.
inline void setHwndTitle(HWND hwnd, const char* title)
{
  if (hwnd == nullptr || title == nullptr)
  {
    return;
  }
  int length = MultiByteToWideChar(CP_UTF8, 0, title, -1, nullptr, 0);
  std::wstring wide(length > 0 ? length : 1, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, title, -1, wide.data(), length);
  SetWindowTextW(hwnd, wide.c_str());
}

// Resizes an HWND's client area to width x height screen points, clamped to
// the work area so a request larger than the display lands at the display.
// The two windows differ only in what they do with the resize the message
// loop then delivers.
inline void resizeHwndClient(
    HWND hwnd,
    uint32_t width,
    uint32_t height,
    float dpiScale)
{
  if (hwnd == nullptr || width == 0 || height == 0)
  {
    return;
  }
  RECT rect = {
      0,
      0,
      static_cast<LONG>(width * dpiScale),
      static_cast<LONG>(height * dpiScale)};
  AdjustWindowRect(
      &rect,
      static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE)),
      GetMenu(hwnd) != nullptr);
  LONG frameWidth = rect.right - rect.left;
  LONG frameHeight = rect.bottom - rect.top;
  RECT work;
  if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
  {
    LONG workWidth = work.right - work.left;
    LONG workHeight = work.bottom - work.top;
    frameWidth = frameWidth < workWidth ? frameWidth : workWidth;
    frameHeight = frameHeight < workHeight ? frameHeight : workHeight;
  }
  SetWindowPos(
      hwnd,
      nullptr,
      0,
      0,
      frameWidth,
      frameHeight,
      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

} // namespace evi
#endif
