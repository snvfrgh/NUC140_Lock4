/******************************************************************************
 * @file     LCD_Internal.h
 * @brief    LCD 模組內部共用宣告 (只給 LCD.c / LCD_Shape.c / LCD_Text.c / LCD_Obj.c include)
 *
 * @details  應用程式請 include "LCD.h"，不要 include 本檔：這裡的變數與函式隨時會改，
 *           名稱 g_lcd_* (共用狀態)、_LCD_* (內部函式) 不是公開 API。
 *           只在一個檔用到的東西留在那個檔裡 (static)，不放這裡。
 ******************************************************************************/

#ifndef LCD_INTERNAL_H
#define LCD_INTERNAL_H

#include "LCD.h"

/* --- 常數與型別 --- */
#define LCD_NIBBLE_MASK      0x0F

/* --- 顯存與字型幾何 --- */
#define LCD_PAGE_ROWS        8                 // 每 Page 列數 (1 byte)
#define LCD_PAGES            (LCD_HEIGHT / LCD_PAGE_ROWS)  // 8 個 Page，每 Page 8 像素高
#define LCD_PAGE_ALL_ROWS    0xFF              // 一個 Page 全部 8 列的遮罩
#define LCD_ANCHOR_COLS      3                 // 錨點編號 = 列 x 3 + 欄 (左 / 中 / 右，見 LCD_Anchor)
#define LCD_BARRIER()        __ASM volatile ("" ::: "memory")   // 編譯器屏障：顯存 / 髒區的寫入不可挪到批次深度改變之後

#define LCD_FULL_TURN   360     // 一圈幾度
#define LCD_HALF_TURN   180
#define LCD_DEG_DOWN    90      // 角度 (順時針，0 = 右)：正下方
#define LCD_DEG_UP      270     // 正上方

/* 扇形 (圓弧用)：從 s 方向順時針掃到 e 方向 (都 x UTILS_TRIG_ONE)，中心 (xc, yc)
 * 點 P 在 A 的順時針那一側 <=> A x P >= 0 (螢幕 y 朝下，叉積正負和數學課相反)
 *   掃過 <= 180 度：在 s 的順時針側、且在 e 的逆時針側
 *   掃過 > 180 度：不在「e 掃到 s」那一塊 (邊上的點算在扇形內) */
typedef struct {
    int32_t xc, yc;
    int32_t sx, sy, ex, ey;
    bool    big;                    // 掃過超過 180 度
} LCD_Sector;

/* 遮罩 (物件顯示比例 RADIAL / CW / CCW 用)：開著時寫進顯存的點只留遮罩內的，遮罩外保留原內容
 * 座標都是 2 倍 (中心可落在半格)；合成時畫物件前設定、畫完關掉 */
#define LCD_MASK_NONE    0
#define LCD_MASK_CIRCLE  1          // 圓 (中心 sec.xc, sec.yc；半徑平方 rr)
#define LCD_MASK_SECTOR  2          // 扇形 sec
#define LCD_MASK_FAR     8192       // 中心、寬高 (2 倍座標) 超過這個不用遮罩 (平方和才不會溢位)

typedef struct {
    uint8_t    type;
    int32_t    rr;
    LCD_Sector sec;
} LCD_Mask;

/* 路徑長度限制 (物件顯示比例 LCD_FILL_PATH 用)：折線路徑 (_LCD_PathAdd，折線 / 螺旋 / 玫瑰線) 只畫到 len 用完
 * 一段的長度 = max(|dx|, |dy|) (= 那段線的點數)；MEASURE 只累加長度、不畫；合成時畫物件前設定、畫完設回 ALL */
#define LCD_PATH_ALL       0
#define LCD_PATH_MEASURE   1
#define LCD_PATH_LIMIT     2

typedef struct {
    uint8_t mode;
    int32_t len;                    // MEASURE：累計總長；LIMIT：剩餘長度
} LCD_PathBudget;

/* 裁切框 (含兩端)：新版繪圖函式只畫在框內，預設 = 整個螢幕
 * 物件有自己的方框 (LCD_Obj_SetSize) 時，合成那一刻暫時縮成方框，畫完還原；框一定在螢幕內 */
