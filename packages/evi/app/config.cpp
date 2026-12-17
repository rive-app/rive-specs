#define MAKESTRING2(s) #s
#define MAKESTRING(s) MAKESTRING2(s)

namespace evi
{
const char* appTitle = MAKESTRING(EVI_APP_TITLE);
}
