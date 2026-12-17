#include "evi/attention.hpp"

#import <AppKit/AppKit.h>

namespace evi
{
void setBadge(const std::string& label)
{
  if (![NSThread isMainThread])
  {
    // The Dock tile is main thread only.
    std::string copy = label;
    dispatch_async(dispatch_get_main_queue(), ^{
      setBadge(copy);
    });
    return;
  }
  NSApp.dockTile.badgeLabel = label.empty()
                                  ? nil
                                  : [NSString
                                        stringWithUTF8String:label.c_str()];
}

void requestAttention()
{
  if (![NSThread isMainThread])
  {
    dispatch_async(dispatch_get_main_queue(), ^{
      requestAttention();
    });
    return;
  }
  [NSApp requestUserAttention:NSInformationalRequest];
}
} // namespace evi
