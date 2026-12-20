#include <cgreen/mocks.h>
#include "../rdesktop.h"

RD_BOOL
mppc_expand_stream(STREAM src, uint32 length, uint8 ctype, STREAM view)
{
  return mock(src, length, ctype, view);
}
