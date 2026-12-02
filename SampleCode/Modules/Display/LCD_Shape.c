/******************************************************************************
 * @file     LCD_Shape.c
 * @brief    LCD 模組：圖形與圖片 (立即畫，照畫筆的墨色、錨點、翻面、倍率、旋轉)
 *
 * @details  線、矩形、圓角矩形、圓、圓弧、橢圓、三角形、多邊形、折線、螺旋、正多邊形、星形、愛心，
 *           以及圖片的貼圖 / 放大 / 旋轉；文字 (LCD_Text.c) 與物件 (LCD_Obj.c) 也用這裡的畫法。
 *           內部共用宣告見 LCD_Internal.h。
 ******************************************************************************/

#include "LCD_Internal.h"
#include <string.h>
#include "Utils.h"     // Utils_Sin1024 / Utils_Cos1024 (旋轉用整數三角函數)

/* --- 私有工具函式 --- */

// 一個點能不能寫：在遮罩內、在畫筆網點上 (都沒開 = 能)
static bool _LCD_MaskHas(int32_t x, int32_t y) {
    if (!_LCD_Gated()) return true;
    return ((_LCD_WriteBits(x, y / LCD_PAGE_ROWS) >> (y % LCD_PAGE_ROWS)) & 1u) != 0;
}

// 依墨色改一個點 (LCD_INK_WHITE 清、BLACK 點、INVERT 反轉)；裁切框外忽略 (須在批次內呼叫)
// 相對框左上角的位移轉無號後，負數變大值，一次比較擋下 (線與圖形逐點走這裡)
static inline void _LCD_PlotInk(int16_t x, int16_t y, uint8_t ink) {
    uint16_t ux = (uint16_t)x, uy = (uint16_t)y, page = uy / LCD_PAGE_ROWS;
    uint8_t  mask, data;

    if ((uint16_t)(x - g_lcd_clip.x0) > (uint16_t)(g_lcd_clip.x1 - g_lcd_clip.x0) ||
        (uint16_t)(y - g_lcd_clip.y0) > (uint16_t)(g_lcd_clip.y1 - g_lcd_clip.y0)) return;
    if (!_LCD_MaskHas(x, y)) return;
    mask = (uint8_t)(1u << (uy % LCD_PAGE_ROWS));
    if (g_lcd_grey_on) {
        _LCD_GreyPlot((uint16_t)(ux + page * LCD_WIDTH), mask, ink);
    } else {
        data = g_lcd_tv[ux + page * LCD_WIDTH];
        if (ink == LCD_INK_INVERT)     data ^= mask;
        else if (ink != LCD_INK_WHITE) data |= mask;            // 黑、灰階關著時當黑色
        else                           data &= (uint8_t)~mask;
        g_lcd_tv[ux + page * LCD_WIDTH] = data;
    }
    _LCD_MarkDirty((int16_t)ux, (int16_t)ux, (int16_t)page, (int16_t)page);
}

// 向下取整的 Page 編號 (y 可為負數：-1 ~ -8 屬於 Page -1)
static int16_t _LCD_PageOf(int16_t y) {
    return (y >= 0) ? (int16_t)(y / LCD_PAGE_ROWS) : (int16_t)(-((-y + LCD_PAGE_ROWS - 1) / LCD_PAGE_ROWS));
}


/* ============================================================================
 * 1. 圖形內部 (線、矩形、圓、三角形、多邊形共用的畫法)
 * ============================================================================
 */
/* --- 線 (新舊 API 共用)：端點離螢幕太遠時先裁到「螢幕外再一個螢幕寬高」的範圍內，再畫 ---
 * 超出範圍的長線裁切點取整數，畫面內的位置誤差 <= 1 像素
 * 裁切後跨度不超過 3 倍螢幕，水平 / 垂直線的長度不會超出 int16 */
#define LCD_CLIP_X_MIN   (-LCD_WIDTH)
#define LCD_CLIP_X_MAX   (2 * LCD_WIDTH - 1)
#define LCD_CLIP_Y_MIN   (-LCD_HEIGHT)
#define LCD_CLIP_Y_MAX   (2 * LCD_HEIGHT - 1)
#define LCD_OUT_LEFT     1u
#define LCD_OUT_RIGHT    2u
#define LCD_OUT_TOP      4u
#define LCD_OUT_BOTTOM   8u

static uint8_t _LCD_OutCode(int32_t x, int32_t y) {
    uint8_t c = 0;
    if (x < LCD_CLIP_X_MIN)      c |= LCD_OUT_LEFT;
    else if (x > LCD_CLIP_X_MAX) c |= LCD_OUT_RIGHT;
    if (y < LCD_CLIP_Y_MIN)      c |= LCD_OUT_TOP;
    else if (y > LCD_CLIP_Y_MAX) c |= LCD_OUT_BOTTOM;
    return c;
}

// Cohen-Sutherland：把線段裁到範圍內；整條在範圍外回傳 false
// 要裁的那一邊，另一端一定不在同一側 (否則兩端代碼 AND 不為 0 已回傳)，所以除數不為 0
static bool _LCD_ClipLine(int32_t *x0, int32_t *y0, int32_t *x1, int32_t *y1) {
    uint8_t c0 = _LCD_OutCode(*x0, *y0), c1 = _LCD_OutCode(*x1, *y1), c;
    int32_t x, y;
    bool first;

    while (c0 | c1) {
        if (c0 & c1) return false;
        first = (c0 != 0);
        c = first ? c0 : c1;
        if (c & LCD_OUT_TOP) {
            y = LCD_CLIP_Y_MIN; x = *x0 + (int32_t)((int64_t)(*x1 - *x0) * (y - *y0) / (*y1 - *y0));
        } else if (c & LCD_OUT_BOTTOM) {
            y = LCD_CLIP_Y_MAX; x = *x0 + (int32_t)((int64_t)(*x1 - *x0) * (y - *y0) / (*y1 - *y0));
        } else if (c & LCD_OUT_LEFT) {
            x = LCD_CLIP_X_MIN; y = *y0 + (int32_t)((int64_t)(*y1 - *y0) * (x - *x0) / (*x1 - *x0));
        } else {
            x = LCD_CLIP_X_MAX; y = *y0 + (int32_t)((int64_t)(*y1 - *y0) * (x - *x0) / (*x1 - *x0));
        }
        if (first) { *x0 = x; *y0 = y; c0 = _LCD_OutCode(x, y); }
        else       { *x1 = x; *y1 = y; c1 = _LCD_OutCode(x, y); }
    }
    return true;
}

/* 邊：線與三角形、多邊形共用的 Bresenham 走法
 * 兩端先排成「由上往下 (同一列由左往右)」再裁切再走：Line(a, b) 與 Line(b, a) 逐點相同，
 * 多邊形的邊也和用 Line 畫同一條邊逐點相同；y 只增不減，所以每一列的點一定連成一段 */
// 欄位用 int16：裁切後座標都在裁切範圍內 (多邊形每條邊一個，16 bytes 省堆疊)
typedef struct {
    int16_t x, y;           // 目前這一點
    int16_t x1, y1;         // 終點
    int16_t dx, dy, err;
    int8_t  sx;
    bool    done;           // 已走過終點 (或整條在裁切範圍外)
} LCD_Edge;

static void _LCD_EdgeInit(LCD_Edge *e, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    int32_t t;

    if (y0 > y1 || (y0 == y1 && x0 > x1)) {
        t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }
    e->done = !_LCD_ClipLine(&x0, &y0, &x1, &y1);  // 裁切點落在線段上，排好的上下順序不變
    e->x  = (int16_t)x0; e->y  = (int16_t)y0;
    e->x1 = (int16_t)x1; e->y1 = (int16_t)y1;
    e->dx = (int16_t)((x1 >= x0) ? (x1 - x0) : (x0 - x1));
    e->dy = (int16_t)(y1 - y0);
    e->sx = (int8_t)((x0 < x1) ? 1 : -1);
    e->err = (int16_t)(e->dx - e->dy);
}

static inline void _LCD_EdgeStep(LCD_Edge *e) {
    int32_t e2;

    if (e->x == e->x1 && e->y == e->y1) {
        e->done = true;
        return;
    }
    e2 = e->err * 2;
    if (e2 > -e->dy) { e->err = (int16_t)(e->err - e->dy); e->x = (int16_t)(e->x + e->sx); }
    if (e2 <  e->dx) { e->err = (int16_t)(e->err + e->dx); e->y++; }
}

// 斜線：Bresenham 逐點 (每點只畫一次，INVERT 墨色不會自己抵消)
// 不內聯：LCD_Edge 與暫存器只在斜線時才佔堆疊，水平 / 垂直線的進出成本跟直接填矩形一樣
__attribute__((noinline)) void _LCD_LineSlant(int16_t ax, int16_t ay, int16_t bx, int16_t by, uint8_t ink) {
    LCD_Edge e;

    _LCD_EdgeInit(&e, ax, ay, bx, by);
    if (e.done) return;
    _LCD_BatchBegin();
    while (!e.done) {
        _LCD_PlotInk((int16_t)e.x, (int16_t)e.y, ink);
        _LCD_EdgeStep(&e);
    }
    _LCD_BatchEnd();
}


/* --- 裁切 (線、填矩形、貼圖共用) --- */

// [a, b] (任一順序) 裁到 [min, max]；回傳 false = 整段在範圍外
static inline bool _LCD_ClipSpan(int16_t a, int16_t b, int16_t min, int16_t max, int16_t *lo, int16_t *hi) {
    *lo = (a < b) ? a : b;
    *hi = (a < b) ? b : a;
    if (*hi < min || *lo > max) return false;
    if (*lo < min) *lo = min;
    if (*hi > max) *hi = max;
    return true;
}

// 方框裁切後的範圍 (含兩端) 與它跨的 Page；裁切後一定在裁切框內，int16 放得下
typedef struct {
    int16_t x0, x1, y0, y1;
    int16_t p0, p1;
} LCD_Box;

// 方框 (x, y, w, h) 與裁切框的交集；回傳 false = 沒有交集 (w 或 h <= 0 也是)
static inline bool _LCD_ClipBox(int32_t x, int32_t y, int32_t w, int32_t h, LCD_Box *b) {
    const int32_t x0 = (x < g_lcd_clip.x0) ? g_lcd_clip.x0 : x;
    const int32_t y0 = (y < g_lcd_clip.y0) ? g_lcd_clip.y0 : y;
    const int32_t x1 = (x + w - 1 > g_lcd_clip.x1) ? g_lcd_clip.x1 : x + w - 1;
    const int32_t y1 = (y + h - 1 > g_lcd_clip.y1) ? g_lcd_clip.y1 : y + h - 1;

    if (x0 > x1 || y0 > y1) return false;
    b->x0 = (int16_t)x0; b->x1 = (int16_t)x1;
    b->y0 = (int16_t)y0; b->y1 = (int16_t)y1;
    b->p0 = (int16_t)(y0 / LCD_PAGE_ROWS);
    b->p1 = (int16_t)(y1 / LCD_PAGE_ROWS);
    return true;
}

// 第 page 個 Page 在方框內的列 (上下兩端的 Page 只有一部分)
static inline uint8_t _LCD_BoxRows(const LCD_Box *b, int16_t page) {
    uint8_t rows = LCD_PAGE_ALL_ROWS;

    if (page == b->p0) rows &= (uint8_t)(LCD_PAGE_ALL_ROWS << (b->y0 % LCD_PAGE_ROWS));
    if (page == b->p1) rows &= (uint8_t)(LCD_PAGE_ALL_ROWS >> (LCD_PAGE_ROWS - 1 - b->y1 % LCD_PAGE_ROWS));
    return rows;
}

// 水平 / 垂直線不排序、不走裁切，裁到裁切框內後直接整段改寫 (節奏遊戲每幀幾百條短橫線，省下排序裁切的固定開銷)
// 先裁再算長度：兩端都是 int16 極值時長度放不進 int16
static void _LCD_Line(int16_t ax, int16_t ay, int16_t bx, int16_t by, uint8_t ink) {
    int16_t lo, hi;

    if (ay == by) {
        if (ay < g_lcd_clip.y0 || ay > g_lcd_clip.y1 || !_LCD_ClipSpan(ax, bx, g_lcd_clip.x0, g_lcd_clip.x1, &lo, &hi)) return;
        _LCD_FillRect(lo, ay, (int16_t)(hi - lo + 1), 1, ink);
    } else if (ax == bx) {
        if (ax < g_lcd_clip.x0 || ax > g_lcd_clip.x1 || !_LCD_ClipSpan(ay, by, g_lcd_clip.y0, g_lcd_clip.y1, &lo, &hi)) return;
        _LCD_FillRect(ax, lo, 1, (int16_t)(hi - lo + 1), ink);
    } else {
        _LCD_LineSlant(ax, ay, bx, by, ink);
    }
}

// 以 (x,y) 為中心往兩端延伸到超出螢幕再交給 LCD_Line_Draw (螢幕外的點自動裁切)
// 斜率先約分 (30000/15000 -> 2/1，斜率不變)；仍大於 LCD_SLOPE_MAX 時等比縮小，避免延伸端點超出 int16 範圍
#define LCD_SLOPE_MAX  256

// 有遮罩或灰階：逐欄 (遮罩取交集、補寫灰階平面)
// 不內嵌：它的區域變數與暫存器不壓到純色填滿 (板上計時：純色快 4% ~ 9%、灰階快 3%，圓形遮罩慢 1.5%)
__attribute__((noinline)) static void _LCD_FillBoxMasked(const LCD_Box *b, uint8_t ink, uint8_t inkv) {
    const int32_t x1 = b->x1;
    int16_t       page;
    int32_t       col;

    for (page = b->p0; page <= b->p1; page++) {
        const uint8_t rows = _LCD_BoxRows(b, page);
        uint8_t      *cell = &g_lcd_tv[b->x0 + page * LCD_WIDTH];

        for (col = b->x0; col <= x1; col++, cell++) {
            const uint8_t m = (uint8_t)(rows & _LCD_MaskOrAll(col, page));
            if (inkv == LCD_INK_INVERT) *cell ^= m;
            else *cell = (uint8_t)((*cell & (uint8_t)~m) | ((inkv == LCD_INK_BLACK) ? m : 0u));
            if (g_lcd_grey_on) _LCD_GreyPut((uint16_t)(col + page * LCD_WIDTH), m, ink);
        }
    }
}

// 沒有遮罩與灰階：一個 Page 用同一個列遮罩連寫整段
static inline void _LCD_FillPage(const LCD_Box *b, int16_t page, uint8_t inkv) {
    uint8_t      *cell = &g_lcd_tv[b->x0 + page * LCD_WIDTH];
    const uint8_t rows = _LCD_BoxRows(b, page);
    int16_t       col;

    if (inkv == LCD_INK_INVERT) {
        for (col = b->x0; col <= b->x1; col++, cell++) *cell ^= rows;
        return;
    }
    const uint8_t set = (inkv == LCD_INK_BLACK) ? rows : 0;
    for (col = b->x0; col <= b->x1; col++, cell++) *cell = (uint8_t)((*cell & (uint8_t)~rows) | set);
}

// 先裁切再逐 Page 整段改寫：同一 Page 的列共用一個遮罩，一個 byte 只寫一次
// ink：LCD_INK_WHITE 清、LCD_INK_BLACK 點、LCD_INK_INVERT 反轉
void _LCD_FillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t ink) {
    const uint8_t inkv = _LCD_InkV(ink);
    LCD_Box b;
    int16_t page;

    if (!_LCD_ClipBox(x, y, w, h, &b)) return;
    _LCD_BatchBegin();
    if (_LCD_Gated() || g_lcd_grey_on) _LCD_FillBoxMasked(&b, ink, inkv);
    else for (page = b.p0; page <= b.p1; page++) _LCD_FillPage(&b, page, inkv);
    _LCD_MarkDirty(b.x0, b.x1, b.p0, b.p1);
    _LCD_BatchEnd();
}

/* --- 圓 / 橢圓 (新舊 API 共用)：只算第一象限，同一列的點連成一段 [xa, xb] 後一次畫出四個對稱段 ---
 * 每個像素只畫一次，INVERT 墨色不會抵消；圓與橢圓各自計算，共用下面兩個畫段函式 */

#define LCD_HSPAN_PLOT_MAX   8      // 這個長度以下逐點畫比較快 (整段改寫每次呼叫有固定開銷)

// 水平一段 (x0 ~ x1，含兩端) 裁到裁切框內再畫 (須在批次內呼叫)
static void _LCD_HSpan(int32_t x0, int32_t x1, int32_t y, uint8_t ink) {
    if (y < g_lcd_clip.y0 || y > g_lcd_clip.y1 || x1 < g_lcd_clip.x0 || x0 > g_lcd_clip.x1) return;
    if (x0 < g_lcd_clip.x0) x0 = g_lcd_clip.x0;
    if (x1 > g_lcd_clip.x1) x1 = g_lcd_clip.x1;
    if (x1 - x0 < LCD_HSPAN_PLOT_MAX) {
        for (; x0 <= x1; x0++) _LCD_PlotInk((int16_t)x0, (int16_t)y, ink);
        return;
    }
    _LCD_FillRect((int16_t)x0, (int16_t)y, (int16_t)(x1 - x0 + 1), 1, ink);
}

// 一段 [x0, x1] 只畫扇形內的點 (連續的點合成一段再畫)
static void _LCD_SectorSpan(const LCD_Sector *s, int32_t x0, int32_t x1, int32_t y, uint8_t ink) {
    int32_t x, run = -1;

    if (y < g_lcd_clip.y0 || y > g_lcd_clip.y1) return;                     // 整列在裁切框外：不必逐點判斷
    if (x0 < g_lcd_clip.x0) x0 = g_lcd_clip.x0;                             // 螢幕外的點不用判斷
    if (x1 > g_lcd_clip.x1) x1 = g_lcd_clip.x1;
    for (x = x0; x <= x1 + 1; x++) {
        if (x <= x1 && _LCD_SectorHas(s, x, y)) {
            if (run < 0) run = x;
        } else if (run >= 0) {
            _LCD_HSpan(run, x - 1, y, ink);
            run = -1;
        }
    }
}

// 四個角的圓心：左 xl、右 xr、上 yt、下 yb (圓 / 橢圓四個重合；圓角矩形分開，中間連直線)
// sec 不是 NULL 時只畫扇形內的點 (圓弧)
typedef struct {
    int32_t xl, xr, yt, yb;
    const LCD_Sector *sec;
} LCD_Corners;

static void _LCD_CornerSpan(const LCD_Corners *c, int32_t x0, int32_t x1, int32_t y, uint8_t ink) {
    if (c->sec != NULL) _LCD_SectorSpan(c->sec, x0, x1, y, ink);
    else                _LCD_HSpan(x0, x1, y, ink);
}

