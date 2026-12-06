// See ts_locale.h. The tables are generated from TS_STR_LIST, so adding a row adds
// both languages at once and an id can never point at the wrong sentence.
#include "ts_locale.h"

#define TS_X_EN(id, en, zh) en,
static const char* kEn[] = { TS_STR_LIST(TS_X_EN) };
#undef TS_X_EN

#define TS_X_ZH(id, en, zh) zh,
static const char* kZh[] = { TS_STR_LIST(TS_X_ZH) };
#undef TS_X_ZH

// Index order matches src/paint/ts_paint.cpp g_shapeNames (plus the "imported"
// fallback the painter returns for out-of-range shapes).
static const char* kShapeEn[TS_SHAPE_COUNT + 1] = {
    "circle", "ring", "square", "chevron", "cross", "triangle", "star", "bar", "imported"
};
static const char* kShapeZh[TS_SHAPE_COUNT + 1] = {
    "圆形", "圆环", "方形", "V 形标", "十字", "三角形", "星形", "条状", "外部导入"
};

int tsLang = TS_LANG_EN;
int tsCjkAvailable = 0;

void ts_lang_detect(void) {
    // The *installation/user profile* UI language, not the thread locale: a Chinese
    // Windows with an English-locale process must still start in Chinese, and an
    // en-US install with Chinese fonts must not. GetThreadUILanguage() is the fallback
    // for a profile whose UI language was never set.
    LANGID lid = GetUserDefaultUILanguage();
    if (PRIMARYLANGID(lid) != LANG_CHINESE) {
        LANGID t = GetThreadUILanguage();
        if (PRIMARYLANGID(t) == LANG_CHINESE) lid = t;
    }
    tsLang = (PRIMARYLANGID(lid) == LANG_CHINESE) ? TS_LANG_ZH : TS_LANG_EN;
}

const char* ts_str(int id) {
    if (id < 0 || id >= (int)TS_STR_N) return "";
    const char* s = (tsLang == TS_LANG_ZH && tsCjkAvailable) ? kZh[id] : kEn[id];
    return s ? s : "";
}

const char* ts_shape_name(int shape) {
    int i = (shape < 0 || shape >= TS_SHAPE_COUNT) ? TS_SHAPE_COUNT : shape;
    const char* s = (tsLang == TS_LANG_ZH && tsCjkAvailable) ? kShapeZh[i] : kShapeEn[i];
    return s;
}

int ts_locale_codepoints(u32* out, int cap) {
    if (!out || cap <= 0) return 0;
    int n = 0;
    // Only the Chinese side is a CJK requirement; the English table is Latin.
    for (int pass = 0; pass < 2; pass++) {
        const char** strs = pass ? kZh : kShapeZh;
        int count = pass ? (int)TS_STR_N : TS_SHAPE_COUNT + 1;
        for (int i = 0; i < count; i++) {
            const char* p = strs[i];
            u32 cp = 0;
            while (p && *p) {
                int adv = ts_utf8_next(p, &cp);
                if (adv <= 0) break;
                p += adv;
                if (cp < 0x80) continue;               // latin is not a CJK requirement
                int dup = 0;
                for (int k = 0; k < n; k++) if (out[k] == cp) { dup = 1; break; }
                if (!dup && n < cap) out[n++] = cp;
            }
        }
    }
    return n;
}