typedef struct {
    int16_t x0, y0, x1, y1;
} LCD_Clip;

/* --- 畫筆：新版繪圖函式共用的設定 (墨色、底色、錨點)，設定一次之後的圖形都照它畫 --- */
typedef struct {
    uint8_t ink;       // LCD_Ink
    uint8_t paper;     // LCD_Ink：圖片 / 文字位元 0 的點 (LCD_PAPER_NONE = 透明)
    uint8_t anchor;    // LCD_Anchor：方框類圖形的 (x, y) 是方框上哪一點
    uint8_t flip;      // LCD_FLIP_*：圖片翻面
    uint8_t scale;     // 圖片放大倍率 (>= 1)
    int16_t rotate;    // 圖片順時針旋轉角度 (0 ~ 359)
    const LCD_Font *font;   // 文字字型；NULL = 預設 8x16 (用 _LCD_Font() 讀：只有文字函式才連結 8x16 字型表，不印字的程式省 1.5KB)
    uint8_t pattern;   // LCD_Pattern：只寫網點上的點 (和遮罩一起由 _LCD_WriteBits 套用)
} LCD_PenState;

/* 旋轉 (可同時翻面、放大)：繞錨點順時針轉 deg 度，做法：
 * 掃描旋轉軸周圍每個螢幕點，反推回圖片座標 (反向映射，斜角不會破洞)；座標用 2 倍值，落在兩像素之間的旋轉軸也能對齊
 * 放大 / 翻面看成一張 (w*n) x (h*n) 的虛擬圖：反推出的虛擬圖座標除以 n 就是原圖像素，最後再翻面
 * 「逆旋轉、四捨五入、2 倍座標轉像素、除以 n」合併成一次 floor((N + K) / D)，而 N 對螢幕 X、Y 都是線性的，
 * 所以往右一點、往下一列都只要加上固定的商與餘數 (LCD_FloorAcc)，掃描時沒有乘除法 */
typedef struct {
    int32_t q, r;    // 值 = q * D + r，0 <= r < D
} LCD_FloorAcc;

#define LCD_ROT_MARGIN   2      // 旋轉後外接矩形往外多掃幾點 (整數除法截斷 + 四捨五入，各最多差 1 點)

/* 旋轉的換算參數：螢幕點 (X, Y) 對應虛擬圖 (放大後) 的
 *   欄 = floor(((2X - px2) * c + (2Y - py2) * s + ku) / D)、列 = floor(((2Y - py2) * c - (2X - px2) * s + kv) / D)
 * 畫 (_LCD_RotScan) 與外接矩形 (_LCD_ImageRotRect) 共用，畫出來的點一定在矩形裡 */
typedef struct {
    int32_t c, s, D, px2, py2;
    int64_t ku, kv;
} LCD_RotMap;

/* 掃描起點對應的欄 u、列 v，與往右一點 (x)、往下一列 (y) 的增量 (_LCD_RotMapStart 算) */
typedef struct {
    LCD_FloorAcc u, v, ux, vx, uy, vy;
} LCD_RotStep;

/* --- 共用狀態 (定義在 LCD.c / LCD_Shape.c / LCD_Text.c / LCD_Obj.c) --- */
extern uint8_t *g_lcd_tv;
extern volatile bool g_lcd_grey_on;
extern volatile uint8_t g_lcd_fps;
extern void (*volatile g_lcd_compose)(bool frame);
extern void (*volatile g_lcd_obj_render)(void);
extern volatile bool g_lcd_scene_dirty;
extern volatile bool g_lcd_composing;
extern volatile uint8_t g_lcd_batch_depth;
extern int16_t g_lcd_dirty_x0, g_lcd_dirty_x1;
extern int16_t g_lcd_dirty_p0, g_lcd_dirty_p1;
extern LCD_Mask g_lcd_mask;
extern LCD_Clip g_lcd_clip;
extern LCD_PathBudget g_lcd_path;
extern const LCD_PenState LCD_PEN_DEFAULT;
extern LCD_PenState g_lcd_pen;

