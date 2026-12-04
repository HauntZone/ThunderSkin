// Single translation unit instantiating cgltf (same reason as ts_stb.cpp: one
// definition of the implementation, declarations everywhere else).
#define CGLTF_IMPLEMENTATION
#include "../../vendor/cgltf.h"
