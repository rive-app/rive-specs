#include "evi/appearance.hpp"

#import <AppKit/AppKit.h>

namespace evi
{
Appearance systemAppearance()
{
  // The app's own appearance may be pinned, so read the system's choice.
  NSString* style = [[NSUserDefaults standardUserDefaults]
      stringForKey:@"AppleInterfaceStyle"];
  return [style isEqualToString:@"Dark"] ? Appearance::dark : Appearance::light;
}

void setAppAppearance(std::optional<Appearance> appearance)
{
  if (!appearance.has_value())
  {
    NSApp.appearance = nil;
    return;
  }
  NSApp.appearance = [NSAppearance
      appearanceNamed:*appearance == Appearance::dark ? NSAppearanceNameDarkAqua
                                                      : NSAppearanceNameAqua];
}
} // namespace evi
