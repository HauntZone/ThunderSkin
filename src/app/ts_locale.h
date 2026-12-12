// UI text for ThunderSkin: English + Simplified Chinese, one row per string.
//
// Why a table instead of inline literals: every label in the panel is also a
// *font coverage requirement*. The nuklear backend scans this table for codepoints
// and verifies the baked atlas really contains them (see nkd3d_init). That check is
// worthless if the strings live scattered through the UI code, and it is the only
// thing standing between "the atlas packed badly" and a panel full of wrong glyphs.
//
// Why an X-macro: two parallel hand-maintained arrays drift silently -- the index
// still compiles, the label is simply the wrong sentence. Generating both tables
// from one list makes that impossible.
#ifndef TS_LOCALE_H
#define TS_LOCALE_H

#include "../core/ts_core.h"

enum { TS_LANG_EN = 0, TS_LANG_ZH = 1, TS_LANG_COUNT };

#define TS_STR_LIST(X)                                                              \
    X(PANEL_TITLE,      "ThunderSkin",                          "ThunderSkin")                       \
    X(LOAD_MODEL,       "load model (.glb/.gltf/.obj)...",      "载入模型（.glb/.gltf/.obj）…")        \
    X(LOAD_OK,          "loaded: %s",                           "已载入：%s")                         \
    X(LOAD_FAIL,        "FAILED to load %s -- old model kept (see thunderskin.log)",                 \
                        "载入失败：%s —— 已保留原模型（详见 thunderskin.log）")                        \
    X(TRI_STAT,         "%u tris paintable / %u untextured / %u targets",                            \
                        "%u 个可绘制三角面 / %u 个无贴图 / %u 个绘制目标")                             \
    X(PERF_STAT,        "%.0f fps   %ux%u   strokes %llu",     "%.0f FPS   %u×%u   %llu 次笔触")      \
    X(TEMPLATE,         "template: %s",                         "模板：%s")                            \
    X(TEMPLATE_NONE,    "none (synthesise on export)",          "无（导出时自动生成）")                \
    X(SEC_BRUSH,        "BRUSH  (left-drag on the model)",      "笔刷（在模型上左键拖动）")            \
    X(RADIUS,           "radius",                               "半径")                                \
    X(HARDNESS,         "hardness",                             "硬度")                                \
    X(OPACITY,          "opacity",                              "不透明度")                            \
    X(COLOUR,           "colour",                               "颜色")                                \
    X(MODE_COLOUR,      "paint COLOUR (RGB)",                   "绘制颜色（RGB）")                     \
    X(MODE_MASK,        "paint MASK (camo overlay alpha)",      "绘制遮罩（迷彩覆盖 alpha）")          \
    X(MODE_DECAL,       "stamp DECAL (tip = shape or image)",   "盖贴花（笔尖=形状或图片）")           \
    X(SEC_LAYERS,       "LAYERS (colour stack, per target)",    "图层（颜色堆栈，按绘制目标）")         \
    X(LAYER_NAME,       "layer %d",                             "图层 %d")                            \
    X(LAYER_ADD,        "add layer",                            "新建图层")                            \
    X(LAYER_DEL,        "delete",                               "删除")                                \
    X(LAYER_SHOW,       "show",                                 "显示")                                \
    X(LAYER_HIDE,       "hide",                                 "隐藏")                                \
    X(LAYER_OPACITY,    "layer opacity",                        "图层不透明度")                         \
    X(SHOW_TARGETS,     "show paint targets",                   "显示绘制目标")                        \
    X(TARGET_ROW,       "%s target %u   %ux%u   %u tris",      "%s目标 %u   %u×%u   %u 面")           \
    X(SEC_CAMO,         "CAMOUFLAGE (world-space noise blocks)","迷彩（世界空间噪声色块）")            \
    X(ENABLED,          "enabled",                              "启用")                                \
    X(CAMO_SCALE,       "scale",                                "缩放")                                \
    X(CAMO_FEATHER,     "feather",                              "羽化")                                \
    X(CAMO_SEED,        "seed",                                 "随机种子")                            \
    X(CAMO_COLOUR,      "camo colour %d",                       "迷彩颜色 %d")                         \
    X(DECAL_SHAPE,      "tip: %s",                              "笔尖：%s")                            \
    X(DECAL_IMPORT,     "import decal image...",                "导入贴花图片…")                       \
    X(DECAL_RES,        "import resample edge",                 "导入重采样边长")                      \
    X(DECAL_RES_NATIVE, "native",                               "原图")                                \
    X(DECAL_LAYER_RES,  "layer resolution (stamp sharpness)",   "图层分辨率（盖章清晰度）")             \
    X(DECAL_RES_NOTE,   "layer resolution switched: layer contents and undo cleared",                   \
                        "层分辨率已切换：图层笔迹与撤销历史已清空")                                     \
    X(DLG_DECAL_TITLE,  "Open decal image",                     "打开贴花图片")                        \
    X(DLG_DECAL_FILTER, "Images (*.png;*.jpg;*.jpeg;*.tga;*.bmp)",                                   \
                        "图片 (*.png;*.jpg;*.jpeg;*.tga;*.bmp)")                                      \
    X(SEC_EXPORT,       "EXPORT (UserSkins folder)",            "导出（UserSkins 文件夹）")            \
    X(EXPORT_DIR,       "export folder",                        "导出目录")                            \
    X(TMPL_DIR,         "template folder (optional)",           "模板目录（可选）")                    \
    X(EXPORT_FORMAT,    "format",                               "格式")                                \
    X(VEHICLE_ID,       "vehicle id (.blk name)",               "载具内部名（.blk 文件名）")           \
    X(AIRCRAFT_CHK,     "aircraft (alpha-mask + 8192 rules)",   "飞行载具（alpha 遮罩与 8192 规则）")  \
    X(LOAD_TEMPLATE,    "load template .blk",                   "载入模板 .blk")                       \
    X(DO_EXPORT,        "EXPORT + validate",                    "导出并校验")                          \
    X(EXPORT_RESULT,    "%s: %u texture(s) written to %s",      "%s：已写入 %u 张贴图到 %s")           \
    X(V_OK,             "OK",                                   "成功")                                \
    X(V_FAILED,         "FAILED",                               "失败")                                \
    X(TITLE_SUFFIX,     "War Thunder livery tool",              "War Thunder 涂装编辑器")            \
    X(RENAMED,          "renamed for the game:",                "已按游戏规则改名：")                 \
    X(HINT_MOUSE,       "LEFT drag paints / RIGHT drag orbits / wheel zoom",                          \
                        "左键拖动绘制 / 右键拖动旋转 / 滚轮缩放")                                       \
    X(HINT_PAN,         "MMB or Shift+RIGHT pans / F resets view",                                    \
                        "中键或 Shift+右键平移 / F 重置视角")                                            \
    X(VIEW_RESET,       "reset view (F)",                       "重置视角（F）")                        \
    X(HINT_KEYS,        "Ctrl+Z undo / ESC quit",               "Ctrl+Z 撤销 / ESC 退出")              \
    X(LANG_SWITCH,      "switch to Chinese",                    "切换为 English")                      \
    X(NO_CJK_FONT,      "no CJK font found -- Chinese UI unavailable",                                 \
                        "未找到中文字体，无法显示中文界面")                                             \
    X(DLG_MODEL_TITLE,  "Open model (.glb/.gltf/.obj)",         "打开模型（.glb/.gltf/.obj）")         \
    X(DLG_MODEL_FILTER, "Paintable models (*.glb;*.gltf;*.obj)",                                     \
                        "可绘制模型 (*.glb;*.gltf;*.obj)")                                            \
    X(DLG_ALL_FILTER,   "All files",                            "所有文件")

#define TS_X_ENUM(id, en, zh) TS_STR_##id,
enum TsStrId { TS_STR_LIST(TS_X_ENUM) TS_STR_N };
#undef TS_X_ENUM

// Decal shape names: the painter keeps ASCII identifiers (they are also written into
// decal records), the panel shows the localised name for the same index.
#define TS_SHAPE_COUNT 8
const char* ts_shape_name(int shape);

// Current UI language. ts_lang_detect() seeds it from the system UI language; the
// panel can switch it. ts_cjkAvailable() is answered by the font backend, not here:
// Chinese labels are only offered when the atlas actually carries the glyphs, because
// a missing glyph in nuklear is an invisible blank, not an error.
extern int tsLang;
extern int tsCjkAvailable;

void ts_lang_detect(void);
const char* ts_str(int id);
#define TS(id) ts_str(TS_STR_##id)

// Collects every distinct codepoint used by the Chinese table (the font coverage
// requirement). Returns the count written; `cap` is a hard bound, never overrun.
int ts_locale_codepoints(u32* out, int cap);

#endif // TS_LOCALE_H