// 第一象限中「離圓心 dy 列、x 從 xa 到 xb」的一段，畫出上下左右四個對稱段
// (xa = 0 或實心時左右合併成一段 (含中間直線)、dy = 0 且上下圓心重合時只畫一列)
static void _LCD_CornerRow(const LCD_Corners *c, int32_t dy, int32_t xa, int32_t xb, uint8_t ink, bool fill) {
    int32_t ys[2] = { c->yt - dy, c->yb + dy };
    uint8_t k, rows = (dy == 0 && c->yt == c->yb) ? 1 : 2;

    for (k = 0; k < rows; k++) {
        if (fill || xa == 0) {
            _LCD_CornerSpan(c, c->xl - xb, c->xr + xb, ys[k], ink);
        } else {
            _LCD_CornerSpan(c, c->xl - xb, c->xl - xa, ys[k], ink);
            _LCD_CornerSpan(c, c->xr + xa, c->xr + xb, ys[k], ink);
        }
    }
}

static void _LCD_QuadRow(int32_t xc, int32_t yc, int32_t dy, int32_t xa, int32_t xb, uint8_t ink, bool fill) {
    const LCD_Corners c = { xc, xc, yc, yc, NULL };
    _LCD_CornerRow(&c, dy, xa, xb, ink, fill);
}

/* 圓：Bresenham 八分對稱，只算 x = 0 到 x = y 那 1/8 圈 (迴圈約 0.71r 次，全用 32 位元整數)
 * 這 1/8 圈的每個點 (x, y) 同時決定兩列：
 *   上方列 dy = y：同一個 y 的點連成一段 [xa, x]，y 要往下換時畫出
 *   側邊列 dy = x：x 每步 +1，所以每列剛好一點 (在 y)；x == y 的對角點和上方列是同一點，跳過
 * 與逐點畫的 Bresenham 圓逐點相同 */
static void _LCD_CircleCorners(const LCD_Corners *c, int16_t r, uint8_t ink, bool fill) {
    int32_t x = 0, y = r, xa = 0, p = 3 - 2 * (int32_t)r;

    while (y >= x) {
        if (x != y) _LCD_CornerRow(c, x, y, y, ink, fill);            // 側邊列
        if (p < 0) {
            p += 4 * x + 6;
        } else {
            _LCD_CornerRow(c, y, xa, x, ink, fill);                   // 上方列 y 結束
            p += 4 * (x - y) + 10;
            y--;
            xa = x + 1;
        }
        x++;
    }
    if (xa <= x - 1) _LCD_CornerRow(c, y, xa, x - 1, ink, fill);     // 迴圈結束時還沒畫的上方列
}

/* 畫筆放大套在形狀的長度上 (半徑、寬高、間距)：*v 乘上倍率，軸 (圓心、錨點、第一點) 不動，線寬仍是 1 點
 * 畫與外接矩形都在同一個地方乘 (兩邊一定一致)；放大後超出 int16 回傳 false (整個不畫，同頂點超出) */
static bool _LCD_PenLen(int16_t *v) {
    const int32_t s = (int32_t)*v * g_lcd_pen.scale;

    if (s < INT16_MIN || s > INT16_MAX) return false;
    *v = (int16_t)s;
    return true;
}

static void _LCD_Circle(int16_t xc, int16_t yc, int16_t r, uint8_t ink, bool fill) {
    const LCD_Corners c = { xc, xc, yc, yc, NULL };

    if (!_LCD_PenLen(&r) || r < 0) return;
    _LCD_BatchBegin();
    _LCD_CircleCorners(&c, r, ink, fill);
    _LCD_BatchEnd();
}

/* 畫筆的翻面 + 旋轉套在圖形自己的角度上 (先翻再轉，同圖片)：左右翻 θ → 180 - θ、上下翻 θ → -θ，再加旋轉
 * sub = 角度單位 (1 = 度、LCD_ROSE_SUB = 1/16 度)；回傳 0 ~ 360 x sub - 1 */
static int32_t _LCD_PenAngleSub(int32_t a, int32_t sub) {
    const int32_t full = (int32_t)LCD_FULL_TURN * sub;

    if (g_lcd_pen.flip & LCD_FLIP_H) a = (int32_t)LCD_HALF_TURN * sub - a;
    if (g_lcd_pen.flip & LCD_FLIP_V) a = -a;
    a += (int32_t)g_lcd_pen.rotate * sub;
    return ((a % full) + full) % full;
}

int16_t _LCD_PenAngle(int32_t deg) {
    return (int16_t)_LCD_PenAngleSub(deg, 1);
}

// 畫筆只翻一邊 (左右或上下其中之一) = 鏡射：順時針變逆時針
bool _LCD_PenMirrored(void) {
    return g_lcd_pen.flip == LCD_FLIP_H || g_lcd_pen.flip == LCD_FLIP_V;
}

/* 圓弧從 start 順時針掃 sweep 度 (0 < sweep <= 360)，套上畫筆後畫面上的起點：
 * 鏡射時掃的方向反過來，原本的終點變成起點 (圓弧與外接矩形共用) */
int16_t _LCD_ArcScreenStart(int32_t start, int32_t sweep) {
    return _LCD_PenAngle(_LCD_PenMirrored() ? start + sweep : start);
}

/* 圓弧 / 扇形：同一個圓 (與 LCD_Circle_Draw / Fill 同一組點)，只留從 start 順時針到 end 的那一塊 (再加畫筆翻面、旋轉)
 * 掃過 >= 360 度 = 整個圓；end < start 繞過 0 度 (300 → 60 = 120 度)；start = end 不畫 */
static void _LCD_Arc(int16_t xc, int16_t yc, int16_t r, int16_t start, int16_t end, uint8_t ink, bool fill) {
    LCD_Sector  s;
    LCD_Corners c = { xc, xc, yc, yc, NULL };
    int32_t     sweep = (int32_t)end - start;

    if (!_LCD_PenLen(&r) || r < 0 || sweep == 0) return;
    if (sweep < LCD_FULL_TURN) {
        sweep = (sweep % LCD_FULL_TURN + LCD_FULL_TURN) % LCD_FULL_TURN;
        if (sweep == 0) return;                                     // 例：start 10、end 370 - 360 = 10
        start = _LCD_ArcScreenStart(start, sweep);
        s.xc = xc; s.yc = yc;
        s.sx = Utils_Cos1024(start);
        s.sy = Utils_Sin1024(start);
        s.ex = Utils_Cos1024((int16_t)(start + sweep));
        s.ey = Utils_Sin1024((int16_t)(start + sweep));
        s.big = (sweep > LCD_HALF_TURN);
        c.sec = &s;
    }
    _LCD_BatchBegin();
    _LCD_CircleCorners(&c, r, ink, fill);
    _LCD_BatchEnd();
}

/* 圓角矩形 (x, y 左上角)：四個角是半徑 r 的四分之一圓 (與 LCD_Circle_Draw 同一組點)，中間連直線
 * r 超過短邊一半自動縮小 (變成膠囊形)；r = 0 與 LCD_Rect_Draw / Fill 相同；每個像素只畫一次 */
void _LCD_RoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint8_t ink, bool fill) {
    LCD_Corners c;
    int32_t row;

    if (w <= 0 || h <= 0 || r < 0) return;
    c.sec = NULL;
    if (r > (w - 1) / 2) r = (int16_t)((w - 1) / 2);
    if (r > (h - 1) / 2) r = (int16_t)((h - 1) / 2);
    c.xl = (int32_t)x + r;  c.xr = (int32_t)x + w - 1 - r;
    c.yt = (int32_t)y + r;  c.yb = (int32_t)y + h - 1 - r;
    _LCD_BatchBegin();
    _LCD_CircleCorners(&c, r, ink, fill);                               // 四個角 + 上下兩條邊
    for (row = c.yt + 1; row < c.yb; row++) {                           // 中間的列：左右兩條邊
        if (fill || w <= 2) {
            _LCD_HSpan(x, (int32_t)x + w - 1, row, ink);
        } else {
            _LCD_HSpan(x, x, row, ink);
            _LCD_HSpan((int32_t)x + w - 1, (int32_t)x + w - 1, row, ink);
        }
    }
    _LCD_BatchEnd();
}

/* 橢圓：中點橢圓演算法 (沒有對角線對稱，只能算 1/4 圈)：x 由 0 往右、y 由 ry 往下 (y 只減不增)
 * rx = ry = r 時與圓逐點相同 (2026-11-14 開發板比對 r = 1 ~ 40)；決策變數用 int64，大半徑不溢位 */
typedef struct {
    int16_t xc, yc;
    uint8_t ink;
    bool    fill;
    int32_t y, xa, xb;      // 目前累積的這一列：象限內 y、x 從 xa 到 xb
} LCD_EllipseRun;

static void _LCD_EllipseRow(const LCD_EllipseRun *r) {
    _LCD_QuadRow(r->xc, r->yc, r->y, r->xa, r->xb, r->ink, r->fill);
}

static void _LCD_EllipsePut(LCD_EllipseRun *r, int32_t x, int32_t y) {
    if (y != r->y) {
        _LCD_EllipseRow(r);
        r->y  = y;
        r->xa = x;
    }
    r->xb = x;
}

// 畫筆旋轉 90 / 270 度：橢圓只是 rx、ry 對調
static bool _LCD_OvalQuarter(void) {
    return (g_lcd_pen.rotate % LCD_HALF_TURN) == LCD_HALF_TURN / 2;
}

static bool _LCD_OvalTurned(int16_t rx, int16_t ry);
static void _LCD_OvalTurnedDraw(int16_t xc, int16_t yc, int16_t rx, int16_t ry, uint8_t ink, bool fill);

// 圓心 (xc, yc)、水平半徑 rx、垂直半徑 ry；任一半徑 < 0 不畫，= 0 退化成線或一點
// 跟著畫筆旋轉：90 / 270 度 = rx、ry 對調 (逐點精準)；其他角度見 _LCD_OvalTurnedDraw；rx = ry (圓) 不受影響
static void _LCD_Ellipse(int16_t xc, int16_t yc, int16_t rx, int16_t ry, uint8_t ink, bool fill) {
    LCD_EllipseRun r;
    int64_t a2, b2, d1, d2;
    int32_t x = 0, y;
    int16_t t;

    if (!_LCD_PenLen(&rx) || !_LCD_PenLen(&ry) || rx < 0 || ry < 0) return;
    if (_LCD_OvalTurned(rx, ry)) {
        _LCD_OvalTurnedDraw(xc, yc, rx, ry, ink, fill);
        return;
    }
    if (_LCD_OvalQuarter()) { t = rx; rx = ry; ry = t; }
    y = ry;
    r.xc = xc; r.yc = yc; r.ink = ink; r.fill = fill;
    r.y = ry; r.xa = 0; r.xb = 0;
    _LCD_BatchBegin();
    if (ry == 0) {                                          // 水平線
        _LCD_HSpan((int32_t)xc - rx, (int32_t)xc + rx, yc, ink);
    } else if (rx == 0) {                                   // 垂直線 (每列一點)
        for (y = -ry; y <= ry; y++) _LCD_HSpan(xc, xc, (int32_t)yc + y, ink);
    } else {
        a2 = (int64_t)rx * rx;
        b2 = (int64_t)ry * ry;
        d1 = 4 * b2 - 4 * a2 * ry + a2;                     // 決策變數放大 4 倍，避免 0.25 的小數
        while (b2 * x < a2 * y) {                           // 區段 1：斜率 > -1，x 每步 +1
            _LCD_EllipsePut(&r, x, y);
            if (d1 < 0) {
                d1 += 4 * b2 * (2 * x + 3);
            } else {
                d1 += 4 * b2 * (2 * x + 3) + 4 * a2 * (-2 * y + 2);
                y--;
            }
            x++;
        }
        d2 = b2 * (2 * x + 1) * (2 * x + 1) + 4 * a2 * (int64_t)(y - 1) * (y - 1) - 4 * a2 * b2;
        while (y >= 0) {                                    // 區段 2：y 每步 -1
            _LCD_EllipsePut(&r, x, y);
            if (d2 > 0) {
                d2 += 4 * a2 * (-2 * y + 3);
            } else {
                d2 += 4 * b2 * (2 * x + 2) + 4 * a2 * (-2 * y + 3);
                x++;
            }
            y--;
        }
        _LCD_EllipseRow(&r);                                // 最後一列 (y = 0)
    }
    _LCD_BatchEnd();
}

/* --- 三角形 / 多邊形共用的逐列工具 --- */

// 這條邊在第 row 列的那一段 (邊已走過的列不能再問)；回傳 false = 這一列沒有這條邊的點
static bool _LCD_EdgeRun(LCD_Edge *e, int32_t row, int16_t *lo, int16_t *hi) {
    while (!e->done && e->y < row) _LCD_EdgeStep(e);           // 跳過螢幕上方的列
    if (e->done || e->y != row) return false;
    *lo = e->x;
    *hi = e->x;
    while (1) {
        _LCD_EdgeStep(e);
        if (e->done || e->y != row) return true;
        if (e->x < *lo) *lo = e->x;
        if (e->x > *hi) *hi = e->x;
    }
}

/* 邊 (a → b) 在第 row 列被裁掉了 (一定在螢幕左右一個螢幕寬以外)：只要知道在哪一側，
 * 回傳螢幕外一格 (-1 或 LCD_WIDTH)，實心照樣填到螢幕邊；用乘法比較，不用除法 (Cortex-M0 沒有除法指令)
 * 條件：ay != by */
static int16_t _LCD_EdgeSide(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t row) {
    int64_t num = (int64_t)(bx - ax) * (row - ay);              // x - ax = num / (by - ay)
    int64_t lim = (int64_t)(LCD_CENTER_X - ax) * (by - ay);     // x < LCD_CENTER_X  <=>  num < lim (分母為正時)

    if (by < ay) {
        num = -num;
        lim = -lim;
    }
    return (int16_t)((num < lim) ? -1 : LCD_WIDTH);
}

// 依左端排序後合併重疊 / 相鄰的段再畫 (每個像素只畫一次)；n >= 1
static void _LCD_SpanUnion(int16_t *lo, int16_t *hi, uint8_t n, int32_t y, uint8_t ink) {
    uint8_t i, j;
    int16_t t;

    for (i = 1; i < n; i++) {
        for (j = i; j > 0 && lo[j] < lo[j - 1]; j--) {
            t = lo[j]; lo[j] = lo[j - 1]; lo[j - 1] = t;
            t = hi[j]; hi[j] = hi[j - 1]; hi[j - 1] = t;
        }
    }
    for (i = 1; i < n; i++) {
        if (lo[i] <= hi[0] + 1) {
            if (hi[i] > hi[0]) hi[0] = hi[i];
        } else {
            _LCD_HSpan(lo[0], hi[0], y, ink);
            lo[0] = lo[i];
            hi[0] = hi[i];
        }
    }
    _LCD_HSpan(lo[0], hi[0], y, ink);
}

/* --- 多邊形 (凹的、邊互相交叉的都可以) ---
 * 每條邊一個 LCD_Edge 由上往下走 (和 Line 畫同一條邊逐點相同)，逐列收集：
 *   外框：每條邊在這一列的那一段
 *   實心再加內部：每條邊和這一列的交點 (上端含、下端不含，水平邊不算)，依 x 排序後取環繞數不為 0 的區間
 *   (非零規則，同 Canvas / SVG 預設)
 *   交點取這條邊在這一列畫出來那一段的左端 (那一段本來就要畫，取段內哪一點聯集結果都一樣，
 *   也不會比外框多出去)；這一列被裁掉的邊只需要知道在螢幕左邊還是右邊 (_LCD_EdgeSide)
 * 全部取聯集再畫，每個像素只畫一次 (INVERT 墨色不會抵消)；三角形也走這裡 (凸的，結果同「最左到最右」)
 * 折線 (LCD_POLY_OPEN) 少最後一點連回第一點那條邊
 * 堆疊約 LCD_POLYGON_MAX * 27 bytes */
#define LCD_POLY_SPANS   (LCD_POLYGON_MAX + LCD_POLYGON_MAX / 2)   // 每列最多：每條邊一段 + 內部區間

typedef enum {
    LCD_POLY_OUTLINE = 0,   // 空心 (封閉)
    LCD_POLY_FILL,          // 實心
    LCD_POLY_OPEN           // 折線 (不封口)
} LCD_PolyMode;

// 一列的暫存：要畫的區間 (外框段 + 內部區間) 與實心用的交點
typedef struct {
    int16_t lo[LCD_POLY_SPANS], hi[LCD_POLY_SPANS];
    int16_t cx[LCD_POLYGON_MAX];    // 交點 x (依 x 排好)
    int8_t  cw[LCD_POLYGON_MAX];    // 交點的方向：+1 = 邊往下、-1 = 往上
    int8_t  run[LCD_POLYGON_MAX];   // 邊 k 這一列的外框段在 lo / hi 的位置 (-1 = 沒有)
    uint8_t ns, nc;                 // 區間數、交點數
} LCD_PolyRow;

// 邊 k 的終點：頂點 k + 1 (最後一點連回第一點)
static inline uint8_t _LCD_PolyNext(uint8_t k, uint8_t n) {
    return (uint8_t)((k + 1 == n) ? 0 : k + 1);
}

// 每條邊一個 LCD_Edge，回傳邊數 (折線少最後一條；1 點 = 一條長度 0 的邊 = 一點)；*top ~ *bottom = 頂點的列範圍裁到螢幕內
static uint8_t _LCD_PolyEdges(LCD_Edge e[], const LCD_Point *pt, uint8_t n, LCD_PolyMode mode, int32_t *top, int32_t *bottom) {
    const uint8_t ne = (uint8_t)((mode == LCD_POLY_OPEN && n > 1) ? n - 1 : n);
    uint8_t       k, b;

    *top = pt[0].y;
    *bottom = pt[0].y;
    for (k = 0; k < n; k++) {
        b = _LCD_PolyNext(k, n);
        if (k < ne) _LCD_EdgeInit(&e[k], pt[k].x, pt[k].y, pt[b].x, pt[b].y);
        if (pt[k].y < *top) *top = pt[k].y;
        if (pt[k].y > *bottom) *bottom = pt[k].y;
    }
    if (*top < 0) *top = 0;
    if (*bottom > LCD_HEIGHT - 1) *bottom = LCD_HEIGHT - 1;
    return ne;
}

/* 截短的邊 (折線路徑的長度限制截在邊的中間)：邊 k 只留主軸 (變化大的那一軸) 離起點 a 不超過 len 的點，
 * 和整條邊的前段逐點相同 (同 _LCD_LinePrefix)；k = -1 = 沒有 */
typedef struct {
    int8_t  k;
    bool    xmajor;
    int16_t ax, ay;
    int32_t len;
} LCD_PolyCut;

// 截短的邊在 row 這一列的那一段縮成前段；回傳 false = 這一列沒有前段的點
static bool _LCD_PolyCutRun(const LCD_PolyCut *c, int32_t row, int16_t *lo, int16_t *hi) {
    if (!c->xmajor) return row >= c->ay - c->len && row <= c->ay + c->len;   // 主軸是 y：每列一點
    if (*lo < c->ax - c->len) *lo = (int16_t)(c->ax - c->len);
    if (*hi > c->ax + c->len) *hi = (int16_t)(c->ax + c->len);
    return *lo <= *hi;
}

