#if defined(EVI_PLATFORM_LINUX)

#include "evi/clipboard.hpp"
#include "wayland_linux.hpp"
#include "x11_context.hpp"

#include <X11/Xatom.h>
#include <sys/select.h>

#include <cstdint>
#include <ctime>
#include <string>

namespace evi
{
namespace
{
// The text we own, and the whole clipboard when there is no display.
std::string s_text;
bool s_owner = false;

// A selection owner that never answers would otherwise hang the frame.
constexpr double kReplyTimeout = 1.0;

struct Atoms
{
  Atom clipboard;
  Atom utf8;
  Atom targets;
  Atom text;
  Atom incr;
  // Where owners deliver their data to us.
  Atom property;
};

const Atoms& atoms(Display* display)
{
  static Atoms s_atoms;
  static bool s_ready = false;
  if (!s_ready)
  {
    s_atoms.clipboard = XInternAtom(display, "CLIPBOARD", False);
    s_atoms.utf8 = XInternAtom(display, "UTF8_STRING", False);
    s_atoms.targets = XInternAtom(display, "TARGETS", False);
    s_atoms.text = XInternAtom(display, "TEXT", False);
    s_atoms.incr = XInternAtom(display, "INCR", False);
    s_atoms.property = XInternAtom(display, "EVI_CLIPBOARD", False);
    s_ready = true;
  }
  return s_atoms;
}

double now()
{
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

struct Match
{
  int type;
  ::Window window;
  // The selection and target asked for, or the property awaited, so a
  // late reply to an earlier request is not taken for this one.
  Atom selection = None;
  Atom target = None;
  Atom atom = None;
};

Bool matchEvent(Display*, XEvent* event, XPointer arg)
{
  const Match& match = *reinterpret_cast<const Match*>(arg);
  if (event->type != match.type)
  {
    return False;
  }
  if (match.type == SelectionNotify)
  {
    return event->xselection.requestor == match.window &&
           event->xselection.selection == match.selection &&
           event->xselection.target == match.target;
  }
  return event->xproperty.window == match.window &&
         event->xproperty.atom == match.atom &&
         event->xproperty.state == PropertyNewValue;
}

// Pulls just the awaited event out of the queue, leaving the rest for the
// platform loop.
bool waitForEvent(Display* display, Match match, XEvent& out)
{
  const double deadline = now() + kReplyTimeout;
  for (;;)
  {
    if (XCheckIfEvent(
            display,
            &out,
            matchEvent,
            reinterpret_cast<XPointer>(&match)))
    {
      return true;
    }
    double remaining = deadline - now();
    if (remaining <= 0)
    {
      return false;
    }
    int fd = ConnectionNumber(display);
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(fd, &readable);
    timeval timeout;
    timeout.tv_sec = (time_t)remaining;
    timeout.tv_usec = (suseconds_t)((remaining - timeout.tv_sec) * 1e6);
    select(fd + 1, &readable, nullptr, nullptr, &timeout);
  }
}

// Reads and deletes the property, which for INCR transfers is also what asks
// the owner for the next chunk.
bool readProperty(
    Display* display,
    ::Window window,
    Atom property,
    std::string& out,
    Atom& type)
{
  Atom actualType = None;
  int format = 0;
  unsigned long items = 0;
  unsigned long bytesAfter = 0;
  unsigned char* data = nullptr;
  out.clear();
  if (XGetWindowProperty(
          display,
          window,
          property,
          0,
          0,
          False,
          AnyPropertyType,
          &actualType,
          &format,
          &items,
          &bytesAfter,
          &data) != Success)
  {
    return false;
  }
  if (data != nullptr)
  {
    XFree(data);
    data = nullptr;
  }
  type = actualType;
  // One written from here on is the next to read.
  if (type == None)
  {
    return true;
  }
  if (XGetWindowProperty(
          display,
          window,
          property,
          0,
          (long)((bytesAfter + 3) / 4),
          True,
          AnyPropertyType,
          &actualType,
          &format,
          &items,
          &bytesAfter,
          &data) != Success)
  {
    return false;
  }
  if (data != nullptr)
  {
    if (format == 8)
    {
      out.assign(reinterpret_cast<const char*>(data), items);
    }
    XFree(data);
  }
  return true;
}

std::string latin1ToUtf8(const std::string& text)
{
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text)
  {
    if (c < 0x80)
    {
      out.push_back((char)c);
    }
    else
    {
      out.push_back((char)(0xC0 | (c >> 6)));
      out.push_back((char)(0x80 | (c & 0x3F)));
    }
  }
  return out;
}

// Legacy STRING requestors get Latin-1, with a question mark for anything
// past it.
std::string utf8ToLatin1(const std::string& text)
{
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();)
  {
    unsigned char c = (unsigned char)text[i];
    uint32_t code;
    size_t length;
    if (c < 0x80)
    {
      code = c;
      length = 1;
    }
    else if ((c & 0xE0) == 0xC0)
    {
      code = c & 0x1F;
      length = 2;
    }
    else if ((c & 0xF0) == 0xE0)
    {
      code = c & 0x0F;
      length = 3;
    }
    else
    {
      code = c & 0x07;
      length = 4;
    }
    for (size_t k = 1; k < length && i + k < text.size(); k++)
    {
      code = (code << 6) | ((unsigned char)text[i + k] & 0x3F);
    }
    out.push_back(code < 0x100 ? (char)code : '?');
    i += length;
  }
  return out;
}

bool convertAndWait(
    Display* display,
    ::Window window,
    Atom selection,
    Atom target,
    Atom property,
    Time time)
{
  XConvertSelection(display, selection, target, property, window, time);
  XEvent event;
  return waitForEvent(
             display,
             Match{
                 .type = SelectionNotify,
                 .window = window,
                 .selection = selection,
                 .target = target},
             event) &&
         event.xselection.property != None;
}
} // namespace