/* --- 共用函式 --- */
void _LCD_BatchEnd(void);
bool _LCD_SectorHas(const LCD_Sector *s, int32_t px, int32_t py);
uint8_t _LCD_MaskBits(int32_t x, int32_t page);
__attribute__((noinline)) void _LCD_GreyPut(uint16_t i, uint8_t m, uint8_t ink);
__attribute__((noinline)) void _LCD_GreyPutImage(uint16_t i, uint8_t bits, uint8_t rows, uint16_t inks);
__attribute__((noinline)) void _LCD_GreyPlot(uint16_t i, uint8_t m, uint8_t ink);
void _LCD_ComposeFrame(bool frame);
void _LCD_ComposeUpdate(void);
void _LCD_TargetScratch(uint8_t *line, uint8_t *grey);     // 繪圖目標換成一小段暫存 (只畫第 0 頁、裁切框內)
void _LCD_TargetBack(void);                                // 繪圖目標換回背景
void _LCD_AutoFpsOn(void);
void _LCD_AutoFpsRelease(void);
__attribute__((noinline)) void _LCD_LineSlant(int16_t ax, int16_t ay, int16_t bx, int16_t by, uint8_t ink);
void _LCD_FillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t ink);
void _LCD_RoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint8_t ink, bool fill);
void _LCD_ImageBlit(int32_t x, int32_t y, const LCD_Image *img, uint8_t flip, uint8_t ink, uint8_t paper);
void _LCD_ImageBlitScaled(int32_t x, int32_t y, const LCD_Image *img, uint8_t scale, uint8_t flip, uint8_t ink, uint8_t paper);
void _LCD_RotMapSet(LCD_RotMap *m, int16_t x, int16_t y, uint8_t anchor, int32_t W, int32_t H, int16_t deg, uint8_t scale);

/* 形狀物件用 (LCD_Shape.c)：頂點陣列平移後再畫；外接矩形照畫的公式算
 * (畫筆翻面、旋轉照 g_lcd_pen，呼叫端先換成物件的畫筆；頂點類繞平移後的第一點) */
void _LCD_PolygonAt(const LCD_Point *pts, uint8_t n, int16_t dx, int16_t dy, bool fill);
void _LCD_PolylineAt(const LCD_Point *pts, uint8_t n, int16_t dx, int16_t dy);
LCD_Rect _LCD_RectOf(int32_t x0, int32_t y0, int32_t x1, int32_t y1);
LCD_Rect _LCD_PointsRect(const LCD_Point *pts, uint8_t n, int16_t dx, int16_t dy);
LCD_Rect _LCD_BoxRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r);   // 矩形 (r = 0) / 圓角矩形，錨點照畫筆
LCD_Rect _LCD_NGonRect(int16_t x, int16_t y, int16_t r, uint8_t sides);
LCD_Rect _LCD_CircleRect(int16_t x, int16_t y, int16_t r);
LCD_Rect _LCD_EllipseRect(int16_t x, int16_t y, int16_t rx, int16_t ry);
LCD_Rect _LCD_StarRect(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points);
LCD_Rect _LCD_SpiralRect(int16_t x, int16_t y, int16_t spacing, uint8_t turns);
LCD_Rect _LCD_RoseRect(int16_t x, int16_t y, int16_t r, uint8_t m, uint8_t n);
LCD_Rect _LCD_HeartRect(int16_t x, int16_t y, int16_t r);
LCD_Rect _LCD_ArcRect(int16_t xc, int16_t yc, int16_t r, int16_t start, int16_t end, bool fill);
int16_t _LCD_PenAngle(int32_t deg);                                // 圖形自己的角度套上畫筆翻面 + 旋轉 (0 ~ 359)
int16_t _LCD_NGonDeg(uint8_t sides, uint8_t k);                    // 正多邊形第 k 個頂點的角度 (已套畫筆)
bool _LCD_PenMirrored(void);                                        // 畫筆只翻一邊 (順時針變逆時針)
int16_t _LCD_ArcScreenStart(int32_t start, int32_t sweep);          // 圓弧套上畫筆後畫面上順時針掃的起點 (0 < sweep <= 360)
LCD_Rect _LCD_ImageRotRect(int16_t x, int16_t y, uint8_t anchor, const LCD_Image *img, int16_t deg, uint8_t scale);