// 外框：每條邊在 row 這一列的那一段
static void _LCD_PolyRuns(LCD_PolyRow *r, LCD_Edge e[], uint8_t ne, int32_t row, const LCD_PolyCut *cut) {
    uint8_t k, ns = 0;              // 區間數先放區域變數：r->ns 是 uint8_t，任何 byte 寫入都可能改到它，編譯器會每次重讀

    for (k = 0; k < ne; k++) {
        r->run[k] = -1;
        if (!_LCD_EdgeRun(&e[k], row, &r->lo[ns], &r->hi[ns])) continue;
        if (k == cut->k && !_LCD_PolyCutRun(cut, row, &r->lo[ns], &r->hi[ns])) continue;
        r->run[k] = (int8_t)ns++;
    }
    r->ns = ns;
}

// 交點依 x 插入排序
static void _LCD_CrossInsert(LCD_PolyRow *r, int16_t x, int8_t w) {
    uint8_t i;

    for (i = r->nc; i > 0 && r->cx[i - 1] > x; i--) {
        r->cx[i] = r->cx[i - 1];
        r->cw[i] = r->cw[i - 1];
    }
    r->cx[i] = x;
    r->cw[i] = w;
    r->nc++;
}

// 實心：每條邊和 row 這一列的交點 (上端含、下端不含；水平邊上下端同一列，自然不算)
static void _LCD_PolyCrossings(LCD_PolyRow *r, const LCD_Point *pt, uint8_t n, int32_t row) {
    uint8_t k, b;
    int32_t ay, by;

    r->nc = 0;
    for (k = 0; k < n; k++) {
        b  = _LCD_PolyNext(k, n);
        ay = pt[k].y;
        by = pt[b].y;
        if (row < ((ay < by) ? ay : by) || row >= ((ay > by) ? ay : by)) continue;
        _LCD_CrossInsert(r, (r->run[k] >= 0) ? r->lo[r->run[k]] : _LCD_EdgeSide(pt[k].x, ay, pt[b].x, by, row),
                         (int8_t)((ay < by) ? 1 : -1));
    }
}

// 非零規則：交點由左到右累加方向，環繞數不為 0 的區間加進要畫的區間
static void _LCD_PolyInside(LCD_PolyRow *r) {
    int16_t wind = 0;
    uint8_t i;

    for (i = 0; i < r->nc; i++) {
        if (wind == 0) r->lo[r->ns] = r->cx[i];
        wind = (int16_t)(wind + r->cw[i]);
        if (wind == 0) r->hi[r->ns++] = r->cx[i];
    }
}

// cut = 截短的最後一條邊 (只有折線路徑用；NULL = 沒有)
static void _LCD_PolygonCut(const LCD_Point *pt, uint8_t n, uint8_t ink, LCD_PolyMode mode, const LCD_PolyCut *cut) {
    static const LCD_PolyCut none = { -1, false, 0, 0, 0 };
    LCD_Edge    e[LCD_POLYGON_MAX];
    LCD_PolyRow r;
    int32_t     row, top, bottom;
    uint8_t     ne;

    if (pt == NULL || n == 0 || n > LCD_POLYGON_MAX) return;
    if (cut == NULL) cut = &none;
    ne = _LCD_PolyEdges(e, pt, n, mode, &top, &bottom);
    _LCD_BatchBegin();
    for (row = top; row <= bottom; row++) {
        _LCD_PolyRuns(&r, e, ne, row, cut);
        if (mode == LCD_POLY_FILL) {
            _LCD_PolyCrossings(&r, pt, n, row);
            _LCD_PolyInside(&r);
        }
        if (r.ns > 0) _LCD_SpanUnion(r.lo, r.hi, r.ns, row, ink);
    }
    _LCD_BatchEnd();
}

static void _LCD_Polygon(const LCD_Point *pt, uint8_t n, uint8_t ink, LCD_PolyMode mode) {
    _LCD_PolygonCut(pt, n, ink, mode, NULL);
}

/* ============================================================================
 * 2. 圖形與圖片 (立即畫)
 * ============================================================================
 */
void LCD_Pixel_Draw(int16_t x, int16_t y) {
    _LCD_BatchBegin();
    _LCD_PlotInk(x, y, g_lcd_pen.ink);
    _LCD_BatchEnd();
}

// v / d 四捨五入 (d > 0；正負對稱，圖形左右上下對稱)；d 是常數時 inline 後編譯器直接換成移位
static inline int32_t _LCD_DivRound(int32_t v, int32_t d) {
    return (v + (v >= 0 ? d / 2 : -(d / 2))) / d;
}

// 頂點座標放得進 int16 (LCD_Point)：放不進的形狀整個不畫 (轉成 int16 會繞回另一邊，畫出橫跨螢幕的亂線)
static bool _LCD_Fits16(int32_t v) {
    return v >= INT16_MIN && v <= INT16_MAX;
}

/* --- 畫筆的翻面 + 放大 + 旋轉套在頂點上 (線、三角形、多邊形、折線：繞第一點；先翻再轉，同圖片) ---
 * 相對軸的位移先鏡射 (左右翻 dx 變號、上下翻 dy 變號)、乘上倍率，再順時針轉；四捨五入，正負對稱 (90 度倍數逐點精準) */
typedef struct {
    int16_t cos, sin;               // 旋轉角 x UTILS_TRIG_ONE
    int8_t  fx, fy;                 // 翻面：-1 = 鏡射
    uint8_t scale;                  // 放大倍率 (繞軸放大，線寬不變)
    bool    on;                     // 有翻面、旋轉或放大 (沒有 = 照原樣)
} LCD_Xform;

#define LCD_XFORM_FAR   (1L << 19)  // 放大後位移超過這個：轉完一定超出 int16 (乘 1024 也不溢位)

static void _LCD_XformSet(LCD_Xform *t) {
    t->cos = Utils_Cos1024(g_lcd_pen.rotate);
    t->sin = Utils_Sin1024(g_lcd_pen.rotate);
    t->fx  = (int8_t)((g_lcd_pen.flip & LCD_FLIP_H) ? -1 : 1);
    t->fy  = (int8_t)((g_lcd_pen.flip & LCD_FLIP_V) ? -1 : 1);
    t->scale = g_lcd_pen.scale;
    t->on  = g_lcd_pen.rotate != 0 || g_lcd_pen.flip != LCD_FLIP_NONE || g_lcd_pen.scale != 1;
}

// (x, y) 繞軸 (px, py) 翻面 + 旋轉；結果超出 int16 回傳 false (整個形狀不畫，同其他算頂點的圖形)
static bool _LCD_XformPoint(const LCD_Xform *t, int32_t px, int32_t py, int32_t x, int32_t y, LCD_Point *out) {
    if (t->on) {
        const int32_t dx = (x - px) * t->fx * t->scale, dy = (y - py) * t->fy * t->scale;   // |d| < 2^25
        if (dx > LCD_XFORM_FAR || dx < -LCD_XFORM_FAR || dy > LCD_XFORM_FAR || dy < -LCD_XFORM_FAR) return false;
        x = px + _LCD_DivRound(dx * t->cos - dy * t->sin, UTILS_TRIG_ONE);
        y = py + _LCD_DivRound(dx * t->sin + dy * t->cos, UTILS_TRIG_ONE);
    }
    if (!_LCD_Fits16(x) || !_LCD_Fits16(y)) return false;
    out->x = (int16_t)x;
    out->y = (int16_t)y;
    return true;
}

/* 頂點陣列平移 (dx, dy) 再套畫筆 (繞平移後的第一點)，填進 out[] (n <= LCD_POLYGON_MAX)；超出 int16 回傳 false
 * 畫與外接矩形共用，兩邊的點一定相同 */
static bool _LCD_PenPoints(const LCD_Point *pts, uint8_t n, int16_t dx, int16_t dy, LCD_Point *out) {
    const int32_t px = (int32_t)pts[0].x + dx, py = (int32_t)pts[0].y + dy;
    LCD_Xform t;
    uint8_t   i;

    _LCD_XformSet(&t);
    for (i = 0; i < n; i++) {
        if (!_LCD_XformPoint(&t, px, py, (int32_t)pts[i].x + dx, (int32_t)pts[i].y + dy, &out[i])) return false;
    }
    return true;
}

static bool _LCD_PathOn(void);
static void _LCD_PathShape(const LCD_Point *pt, uint8_t n, bool closed);

void LCD_Line_Draw(int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    const LCD_Point ends[2] = { { x0, y0 }, { x1, y1 } };
    LCD_Point pt[2];

    if (!_LCD_PenPoints(ends, 2, 0, 0, pt)) return;                     // 繞起點翻面、旋轉
    if (_LCD_PathOn()) _LCD_PathShape(pt, 2, false);                    // 物件顯示比例 PATH：從起點畫到長度用完
    else               _LCD_Line(pt[0].x, pt[0].y, pt[1].x, pt[1].y, g_lcd_pen.ink);
}

// 從 (x, y) 往 deg 方向 len 遠的點 (四捨五入到最近的點)；超出 int16 時 *ok 設成 false
static LCD_Point _LCD_Polar(int16_t x, int16_t y, int16_t deg, int16_t len, bool *ok) {
    const int32_t px = x + _LCD_DivRound((int32_t)len * Utils_Cos1024(deg), UTILS_TRIG_ONE);   // sin、cos 放大 UTILS_TRIG_ONE 倍，縮回來
    const int32_t py = y + _LCD_DivRound((int32_t)len * Utils_Sin1024(deg), UTILS_TRIG_ONE);
    LCD_Point p;

    if (!_LCD_Fits16(px) || !_LCD_Fits16(py)) *ok = false;
    p.x = (int16_t)px;
    p.y = (int16_t)py;
    return p;
}

void LCD_Line_DrawAngle(int16_t x, int16_t y, int16_t deg, int16_t len) {
    LCD_Point end;
    bool ok = true;

    if (!_LCD_PenLen(&len) || len < 0) return;
    end = _LCD_Polar(x, y, _LCD_PenAngle(deg), len, &ok);          // 跟著畫筆翻面、旋轉 (繞起點)
    if (ok) _LCD_Line(x, y, end.x, end.y, g_lcd_pen.ink);
}

bool LCD_Pixel_Get(int16_t x, int16_t y) {
    if (x < 0 || x >= LCD_WIDTH || y < 0 || y >= LCD_HEIGHT) return false;
    return ((g_lcd_tv[x + (y / LCD_PAGE_ROWS) * LCD_WIDTH] >> (y % LCD_PAGE_ROWS)) & 1u) != 0;
}

void LCD_Circle_Draw(int16_t x, int16_t y, int16_t r) {
    _LCD_Circle(x, y, r, g_lcd_pen.ink, false);
}

void LCD_Circle_Fill(int16_t x, int16_t y, int16_t r) {
    _LCD_Circle(x, y, r, g_lcd_pen.ink, true);
}

void LCD_Arc_Draw(int16_t x, int16_t y, int16_t r, int16_t start, int16_t end) {
    _LCD_Arc(x, y, r, start, end, g_lcd_pen.ink, false);
}

void LCD_Arc_Fill(int16_t x, int16_t y, int16_t r, int16_t start, int16_t end) {
    _LCD_Arc(x, y, r, start, end, g_lcd_pen.ink, true);
}

void LCD_Ellipse_Draw(int16_t x, int16_t y, int16_t rx, int16_t ry) {
    _LCD_Ellipse(x, y, rx, ry, g_lcd_pen.ink, false);
}

void LCD_Ellipse_Fill(int16_t x, int16_t y, int16_t rx, int16_t ry) {
    _LCD_Ellipse(x, y, rx, ry, g_lcd_pen.ink, true);
}

void LCD_Triangle_Draw(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2) {
    const LCD_Point pt[3] = { { x0, y0 }, { x1, y1 }, { x2, y2 } };
    _LCD_PolygonAt(pt, 3, 0, 0, false);
}

void LCD_Triangle_Fill(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2) {
    const LCD_Point pt[3] = { { x0, y0 }, { x1, y1 }, { x2, y2 } };
    _LCD_PolygonAt(pt, 3, 0, 0, true);
}

void LCD_Polygon_Draw(const LCD_Point *pts, uint8_t n) {
    _LCD_PolygonAt(pts, n, 0, 0, false);
}

void LCD_Polygon_Fill(const LCD_Point *pts, uint8_t n) {
    _LCD_PolygonAt(pts, n, 0, 0, true);
}

static int32_t _LCD_Abs32(int32_t v) {
    return (v < 0) ? -v : v;
}

/* 折線路徑 (折線、螺旋共用)：點一個一個加進來，每 LCD_POLYGON_MAX 點交給多邊形畫一段 (段內取聯集)
 * 相鄰兩段共用接點：INVERT 時接點兩段各反轉一次 → 補一次；和上一點相同的點略過 (須在批次內使用) */
typedef struct {
    LCD_Point pt[LCD_POLYGON_MAX];
    uint8_t   n;
    bool      joint;                // 已經畫過一段 (pt[0] 是和上一段共用的接點)
    int32_t   cut;                  // >= 0：最後一點是被長度截斷的那條邊的原終點，只畫到離起點 cut 步 (-1 = 沒有)
} LCD_Path;

static void _LCD_PathInit(LCD_Path *p) {
    p->n = 0;
    p->joint = false;
    p->cut = -1;
}

// 截短的邊 k (a → b，只留前段 len 步)；k = -1 = 沒有
static void _LCD_PathCutSet(LCD_PolyCut *c, int8_t k, LCD_Point a, LCD_Point b, int32_t len) {
    c->k = k;
    c->xmajor = _LCD_Abs32((int32_t)b.x - a.x) >= _LCD_Abs32((int32_t)b.y - a.y);
    c->ax = a.x;
    c->ay = a.y;
    c->len = len;
}

/* 線 a → b 的前段：和整條線逐點相同 (同一個 Bresenham)，只留主軸 (變化大的那一軸) 離 a 不超過 len 的點
 * 長度限制截在邊的中間時用：重新算一條 a 到截點的短線斜率不同，會在完整的邊旁邊多出點
 * 不內聯：不佔 _LCD_PathFlush 的堆疊 (它還要往下呼叫多邊形) */
__attribute__((noinline)) static void _LCD_LinePrefix(LCD_Point a, LCD_Point b, int32_t len, uint8_t ink) {
    const bool xmajor = _LCD_Abs32((int32_t)b.x - a.x) >= _LCD_Abs32((int32_t)b.y - a.y);
    LCD_Edge   e;

    _LCD_EdgeInit(&e, a.x, a.y, b.x, b.y);
    for (; !e.done; _LCD_EdgeStep(&e)) {
        if (_LCD_Abs32(xmajor ? (int32_t)e.x - a.x : (int32_t)e.y - a.y) <= len) _LCD_PlotInk(e.x, e.y, ink);
    }
}

LCD_PathBudget g_lcd_path = { LCD_PATH_ALL, 0 };

static void _LCD_PathFlush(LCD_Path *p) {
    uint8_t k;

    if (g_lcd_path.mode == LCD_PATH_MEASURE) {
        // 只量長度：不畫
    } else if (g_lcd_pen.ink != LCD_INK_INVERT) {                       // 黑 / 白：重畫同一點沒差，逐段畫線最快
        if (p->n == 1) _LCD_PlotInk(p->pt[0].x, p->pt[0].y, g_lcd_pen.ink);
        for (k = 1; k < p->n; k++) {
            if (k == p->n - 1 && p->cut >= 0) _LCD_LinePrefix(p->pt[k - 1], p->pt[k], p->cut, g_lcd_pen.ink);
            else _LCD_Line(p->pt[k - 1].x, p->pt[k - 1].y, p->pt[k].x, p->pt[k].y, g_lcd_pen.ink);
        }
    } else {
        LCD_PolyCut c;
        _LCD_PathCutSet(&c, (int8_t)((p->cut >= 0 && p->n > 1) ? p->n - 2 : -1), p->pt[(p->n > 1) ? p->n - 2 : 0], p->pt[p->n - 1], p->cut);
        _LCD_PolygonCut(p->pt, p->n, g_lcd_pen.ink, LCD_POLY_OPEN, &c);
        if (p->joint) _LCD_PlotInk(p->pt[0].x, p->pt[0].y, g_lcd_pen.ink);
    }
    p->joint = true;
    p->pt[0] = p->pt[p->n - 1];
    p->n = 1;
}

/* 長度限制 (g_lcd_path)：MEASURE 累加這段長度；LIMIT 用完後的點不加，跨過的那段截短到剛好用完
 * (留原終點、記下 cut，畫的時候只畫那條邊的前段，和完整的邊逐點相同；之後的點都不加) */
static void _LCD_PathAdd(LCD_Path *p, LCD_Point q) {
    if (p->n > 0 && p->pt[p->n - 1].x == q.x && p->pt[p->n - 1].y == q.y) return;
    if (g_lcd_path.mode != LCD_PATH_ALL && p->n > 0) {
        const LCD_Point a = p->pt[p->n - 1];
        const int32_t dx = (int32_t)q.x - a.x, dy = (int32_t)q.y - a.y;
        const int32_t len = (_LCD_Abs32(dx) > _LCD_Abs32(dy)) ? _LCD_Abs32(dx) : _LCD_Abs32(dy);
        if (g_lcd_path.mode == LCD_PATH_MEASURE) {
            g_lcd_path.len += len;
        } else if (g_lcd_path.len <= 0) {
            return;
        } else if (len > g_lcd_path.len) {
            p->cut = g_lcd_path.len;
            g_lcd_path.len = 0;
        } else {
            g_lcd_path.len -= len;
        }
    }
    p->pt[p->n++] = q;
    if (p->n == LCD_POLYGON_MAX) _LCD_PathFlush(p);
}

static void _LCD_PathEnd(LCD_Path *p) {
    if (p->n > 1 || (p->n == 1 && !p->joint)) _LCD_PathFlush(p);  // 剩一點且畫過 = 最後一段的終點，已經畫了
}

// 物件顯示比例 PATH 正在量長度或限制長度 (外框改成沿邊依序畫，見 _LCD_PathShape)
static bool _LCD_PathOn(void) {
    return g_lcd_path.mode != LCD_PATH_ALL;
}

/* 頂點路徑：顯示比例 PATH 時線、三角形、多邊形、矩形、正多邊形、星形的外框改走這裡 (從第一點沿著邊畫到長度用完；
 * 比例 100% 不走這裡，照原本的畫法)。closed = 最後連回第一點 (2 點以下不連，免得來回走兩次)
 * 封閉、超過一段 (LCD_POLYGON_MAX 點) 且走回第一點時，INVERT 墨色的第一點在第一段和最後一段各反轉一次 → 補一次 */
