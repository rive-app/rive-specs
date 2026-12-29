#include "rive_cli/player/app_file.hpp"

#if defined(EVI_PLATFORM_IOS)
#import <Foundation/Foundation.h>

namespace rive::cli
{
std::string appBundleDirectory()
{
  return NSBundle.mainBundle.resourcePath.UTF8String;
}

std::string decomposed(const std::string& text)
{
  NSString* string = @(text.c_str());
  return string ? string.decomposedStringWithCanonicalMapping.UTF8String : "";
}
} // namespace rive::cli
#endif
