#include "evi/app.hpp"
#include "rive/text/font_hb.hpp"
#include <algorithm>

using namespace evi;

Resource::~Resource()
{
  auto& res = pendingResources();
  auto it = std::find(res.begin(), res.end(), this);
  if (it != res.end())
  {
    res.erase(it);
  }
}

bool FontResource::loaded(rive::Span<uint8_t> bytes)
{
  m_font = HBFont::Decode(bytes);
  return m_font != nullptr;
}

bool loadResourcesSync(evi::App* app)
{
  std::vector<uint8_t> bytes;
  auto resources = Resource::pendingResources();
  for (auto* resource : resources)
  {
#ifdef EVI_RESOURCE_ROOT
    auto fullname = std::string(EVI_RESOURCE_ROOT "resources/") +
                    resource->path();
#else
    auto fullname = std::string("resources/") + resource->path();
#endif
    FILE* fp = fopen(fullname.c_str(), "rb");
    if (fp == nullptr)
    {
      fprintf(stderr, "Failed to load file: %s\n", fullname.c_str());
      return false;
    }

    fseek(fp, 0, SEEK_END);
    const size_t length = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    bytes.resize(length);
    if (fread(bytes.data(), 1, length, fp) != length)
    {
      fclose(fp);
      fprintf(stderr, "Failed to read file: %s\n", fullname.c_str());
      return false;
    }
    fclose(fp);

    if (!resource->loaded(bytes))
    {
      fprintf(stderr, "Failed to load resource: %s\n", fullname.c_str());
      return false;
    }
  }
  Resource::pendingResources().clear();
  return true;
}
