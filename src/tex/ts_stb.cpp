// Single translation unit that instantiates stb_image.
//
// Every other file just includes vendor/stb_image.h for the declarations. Keeping
// the implementation in exactly one TU avoids duplicate symbols when a spike or tool
// links both ts_mesh.cpp (which calls stbi_info_*) and a test that decodes pixels.
// TGA is in the set because game-generated UserSkins templates ship their textures
// as .tga, and content matching (bug #27) decodes them; model imports only ever
// feed it JPEG/PNG, so this widens nothing they do.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_TGA
#include "../../vendor/stb_image.h"
