#if defined(EVI_PLATFORM_WINDOWS) && !defined(TESTING)

#include "file_drop_windows.h"

#include "evi/app.hpp"

#include <shellapi.h>

#include <string>
#include <vector>

namespace evi
{
namespace
{
class DropTarget final : public IDropTarget
{
public:
  DropTarget(HWND hwnd, App* app, Window* window)
      : m_hwnd(hwnd)
      , m_app(app)
      , m_window(window)
  {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
  {
    if (out == nullptr)
    {
      return E_POINTER;
    }
    *out = nullptr;
    if (!IsEqualIID(id, __uuidof(IUnknown)) &&
        !IsEqualIID(id, __uuidof(IDropTarget)))
    {
      return E_NOINTERFACE;
    }
    *out = static_cast<IDropTarget*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override
  {
    return (ULONG)InterlockedIncrement(&m_references);
  }
  ULONG STDMETHODCALLTYPE Release() override
  {
    ULONG left = (ULONG)InterlockedDecrement(&m_references);
    if (left == 0)
    {
      delete this;
    }
    return left;
  }

  HRESULT STDMETHODCALLTYPE
  DragEnter(IDataObject* data, DWORD keys, POINTL at, DWORD* effect) override
  {
    FORMATETC format = kFiles;
    m_files = data != nullptr && data->QueryGetData(&format) == S_OK;
    return DragOver(keys, at, effect);
  }

  HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL at, DWORD* effect) override
  {
    const Point point = pointOf(at);
    const bool accepts = m_files && (*effect & DROPEFFECT_COPY) != 0 &&
                         m_app->acceptsFileDrop(m_window, point.x, point.y);
    *effect = accepts ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DragLeave() override
  {
    if (m_files)
    {
      m_app->onFileDragEnd(m_window);
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE
  Drop(IDataObject* data, DWORD keys, POINTL at, DWORD* effect) override
  {
    DragOver(keys, at, effect);
    if (*effect != DROPEFFECT_NONE)
    {
      const Point point = pointOf(at);
      for (const std::string& path : pathsIn(data))
      {
        FileDropEvent event{};
        event.filename = path.c_str();
        event.x = point.x;
        event.y = point.y;
        m_app->onFileDrop(m_window, event);
      }
    }
    return DragLeave();
  }

private:
  struct Point
  {
    float x, y;
  };

  static constexpr FORMATETC kFiles =
      {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};

  Point pointOf(POINTL at) const
  {
    POINT point = {at.x, at.y};
    ScreenToClient(m_hwnd, &point);
    const float dpi = m_window->dpiScale();
    return {(float)point.x / dpi, (float)point.y / dpi};
  }

  static std::vector<std::string> pathsIn(IDataObject* data)
  {
    std::vector<std::string> paths;
    FORMATETC format = kFiles;
    STGMEDIUM medium = {};
    if (FAILED(data->GetData(&format, &medium)))
    {
      return paths;
    }
    HDROP drop = (HDROP)medium.hGlobal;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; i++)
    {
      std::wstring wide(DragQueryFileW(drop, i, nullptr, 0) + 1, L'\0');
      const int length = (int)
          DragQueryFileW(drop, i, wide.data(), (UINT)wide.size());
      std::string path(
          WideCharToMultiByte(
              CP_UTF8,
              0,
              wide.data(),
              length,
              nullptr,
              0,
              nullptr,
              nullptr),
          '\0');
      WideCharToMultiByte(
          CP_UTF8,
          0,
          wide.data(),
          length,
          path.data(),
          (int)path.size(),
          nullptr,
          nullptr);
      if (!path.empty())
      {
        paths.push_back(std::move(path));
      }
    }
    ReleaseStgMedium(&medium);
    return paths;
  }

  LONG m_references = 1;
  HWND m_hwnd;
  App* m_app;
  Window* m_window;
  bool m_files = false;
};
} // namespace

FileDrops::FileDrops(HWND hwnd, App* app, Window* window) : m_hwnd(hwnd)
{
  // Never undone, as audio still open at exit is released through COM.
  if (SUCCEEDED(OleInitialize(nullptr)))
  {
    DropTarget* target = new DropTarget(hwnd, app, window);
    RegisterDragDrop(hwnd, target);
    target->Release();
  }
}

FileDrops::~FileDrops() { RevokeDragDrop(m_hwnd); }
} // namespace evi

#endif
