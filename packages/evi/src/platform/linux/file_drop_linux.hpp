#ifndef _EVI_FILE_DROP_LINUX_HPP_
#define _EVI_FILE_DROP_LINUX_HPP_

#include "evi/app.hpp"

#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

#include <unistd.h>

namespace evi
{
constexpr const char* kUriListMime = "text/uri-list";

// The files of this computer that a text/uri-list names.
inline std::vector<std::string> pathsFromUriList(const std::string& list)
{
  char name[256] = {};
  gethostname(name, sizeof(name) - 1);
  std::vector<std::string> paths;
  for (size_t at = 0; at < list.size();)
  {
    size_t end = list.find_first_of(std::string("\r\n\0", 3), at);
    end = end == std::string::npos ? list.size() : end;
    std::string uri = list.substr(at, end - at);
    at = end + 1;
    if (uri.compare(0, 5, "file:") != 0)
    {
      continue;
    }
    size_t start = 5;
    if (uri.compare(start, 2, "//") == 0)
    {
      start = uri.find('/', 7);
      std::string host = uri.substr(
          7,
          start == std::string::npos ? start : start - 7);
      if (!host.empty() && host != "localhost" && host != name)
      {
        continue;
      }
    }
    if (start >= uri.size() || uri[start] != '/')
    {
      continue;
    }
    std::string path;
    for (size_t i = start; i < uri.size(); i++)
    {
      if (uri[i] != '%')
      {
        path.push_back(uri[i]);
        continue;
      }
      const std::string digits = uri.substr(i + 1, 2);
      const bool escape = digits.size() == 2 &&
                          isxdigit((unsigned char)digits[0]) &&
                          isxdigit((unsigned char)digits[1]);
      const char byte = escape ? (char)strtoul(digits.c_str(), nullptr, 16)
                               : '\0';
      if (byte == '\0')
      {
        path.clear();
        break;
      }
      path.push_back(byte);
      i += 2;
    }
    if (!path.empty())
    {
      paths.push_back(std::move(path));
    }
  }
  return paths;
}

// Ends the drag, with the files it brought or none.
inline void dropFiles(
    App& app,
    Window* window,
    const std::string& list,
    float x,
    float y)
{
  for (const std::string& path : pathsFromUriList(list))
  {
    FileDropEvent event{};
    event.filename = path.c_str();
    event.x = x;
    event.y = y;
    app.onFileDrop(window, event);
  }
  app.onFileDragEnd(window);
}
} // namespace evi

#endif