static void _LCD_PathShape(const LCD_Point *pt, uint8_t n, bool closed) {
    LCD_Path path;
    uint8_t  i;
    bool     twice = false;

    _LCD_PathInit(&path);
    _LCD_BatchBegin();
    for (i = 0; i < n; i++) _LCD_PathAdd(&path, pt[i]);
    if (closed && n > 2) {
        const bool drawn = path.joint;                                  // 第一點所在的那一段已經畫了
        _LCD_PathAdd(&path, pt[0]);
        twice = drawn && path.cut < 0 && path.pt[path.n - 1].x == pt[0].x && path.pt[path.n - 1].y == pt[0].y;
    }
    _LCD_PathEnd(&path);
    if (twice && g_lcd_path.mode == LCD_PATH_LIMIT && g_lcd_pen.ink == LCD_INK_INVERT) _LCD_PlotInk(pt[0].x, pt[0].y, g_lcd_pen.ink);
    _LCD_BatchEnd();
}

// 頂點類形狀 (三角形、多邊形、正多邊形、星形)：外框在顯示比例 PATH 時沿邊畫，其他照多邊形畫
static void _LCD_PolyShape(const LCD_Point *pt, uint8_t n, LCD_PolyMode mode) {
    if (mode == LCD_POLY_OUTLINE && _LCD_PathOn()) _LCD_PathShape(pt, n, true);
    else                                           _LCD_Polygon(pt, n, g_lcd_pen.ink, mode);
}

// 折線整個平移 (dx, dy) 再套畫筆翻面、旋轉 (繞第一點) 再畫 (立即畫 0, 0；折線物件 = 物件位置減建立時的第一點)
void _LCD_PolylineAt(const LCD_Point *pts, uint8_t n, int16_t dx, int16_t dy) {
    LCD_Xform t;
    LCD_Path  path;
    LCD_Point q;
    int32_t   px, py;
    uint8_t   i;

    if (pts == NULL || n == 0) return;
    _LCD_XformSet(&t);
    px = (int32_t)pts[0].x + dx;
    py = (int32_t)pts[0].y + dy;
    for (i = 0; i < n; i++) {                                           // 超出 int16：整條不畫
        if (!_LCD_XformPoint(&t, px, py, (int32_t)pts[i].x + dx, (int32_t)pts[i].y + dy, &q)) return;
    }
    _LCD_PathInit(&path);
    _LCD_BatchBegin();
    for (i = 0; i < n; i++) {
        (void)_LCD_XformPoint(&t, px, py, (int32_t)pts[i].x + dx, (int32_t)pts[i].y + dy, &q);
        _LCD_PathAdd(&path, q);
    }
    _LCD_PathEnd(&path);
    _LCD_BatchEnd();
}

void LCD_Polyline_Draw(const LCD_Point *pts, uint8_t n) {
    _LCD_PolylineAt(pts, n, 0, 0);
}

// 多邊形 / 三角形整個平移 (dx, dy) 再套畫筆翻面、旋轉 (繞第一點) 再畫 (物件：頂點陣列是程式的，畫的時候才加位移)
void _LCD_PolygonAt(const LCD_Point *pts, uint8_t n, int16_t dx, int16_t dy, bool fill) {
    LCD_Point pt[LCD_POLYGON_MAX];

    if (pts == NULL || n == 0 || n > LCD_POLYGON_MAX) return;
    if (_LCD_PenPoints(pts, n, dx, dy, pt)) _LCD_PolyShape(pt, n, fill ? LCD_POLY_FILL : LCD_POLY_OUTLINE);
}

/* --- 外接矩形 (物件用)：照畫的那一套公式算，不另外掃描像素 ---
 * 頂點類 (線、多邊形、正多邊形、星形、螺旋) 畫出來的點不會超出頂點範圍，頂點的最小 / 最大值就是外接矩形 */
typedef struct {
    int32_t x0, y0, x1, y1;         // 含兩端；x0 > x1 = 還沒有點
} LCD_Bounds;

static void _LCD_BoundsInit(LCD_Bounds *b) {
    b->x0 = INT32_MAX; b->y0 = INT32_MAX;
    b->x1 = INT32_MIN; b->y1 = INT32_MIN;
}

static void _LCD_BoundsAdd(LCD_Bounds *b, int32_t x, int32_t y) {
    if (x < b->x0) b->x0 = x;
    if (x > b->x1) b->x1 = x;
    if (y < b->y0) b->y0 = y;
    if (y > b->y1) b->y1 = y;
}

static LCD_Rect _LCD_BoundsRect(const LCD_Bounds *b) {
    LCD_Rect r = { 0, 0, 0, 0 };

    if (b->x0 > b->x1 || b->y0 > b->y1) return r;
    return _LCD_RectOf(b->x0, b->y0, b->x1, b->y1);
}

// 含兩端的範圍換成 LCD_Rect：超出 int16 的部分夾掉 (超大的圓、橢圓仍蓋住整個螢幕)
LCD_Rect _LCD_RectOf(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    LCD_Rect r = { 0, 0, 0, 0 };

    if (x0 < INT16_MIN) x0 = INT16_MIN;
    if (y0 < INT16_MIN) y0 = INT16_MIN;
    if (x1 > INT16_MAX) x1 = INT16_MAX;
    if (y1 > INT16_MAX) y1 = INT16_MAX;
    if (x0 > x1 || y0 > y1) return r;
    if (x1 - x0 >= INT16_MAX) x1 = x0 + INT16_MAX - 1;                 // 寬高也要放得進 int16
    if (y1 - y0 >= INT16_MAX) y1 = y0 + INT16_MAX - 1;
    r.x = (int16_t)x0;
    r.y = (int16_t)y0;
    r.w = (int16_t)(x1 - x0 + 1);
    r.h = (int16_t)(y1 - y0 + 1);
    return r;
}

// 已算好的頂點的範圍 (正多邊形、星形)
static LCD_Rect _LCD_VertsRect(const LCD_Point *pt, uint8_t n) {
    LCD_Bounds b;
    uint8_t    i;

    _LCD_BoundsInit(&b);
    for (i = 0; i < n; i++) _LCD_BoundsAdd(&b, pt[i].x, pt[i].y);
    return _LCD_BoundsRect(&b);
}

// 線、三角形、多邊形、折線：平移 (dx, dy) 再套畫筆 (繞第一點) 後頂點的範圍 (同 _LCD_PolygonAt / _LCD_PolylineAt)
LCD_Rect _LCD_PointsRect(const LCD_Point *pts, uint8_t n, int16_t dx, int16_t dy) {
    LCD_Bounds b;
    LCD_Xform  t;
    LCD_Point  q;
    uint8_t    i;

    _LCD_BoundsInit(&b);
    if (pts != NULL && n > 0) {
        _LCD_XformSet(&t);
        for (i = 0; i < n; i++) {
            if (!_LCD_XformPoint(&t, (int32_t)pts[0].x + dx, (int32_t)pts[0].y + dy,
                                 (int32_t)pts[i].x + dx, (int32_t)pts[i].y + dy, &q)) { _LCD_BoundsInit(&b); break; }   // 同畫的規則：超出 int16 不畫
            _LCD_BoundsAdd(&b, q.x, q.y);
        }
    }
    return _LCD_BoundsRect(&b);
}

/* 轉了的凸形 (橢圓、矩形、圓角矩形)：外框取一圈頂點 0 ~ n - 1 (最後一點連回第 0 點)，相鄰兩點的邊和 Line 逐點相同
 * 不直接連線：從最上點分成左右兩條鏈 (各自上下單調)，逐列記下每條鏈在這一列的那一段，最後一列一列畫：
 *   空心 = 兩段的聯集 (重疊只畫一次，INVERT 不會自己抵消)；實心 = 最左到最右 (凸形)，所以一定包含空心的每一點
 * 畫出來的點不會超出頂點範圍，外接矩形照頂點算
 *   橢圓 (畫筆旋轉不是 90 的倍數，且 rx != ry)：直立橢圓上每隔 step 度取一點 (x = rx cos t、y = ry sin t)，
 *     繞圓心順時針轉 θ (x' = x cos θ - y sin θ、y' = x sin θ + y cos θ，畫面 y 朝下)；一個半徑是 0 = 轉過去的一條線
 *   矩形 / 圓角矩形 (畫筆旋轉不是 90 的倍數)：四個角的圓心 (圓角 0 = 角落像素本身) 各取一段 90 度圓弧，繞錨點轉；
 *     旋轉軸與圖片旋轉相同 (_LCD_RotMapSet)，實心矩形和全黑圖片轉過去只差在邊上 */
#define LCD_RING_ARC_DEG   114      // 2 像素弧長換成角度的分子：2 x 180 / π ≈ 114 (步長 = 114 / 半徑 度)
#define LCD_RING_STEP_MAX  30       // 最大角度步長 (很小的橢圓 / 圓角)
#define LCD_RING_NONE      0xFFu    // 這一列沒有這條鏈的點
#define LCD_QUARTER_TURN   (LCD_HALF_TURN / 2)

typedef struct {
    int16_t cos, sin;               // 旋轉角 x UTILS_TRIG_ONE
    int16_t step;                   // 取點的角度步長 (度)
    int16_t n;                      // 頂點數
    bool    box;                    // true = 矩形 / 圓角矩形、false = 橢圓
    int16_t xc, yc, rx, ry;         // 橢圓：圓心、半徑
    int16_t m, r;                   // 方框：每個角幾點、圓角半徑
    int32_t ax[2], ay[2];           // 方框：角圓心相對原圖旋轉軸 (2 倍)，[0] = 左 / 上、[1] = 右 / 下
    int32_t px2, py2;               // 方框：畫面旋轉軸 (2 倍)
} LCD_Ring;

// 一列裡兩條鏈各一段：x 夾到螢幕外一格 (-1 ~ LCD_WIDTH) 再 +1 存成 uint8 (裁切框在螢幕內，夾掉的點本來就不畫)
typedef struct {
    uint8_t lo[2], hi[2];           // [鏈] 這一段最左 / 最右；lo = LCD_RING_NONE = 沒有
} LCD_RingRow;

// 圓弧取點的角度步長：弧長約 2 像素一點
static int16_t _LCD_RingStep(int32_t r) {
    int32_t step = (r > 0) ? LCD_RING_ARC_DEG / r : LCD_RING_STEP_MAX;

    if (step < 1) step = 1;
    if (step > LCD_RING_STEP_MAX) step = LCD_RING_STEP_MAX;
    return (int16_t)step;
}

// 畫筆旋轉後橢圓要不要走轉了的畫法 (0 / 180 度不用；90 / 270 度只是 rx、ry 對調，見 _LCD_Ellipse)
static bool _LCD_OvalTurned(int16_t rx, int16_t ry) {
    return (g_lcd_pen.rotate % LCD_HALF_TURN) != 0 && !_LCD_OvalQuarter() && rx != ry;
}

// 橢圓取點參數；轉過去的外框可能超出 int16 時回傳 false (整個不畫，同其他算頂點的圖形)
static bool _LCD_RingOval(LCD_Ring *o, int16_t xc, int16_t yc, int16_t rx, int16_t ry) {
    const int32_t r = (rx > ry) ? rx : ry;

    if (!_LCD_Fits16((int32_t)xc - r) || !_LCD_Fits16((int32_t)xc + r) ||
        !_LCD_Fits16((int32_t)yc - r) || !_LCD_Fits16((int32_t)yc + r)) return false;
    o->box = false;
    o->xc = xc; o->yc = yc; o->rx = rx; o->ry = ry;
    o->cos  = Utils_Cos1024(g_lcd_pen.rotate);
    o->sin  = Utils_Sin1024(g_lcd_pen.rotate);
    o->step = _LCD_RingStep(r);
    if (rx == 0 || ry == 0) o->step = LCD_HALF_TURN;            // 一條線：只取兩端
    o->n = (int16_t)((LCD_FULL_TURN + o->step - 1) / o->step);
    return true;
}

/* 方框取點參數：錨點 (x, y)、w x h (> 0)、圓角 r (>= 0，超過短邊一半自動縮小，同 _LCD_RoundRect)
 * 原圖座標以像素中心為整數 (2 倍)：旋轉軸 = (欄 x w - 1, 列 x h - 1)，同 _LCD_RotMapSet；超出 int16 回傳 false */
static bool _LCD_RingBox(LCD_Ring *o, int16_t x, int16_t y, int16_t w, int16_t h, int16_t r) {
    const int32_t col = g_lcd_pen.anchor % 3, row = g_lcd_pen.anchor / 3;
    const int32_t reach = (int32_t)w + h;                       // 轉到任何角度都不會離錨點更遠
    LCD_RotMap    m;

    if (!_LCD_Fits16((int32_t)x - reach) || !_LCD_Fits16((int32_t)x + reach) ||
        !_LCD_Fits16((int32_t)y - reach) || !_LCD_Fits16((int32_t)y + reach)) return false;
    if (r > (w - 1) / 2) r = (int16_t)((w - 1) / 2);
    if (r > (h - 1) / 2) r = (int16_t)((h - 1) / 2);
    _LCD_RotMapSet(&m, x, y, g_lcd_pen.anchor, w, h, g_lcd_pen.rotate, 1);
    o->box = true;
    o->cos = (int16_t)m.c;
    o->sin = (int16_t)m.s;
    o->px2 = m.px2;
    o->py2 = m.py2;
    o->r   = r;
    o->ax[0] = 2 * (int32_t)r - (col * w - 1);
    o->ax[1] = 2 * ((int32_t)w - 1 - r) - (col * w - 1);
    o->ay[0] = 2 * (int32_t)r - (row * h - 1);
    o->ay[1] = 2 * ((int32_t)h - 1 - r) - (row * h - 1);
    o->step = _LCD_RingStep(r);
    o->m = (int16_t)((r == 0) ? 1 : (LCD_QUARTER_TURN + o->step - 1) / o->step + 1);   // 每個角含兩端
    o->n = (int16_t)(4 * o->m);
    return true;
}

// a / d 往負無限大取整 (d > 0)
static int64_t _LCD_FloorDiv64(int64_t a, int64_t d) {
    const int64_t q = a / d;
    return (a % d < 0) ? q - 1 : q;
}

/* 方框第 k 個頂點：角 q = k / m (0 右下、1 左下、2 左上、3 右上，順時針)，角內第 j 點的角度 t = 90q + j x step (到 90q + 90 為止)
 * 原圖點 (2 倍、x UTILS_TRIG_ONE) 轉過去加上畫面旋轉軸，取最近的像素 */
static LCD_Point _LCD_RingBoxVertex(const LCD_Ring *o, int16_t k) {
    const int64_t one = (int64_t)UTILS_TRIG_ONE * UTILS_TRIG_ONE;
    const int16_t q = (int16_t)(k / o->m), j = (int16_t)(k % o->m);
    const int16_t t = (int16_t)(q * LCD_QUARTER_TURN + ((j * o->step < LCD_QUARTER_TURN) ? j * o->step : LCD_QUARTER_TURN));
    const int64_t sx = (int64_t)o->ax[(q == 1 || q == 2) ? 0 : 1] * UTILS_TRIG_ONE + 2 * (int64_t)o->r * Utils_Cos1024(t);
    const int64_t sy = (int64_t)o->ay[(q >= 2) ? 0 : 1] * UTILS_TRIG_ONE + 2 * (int64_t)o->r * Utils_Sin1024(t);
    LCD_Point p;

    p.x = (int16_t)_LCD_FloorDiv64((int64_t)o->px2 * one + sx * o->cos - sy * o->sin + one, 2 * one);
    p.y = (int16_t)_LCD_FloorDiv64((int64_t)o->py2 * one + sx * o->sin + sy * o->cos + one, 2 * one);
    return p;
}

// 第 k 個頂點 (k 取 n 的餘數)
static LCD_Point _LCD_RingVertex(const LCD_Ring *o, int16_t k) {
    const int64_t one = (int64_t)UTILS_TRIG_ONE * UTILS_TRIG_ONE;
    int16_t   t;
    int64_t   ex, ey, X, Y;
    LCD_Point p;

    k = (int16_t)(k % o->n);
    if (o->box) return _LCD_RingBoxVertex(o, k);
    // 橢圓：t = 0 在直立橢圓的右端，往下為正；一條線時取兩端；四捨五入，正負對稱
    t  = (int16_t)(k * o->step + ((o->rx == 0) ? LCD_QUARTER_TURN : 0));
    ex = (int64_t)o->rx * Utils_Cos1024(t);
    ey = (int64_t)o->ry * Utils_Sin1024(t);
    X  = ex * o->cos - ey * o->sin;
    Y  = ex * o->sin + ey * o->cos;
    p.x = (int16_t)(o->xc + (X + (X >= 0 ? one / 2 : -(one / 2))) / one);
    p.y = (int16_t)(o->yc + (Y + (Y >= 0 ? one / 2 : -(one / 2))) / one);
    return p;
}

// 鏈 c：頂點 from 走到 to (往後，取餘數) 的每條邊，逐點併入那一列的段 (只記裁切框內的列)
static void _LCD_RingChain(const LCD_Ring *o, LCD_RingRow rows[], uint8_t c, int16_t from, int16_t to) {
    LCD_Point a = _LCD_RingVertex(o, from), b;
    LCD_Edge  e;
    int16_t   k;
    uint8_t   ux;

    for (k = from; k != to; ) {
        k = (int16_t)((k + 1) % o->n);
        b = _LCD_RingVertex(o, k);
        _LCD_EdgeInit(&e, a.x, a.y, b.x, b.y);
        for (; !e.done; _LCD_EdgeStep(&e)) {
            if (e.y < g_lcd_clip.y0 || e.y > g_lcd_clip.y1) continue;
            ux = (uint8_t)(((e.x < -1) ? -1 : (e.x > LCD_WIDTH) ? LCD_WIDTH : e.x) + 1);
            if (rows[e.y].lo[c] == LCD_RING_NONE) {
                rows[e.y].lo[c] = ux;
                rows[e.y].hi[c] = ux;
            } else {
                if (ux < rows[e.y].lo[c]) rows[e.y].lo[c] = ux;
                if (ux > rows[e.y].hi[c]) rows[e.y].hi[c] = ux;
            }
        }
        a = b;
    }
}

// 一列：空心畫兩段的聯集 (重疊或相鄰時合成一段)，實心畫最左到最右
static void _LCD_RingRowDraw(const LCD_RingRow *r, int32_t row, uint8_t ink, bool fill) {
    uint8_t l = 0, h = 1;                                       // l = 左邊那段的鏈

    if (r->lo[0] == LCD_RING_NONE && r->lo[1] == LCD_RING_NONE) return;
    if (r->lo[0] == LCD_RING_NONE || r->lo[1] == LCD_RING_NONE) {   // 只有一條鏈 (最上 / 最下的列)
        l = h = (r->lo[0] == LCD_RING_NONE) ? 1 : 0;
    } else if (r->lo[1] < r->lo[0]) {
        l = 1; h = 0;
    }
    if (fill || l == h || r->hi[l] + 1 >= r->lo[h]) {
        const uint8_t right = (r->hi[h] > r->hi[l]) ? r->hi[h] : r->hi[l];
        _LCD_HSpan((int32_t)r->lo[l] - 1, (int32_t)right - 1, row, ink);
        return;
    }
    _LCD_HSpan((int32_t)r->lo[l] - 1, (int32_t)r->hi[l] - 1, row, ink);
    _LCD_HSpan((int32_t)r->lo[h] - 1, (int32_t)r->hi[h] - 1, row, ink);
}

