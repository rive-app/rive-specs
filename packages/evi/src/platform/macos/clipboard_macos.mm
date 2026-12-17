#include "evi/clipboard.hpp"

#import <AppKit/AppKit.h>

namespace evi
{
std::string clipboardText()
{
  NSString* text = [[NSPasteboard generalPasteboard]
      stringForType:NSPasteboardTypeString];
  return text == nil ? std::string() : std::string(text.UTF8String);
}

void setClipboardText(const std::string& text)
{
  // Length aware so an embedded NUL does not truncate, and nil checked
  // because invalid UTF-8 yields no string at all and setString: would
  // raise on it.
  NSString* string = [[NSString alloc] initWithBytes:text.data()
                                              length:text.size()
                                            encoding:NSUTF8StringEncoding];
  if (string == nil)
  {
    return;
  }
  NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
  [pasteboard clearContents];
  [pasteboard setString:string forType:NSPasteboardTypeString];
}
} // namespace evi