bool x11ReadSelection(Atom selection, Atom target, Time time, std::string& out)
{
  out.clear();
  const X11Context& x11 = x11Context();
  const Atoms& a = atoms(x11.display);
  Atom type = None;
  if (!convertAndWait(
          x11.display,
          x11.window,
          selection,
          target,
          a.property,
          time) ||
      !readProperty(x11.display, x11.window, a.property, out, type))
  {
    return false;
  }
  if (type != a.incr)
  {
    return true;
  }
  // Large transfers stream through the property, ending on an empty chunk.
  out.clear();
  for (;;)
  {
    XEvent event;
    std::string chunk;
    if (!waitForEvent(
            x11.display,
            Match{
                .type = PropertyNotify,
                .window = x11.window,
                .atom = a.property},
            event) ||
        !readProperty(x11.display, x11.window, a.property, chunk, type))
    {
      return false;
    }
    // Told of the announcement itself, which is read already.
    if (type == None)
    {
      continue;
    }
    if (chunk.empty())
    {
      return true;
    }
    out += chunk;
  }
}

std::string clipboardText()
{
  if (waylandActive())
  {
    return waylandClipboardText();
  }
  X11Context& x11 = x11Context();
  if (x11.display == nullptr || s_owner)
  {
    return s_text;
  }
  Display* display = x11.display;
  const Atoms& a = atoms(display);
  if (XGetSelectionOwner(display, a.clipboard) == None)
  {
    return std::string();
  }
  // Older owners speak only STRING. What came of a cut off transfer is still
  // pasted.
  std::string result;
  bool latin1 = !x11ReadSelection(a.clipboard, a.utf8, CurrentTime, result) &&
                result.empty();
  if (latin1)
  {
    x11ReadSelection(a.clipboard, XA_STRING, CurrentTime, result);
  }
  return latin1 ? latin1ToUtf8(result) : result;
}

void setClipboardText(const std::string& text)
{
  if (waylandActive())
  {
    waylandSetClipboardText(text);
    return;
  }
  s_text = text;
  X11Context& x11 = x11Context();
  if (x11.display == nullptr)
  {
    return;
  }
  const Atoms& a = atoms(x11.display);
  XSetSelectionOwner(x11.display, a.clipboard, x11.window, CurrentTime);
  s_owner = XGetSelectionOwner(x11.display, a.clipboard) == x11.window;
  XFlush(x11.display);
}

bool x11ClipboardHandleEvent(XEvent& event)
{
  X11Context& x11 = x11Context();
  if (x11.display == nullptr)
  {
    return false;
  }
  Display* display = x11.display;
  const Atoms& a = atoms(display);
  if (event.type == SelectionClear)
  {
    if (event.xselectionclear.selection == a.clipboard)
    {
      s_owner = false;
    }
    return true;
  }
  if (event.type != SelectionRequest)
  {
    return false;
  }

  const XSelectionRequestEvent& request = event.xselectionrequest;
  // Requestors predating ICCCM name no property, so the target stands in.
  Atom property = request.property != None ? request.property : request.target;
  XSelectionEvent reply = {};
  reply.type = SelectionNotify;
  reply.display = display;
  reply.requestor = request.requestor;
  reply.selection = request.selection;
  reply.target = request.target;
  reply.time = request.time;
  reply.property = None;

  if (request.selection == a.clipboard && s_owner)
  {
    if (request.target == a.targets)
    {
      Atom supported[] = {a.targets, a.utf8, a.text, XA_STRING};
      XChangeProperty(
          display,
          request.requestor,
          property,
          XA_ATOM,
          32,
          PropModeReplace,
          reinterpret_cast<unsigned char*>(supported),
          4);
      reply.property = property;
    }
    else if (
        request.target == a.utf8 || request.target == a.text ||
        request.target == XA_STRING)
    {
      bool latin1 = request.target == XA_STRING;
      std::string payload = latin1 ? utf8ToLatin1(s_text) : s_text;
      XChangeProperty(
          display,
          request.requestor,
          property,
          latin1 ? XA_STRING : a.utf8,
          8,
          PropModeReplace,
          reinterpret_cast<const unsigned char*>(payload.data()),
          (int)payload.size());
      reply.property = property;
    }
  }
  XSendEvent(
      display,
      request.requestor,
      False,
      0,
      reinterpret_cast<XEvent*>(&reply));
  XFlush(display);
  return true;
}
} // namespace evi

#endif