// 不內聯：逐列表只在轉了的凸形時才佔堆疊 (LCD_HEIGHT x 4 bytes)
__attribute__((noinline)) static void _LCD_RingDraw(const LCD_Ring *o, uint8_t ink, bool fill) {
    LCD_RingRow rows[LCD_HEIGHT];
    int16_t     k, top = 0, bottom = 0, y_top, y_bottom;
    int32_t     row;
    LCD_Point   p;

    y_top = y_bottom = _LCD_RingVertex(o, 0).y;
    for (k = 1; k < o->n; k++) {                                // 最上 / 最下的頂點 (同高取第一個)
        p = _LCD_RingVertex(o, k);
        if (p.y < y_top)    { top = k;    y_top = p.y; }
        if (p.y > y_bottom) { bottom = k; y_bottom = p.y; }
    }
    if (bottom == top) bottom = (int16_t)((top + o->n - 1) % o->n);   // 全部在同一列 (轉成水平的細線)：鏈 0 走一整圈
    memset(rows, LCD_RING_NONE, sizeof(rows));
    _LCD_RingChain(o, rows, 0, top, bottom);
    _LCD_RingChain(o, rows, 1, bottom, top);
    _LCD_BatchBegin();
    for (row = g_lcd_clip.y0; row <= g_lcd_clip.y1; row++) _LCD_RingRowDraw(&rows[row], row, ink, fill);
    _LCD_BatchEnd();
}

// 頂點的範圍 (= 畫出來的範圍)
static LCD_Rect _LCD_RingRect(const LCD_Ring *o) {
    LCD_Bounds b;
    int16_t    k;

    _LCD_BoundsInit(&b);
    for (k = 0; k < o->n; k++) {
        const LCD_Point p = _LCD_RingVertex(o, k);
        _LCD_BoundsAdd(&b, p.x, p.y);
    }
    return _LCD_BoundsRect(&b);
}

static void _LCD_OvalTurnedDraw(int16_t xc, int16_t yc, int16_t rx, int16_t ry, uint8_t ink, bool fill) {
    LCD_Ring o;

    if (_LCD_RingOval(&o, xc, yc, rx, ry)) _LCD_RingDraw(&o, ink, fill);
}

// 圓的外接矩形 (半徑跟著畫筆放大，同 _LCD_Circle；圓不轉不翻)；半徑 < 0 不畫：沒有矩形
LCD_Rect _LCD_CircleRect(int16_t x, int16_t y, int16_t r) {
    if (!_LCD_PenLen(&r) || r < 0) return (LCD_Rect){ 0, 0, 0, 0 };
    return _LCD_RectOf((int32_t)x - r, (int32_t)y - r, (int32_t)x + r, (int32_t)y + r);
}

LCD_Rect _LCD_EllipseRect(int16_t x, int16_t y, int16_t rx, int16_t ry) {
    LCD_Ring o;

    if (!_LCD_PenLen(&rx) || !_LCD_PenLen(&ry) || rx < 0 || ry < 0) return (LCD_Rect){ 0, 0, 0, 0 };
    if (!_LCD_OvalTurned(rx, ry)) {
        const bool swap = _LCD_OvalQuarter();
        const int32_t w = swap ? ry : rx, h = swap ? rx : ry;
        return _LCD_RectOf((int32_t)x - w, (int32_t)y - h, (int32_t)x + w, (int32_t)y + h);
    }
    return _LCD_RingOval(&o, x, y, rx, ry) ? _LCD_RingRect(&o) : (LCD_Rect){ 0, 0, 0, 0 };
}

/* --- 矩形 / 圓角矩形跟著畫筆旋轉 (繞錨點，同圖片)；翻面看不出來 (方框左右上下對稱) ---
 * 90 度的倍數：方框只是轉到別的位置 (和同尺寸圖片轉過去同一格)，照原本的畫法 (逐點精準)；其他角度走轉了的凸形 */
static bool _LCD_BoxTurned(void) {
    return g_lcd_pen.rotate % LCD_QUARTER_TURN != 0;
}

// 方框在畫面上的位置 (不轉或轉 90 度倍數時)：左上角與寬高
static LCD_Rect _LCD_BoxPlace(int16_t x, int16_t y, int16_t w, int16_t h) {
    const LCD_Image box = { w, h, NULL };
    LCD_Rect r;

    if (g_lcd_pen.rotate != 0) return _LCD_ImageRotRect(x, y, g_lcd_pen.anchor, &box, g_lcd_pen.rotate, 1);
    r.x = x; r.y = y; r.w = w; r.h = h;
    LCD_AnchorToTopLeft(&r.x, &r.y, w, h, (LCD_Anchor)g_lcd_pen.anchor);
    return r;
}

// 外框四邊不重疊 (上下邊含角、左右邊不含角)：INVERT 墨色時四個角不會被反轉兩次
static void _LCD_RectOutline(const LCD_Rect *b, uint8_t ink) {
    const int16_t x = b->x, y = b->y, w = b->w, h = b->h;

    _LCD_BatchBegin();
    _LCD_FillRect(x, y, w, 1, ink);
    if (h > 1) _LCD_FillRect(x, (int16_t)(y + h - 1), w, 1, ink);
    if (h > 2) {
        _LCD_FillRect(x, (int16_t)(y + 1), 1, (int16_t)(h - 2), ink);
        if (w > 1) _LCD_FillRect((int16_t)(x + w - 1), (int16_t)(y + 1), 1, (int16_t)(h - 2), ink);
    }
    _LCD_BatchEnd();
}

/* 轉了的方框 (不內聯：LCD_Ring 只在這裡佔堆疊，之後畫路徑時已經退掉)
 * corners == NULL：畫出來；否則只算四個角 (圓角 0；左上 → 右上 → 右下 → 左下，頂點 2、3、0、1)，不畫
 * 回傳 false = 放不進座標範圍 (不畫) */
__attribute__((noinline)) static bool _LCD_BoxRing(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, bool fill,
                                                   LCD_Point corners[4]) {
    LCD_Ring o;
    int16_t  k;

    if (!_LCD_RingBox(&o, x, y, w, h, r)) return false;
    if (corners == NULL) {
        _LCD_RingDraw(&o, g_lcd_pen.ink, fill);
        return true;
    }
    for (k = 0; k < 4; k++) corners[k] = _LCD_RingVertex(&o, (int16_t)(k + 2));
    return true;
}

/* round = false：矩形 (r 不用)
 * 矩形外框在顯示比例 PATH 時：從左上角順時針沿四邊畫 (左上 → 右上 → 右下 → 左下 → 左上) */
static void _LCD_Box(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, bool round, bool fill) {
    const uint8_t ink = g_lcd_pen.ink;
    LCD_Point c[4];
    LCD_Rect  b;
    bool      path;

    if (!round) r = 0;
    if (!_LCD_PenLen(&w) || !_LCD_PenLen(&h) || !_LCD_PenLen(&r) || w <= 0 || h <= 0 || r < 0) return;
    path = !round && !fill && _LCD_PathOn();
    if (_LCD_BoxTurned()) {
        if (_LCD_BoxRing(x, y, w, h, r, fill, path ? c : NULL) && path) _LCD_PathShape(c, 4, true);
        return;
    }
    b = _LCD_BoxPlace(x, y, w, h);
    if (path) {
        // 畫面上的四角 (左上、右上、右下、左下)；轉 90q 度後原本的左上角在第 q 個，從那裡開始 (同轉了的方框，起點不會跳)
        const LCD_Point s[4] = { { b.x, b.y }, { (int16_t)(b.x + b.w - 1), b.y },
                                 { (int16_t)(b.x + b.w - 1), (int16_t)(b.y + b.h - 1) }, { b.x, (int16_t)(b.y + b.h - 1) } };
        const uint8_t q = (uint8_t)(g_lcd_pen.rotate / LCD_QUARTER_TURN);
        uint8_t k;
        for (k = 0; k < 4; k++) c[k] = s[(k + q) % 4];
        _LCD_PathShape(c, 4, true);
    }
    else if (round) _LCD_RoundRect(b.x, b.y, b.w, b.h, r, ink, fill);
    else if (fill) _LCD_FillRect(b.x, b.y, b.w, b.h, ink);
    else           _LCD_RectOutline(&b, ink);
}

LCD_Rect _LCD_BoxRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r) {
    LCD_Ring o;

    if (!_LCD_PenLen(&w) || !_LCD_PenLen(&h) || !_LCD_PenLen(&r) || w <= 0 || h <= 0 || r < 0) return (LCD_Rect){ 0, 0, 0, 0 };
    if (!_LCD_BoxTurned()) return _LCD_BoxPlace(x, y, w, h);
    return _LCD_RingBox(&o, x, y, w, h, r) ? _LCD_RingRect(&o) : (LCD_Rect){ 0, 0, 0, 0 };
}

void LCD_Rect_Draw(int16_t x, int16_t y, int16_t w, int16_t h) {
    _LCD_Box(x, y, w, h, 0, false, false);
}

void LCD_Rect_Fill(int16_t x, int16_t y, int16_t w, int16_t h) {
    _LCD_Box(x, y, w, h, 0, false, true);
}

void LCD_RoundRect_Draw(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r) {
    _LCD_Box(x, y, w, h, r, true, false);
}

void LCD_RoundRect_Fill(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r) {
    _LCD_Box(x, y, w, h, r, true, true);
}

/* 阿基米德螺旋：r = spacing x 角度 / 360 (每圈往外 spacing)，從圓心往右 (0 度) 順時針往外，再加畫筆旋轉
 * 每步約走 LCD_SPIRAL_ARC 像素 (角度步長 = 弧長 / r，夾在 MIN ~ MAX 度)；最後一點剛好在 turns 圈 */
#define LCD_SPIRAL_ARC_DEG   172    // 3 像素弧長換成角度的分子：3 x 180 / π ≈ 172 (步長 = 172 / r 度)
#define LCD_SPIRAL_STEP_MIN  3      // 最小角度步長 (外圈)
#define LCD_SPIRAL_STEP_MAX  45     // 最大角度步長 (圓心附近)

#define LCD_SPIRAL_SUB       16     // 半徑算到 1/16 像素 (spacing <= LCD_WIDTH、turns <= 255 時 int32 不溢位)

static LCD_Point _LCD_SpiralPoint(int16_t x, int16_t y, int16_t spacing, int32_t deg) {
    const int32_t r = (spacing * deg * LCD_SPIRAL_SUB + LCD_HALF_TURN) / LCD_FULL_TURN;   // 半徑 (1/16 像素)
    const int16_t a = _LCD_PenAngle(deg);
    LCD_Point p;

    p.x = (int16_t)(x + _LCD_DivRound(r * Utils_Cos1024(a), LCD_SPIRAL_SUB * UTILS_TRIG_ONE));   // 1/16 像素 x sin、cos 縮回像素
    p.y = (int16_t)(y + _LCD_DivRound(r * Utils_Sin1024(a), LCD_SPIRAL_SUB * UTILS_TRIG_ONE));
    return p;
}

// 最外圈 (半徑 spacing x turns，再加四捨五入 1 點) 的座標放得進 int16 才畫 (畫與外接矩形共用)
static bool _LCD_SpiralFits(int16_t x, int16_t y, int16_t spacing, uint8_t turns) {
    const int32_t r = (int32_t)spacing * turns + 1;
    return _LCD_Fits16(x - r) && _LCD_Fits16(x + r) && _LCD_Fits16(y - r) && _LCD_Fits16(y + r);
}

// 下一點的角度 (畫與外接矩形共用，兩邊走過的點一定相同)
static int32_t _LCD_SpiralNext(int16_t spacing, int32_t deg, int32_t end) {
    const int32_t r = (int32_t)spacing * deg / LCD_FULL_TURN;
    int32_t step = (r > 0) ? LCD_SPIRAL_ARC_DEG / r : LCD_SPIRAL_STEP_MAX;

    if (step < LCD_SPIRAL_STEP_MIN) step = LCD_SPIRAL_STEP_MIN;
    if (step > LCD_SPIRAL_STEP_MAX) step = LCD_SPIRAL_STEP_MAX;
    deg += step;
    return (deg > end) ? end : deg;
}

void LCD_Spiral_Draw(int16_t x, int16_t y, int16_t spacing, uint8_t turns) {
    const int32_t end = (int32_t)turns * LCD_FULL_TURN;
    LCD_Path path;
    int32_t  deg = 0;

    if (!_LCD_PenLen(&spacing) || spacing <= 0 || spacing > LCD_WIDTH || turns == 0 || !_LCD_SpiralFits(x, y, spacing, turns)) return;
    _LCD_PathInit(&path);
    _LCD_BatchBegin();
    while (1) {
        _LCD_PathAdd(&path, _LCD_SpiralPoint(x, y, spacing, deg));
        if (deg >= end) break;
        deg = _LCD_SpiralNext(spacing, deg, end);
    }
    _LCD_PathEnd(&path);
    _LCD_BatchEnd();
}

// 螺旋的外接矩形：走一遍同樣的點 (每一段都是直線，點的範圍就是畫出來的範圍)
LCD_Rect _LCD_SpiralRect(int16_t x, int16_t y, int16_t spacing, uint8_t turns) {
    const int32_t end = (int32_t)turns * LCD_FULL_TURN;
    LCD_Bounds b;
    LCD_Point  p;
    int32_t    deg = 0;

    _LCD_BoundsInit(&b);
    if (_LCD_PenLen(&spacing) && spacing > 0 && spacing <= LCD_WIDTH && turns != 0 && _LCD_SpiralFits(x, y, spacing, turns)) {
        while (1) {
            p = _LCD_SpiralPoint(x, y, spacing, deg);
            _LCD_BoundsAdd(&b, p.x, p.y);
            if (deg >= end) break;
            deg = _LCD_SpiralNext(spacing, deg, end);
        }
    }
    return _LCD_BoundsRect(&b);
}

/* 玫瑰線：ρ = r x cos(k θ)，k = m / n (先約分)，圓心 (x, y)，再加畫筆旋轉
 * 參數 u (1/16 度)：θ = n x u、k θ = m x u，兩個角度都是 u 的整數倍，不用除法
 * 約分後 m x n 為奇數時 u 走 0 ~ 180 度閉合 (θ 走 n x 180 度)，否則 0 ~ 360 度
 * ρ 為負時點落在反方向 (cos 直接帶負號)，花瓣自然補齊 */
#define LCD_ROSE_SUB        16      // u 的單位：1/16 度 (整數度太粗：n = 9 時 θ 每步跳 9 度)
#define LCD_ROSE_STEP_NUM   1833    // 每步約 2 像素：u 步長 = 2 x 180 x 16 / (π x r x (m + n))
#define LCD_ROSE_STEP_MAX   (15 * LCD_ROSE_SUB)   // 最大步長 15 度 (r 很小時)
#define LCD_ROSE_TRIG_ROUND (UTILS_TRIG_ONE * UTILS_TRIG_ONE)   // ρ (x 1024) 乘 sin / cos (x 1024) 縮回像素

typedef struct {
    int16_t x, y, r;
    uint8_t m, n;
    int32_t end, step;              // u 的終點、步長 (1/16 度)
} LCD_Rose;

static uint8_t _LCD_Gcd(uint8_t a, uint8_t b) {
    while (b != 0) { const uint8_t t = (uint8_t)(a % b); a = b; b = t; }
    return a;
}

// 1/16 度的 sin / cos：整數度查表後線性內插 (a >= 0)
static int32_t _LCD_TrigSub(int32_t a, bool cosine) {
    const int16_t d0 = (int16_t)((a / LCD_ROSE_SUB) % LCD_FULL_TURN);
    const int16_t d1 = (int16_t)((d0 + 1) % LCD_FULL_TURN);
    const int32_t v0 = cosine ? Utils_Cos1024(d0) : Utils_Sin1024(d0);
    const int32_t v1 = cosine ? Utils_Cos1024(d1) : Utils_Sin1024(d1);
    return v0 + _LCD_DivRound((v1 - v0) * (a % LCD_ROSE_SUB), LCD_ROSE_SUB);
}

// 參數檢查 + 約分 + 算終點與步長 (畫與外接矩形共用)；不畫回傳 false
static bool _LCD_RoseSetup(LCD_Rose *s, int16_t x, int16_t y, int16_t r, uint8_t m, uint8_t n) {
    uint8_t g;

    if (!_LCD_PenLen(&r) || r < 0 || r > LCD_ROSE_R_MAX || m == 0 || n == 0 || m > LCD_ROSE_K_MAX || n > LCD_ROSE_K_MAX) return false;
    if (!_LCD_Fits16((int32_t)x - r - 1) || !_LCD_Fits16((int32_t)x + r + 1) ||
        !_LCD_Fits16((int32_t)y - r - 1) || !_LCD_Fits16((int32_t)y + r + 1)) return false;
    g = _LCD_Gcd(m, n);
    s->x = x; s->y = y; s->r = r;
    s->m = (uint8_t)(m / g);
    s->n = (uint8_t)(n / g);
    s->end  = (int32_t)(((s->m * s->n) % 2 != 0) ? LCD_HALF_TURN : LCD_FULL_TURN) * LCD_ROSE_SUB;
    s->step = (r > 0) ? LCD_ROSE_STEP_NUM / ((int32_t)r * (s->m + s->n)) : LCD_ROSE_STEP_MAX;
    if (s->step < 1) s->step = 1;
    if (s->step > LCD_ROSE_STEP_MAX) s->step = LCD_ROSE_STEP_MAX;
    return true;
}

static LCD_Point _LCD_RosePoint(const LCD_Rose *s, int32_t u) {
    const int32_t rho = (int32_t)s->r * _LCD_TrigSub((int32_t)s->m * u, true);                 // ρ x 1024
    const int32_t th  = _LCD_PenAngleSub((int32_t)s->n * u, LCD_ROSE_SUB);         // θ (1/16 度)
    LCD_Point p;

    p.x = (int16_t)(s->x + _LCD_DivRound(rho * _LCD_TrigSub(th, true),  LCD_ROSE_TRIG_ROUND));
    p.y = (int16_t)(s->y + _LCD_DivRound(rho * _LCD_TrigSub(th, false), LCD_ROSE_TRIG_ROUND));
    return p;
}

void LCD_Rose_Draw(int16_t x, int16_t y, int16_t r, uint8_t m, uint8_t n) {
    LCD_Rose s;
    LCD_Path path;
    int32_t  u;

    if (!_LCD_RoseSetup(&s, x, y, r, m, n)) return;
    _LCD_PathInit(&path);
    _LCD_BatchBegin();
    for (u = 0; u < s.end; u += s.step) _LCD_PathAdd(&path, _LCD_RosePoint(&s, u));
    _LCD_PathAdd(&path, _LCD_RosePoint(&s, s.end));   // 終點 = 起點，閉合
    _LCD_PathEnd(&path);
    _LCD_BatchEnd();
}

