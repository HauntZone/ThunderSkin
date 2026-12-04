// Single translation unit instantiating rgbcx (BC1/BC3/BC4/BC5 encoder).
//
// rgbcx.h assumes the includer already pulled in the C runtime pieces it uses
// (memset/fabs/etc) and does not include them itself, so they go here rather than in
// every consumer.
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define RGBCX_IMPLEMENTATION
#include "../../vendor/rgbcx.h"
