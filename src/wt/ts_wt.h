// War Thunder UserSkins format: parse and emit the .blk config, and validate a skin
// folder against the official rules.
//
// Authoritative source: https://wiki.warthunder.com/cdk/creation_camo
// The format is loose files in <game>/UserSkins/<folder>/: textures (.dds or .tga) plus
// exactly one <vehicle_internal_name>.blk. Getting the config wrong is not a graceful
// failure -- the community and the official page both report that a misplaced
// `param:t="camo_skin_tex"` crashes the client.
#ifndef TS_WT_H
#define TS_WT_H

#include "../core/ts_core.h"

enum TsTexKind { TS_TK_REPLACE = 0, TS_TK_SET = 1 };

struct TsRule {
    TsTexKind kind;
    char from[128];      // the game's internal texture name pattern, e.g. "object_122tm_body_c*"
    char to[128];        // our filename in the same folder, e.g. "object_122tm_body.tga"
    bool camoSkinTex;    // param:t="camo_skin_tex" -- ONLY valid inside set_tex
};

struct TsTemplate {
    char vehicleId[128];         // .blk base name == the vehicle internal id
    char folder[512];
    TsRule rules[64];
    u32  ruleCount;
    bool loaded;
    bool synthesized;            // no game template: from: patterns are guesses
    char note[256];

    // Game-name sanitisation record. Model texture/material names are not necessarily
    // legal WT file names (a Chinese community model carries names like "车身_迷彩"),
    // so the synthesiser folds them to lowercase ASCII and records "old -> new" here.
    // Rule i keeps its index even after sanitising, which is what lets run_export map
    // rule i onto paint target i instead of guessing with substring matches.
    u32  renameCount;
    char renames[8][128];
};

// Reads a game-generated template folder (the result of "Create Camouflage Example").
// This is the only reliable source for the `from:` patterns, which are game-internal
// texture names and do NOT match the exported filenames.
bool wt_template_load(TsTemplate* t, const char* folder);
bool wt_template_write(const TsTemplate* t, const char* folder);

// Emitted when there is no template: names are guessed from the model's texture names.
// The validator and the UI must both say clearly that this is unverified.
bool wt_template_synthesize(TsTemplate* t, const char* vehicleId, const char* const* texNames, u32 count);

// Matches a rule's from: pattern (a game-internal texture name with an optional '*'
// wildcard, e.g. "object_122tm_body_c*") against a paint target's texture name (e.g.
// "object_122tm_body_c_ussr_camo_green.jpg"): the pattern stem (everything before the
// first '*') must be a case-insensitive PREFIX of the name's file part. Both substring
// directions are measurably wrong -- the name never fits inside the shorter pattern,
// and plain substring lets "ussr_camo_green*" match every "..._c_ussr_camo_green"
// texture (the camo rule stealing the body target). An empty stem ("*") never matches:
// matching everything is a guess, and guessing is the synthesiser's job, not this one's.
bool wt_rule_matches(const char* fromPattern, const char* texName);

// Sets the .blk base name from user input, folding it to a legal game id and recording
// the change in t->renames. Returns false when the name had to change (the panel must
// then say so -- silently exporting under a different name than the user typed is the
// kind of surprise this project treats as a bug).
bool wt_set_vehicle_id(TsTemplate* t, const char* vehicleId);

// --- validation ---------------------------------------------------------------
enum { TS_V_OK = 0, TS_V_WARN = 1, TS_V_ERROR = 2 };

struct TsIssue {
    int severity;
    char msg[256];
};

struct TsReport {
    TsIssue issues[32];
    u32 count;
    int worst;
    u64 totalBytes;
};

// Checks a prepared skin folder: exactly one .blk, every referenced texture present, no
// unreferenced files, square power-of-two sizes in the allowed set, ASCII-only names,
// param placement, _n via replace_tex only, and the aircraft alpha rule.
// `skippedRules` = template rules run_export could not map onto any paint target; they
// are reported as a warning so a partial export never looks like a complete one.
void wt_validate(TsReport* rep, const char* folder, const TsTemplate* t, bool isAircraft,
                 u32 skippedRules = 0);

// --- texture writing ----------------------------------------------------------
// fmt: "dds" (DXT5/BC3 + full mip chain, the recommended export), "dds32"
// (uncompressed A8R8G8B8, best fidelity), "tga" (32bpp; the game forces mipmapping on
// TGA which is why DDS is preferred), "png" (preview only -- PNG is not documented as
// accepted by the game, so it never goes into a .blk).
bool wt_write_texture(const char* path, const char* fmt, const u8* rgba, u32 w, u32 h, Arena* scratch);

const char* wt_severity_name(int s);

#endif // TS_WT_H