// 玫瑰線的外接矩形：走一遍同樣的點
LCD_Rect _LCD_RoseRect(int16_t x, int16_t y, int16_t r, uint8_t m, uint8_t n) {
    LCD_Rose   s;
    LCD_Bounds b;
    LCD_Point  p;
    int32_t    u;

    _LCD_BoundsInit(&b);
    if (_LCD_RoseSetup(&s, x, y, r, m, n)) {
        for (u = 0; u < s.end; u += s.step) {
            p = _LCD_RosePoint(&s, u);
            _LCD_BoundsAdd(&b, p.x, p.y);
        }
    }
    return _LCD_BoundsRect(&b);
}

/* 正多邊形：頂點在半徑 r 的圓上，底邊水平 (三角形尖朝上、四邊形是正的)，再加畫筆旋轉
 * 第 k 點角度 = 正下方 + (2k + 1) x 180 / sides (整數度四捨五入；7、9、11 邊誤差 < 0.5 度)；回傳套上畫筆後的角度 */
int16_t _LCD_NGonDeg(uint8_t sides, uint8_t k) {
    return _LCD_PenAngle(LCD_DEG_DOWN + ((2 * k + 1) * LCD_HALF_TURN + sides / 2) / sides);
}

static LCD_Point _LCD_NGonPoint(int16_t x, int16_t y, int16_t r, uint8_t sides, uint8_t k, bool *ok) {
    return _LCD_Polar(x, y, _LCD_NGonDeg(sides, k), r, ok);
}

// 正多邊形的頂點填進 pt[] (畫與外接矩形共用)；參數不合法或頂點超出 int16 回傳 false (不畫)
static bool _LCD_NGonPoints(int16_t x, int16_t y, int16_t r, uint8_t sides, LCD_Point *pt) {
    uint8_t k;
    bool    ok = true;

    if (!_LCD_PenLen(&r) || r < 0 || sides < LCD_NGON_MIN || sides > LCD_POLYGON_MAX) return false;
    for (k = 0; k < sides; k++) pt[k] = _LCD_NGonPoint(x, y, r, sides, k, &ok);
    return ok;
}

static void _LCD_NGon(int16_t x, int16_t y, int16_t r, uint8_t sides, LCD_PolyMode mode) {
    LCD_Point pt[LCD_POLYGON_MAX];

    if (_LCD_NGonPoints(x, y, r, sides, pt)) _LCD_PolyShape(pt, sides, mode);
}

// 正多邊形的外接矩形：頂點的範圍
LCD_Rect _LCD_NGonRect(int16_t x, int16_t y, int16_t r, uint8_t sides) {
    LCD_Point pt[LCD_POLYGON_MAX];

    return _LCD_NGonPoints(x, y, r, sides, pt) ? _LCD_VertsRect(pt, sides) : (LCD_Rect){ 0, 0, 0, 0 };
}

void LCD_NGon_Draw(int16_t x, int16_t y, int16_t r, uint8_t sides) {
    _LCD_NGon(x, y, r, sides, LCD_POLY_OUTLINE);
}

void LCD_NGon_Fill(int16_t x, int16_t y, int16_t r, uint8_t sides) {
    _LCD_NGon(x, y, r, sides, LCD_POLY_FILL);
}

/* 星形：2 x points 個頂點，外半徑 r (尖角) 與內半徑 r_inner (凹角) 交替，第一個尖角朝正上方，再加畫筆旋轉
 * 第 k 點角度 = 正上方 + k x 180 / points (points <= 6，都是整數度) */
static LCD_Point _LCD_StarPoint(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points, uint8_t k, bool *ok) {
    const int16_t deg = _LCD_PenAngle(LCD_DEG_UP + k * LCD_HALF_TURN / points);
    return _LCD_Polar(x, y, deg, (k % 2 == 0) ? r : r_inner, ok);
}

// 星形的 2 x points 個頂點填進 pt[] (畫與外接矩形共用)；參數不合法或頂點超出 int16 回傳 false (不畫)
static bool _LCD_StarPoints(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points, LCD_Point *pt) {
    uint8_t k;
    bool    ok = true;

    if (!_LCD_PenLen(&r) || !_LCD_PenLen(&r_inner) || r < 0 || r_inner < 0 || points < LCD_STAR_MIN || points > LCD_STAR_MAX) return false;
    for (k = 0; k < 2 * points; k++) pt[k] = _LCD_StarPoint(x, y, r, r_inner, points, k, &ok);
    return ok;
}

static void _LCD_Star(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points, LCD_PolyMode mode) {
    LCD_Point pt[LCD_POLYGON_MAX];

    if (_LCD_StarPoints(x, y, r, r_inner, points, pt)) _LCD_PolyShape(pt, (uint8_t)(2 * points), mode);
}

// 星形的外接矩形：頂點的範圍
LCD_Rect _LCD_StarRect(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points) {
    LCD_Point pt[LCD_POLYGON_MAX];

    return _LCD_StarPoints(x, y, r, r_inner, points, pt) ? _LCD_VertsRect(pt, (uint8_t)(2 * points))
                                                         : (LCD_Rect){ 0, 0, 0, 0 };
}

void LCD_Star_Draw(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points) {
    _LCD_Star(x, y, r, r_inner, points, LCD_POLY_OUTLINE);
}

void LCD_Star_Fill(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points) {
    _LCD_Star(x, y, r, r_inner, points, LCD_POLY_FILL);
}

/* --- 心形：兩個半徑 a 的圓 (圓心 (±a, 0)) + 下方的 V (45 度切線到尖端)，a = r / 2 ---
 * 心形內 = 在任一個圓內，或在 V 內：v >= 0、|u| - v <= a、|u| + v <= a (1 + √2)
 * 逐點判斷 (每個像素只判斷一次、只畫一次，INVERT 墨色不會抵消)；畫筆旋轉 = 把像素反轉回去再判斷
 * 單位：半像素 x LCD_HEART_SCALE (r 為奇數時圓心在半像素上；旋轉時有小數)；r <= LCD_HEART_R_MAX 時 int32 不溢位
 * (Cortex-M0 的 int64 乘法要呼叫函式庫，慢 5 倍以上)
 * 不旋轉 (最常見) 逐列直接解出範圍：圓 ||u| - a| <= √(界限 - v²)、V |u| <= min(a + v, 斜邊 - v)，一列一次開根號；
 * 旋轉才逐點判斷 (結果和逐點判斷完全相同：不旋轉時 u、v 都是整數像素 x 2 x SCALE)
 * 空心 = 心形內、但上下左右有一點不在心形內 (外框 1 像素，同圓的外框粗細)；用三列位元暫存 (約 60 bytes 堆疊) */
#define LCD_HEART_V_K      2472     // (1 + √2) x UTILS_TRIG_ONE：V 的斜邊
#define LCD_HEART_CENTER   724      // √2 / 2 x UTILS_TRIG_ONE：外框正中在兩圓圓心連線下方 0.707a
#define LCD_HEART_SCALE    16       // 半像素再分幾份 (旋轉後的小數)
#define LCD_HEART_BITS     32       // 每個 uint32_t 存幾欄
#define LCD_HEART_WORDS    ((LCD_WIDTH + 2 + LCD_HEART_BITS - 1) / LCD_HEART_BITS)   // 螢幕寬 + 左右各一欄

typedef struct {
    int16_t x, y, r;
    int16_t cos, sin;               // 畫筆旋轉 (x UTILS_TRIG_ONE)
    int32_t a, off, lim, v_lim;     // a、圓心連線位移 (半像素 x SCALE)；圓與 V 斜邊的界限
} LCD_Heart;

static bool _LCD_HeartHit(const LCD_Heart *h, int32_t px, int32_t py) {
    const int32_t dx = px - h->x, dy = py - h->y;
    const int32_t to_unit = UTILS_TRIG_ONE / (2 * LCD_HEART_SCALE);         // x ONE 的座標 → 半像素 x SCALE
    int32_t u = (dx * h->cos + dy * h->sin) / to_unit;                    // 反轉回未旋轉的座標
    int32_t v = (dy * h->cos - dx * h->sin) / to_unit + h->off;
    int32_t au = (u < 0) ? -u : u;

    if ((au - h->a) * (au - h->a) + v * v <= h->lim) return true;          // 左右對稱：|u| 對右邊的圓
    return v >= 0 && au - v <= h->a && UTILS_TRIG_ONE * (au + v) <= h->v_lim;
}

static inline void _LCD_HeartSet(uint32_t *bits, int32_t i) {
    bits[i / LCD_HEART_BITS] |= 1u << (i % LCD_HEART_BITS);
}

