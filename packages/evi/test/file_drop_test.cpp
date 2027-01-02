#if !defined(_WIN32)
#include "catch_amalgamated.hpp"

#include "../src/platform/linux/file_drop_linux.hpp"

using Paths = std::vector<std::string>;

TEST_CASE("a uri list names this computer's files", "[evi]")
{
  CHECK(
      evi::pathsFromUriList("# two\r\nfile:///a/b.txt\r\nfile:/c%20d\r\n") ==
      Paths{"/a/b.txt", "/c d"});
  CHECK(
      evi::pathsFromUriList("file://localhost/%E3%81%82\nfile:///last") ==
      Paths{"/\xE3\x81\x82", "/last"});
  CHECK(evi::pathsFromUriList(std::string("file:///a\0", 10)) == Paths{"/a"});
  char name[256] = {};
  gethostname(name, sizeof(name) - 1);
  CHECK(
      evi::pathsFromUriList("file://" + std::string(name) + "/a") ==
      Paths{"/a"});
}

TEST_CASE("a uri list's other entries are left out", "[evi]")
{
  CHECK(evi::pathsFromUriList("").empty());
  CHECK(evi::pathsFromUriList("https://rive.app/a\r\nplain").empty());
  CHECK(evi::pathsFromUriList("file://elsewhere.invalid/a").empty());
  CHECK(evi::pathsFromUriList("file:\r\nfile://\r\nfile:a").empty());
  CHECK(evi::pathsFromUriList("file:///a%\r\nfile:///a%2\r\n").empty());
  CHECK(evi::pathsFromUriList("file:///a%+1\r\nfile:///a% 1").empty());
  CHECK(evi::pathsFromUriList("file:///a%-1\r\nfile:///a%0x").empty());
  CHECK(evi::pathsFromUriList("file:///a%zz\r\nfile:///a%00b").empty());
}
#endif
