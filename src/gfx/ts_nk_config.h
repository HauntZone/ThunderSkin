// Nuklear configuration, included before nuklear.h everywhere.
//
// Two things here are load-bearing on x64 MinGW:
//  - NK_INCLUDE_FIXED_TYPES MUST be defined. Otherwise nk_size/nk_ptr fall back to
//    `unsigned long`, which is 32-bit under LLP64, and nuklear's own static asserts
//    (sizeof(nk_size) >= sizeof(void*)) fail with "size '-1' of array is negative".
//    With it they are uintptr_t and the asserts pass.
//  - NK_INCLUDE_STANDARD_VARARGS gates the printf-family helpers (nk_labelf etc).
//    Without it those declarations vanish and callers fail to compile.
//
// These must be set before the FIRST include of nuklear.h in any translation unit --
// the header's include guard silently swallows later, different-configured includes.
#ifndef TS_NK_CONFIG_H
#define TS_NK_CONFIG_H

#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_STANDARD_IO
#define NK_INCLUDE_STANDARD_VARARGS
#define NK_INCLUDE_DEFAULT_ALLOCATOR
#define NK_INCLUDE_VERTEX_BUFFER_OUTPUT   // NOT "NK_INCLUDE_VERTEX_BUFFER": that name
                                           // silently compiles nothing, and nk_convert /
                                           // the vertex layout enums stay invisible
#define NK_INCLUDE_COMMAND_USERDATA
#define NK_INCLUDE_FONT_BAKING
#define NK_INCLUDE_DEFAULT_FONT

#endif // TS_NK_CONFIG_H