// 整數平方根 floor(√n)，n >= 0 (逐位元求，不用除法)
static int32_t _LCD_ISqrt(int32_t n) {
    uint32_t x = (uint32_t)n, root = 0, bit = 1u << 30;

    while (bit > x) bit >>= 2;
    while (bit != 0) {
        if (x >= root + bit) {
            x -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return (int32_t)root;
}

// 位元 lo ~ hi 設成 1 (先裁到 0 ~ n - 1)，一次設一整個 uint32_t
static void _LCD_HeartSetRange(uint32_t *bits, int32_t lo, int32_t hi, int32_t n) {
    const uint32_t full = ~0u;
    int32_t w, w_lo, w_hi;
    uint32_t m;

    if (lo < 0) lo = 0;
    if (hi > n - 1) hi = n - 1;
    if (lo > hi) return;
    w_lo = lo / LCD_HEART_BITS;
    w_hi = hi / LCD_HEART_BITS;
    for (w = w_lo; w <= w_hi; w++) {
        m = full;
        if (w == w_lo) m &= full << (lo % LCD_HEART_BITS);
        if (w == w_hi) m &= full >> (LCD_HEART_BITS - 1 - hi % LCD_HEART_BITS);
        bits[w] |= m;
    }
}

// 中心兩側 |dx| = lo ~ hi 的欄設進位元 (欄 x0 ~ x0 + n - 1 以外不設)
static void _LCD_HeartSpan(const LCD_Heart *h, int32_t lo, int32_t hi, int32_t x0, int32_t n, uint32_t *bits) {
    const int32_t c = h->x - x0;                                    // 中心在第幾位

    _LCD_HeartSetRange(bits, c + lo, c + hi, n);
    _LCD_HeartSetRange(bits, c - hi, c - lo, n);
}

/* 不轉的心形 v (半像素 x SCALE) 那一列，中心兩側 |dx| 的範圍 (畫與外接矩形共用)：
 * 圓 *lo ~ *hi (沒有時 *lo > *hi)、V 0 ~ *vw (沒有時 *vw < 0) */
static void _LCD_HeartRowSpan(const LCD_Heart *h, int32_t v, int32_t *lo, int32_t *hi, int32_t *vw) {
    const int32_t unit = 2 * LCD_HEART_SCALE;                       // 一像素
    const int32_t rest = h->lim - v * v;
    int32_t q, w;

    *lo = 1; *hi = 0; *vw = -1;
    if (rest >= 0) {                                                // 圓：|unit x |dx| - a| <= q
        q   = _LCD_ISqrt(rest);
        *lo = (h->a - q <= 0) ? 0 : (h->a - q + unit - 1) / unit;
        *hi = (h->a + q) / unit;
    }
    if (v >= 0) {                                                   // V：unit x |dx| <= a + v、<= 斜邊 - v
        w = h->v_lim / UTILS_TRIG_ONE - v;
        if (h->a + v < w) w = h->a + v;
        if (w >= 0) *vw = w / unit;
    }
}

// 第 py 列、欄 x0 ~ x0 + n - 1 的心形位元
static void _LCD_HeartRow(const LCD_Heart *h, int32_t py, int32_t x0, int32_t n, uint32_t *bits) {
    int32_t i, lo, hi, vw;

    for (i = 0; i < LCD_HEART_WORDS; i++) bits[i] = 0;
    if (h->sin != 0 || h->cos != UTILS_TRIG_ONE) {                  // 旋轉：逐點判斷
        for (i = 0; i < n; i++) {
            if (_LCD_HeartHit(h, x0 + i, py)) _LCD_HeartSet(bits, i);
        }
        return;
    }
    _LCD_HeartRowSpan(h, (py - h->y) * 2 * LCD_HEART_SCALE + h->off, &lo, &hi, &vw);
    if (lo <= hi) _LCD_HeartSpan(h, lo, hi, x0, n, bits);
    if (vw >= 0)  _LCD_HeartSpan(h, 0, vw, x0, n, bits);
}

/* 第 py 列要畫的位元一次算 32 欄：實心 = 心形內；空心 = 心形內且上下左右有一點不在心形內
 * (左右鄰點跨 uint32_t 時從隔壁字補；範圍外的位元都是 0 = 心形外)，再把連續的 1 交給 _LCD_HSpan */
static void _LCD_HeartPlot(const uint32_t *up, const uint32_t *cur, const uint32_t *down,
                           int32_t x0, int32_t py, bool fill, uint8_t ink) {
    const uint32_t full = ~0u;
    uint32_t m, left, right;
    int32_t  w, b, run = -1;

    for (w = 0; w < LCD_HEART_WORDS; w++) {
        m = cur[w];
        if (!fill && m != 0) {
            left  = (m << 1) | ((w > 0) ? cur[w - 1] >> (LCD_HEART_BITS - 1) : 0);              // 每一位放左鄰點
            right = (m >> 1) | ((w + 1 < LCD_HEART_WORDS) ? cur[w + 1] << (LCD_HEART_BITS - 1) : 0);
            m &= ~(left & right & up[w] & down[w]);
        }
        if ((m == 0 && run < 0) || (m == full && run >= 0)) continue;   // 整字沒有變化
        for (b = 0; b < LCD_HEART_BITS; b++) {
            if ((m >> b) & 1u) {
                if (run < 0) run = w * LCD_HEART_BITS + b;
            } else if (run >= 0) {
                _LCD_HSpan(x0 + run, x0 + w * LCD_HEART_BITS + b - 1, py, ink);   // 螢幕外一圈由 _LCD_HSpan 裁掉
                run = -1;
            }
        }
    }
}

// 心形左右對稱：左右翻不變、上下翻 = 轉 180 度，所以只看旋轉 + 上下翻
static int16_t _LCD_HeartTurn(void) {
    return (int16_t)((g_lcd_pen.rotate + ((g_lcd_pen.flip & LCD_FLIP_V) ? LCD_HALF_TURN : 0)) % LCD_FULL_TURN);
}

// 心形參數 (畫與外接矩形共用)
static void _LCD_HeartSetup(LCD_Heart *h, int16_t x, int16_t y, int16_t r) {
    h->x = x; h->y = y; h->r = r;
    h->cos   = Utils_Cos1024(_LCD_HeartTurn());
    h->sin   = Utils_Sin1024(_LCD_HeartTurn());
    h->a     = r * LCD_HEART_SCALE;
    h->off   = (LCD_HEART_CENTER * r + UTILS_TRIG_ONE) / (2 * UTILS_TRIG_ONE) * 2 * LCD_HEART_SCALE;   // 取整數像素
    h->lim   = (r * r + 2 * r) * LCD_HEART_SCALE * LCD_HEART_SCALE;  // 圓：a² + a (像素中心取整，同中點圓)
    h->v_lim = (LCD_HEART_V_K * r + UTILS_TRIG_ONE) * LCD_HEART_SCALE;  // V 斜邊 (多半像素，同上取整)
}

// 不轉時心形要算到多遠 (方框外一圈)；轉的時候任何角度都在這個方框內
static int32_t _LCD_HeartReach(int16_t r) {
    return (_LCD_HeartTurn() == 0) ? r + 1 : r + r / 4 + 2;
}

static void _LCD_Heart(int16_t x, int16_t y, int16_t r, bool fill) {
    uint32_t  rows[3][LCD_HEART_WORDS], *up = rows[0], *cur = rows[1], *down = rows[2], *t;
    LCD_Heart h;
    int32_t   reach, x0, x1, y0, y1, n, py, i;

    if (!_LCD_PenLen(&r) || r < 0 || r > LCD_HEART_R_MAX) return;
    _LCD_HeartSetup(&h, x, y, r);
    reach = _LCD_HeartReach(r);
    x0 = x - reach; x1 = x + reach; y0 = y - reach; y1 = y + reach;
    if (x0 < -1) x0 = -1;                                          // 只算螢幕和外面一圈 (外框要看鄰點)
    if (x1 > LCD_WIDTH) x1 = LCD_WIDTH;
    if (y0 < -1) y0 = -1;
    if (y1 > LCD_HEIGHT) y1 = LCD_HEIGHT;
    if (x0 > x1 || y0 > y1) return;
    n = x1 - x0 + 1;
    _LCD_HeartRow(&h, y0, x0, n, cur);
    for (i = 0; i < LCD_HEART_WORDS; i++) up[i] = 0;
    _LCD_BatchBegin();
    for (py = y0; py <= y1; py++) {
        if (py < y1) _LCD_HeartRow(&h, py + 1, x0, n, down);
        else for (i = 0; i < LCD_HEART_WORDS; i++) down[i] = 0;
        if (py >= 0 && py < LCD_HEIGHT) _LCD_HeartPlot(up, cur, down, x0, py, fill, g_lcd_pen.ink);
        t = up; up = cur; cur = down; down = t;
    }
    _LCD_BatchEnd();
}

void LCD_Heart_Draw(int16_t x, int16_t y, int16_t r) {
    _LCD_Heart(x, y, r, false);
}

void LCD_Heart_Fill(int16_t x, int16_t y, int16_t r) {
    _LCD_Heart(x, y, r, true);
}

// 向下 / 向上取整的除法 (d > 0；a 可為負數)
static int32_t _LCD_DivFloor(int32_t a, int32_t d) {
    int32_t q = a / d;
    if (a % d != 0 && a < 0) q--;
    return q;
}

static int32_t _LCD_DivCeil(int32_t a, int32_t d) {
    return -_LCD_DivFloor(-a, d);
}

// 不轉的心形：v (半像素 x SCALE) 那一列有沒有點
static bool _LCD_HeartRowHas(const LCD_Heart *h, int32_t v) {
    int32_t lo, hi, vw;

    _LCD_HeartRowSpan(h, v, &lo, &hi, &vw);
    return lo <= hi || vw >= 0;
}

// 轉過的心形判斷點時 u、v 用整數除法 (捨去小數，各差最多 1 個單位)，邊緣的點可能多出數學範圍一點點：外接矩形多留 2 個單位
#define LCD_HEART_RECT_PAD   (2 * UTILS_TRIG_ONE)

// 轉過的心形：(u, w) (w = v - off，半像素 x SCALE) 轉到螢幕座標 (像素 x 2 x SCALE x UTILS_TRIG_ONE) 併進範圍
static void _LCD_HeartAdd(LCD_Bounds *b, const LCD_Heart *h, int32_t u, int32_t w, int32_t radius) {
    const int32_t sx = u * h->cos - w * h->sin, sy = u * h->sin + w * h->cos;

    _LCD_BoundsAdd(b, sx - radius, sy - radius);
    _LCD_BoundsAdd(b, sx + radius, sy + radius);
}

/* 心形的外接矩形
 * 不轉：直接用畫的範圍公式 (和畫出來的點完全相同)：最寬在兩圓圓心那一列 (off 是整數像素，一定有這一列)，
 *       上下從圓頂 / V 尖往內找第一列有點的
 * 轉：兩個圓 (圓心 ± 半徑) 與 V 的五個頂點轉過去取範圍 (數學上的範圍：可能比畫出來的點大 1 點，不會小)，再限制在 reach 方框內 */
LCD_Rect _LCD_HeartRect(int16_t x, int16_t y, int16_t r) {
    const int32_t unit = 2 * LCD_HEART_SCALE, K = unit * UTILS_TRIG_ONE;
    LCD_Heart  h;
    LCD_Bounds b;
    int32_t    q, L, top, bottom, half, reach;

    _LCD_BoundsInit(&b);
    if (!_LCD_PenLen(&r) || r < 0 || r > LCD_HEART_R_MAX) return _LCD_BoundsRect(&b);
    _LCD_HeartSetup(&h, x, y, r);
    q = _LCD_ISqrt(h.lim);
    L = h.v_lim / UTILS_TRIG_ONE;                                   // V 尖端
    reach = _LCD_HeartReach(r);
    if (_LCD_HeartTurn() == 0) {
        half = (h.a + q) / unit;
        if ((h.a + L) / 2 / unit > half) half = (h.a + L) / 2 / unit;   // V 最寬處 (比圓窄，保險起見)
        top = _LCD_DivCeil(-q - h.off, unit);
        while (top < reach && !_LCD_HeartRowHas(&h, top * unit + h.off)) top++;
        bottom = _LCD_DivFloor(((q > L) ? q : L) - h.off, unit);
        while (bottom > -reach && !_LCD_HeartRowHas(&h, bottom * unit + h.off)) bottom--;
        _LCD_BoundsAdd(&b, x - half, y + top);
        _LCD_BoundsAdd(&b, x + half, y + bottom);
        return _LCD_BoundsRect(&b);
    }
    _LCD_HeartAdd(&b, &h, -h.a, -h.off, q * UTILS_TRIG_ONE);         // 兩個圓
    _LCD_HeartAdd(&b, &h,  h.a, -h.off, q * UTILS_TRIG_ONE);
    _LCD_HeartAdd(&b, &h, -(L + h.a) / 2, (L - h.a) / 2 - h.off, 0);  // V 的頂點 (兩圓上的切點在圓內，不必算)
    _LCD_HeartAdd(&b, &h,  (L + h.a) / 2, (L - h.a) / 2 - h.off, 0);
    _LCD_HeartAdd(&b, &h, 0, L - h.off, 0);
    b.x0 = _LCD_DivCeil(b.x0 - LCD_HEART_RECT_PAD, K);  b.x1 = _LCD_DivFloor(b.x1 + LCD_HEART_RECT_PAD, K);   // 像素中心在範圍內才可能畫到
    b.y0 = _LCD_DivCeil(b.y0 - LCD_HEART_RECT_PAD, K);  b.y1 = _LCD_DivFloor(b.y1 + LCD_HEART_RECT_PAD, K);
    if (b.x0 < -reach) b.x0 = -reach;
    if (b.x1 >  reach) b.x1 =  reach;
    if (b.y0 < -reach) b.y0 = -reach;
    if (b.y1 >  reach) b.y1 =  reach;
    b.x0 += x; b.x1 += x; b.y0 += y; b.y1 += y;
    return _LCD_BoundsRect(&b);
}

/* 圓弧 / 扇形的外接矩形 (相對圓心算)：
 * 掃過的上下左右 (剛好 r，和圓的點相同)、兩端的方向 (外圈 √(r² + r)、內圈 r - 1：圓的點都在這兩圈之間)、扇形再加圓心
 * 兩端用數學上的範圍：可能比畫出來的點大 1 點，不會小 (像素中心在範圍內才畫得到，所以最小值取上整、最大值取下整)
 * 結果一定在整個圓的方框 ±r 內：外圈 √(r² + r) < r + 1，取下整不超過 r */
#define LCD_ARC_SUB      32         // 半徑算到 1/32 像素
#define LCD_ARC_R_MAX    1024       // 超過這個半徑直接用整個圓的方框 (r² x SUB² 才不會溢位)

// 兩端的方向 (外圈、內圈) 與扇形的圓心，換成像素
static void _LCD_ArcEnds(LCD_Bounds *b, int16_t r, int32_t start, int32_t sweep, bool fill) {
    const int32_t K  = LCD_ARC_SUB * UTILS_TRIG_ONE;
    const int32_t ro = _LCD_ISqrt(((int32_t)r * r + r) * LCD_ARC_SUB * LCD_ARC_SUB);
    const int32_t ri = (r > 0) ? (int32_t)(r - 1) * LCD_ARC_SUB : 0;
    int32_t       a, i;

    if (fill) _LCD_BoundsAdd(b, 0, 0);
    for (i = 0; i < 2; i++) {
        a = start + i * sweep;
        _LCD_BoundsAdd(b, ro * Utils_Cos1024((int16_t)a), ro * Utils_Sin1024((int16_t)a));
        _LCD_BoundsAdd(b, ri * Utils_Cos1024((int16_t)a), ri * Utils_Sin1024((int16_t)a));
    }
    b->x0 = _LCD_DivCeil(b->x0, K);  b->x1 = _LCD_DivFloor(b->x1, K);
    b->y0 = _LCD_DivCeil(b->y0, K);  b->y1 = _LCD_DivFloor(b->y1, K);
}

// 右、下、左、上 (0、90、180、270 度) 在掃過的範圍內的，加上那一點
static void _LCD_ArcAxes(LCD_Bounds *b, int16_t r, int32_t start, int32_t sweep) {
    int32_t k;

    for (k = 0; k < 4; k++) {
        if ((((int32_t)k * LCD_DEG_DOWN - start) % LCD_FULL_TURN + LCD_FULL_TURN) % LCD_FULL_TURN > sweep) continue;
        _LCD_BoundsAdd(b, (k == 0) ? r : (k == 2) ? -r : 0, (k == 1) ? r : (k == 3) ? -r : 0);
    }
}

LCD_Rect _LCD_ArcRect(int16_t xc, int16_t yc, int16_t r, int16_t start, int16_t end, bool fill) {
    int32_t    sweep = (int32_t)end - start;
    LCD_Bounds b;

    _LCD_BoundsInit(&b);
    if (!_LCD_PenLen(&r) || r < 0 || sweep == 0) return _LCD_BoundsRect(&b);
    if (sweep >= LCD_FULL_TURN || r > LCD_ARC_R_MAX) {
        _LCD_BoundsAdd(&b, xc - r, yc - r);
        _LCD_BoundsAdd(&b, xc + r, yc + r);
        return _LCD_BoundsRect(&b);
    }
    sweep = (sweep % LCD_FULL_TURN + LCD_FULL_TURN) % LCD_FULL_TURN;
    if (sweep == 0) return _LCD_BoundsRect(&b);
    start = _LCD_ArcScreenStart(start, sweep);                              // 同 _LCD_Arc
    _LCD_ArcEnds(&b, r, start, sweep, fill);
    _LCD_ArcAxes(&b, r, start, sweep);
    b.x0 += xc; b.x1 += xc; b.y0 += yc; b.y1 += yc;
    return _LCD_BoundsRect(&b);
}

/* --- 圖片 --- */

/* 墨色換成兩個遮罩，一個 byte 的 8 列一起算：新值 = (舊值 & keep) ^ flip
 *   白：keep 0、flip 0    黑：keep 0、flip 1    反轉：keep 1、flip 1    透明 (LCD_PAPER_NONE)：keep 1、flip 0 */
static uint8_t _LCD_InkKeep(uint8_t ink) {
    ink = _LCD_InkV(ink);
    return (ink == LCD_INK_INVERT || ink == LCD_PAPER_NONE) ? LCD_PAGE_ALL_ROWS : 0u;
}

static uint8_t _LCD_InkFlip(uint8_t ink) {
    ink = _LCD_InkV(ink);
    return (ink == LCD_INK_INVERT || ink == LCD_INK_BLACK) ? LCD_PAGE_ALL_ROWS : 0u;
}

// 圖片第 page 個 Page 那一列 byte 的起點；Page 在圖片外回傳 NULL (當作全 0)
static const uint8_t *_LCD_ImagePage(const LCD_Image *img, int16_t page) {
    if (page < 0 || page >= (img->h + LCD_PAGE_ROWS - 1) / LCD_PAGE_ROWS) return NULL;
    return &img->data[page * img->w];
}

/* 一個 Page 的墨色遮罩：bits 為 1 的列用墨色、為 0 的列用底色，mask 以外的列 (圖外) 保留
 * keep = 底色 keep ^ (bits & (墨 keep ^ 底 keep))，flip 同理；每個 byte 只剩幾個位元運算 */
typedef struct {
    uint8_t keep0, keepd, keepout;   // 底色的 keep、墨色與底色 keep 的差、圖外的列 (全保留)
    uint8_t flip0, flipd;            // 底色的 flip、墨色與底色 flip 的差 (都已限制在 mask 內)
} LCD_InkMask;

static void _LCD_InkMaskSet(LCD_InkMask *m, uint8_t ink, uint8_t paper, uint8_t mask) {
    m->keep0   = _LCD_InkKeep(paper);
    m->keepd   = (uint8_t)(_LCD_InkKeep(ink) ^ m->keep0);
    m->keepout = (uint8_t)~mask;
    m->flip0   = (uint8_t)(_LCD_InkFlip(paper) & mask);
    m->flipd   = (uint8_t)((_LCD_InkFlip(ink) & mask) ^ m->flip0);
}

static inline uint8_t _LCD_InkKeepOf(const LCD_InkMask *m, uint8_t bits) {
    return (uint8_t)((m->keep0 ^ (bits & m->keepd)) | m->keepout);
}

static inline uint8_t _LCD_InkFlipOf(const LCD_InkMask *m, uint8_t bits) {
    return (uint8_t)(m->flip0 ^ (bits & m->flipd));
}

/* 一個 byte 的 8 個位元順序反過來 (上下翻轉用)：查 4 位元反轉表兩次 */
static const uint8_t LCD_NIBBLE_REVERSE[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
#define LCD_NIBBLE_BITS   4u        // 遮罩 LCD_NIBBLE_MASK 在檔頭

static inline uint8_t _LCD_ReverseBits(uint8_t b) {
    return (uint8_t)((LCD_NIBBLE_REVERSE[b & LCD_NIBBLE_MASK] << LCD_NIBBLE_BITS) | LCD_NIBBLE_REVERSE[b >> LCD_NIBBLE_BITS]);
}

/* 顯存一個 Page 的 8 列 = 圖片從第 rw 列起連續 8 列，跨圖片相鄰兩個 Page (top、next)：兩個 byte 接成 16 位元再右移 off */
typedef struct {
    const uint8_t *top, *next;      // Page 在圖片外是 NULL (當作全 0)
    int16_t        off;
} LCD_ImageRows;

static inline void _LCD_ImageRowsAt(LCD_ImageRows *s, const LCD_Image *img, int16_t rw) {
    const int16_t sp = _LCD_PageOf(rw);

    s->off  = (int16_t)(rw - sp * LCD_PAGE_ROWS);
    s->top  = _LCD_ImagePage(img, sp);
    s->next = _LCD_ImagePage(img, (int16_t)(sp + 1));
}

// 圖片第 col 欄從 rw 起的 8 列 (最低位元 = 最上面那列)
static inline uint8_t _LCD_ImageBits(const LCD_ImageRows *s, int32_t col) {
    return (uint8_t)((((s->top != NULL) ? s->top[col] : 0u) | (((s->next != NULL) ? s->next[col] : 0u) << LCD_PAGE_ROWS)) >> s->off);
}

// 寫一格：keep / xr 是這格的墨色遮罩 (_LCD_InkKeepOf / _LCD_InkFlipOf)，bits 是圖片的位元，rows 是方框內的列
static inline void _LCD_ImagePut(uint8_t *cell, int32_t x, int16_t page, uint8_t keep, uint8_t xr,
                                 uint8_t bits, uint8_t rows, uint16_t inks) {
    *cell = _LCD_MaskMerge(*cell, (uint8_t)((*cell & keep) ^ xr), x, page);
    if (g_lcd_grey_on) _LCD_GreyPutImage((uint16_t)(cell - g_lcd_tv), bits, rows, inks);
}

/* 預設畫筆 (黑墨白底)、不翻面、沒有遮罩與灰階，這個 Page 剛好對齊且 8 列都在方框內：整段直接複製 (全螢幕圖 = 一次 memcpy 的速度)
 * 8 列都在方框內 = 都在圖內，所以 top 一定不是 NULL */
static inline bool _LCD_BlitCanCopy(uint8_t ink, uint8_t paper, uint8_t flip, uint8_t rows, const LCD_ImageRows *s) {
    return ink == LCD_INK_BLACK && paper == LCD_INK_WHITE && flip == LCD_FLIP_NONE && s->off == 0 &&
           rows == LCD_PAGE_ALL_ROWS && !_LCD_Gated() && !g_lcd_grey_on;
}

/* 原尺寸的圖片 (可翻面)：以「顯存 Page × 欄」為單位，每個 byte 從圖片取對應的 8 列一次寫入 (y 不必對齊 8)
 *   上下翻轉：顯存往下一列 = 圖片往上一列，取同樣的 8 列再把位元順序反過來
 *   左右翻轉：螢幕往右一欄 = 圖片往左一欄
 * 位元 1 套墨色、位元 0 套底色；方框 (圖片與裁切框的交集) 以外的列用遮罩保留原內容 */
void _LCD_ImageBlit(int32_t x, int32_t y, const LCD_Image *img, uint8_t flip, uint8_t ink, uint8_t paper) {
    const int16_t  dir  = (flip & LCD_FLIP_H) ? -1 : 1;
    const uint16_t inks = (uint16_t)(ink | paper << 8);
    LCD_Box b;
    int16_t page;

    if (!_LCD_ClipBox(x, y, img->w, img->h, &b)) return;
    _LCD_BatchBegin();
    for (page = b.p0; page <= b.p1; page++) {
        const uint8_t rows = _LCD_BoxRows(&b, page);
        const int16_t r0   = (int16_t)(page * LCD_PAGE_ROWS - y);           // 這個 Page 最上列是圖片第幾列
        uint8_t      *cell = &g_lcd_tv[b.x0 + page * LCD_WIDTH];
        int32_t       col  = (flip & LCD_FLIP_H) ? (img->w - 1 - (b.x0 - x)) : (b.x0 - x);
        int32_t       X;
        LCD_ImageRows s;
        LCD_InkMask   m;

        _LCD_ImageRowsAt(&s, img, (flip & LCD_FLIP_V) ? (int16_t)(img->h - LCD_PAGE_ROWS - r0) : r0);
        if (_LCD_BlitCanCopy(ink, paper, flip, rows, &s)) {
            memcpy(cell, &s.top[col], (size_t)(b.x1 - b.x0 + 1));
            continue;
        }
        _LCD_InkMaskSet(&m, ink, paper, rows);
        for (X = b.x0; X <= b.x1; X++, cell++, col += dir) {
            uint8_t bits = _LCD_ImageBits(&s, col);
            if (flip & LCD_FLIP_V) bits = _LCD_ReverseBits(bits);
            _LCD_ImagePut(cell, X, page, _LCD_InkKeepOf(&m, bits), _LCD_InkFlipOf(&m, bits), bits, rows, inks);
        }
    }
    _LCD_MarkDirty(b.x0, b.x1, b.p0, b.p1);
    _LCD_BatchEnd();
}

/* 放大 n 倍 (n >= 2，可翻面)：每個原圖像素變成 n x n 方塊；翻面以放大後的方框翻
 * 顯存一個 Page 的 8 列只會用到原圖連續 k 列 (k <= 5)：先建一張 2^k 格的對照表「這 k 列的位元 → 顯存 byte」，
 * 之後每個原圖欄只取一次 (同 _LCD_ImageBlit 的 16 位元視窗)，查表、算好墨色遮罩後連寫 n 欄；欄用累加換算，不做除法 */
#define LCD_SCALE_LUT_ROWS   5u     // n >= 2 時一個 Page (8 列) 最多跨原圖 5 列

/* cover[j] = 原圖第 rmin + j 列蓋到這個 Page 的哪幾列 (只算 rows 裡的列)；回傳 rmin
 * top = 這個 Page 最上列是放大後方框裡第幾列，h = 原圖高 */
static int32_t _LCD_ScaleCover(uint8_t cover[], uint8_t rows, int32_t top, int32_t h, uint8_t scale, uint8_t flip) {
    uint8_t row[LCD_PAGE_ROWS], i;
    int32_t r, rmin = h;

    for (i = 0; i < LCD_PAGE_ROWS; i++) {
        if (!(rows & (1u << i))) continue;
        r = (top + i) / scale;
        if (flip & LCD_FLIP_V) r = h - 1 - r;
        if (r < rmin) rmin = r;
        row[i] = (uint8_t)r;                                    // 先存低位元組，下面再減 rmin (差距 < 5，不會出錯)
    }
    memset(cover, 0, LCD_SCALE_LUT_ROWS);
    for (i = 0; i < LCD_PAGE_ROWS; i++) {
        if (rows & (1u << i)) cover[(uint8_t)(row[i] - (uint8_t)rmin)] |= (uint8_t)(1u << i);
    }
    return rmin;
}

// lut[原圖這 k 列的位元] = 顯存 byte，從 cover 逐位元疊出來 (2^k 步)；回傳 k (用到幾列)
static uint8_t _LCD_ScaleLut(uint8_t lut[], const uint8_t cover[]) {
    uint8_t k = LCD_SCALE_LUT_ROWS, j, idx;

    while (k > 0 && cover[k - 1] == 0) k--;
    lut[0] = 0;
    for (j = 0; j < k; j++) {
        for (idx = 0; idx < (1u << j); idx++) lut[idx | (1u << j)] = (uint8_t)(lut[idx] | cover[j]);
    }
    return k;
}

void _LCD_ImageBlitScaled(int32_t x, int32_t y, const LCD_Image *img, uint8_t scale, uint8_t flip,
                                 uint8_t ink, uint8_t paper) {
    const int16_t  dir  = (flip & LCD_FLIP_H) ? -1 : 1;
    const uint16_t inks = (uint16_t)(ink | paper << 8);
    LCD_Box b;
    int16_t page;

    if (!_LCD_ClipBox(x, y, (int32_t)img->w * scale, (int32_t)img->h * scale, &b)) return;
    _LCD_BatchBegin();
    for (page = b.p0; page <= b.p1; page++) {
        const uint8_t rows = _LCD_BoxRows(&b, page);
        uint8_t       cover[LCD_SCALE_LUT_ROWS], lut[1u << LCD_SCALE_LUT_ROWS], k, bits, keep, xr;
        uint8_t      *cell = &g_lcd_tv[b.x0 + page * LCD_WIDTH];
        int32_t       c    = (b.x0 - x) / scale;                // 第一欄對應原圖哪一欄、在放大方塊裡的第幾格
        int32_t       sub  = (b.x0 - x) - c * scale;
        int32_t       X    = b.x0;
        LCD_ImageRows s;
        LCD_InkMask   m;

        _LCD_ImageRowsAt(&s, img, (int16_t)_LCD_ScaleCover(cover, rows, page * LCD_PAGE_ROWS - y, img->h, scale, flip));
        k = _LCD_ScaleLut(lut, cover);
        _LCD_InkMaskSet(&m, ink, paper, rows);
        if (flip & LCD_FLIP_H) c = img->w - 1 - c;
        while (X <= b.x1) {
            bits = lut[_LCD_ImageBits(&s, c) & ((1u << k) - 1u)];
            keep = _LCD_InkKeepOf(&m, bits);                    // 這個原圖欄放大後的 n 欄都一樣
            xr   = _LCD_InkFlipOf(&m, bits);
            for (; sub < scale && X <= b.x1; sub++, X++, cell++) _LCD_ImagePut(cell, X, page, keep, xr, bits, rows, inks);
            sub = 0;
            c += dir;
        }
    }
    _LCD_MarkDirty(b.x0, b.x1, b.p0, b.p1);
    _LCD_BatchEnd();
}

static LCD_FloorAcc _LCD_FloorDiv(int64_t a, int32_t d) {
    LCD_FloorAcc v;
    int64_t q = a / d, r = a - q * d;

    if (r < 0) { q--; r += d; }
    v.q = (int32_t)q;
    v.r = (int32_t)r;
    return v;
}

void _LCD_RotMapSet(LCD_RotMap *m, int16_t x, int16_t y, uint8_t anchor, int32_t W, int32_t H, int16_t deg, uint8_t scale) {
    const int32_t col = anchor % 3, row = anchor / 3;
    int32_t rw, rh;

    m->c = Utils_Cos1024(deg);
    m->s = Utils_Sin1024(deg);
    m->D = 2 * UTILS_TRIG_ONE * scale;                          // 2 倍座標 → 像素 → 原圖像素 一次除完
    rw   = (m->c * m->c >= m->s * m->s) ? W : H;                // 畫面上沿 x / y 軸的邊長 (接近 90 / 270 度時寬高互換)
    rh   = (m->c * m->c >= m->s * m->s) ? H : W;
    m->px2 = 2 * x + (col * rw - 1) - 2 * ((col * rw) / 2);     // 畫面旋轉軸 (2 倍)
    m->py2 = 2 * y + (row * rh - 1) - 2 * ((row * rh) / 2);
    m->ku  = UTILS_TRIG_ONE / 2 + (int64_t)UTILS_TRIG_ONE * col * W;   // 原圖旋轉軸 (2 倍) col*W - 1，再 +1 (四捨五入)
    m->kv  = UTILS_TRIG_ONE / 2 + (int64_t)UTILS_TRIG_ONE * row * H;
}

// 掃描起點 (X0, Y0) 逆旋轉 (順時針的反向) 回原圖欄、列，與往右一點 / 往下一列 (2 倍座標 +2) 的增量
static void _LCD_RotMapStart(const LCD_RotMap *m, int32_t X0, int32_t Y0, LCD_RotStep *st) {
    const int64_t du2 = 2 * (int64_t)X0 - m->px2, dv2 = 2 * (int64_t)Y0 - m->py2;   // 相對旋轉軸 (2 倍)

    st->u  = _LCD_FloorDiv(du2 * m->c + dv2 * m->s + m->ku, m->D);
    st->v  = _LCD_FloorDiv(dv2 * m->c - du2 * m->s + m->kv, m->D);
    st->ux = _LCD_FloorDiv(2 * m->c, m->D);
    st->vx = _LCD_FloorDiv(-2 * m->s, m->D);
    st->uy = _LCD_FloorDiv(2 * m->s, m->D);
    st->vy = _LCD_FloorDiv(2 * m->c, m->D);
}

/* 旋轉圖片畫出來的點的外接矩形 (物件 LCD_Obj_GetRect 用)：
 * 螢幕點 (X, Y) 會畫 <=> 反推的欄、列在圖內，也就是 (2 倍座標 du2 = 2X - px2、dv2 = 2Y - py2)
 *   A = du2*c + dv2*s 在 [-ku, w*D - ku - 1]、B = dv2*c - du2*s 在 [-kv, h*D - kv - 1] (同 _LCD_ImageRotate 的判斷)
 * 反解 du2 = (A*c - B*s) / K、dv2 = (A*s + B*c) / K (K = c² + s²)，A、B 取四個角就是 X、Y 的上下限，
 * 再往內取整數：一定蓋住畫出來的點，斜角時角落附近沒有整數點，最多每邊多 1 ~ 2 點 */
LCD_Rect _LCD_ImageRotRect(int16_t x, int16_t y, uint8_t anchor, const LCD_Image *img, int16_t deg, uint8_t scale) {
    const int32_t W = (int32_t)img->w * scale, H = (int32_t)img->h * scale;
    LCD_RotMap m;
    LCD_Rect rc;
    int64_t a[2], b[2], K, px, py, nx, ny, x0 = INT64_MAX, x1 = INT64_MIN, y0 = INT64_MAX, y1 = INT64_MIN;
    uint8_t i, j;

    _LCD_RotMapSet(&m, x, y, anchor, W, H, deg, scale);
    a[0] = -m.ku;  a[1] = (int64_t)img->w * m.D - m.ku - 1;
    b[0] = -m.kv;  b[1] = (int64_t)img->h * m.D - m.kv - 1;
    K  = (int64_t)m.c * m.c + (int64_t)m.s * m.s;
    px = (int64_t)m.px2 * K;
    py = (int64_t)m.py2 * K;
    for (i = 0; i < 2; i++) {
        for (j = 0; j < 2; j++) {                               // 2K X = A*c - B*s + px2*K，2K Y = A*s + B*c + py2*K
            nx = a[i] * m.c - b[j] * m.s + px;
            ny = a[i] * m.s + b[j] * m.c + py;
            if (nx < x0) x0 = nx;
            if (nx > x1) x1 = nx;
            if (ny < y0) y0 = ny;
            if (ny > y1) y1 = ny;
        }
    }
    x0 = _LCD_FloorDiv(x0 + 2 * K - 1, (int32_t)(2 * K)).q;     // 下限往上取整、上限往下取整 (2K < 2^22，int32 放得下)
    y0 = _LCD_FloorDiv(y0 + 2 * K - 1, (int32_t)(2 * K)).q;
    x1 = _LCD_FloorDiv(x1, (int32_t)(2 * K)).q;
    y1 = _LCD_FloorDiv(y1, (int32_t)(2 * K)).q;
    rc.x = (int16_t)x0;
    rc.y = (int16_t)y0;
    rc.w = (int16_t)((x1 >= x0) ? x1 - x0 + 1 : 0);
    rc.h = (int16_t)((y1 >= y0) ? y1 - y0 + 1 : 0);
    return rc;
}

// a 縮成 a 與 (x0, y0) ~ (x1, y1) 的交集
static void _LCD_BoundsAnd(LCD_Bounds *a, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    if (x0 > a->x0) a->x0 = x0;
    if (y0 > a->y0) a->y0 = y0;
    if (x1 < a->x1) a->x1 = x1;
    if (y1 < a->y1) a->y1 = y1;
}

/* 旋轉要掃描的範圍 (含兩端)，回傳 false = 沒有點要掃：三個方框的交集
 *   以旋轉軸為中心、半徑 r 的方框 (r >= 旋轉軸到最遠角)
 *   轉過去的方框四個角的外接矩形，放寬 LCD_ROT_MARGIN 點吸收四捨五入：斜角時掃描點少一半以上
 *   裁切框 */
static bool _LCD_RotScanBox(LCD_Bounds *sb, const LCD_RotMap *m, int16_t x, int16_t y, uint8_t anchor, int32_t W, int32_t H) {
    const int32_t col = anchor % 3, row = anchor / 3;
    const int32_t r   = ((col == 1) ? (W + 1) / 2 : W) + ((row == 1) ? (H + 1) / 2 : H) + 1;
    const int64_t eu[2] = { -(int64_t)col * W, 2 * (int64_t)W - (int64_t)col * W };   // 原圖左右緣 (2 倍，相對旋轉軸)
    const int64_t ev[2] = { -(int64_t)row * H, 2 * (int64_t)H - (int64_t)row * H };
    LCD_Bounds cb;
    uint8_t    i, j;

    _LCD_BoundsInit(&cb);
    for (i = 0; i < 2; i++) {
        for (j = 0; j < 2; j++) {                               // 順時針轉回螢幕 (2 倍)，再換成像素
            _LCD_BoundsAdd(&cb, (int32_t)(((int64_t)m->px2 * UTILS_TRIG_ONE + eu[i] * m->c - ev[j] * m->s) / (2 * UTILS_TRIG_ONE)),
                                (int32_t)(((int64_t)m->py2 * UTILS_TRIG_ONE + eu[i] * m->s + ev[j] * m->c) / (2 * UTILS_TRIG_ONE)));
        }
    }
    cb.x0 -= LCD_ROT_MARGIN;
    cb.x1 += LCD_ROT_MARGIN;
    cb.y0 -= LCD_ROT_MARGIN;
    cb.y1 += LCD_ROT_MARGIN;
    sb->x0 = x - r; sb->x1 = x + r;
    sb->y0 = y - r; sb->y1 = y + r;
    _LCD_BoundsAnd(sb, cb.x0, cb.y0, cb.x1, cb.y1);
    _LCD_BoundsAnd(sb, g_lcd_clip.x0, g_lcd_clip.y0, g_lcd_clip.x1, g_lcd_clip.y1);
    return sb->x0 <= sb->x1 && sb->y0 <= sb->y1;
}

// 反推的原圖欄 u、列 v 在 w x h 的圖內
static inline bool _LCD_RotInside(int32_t u, int32_t v, int32_t w, int32_t h) {
    return u >= 0 && u < w && v >= 0 && v < h;
}

// 原圖 (u, v) 那一點 (翻面前的座標，要在圖內) 是 1 (墨色) 還是 0 (底色)
static inline bool _LCD_RotBit(const uint8_t *data, int32_t w, int32_t h, uint8_t flip, int32_t u, int32_t v) {
    if (flip & LCD_FLIP_H) u = w - 1 - u;
    if (flip & LCD_FLIP_V) v = h - 1 - v;
    return ((data[u + (v / LCD_PAGE_ROWS) * w] >> (v % LCD_PAGE_ROWS)) & 1u) != 0;
}

/* 同一列：顯存那一排 byte 與位元固定，墨色 / 底色先換成這一位元的 keep、flip (新值 = (舊值 & keep) ^ flip) */
typedef struct {
    uint8_t *line;
    uint8_t  bit, keep1, flip1, keep0, flip0;   // 1 = 墨色、0 = 底色
} LCD_RotRow;

static inline void _LCD_RotRowSet(LCD_RotRow *rr, int32_t Y, uint8_t ink, uint8_t paper) {
    rr->line  = &g_lcd_tv[(Y / LCD_PAGE_ROWS) * LCD_WIDTH];
    rr->bit   = (uint8_t)(1u << (Y % LCD_PAGE_ROWS));
    rr->keep1 = (uint8_t)(_LCD_InkKeep(ink) | (uint8_t)~rr->bit);
    rr->flip1 = (uint8_t)(_LCD_InkFlip(ink) & rr->bit);
    rr->keep0 = (uint8_t)(_LCD_InkKeep(paper) | (uint8_t)~rr->bit);
    rr->flip0 = (uint8_t)(_LCD_InkFlip(paper) & rr->bit);
}

// 畫一點：on = 原圖那一點是 1 (墨色) 或 0 (底色)
static inline void _LCD_RotPut(const LCD_RotRow *rr, int32_t X, bool on, uint8_t ink, uint8_t paper) {
    if (on) {
        rr->line[X] = (uint8_t)((rr->line[X] & rr->keep1) ^ rr->flip1);
        if (g_lcd_grey_on) _LCD_GreyPut((uint16_t)(rr->line + X - g_lcd_tv), rr->bit, ink);
    } else {
        rr->line[X] = (uint8_t)((rr->line[X] & rr->keep0) ^ rr->flip0);
        if (g_lcd_grey_on) _LCD_GreyPut((uint16_t)(rr->line + X - g_lcd_tv), rr->bit, paper);
    }
}

/* 旋轉要畫的來源：圖片 (data = 點陣、flip 照畫筆)，或字串 (把字串當成一張「字串條」圖片：
 * 寬 = (n - 1) x 步距 + 字寬、高 = 字高，字距欄與表外字元的位元都是 0，同 LCD_Text.c 的 _LCD_TextDraw) */
typedef struct {
    const uint8_t  *data;           // 圖片點陣 (字串時不用)
    const LCD_Font *font;           // 字串的字型 (圖片時不用)
    const char     *str;            // 字串 (圖片時不用)
    int32_t         w, h;           // 原尺寸寬高
    uint8_t         flip;           // 翻面 (照畫筆；字串整條翻)
} LCD_RotSrc;

// 字串條 (u, v) 那一點 (要在條內) 是 1 還是 0：先翻面，再取第 u / 步距 個字的第 u % 步距 欄
static inline bool _LCD_RotTextBit(const LCD_RotSrc *s, int32_t u, int32_t v) {
    const LCD_Font *f = s->font;
    int32_t         i, c;
    uint8_t         ch;

    if (s->flip & LCD_FLIP_H) u = s->w - 1 - u;
    if (s->flip & LCD_FLIP_V) v = s->h - 1 - v;
    i  = u / f->advance;
    c  = u - i * f->advance;
    ch = (uint8_t)s->str[i];
    if (c >= f->w || ch < f->first || ch > f->last) return false;
    return ((f->data[(ch - f->first) * (int32_t)f->w * ((f->h + LCD_PAGE_ROWS - 1) / LCD_PAGE_ROWS) +
                     c + (v / LCD_PAGE_ROWS) * f->w] >> (v % LCD_PAGE_ROWS)) & 1u) != 0;
}

/* 旋轉 (可放大、翻面)：掃描範圍裡每一點逆旋轉回原圖欄、列 (累加，不做除法)，在圖內才畫
 * 圖片與字串共用；text 是常數，展開兩份，圖片那份的逐點迴圈不多一個判斷 */
static inline __attribute__((always_inline)) void _LCD_RotScan(int16_t x, int16_t y, uint8_t anchor, const LCD_RotSrc *s,
                                                              int16_t deg, uint8_t scale, uint8_t ink, uint8_t paper, bool text) {
    const int32_t   W = s->w * scale, H = s->h * scale;
    const int32_t   w = s->w, h = s->h;
    const uint8_t  *data = s->data;
    const uint8_t   flip = s->flip;
    LCD_RotMap   m;
    LCD_RotStep  st;
    LCD_Bounds   sb;
    LCD_RotRow   rr;
    LCD_FloorAcc u, v, ur, vr;
    int32_t      X, Y, D;

    _LCD_RotMapSet(&m, x, y, anchor, W, H, deg, scale);
    if (!_LCD_RotScanBox(&sb, &m, x, y, anchor, W, H)) return;
    _LCD_RotMapStart(&m, sb.x0, sb.y0, &st);
    D = m.D;                        // D、w、h、data 用區域變數：寫顯存 (uint8_t*) 後編譯器不必每點重讀 m、img
    u = st.u;
    v = st.v;
    _LCD_BatchBegin();
    for (Y = sb.y0; Y <= sb.y1; Y++) {
        _LCD_RotRowSet(&rr, Y, ink, paper);
        ur = u;
        vr = v;
        for (X = sb.x0; X <= sb.x1; X++) {
            if (_LCD_RotInside(ur.q, vr.q, w, h) && _LCD_MaskHas(X, Y)) {
                _LCD_RotPut(&rr, X, text ? _LCD_RotTextBit(s, ur.q, vr.q) : _LCD_RotBit(data, w, h, flip, ur.q, vr.q), ink, paper);
            }
            _LCD_FloorAdd(&ur, &st.ux, D);
            _LCD_FloorAdd(&vr, &st.vx, D);
        }
        _LCD_FloorAdd(&u, &st.uy, D);
        _LCD_FloorAdd(&v, &st.vy, D);
    }
    _LCD_MarkDirty((int16_t)sb.x0, (int16_t)sb.x1, (int16_t)(sb.y0 / LCD_PAGE_ROWS), (int16_t)(sb.y1 / LCD_PAGE_ROWS));
    _LCD_BatchEnd();
}

static void _LCD_ImageRotate(int16_t x, int16_t y, uint8_t anchor, const LCD_Image *img, int16_t deg,
                             uint8_t scale, uint8_t flip, uint8_t ink, uint8_t paper) {
    LCD_RotSrc s;

    s.data = img->data; s.font = NULL; s.str = NULL;
    s.w = img->w; s.h = img->h; s.flip = flip;
    _LCD_RotScan(x, y, anchor, &s, deg, scale, ink, paper, false);
}

// 轉了或翻面的字串 (LCD_Text_PrintXY 用)：n 字 (>= 1)，以錨點 (x, y) 為軸，墨色 / 底色 / 倍率 / 翻面 / 旋轉照畫筆
void _LCD_TextRotate(int16_t x, int16_t y, const LCD_Font *f, const char *str, uint16_t n) {
    LCD_RotSrc s;

    s.data = NULL; s.font = f; s.str = str;
    s.w = (int32_t)(n - 1) * f->advance + f->w;
    s.h = f->h;
    s.flip = g_lcd_pen.flip;
    _LCD_RotScan(x, y, g_lcd_pen.anchor, &s, g_lcd_pen.rotate, g_lcd_pen.scale, g_lcd_pen.ink, g_lcd_pen.paper, true);
}

void LCD_Image_Draw(int16_t x, int16_t y, const LCD_Image *img) {
    int32_t W, H, tx, ty;
    uint8_t a = g_lcd_pen.anchor;

    if (img == NULL || img->data == NULL || img->w <= 0 || img->h <= 0) return;
    if (g_lcd_pen.rotate != 0) {
        _LCD_ImageRotate(x, y, a, img, g_lcd_pen.rotate, g_lcd_pen.scale, g_lcd_pen.flip, g_lcd_pen.ink, g_lcd_pen.paper);
        return;
    }
    W  = (int32_t)img->w * g_lcd_pen.scale;                         // 放大後的方框；錨點那一點不動 (放大的支點)
    H  = (int32_t)img->h * g_lcd_pen.scale;
    tx = x - W * (a % 3) / 2;                                   // 同 LCD_AnchorToTopLeft，但用 32 位元 (放大後可能超過 int16)
    ty = y - H * (a / 3) / 2;
    if (g_lcd_pen.scale == 1) {
        _LCD_ImageBlit(tx, ty, img, g_lcd_pen.flip, g_lcd_pen.ink, g_lcd_pen.paper);
    } else {
        _LCD_ImageBlitScaled(tx, ty, img, g_lcd_pen.scale, g_lcd_pen.flip, g_lcd_pen.ink, g_lcd_pen.paper);
    }
}