/* 文字旋轉 (LCD_Shape.c，和圖片旋轉同一套逐點反推)：n >= 1 字，錨點 (x, y) 是旋轉軸，墨色 / 底色 / 倍率 / 翻面 / 旋轉照畫筆 */
void _LCD_TextRotate(int16_t x, int16_t y, const LCD_Font *f, const char *str, uint16_t n);

/* --- 每點都會呼叫的小函式：寫在這裡讓每個檔都能 inline --- */

static inline void _LCD_BatchBegin(void) { g_lcd_batch_depth++; LCD_BARRIER(); }

// 把矩形區域 (x0 ~ x1、Page p0 ~ p1) 併入髒區
static inline void _LCD_MarkDirty(int16_t x0, int16_t x1, int16_t p0, int16_t p1) {
    if (x0 < g_lcd_dirty_x0) g_lcd_dirty_x0 = x0;
    if (x1 > g_lcd_dirty_x1) g_lcd_dirty_x1 = x1;
    if (p0 < g_lcd_dirty_p0) g_lcd_dirty_p0 = p0;
    if (p1 > g_lcd_dirty_p1) g_lcd_dirty_p1 = p1;
}

// 有沒有限制只寫部分的點 (遮罩或畫筆網點)；沒有時各繪圖函式走整 byte 的快速路徑
static inline bool _LCD_Gated(void) {
    return g_lcd_mask.type != LCD_MASK_NONE || g_lcd_pen.pattern != LCD_PATTERN_SOLID;
}

// 畫筆網點在第 x 欄某一頁能寫的位元 (Page 從偶數列開始，所以只看 x 的奇偶)
static inline uint8_t _LCD_PatternBits(int32_t x) {
    switch (g_lcd_pen.pattern) {
    case LCD_PATTERN_HALF:    return (x & 1) ? 0xAAu : 0x55u;   // (x + y) 偶數
    case LCD_PATTERN_QUARTER: return (x & 1) ? 0x00u : 0x55u;   // x、y 都偶數
    default:                  return LCD_PAGE_ALL_ROWS;
    }
}

// 第 page 頁 x 欄能寫的位元 = 遮罩內 且 網點上 (呼叫端已確認 _LCD_Gated)
static inline uint8_t _LCD_WriteBits(int32_t x, int32_t page) {
    const uint8_t m = (g_lcd_mask.type == LCD_MASK_NONE) ? (uint8_t)LCD_PAGE_ALL_ROWS : _LCD_MaskBits(x, page);
    return (uint8_t)(m & _LCD_PatternBits(x));
}

// 新值只留遮罩內、網點上的位元 (都沒開 = 新值)
static inline uint8_t _LCD_MaskMerge(uint8_t old, uint8_t nv, int32_t x, int32_t page) {
    uint8_t m;

    if (!_LCD_Gated()) return nv;
    m = _LCD_WriteBits(x, page);
    return (uint8_t)((old & (uint8_t)~m) | (nv & m));
}

// 寫黑白平面用的墨色：灰階墨色在灰階開著時黑白平面是 0 (當白色寫，灰階另外寫)，關著時當黑色
static inline uint8_t _LCD_InkV(uint8_t ink) {
    if (ink < LCD_INK_GREY1) return ink;
    return g_lcd_grey_on ? (uint8_t)LCD_INK_WHITE : (uint8_t)LCD_INK_BLACK;
}

// 第 page 頁 x 欄能寫的位元 (遮罩、網點都沒開 = 全部)
static inline uint8_t _LCD_MaskOrAll(int32_t x, int32_t page) {
    return _LCD_Gated() ? _LCD_WriteBits(x, page) : (uint8_t)LCD_PAGE_ALL_ROWS;
}

static inline void _LCD_FloorAdd(LCD_FloorAcc *a, const LCD_FloorAcc *step, int32_t d) {
    a->q += step->q;
    a->r += step->r;
    if (a->r >= d) { a->r -= d; a->q++; }
}

#endif // LCD_INTERNAL_H
