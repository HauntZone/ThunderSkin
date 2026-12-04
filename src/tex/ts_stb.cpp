// Single translation unit that instantiates stb_image.
//
// Every other file just includes vendor/stb_image.h for the declarations. Keeping
// the implementation in exactly one TU avoids duplicate symbols when a spike or tool
// links both ts_mesh.cpp (which calls stbi_info_*) and a test that decodes pixels.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "../../vendor/stb_image.h"
