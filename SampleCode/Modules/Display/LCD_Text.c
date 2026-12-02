/******************************************************************************
 * @file     LCD_Text.c
 * @brief    LCD 模組：字型與文字 (立即畫，照畫筆的字型、墨色、底色、倍率、錨點)
 *
 * @details  字型是資料 (LCD_Font)，文字先排成一條字形圖片再用圖片的畫法 (LCD_Shape.c) 貼上。
 *           字型表 LCD_Font.h 只由本檔 include：不印字的程式不會連結字型表。
 *           內部共用宣告見 LCD_Internal.h。
 ******************************************************************************/

#include "LCD_Internal.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "LCD_Font.h"  // 自有 8x16 / 5x7 字型表 (const，存於 Flash)

#define LCD_5X7_GAP          1                 // 5x7 字元間空白欄數 (字形本身用滿 5 欄)
#define LCD_5X7_PITCH        (LCD_FONT5X7_WIDTH + LCD_5X7_GAP)  // 5x7 每字步距 6 像素 (每行 21 字)
#define LCD_5X7_CELL_H       8                 // 5x7 字格高 (字形 7 列 + 底部 1 列空白)
#define LCD_5X7_GLYPH_H      7                 // 5x7 字形高 (字串方框用，不含底部空白列)
#define LCD_3X5_PITCH        (LCD_FONT3X5_WIDTH + 1)  // 3x5 每字步距 4 像素 (字距 1 欄，每行 32 字)
#define LCD_3X5_CELL_H       6                 // 3x5 字格高 (字形 5 列 + 底部 1 列空白，10 行)
#define LCD_3X5_GLYPH_H      5                 // 3x5 字形高
#define LCD_FONT8X16_HEIGHT  16                // 8x16 字高
#define LCD_PRINTF_BUF       (LCD_PRINTF_MAX_CHARS + 1)  // Printf 格式化緩衝 (含結尾 '\0')
#define LCD_KV_SEPARATOR     '\t'              // LCD_Text_PrintfLR 左右分隔 (只認第一個；字型沒有 '\t'，其餘的顯示為空白)
#define LCD_KV_COMPACT_JOIN  ':'               // 左右放不下一行時的緊湊格式連接字元

/* --- 共用資源常數 (宣告見 LCD.h 共用型別) --- */
const LCD_Font LCD_FONT_8X16 = LCD_FONT(LCD_FONT_FIRST_CHAR, LCD_FONT8X16_LAST_CHAR, LCD_FONT8X16_WIDTH,
                                        LCD_FONT8X16_HEIGHT, LCD_FONT8X16_WIDTH, LCD_FONT8X16_HEIGHT, LCD_Font8x16);
const LCD_Font LCD_FONT_5X7  = LCD_FONT(LCD_FONT_FIRST_CHAR, LCD_FONT5X7_LAST_CHAR, LCD_FONT5X7_WIDTH,
                                        LCD_5X7_GLYPH_H, LCD_5X7_PITCH, LCD_5X7_CELL_H, LCD_Font5x7);
const LCD_Font LCD_FONT_3X5  = LCD_FONT(LCD_FONT_FIRST_CHAR, LCD_FONT3X5_LAST_CHAR, LCD_FONT3X5_WIDTH,
                                        LCD_3X5_GLYPH_H, LCD_3X5_PITCH, LCD_3X5_CELL_H, LCD_Font3x5);

// 寫入顯存單一 Page 欄位並擴大髒區 (呼叫端須保證座標在範圍內；須在批次內呼叫；只寫遮罩內的位元；黑白兩色)
static inline void _LCD_PutByteInBounds(int16_t x, int16_t page, uint8_t data) {
    const uint16_t i = (uint16_t)(x + page * LCD_WIDTH);

    g_lcd_tv[i] = _LCD_MaskMerge(g_lcd_tv[i], data, x, page);
    if (g_lcd_grey_on) _LCD_GreyPut(i, _LCD_MaskOrAll(x, page), LCD_INK_WHITE);   // 灰階平面清掉 (這裡只寫黑白)
    _LCD_MarkDirty(x, x, page, page);
}

// 畫筆目前的字型 (NULL 換成預設 8x16)
static const LCD_Font *_LCD_Font(void) {
    return (g_lcd_pen.font != NULL) ? g_lcd_pen.font : &LCD_FONT_8X16;
}

/* --- 文字 --- */
void LCD_Pen_SetFont(const LCD_Font *font) {
    if (font == NULL || font->data == NULL || font->w == 0 || font->h == 0 || font->first > font->last ||
        font->advance < font->w || font->line_h < font->h) return;
    g_lcd_pen.font = font;
}

const LCD_Font *LCD_Pen_GetFont(void) {
    return _LCD_Font();
}

uint8_t LCD_Text_GetLineCount(void) {
    return (uint8_t)(LCD_HEIGHT / ((int32_t)_LCD_Font()->line_h * g_lcd_pen.scale));
}

uint8_t LCD_Text_GetLineChars(void) {
    return (uint8_t)(LCD_WIDTH / ((int32_t)_LCD_Font()->advance * g_lcd_pen.scale));
}

// 前 n 字的字串方框：寬 = (n - 1) x 步距 + 字寬、高 = 字高，都再乘倍率 (n = 0 時 0 x 0)
static void _LCD_TextSize(uint16_t n, int32_t *w, int32_t *h) {
    const LCD_Font *f = _LCD_Font();

    *w = (n == 0) ? 0 : ((int32_t)(n - 1) * f->advance + f->w) * g_lcd_pen.scale;
    *h = (n == 0) ? 0 : (int32_t)f->h * g_lcd_pen.scale;
}

LCD_Size LCD_Text_GetSize(const char *str) {
    size_t  n = (str != NULL) ? strlen(str) : 0;
    int32_t tw, th;
    LCD_Size s;

    if (n > LCD_TEXT_MAX_CHARS) n = LCD_TEXT_MAX_CHARS;
    _LCD_TextSize((uint16_t)n, &tw, &th);
    s.w = (int16_t)tw;
    s.h = (int16_t)th;
    return s;
}

/* 把字串看成一張「字串條」圖片：寬 = (n - 1) x 步距 + 字寬、高 = 字高 (原尺寸)，字距欄與表外字元的位元都是 0 (塗底色)
 * 只組螢幕看得到的那幾欄 (每次最多 LCD_TEXT_STRIP_BYTES)，整段交給圖片快速路徑：每個 Page 的準備只做一次，不是每個字一次
 * 墨色、底色、倍率照畫筆；不翻面、不旋轉 (轉了或翻面的字串由 LCD_Text_PrintXY 交給 _LCD_TextRotate；整行排版不翻不轉) */
#define LCD_TEXT_STRIP_BYTES  128   // 字串條暫存：字高 2 個 Page (8x16) 時一次 64 欄
static uint8_t s_text_strip[LCD_TEXT_STRIP_BYTES];   // 放全域不放堆疊 (堆疊只有 2KB)；主程式與掛鉤 (PendSV) 都會用，靠批次深度互斥：
// 下面先 _LCD_BatchBegin 才填緩衝，PendSV 看到深度 > 0 不會合成 (所以 _LCD_BatchBegin 不可往後挪)

static void _LCD_TextDraw(int32_t x, int32_t y, const char *str, uint16_t n) {
    const LCD_Font *f = _LCD_Font();
    const uint8_t sc = g_lcd_pen.scale;
    const int32_t pages = (f->h + LCD_PAGE_ROWS - 1) / LCD_PAGE_ROWS, gbytes = (int32_t)f->w * pages;
    const int32_t W = (int32_t)(n - 1) * f->advance + f->w;    // 字串條原尺寸寬
    int32_t u, u1, chunk, k, p, i, c, run, gl, j;
    uint8_t *const buf = s_text_strip, ch, *d;
    const uint8_t *g, *gp;
    LCD_Image strip;

    if (n == 0 || x >= LCD_WIDTH || y >= LCD_HEIGHT || x + W * sc <= 0 || y + (int32_t)f->h * sc <= 0) return;
    u  = (x < 0) ? -x / sc : 0;                                 // 第一個看得到的欄 (原尺寸)
    u1 = (LCD_WIDTH - 1 - x) / sc;                              // 最後一個看得到的欄 (x < LCD_WIDTH，不會是負數)
    if (u1 > W - 1) u1 = W - 1;
    chunk = LCD_TEXT_STRIP_BYTES / pages;
    i = u / f->advance;                                         // 欄 u 是第 i 個字的第 c 欄
    c = u - i * f->advance;
    strip.h    = f->h;
    strip.data = buf;
    _LCD_BatchBegin();
    while (u <= u1) {
        strip.w = (int16_t)((u1 - u + 1 < chunk) ? u1 - u + 1 : chunk);
        for (k = 0; k < strip.w; k += run) {                    // 一次放一個字 (或它在這段裡的部分)：字形欄照抄、字距欄填 0
            ch  = (uint8_t)str[i];
            g   = (ch >= f->first && ch <= f->last) ? &f->data[(ch - f->first) * gbytes] : NULL;
            run = f->advance - c;
            if (run > strip.w - k) run = strip.w - k;
            gl  = (c < f->w) ? f->w - c : 0;                    // 這段裡屬於字形的欄數
            if (gl > run) gl = run;
            for (p = 0; p < pages; p++) {
                d  = &buf[k + p * strip.w];
                gp = (g != NULL) ? &g[p * f->w + c] : NULL;
                for (j = 0; j < gl; j++)  d[j] = (gp != NULL) ? gp[j] : 0u;
                for (; j < run; j++)      d[j] = 0u;
            }
            c += run;
            if (c == f->advance) { c = 0; i++; }
        }
        if (sc == 1) _LCD_ImageBlit(x + u, y, &strip, LCD_FLIP_NONE, g_lcd_pen.ink, g_lcd_pen.paper);
        else         _LCD_ImageBlitScaled(x + u * sc, y, &strip, sc, LCD_FLIP_NONE, g_lcd_pen.ink, g_lcd_pen.paper);
        u += strip.w;
    }
    _LCD_BatchEnd();
}

void LCD_Text_PrintXY(int16_t x, int16_t y, const char *str) {
    size_t  n;
    int32_t w, h;
    const uint8_t a = g_lcd_pen.anchor;

    if (str == NULL || *str == '\0') return;
    n = strlen(str);
    if (n > LCD_TEXT_MAX_CHARS) n = LCD_TEXT_MAX_CHARS;
    if (g_lcd_pen.rotate != 0 || g_lcd_pen.flip != LCD_FLIP_NONE) {   // 跟著畫筆翻面、旋轉：整條字串當圖片，繞錨點轉
        _LCD_TextRotate(x, y, _LCD_Font(), str, (uint16_t)n);
        return;
    }
    _LCD_TextSize((uint16_t)n, &w, &h);
    _LCD_TextDraw(x - w * (a % LCD_ANCHOR_COLS) / 2, y - h * (a / LCD_ANCHOR_COLS) / 2, str, (uint16_t)n);   // 同 LCD_AnchorToTopLeft (32 位元)
}

void LCD_Text_PrintfXY(int16_t x, int16_t y, const char *fmt, ...) {
    char buf[LCD_PRINTF_BUF];
    va_list args;

    if (fmt == NULL) return;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    LCD_Text_PrintXY(x, y, buf);
}

void LCD_Text_PrintAt(int16_t x, int16_t y, LCD_Anchor anchor, const char *str) {
    const uint8_t saved = g_lcd_pen.anchor;

    if (anchor > LCD_ANCHOR_BR) return;
    g_lcd_pen.anchor = (uint8_t)anchor;   // 只借這一次 (旋轉 / 翻面的軸也跟著用這個錨點)
    LCD_Text_PrintXY(x, y, str);
    g_lcd_pen.anchor = saved;
}

void LCD_Text_PrintfAt(int16_t x, int16_t y, LCD_Anchor anchor, const char *fmt, ...) {
    char buf[LCD_PRINTF_BUF];
    va_list args;

    if (fmt == NULL) return;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    LCD_Text_PrintAt(x, y, anchor, buf);
}

/* 整行重畫，一行最多兩段字串 (各自的方框從行的上緣 x0 / x1 起，x0 + w0 <= x1)：
 * 行內兩個方框以外的地方先塗底色 (方框內由文字自己塗)，每個點只畫一次 (INVERT 也正確)；底色透明時不清行，只畫筆畫
 * 只有一段時第二段傳 x1 = LCD_WIDTH、n1 = 0 */
static void _LCD_TextRow(int16_t y, int16_t row_h, int32_t x0, const char *s0, uint16_t n0,
                         int32_t x1, const char *s1, uint16_t n1) {
    int32_t w0, h0, w1, h1;
    const uint8_t paper = g_lcd_pen.paper;

    _LCD_TextSize(n0, &w0, &h0);
    _LCD_TextSize(n1, &w1, &h1);
    _LCD_BatchBegin();
    if (paper != LCD_PAPER_NONE) {
        _LCD_FillRect(0, y, (int16_t)x0, row_h, paper);                                         // 第一段左邊
        _LCD_FillRect((int16_t)(x0 + w0), y, (int16_t)(x1 - x0 - w0), row_h, paper);            // 兩段之間
        _LCD_FillRect((int16_t)(x1 + w1), y, (int16_t)(LCD_WIDTH - x1 - w1), row_h, paper);     // 第二段右邊
        _LCD_FillRect((int16_t)x0, (int16_t)(y + h0), (int16_t)w0, (int16_t)(row_h - h0), paper); // 兩段下面 (5x7 第 8 列)
        _LCD_FillRect((int16_t)x1, (int16_t)(y + h1), (int16_t)w1, (int16_t)(row_h - h1), paper);
    }
    _LCD_TextDraw(x0, y, s0, n0);
    _LCD_TextDraw(x1, y, s1, n1);
    _LCD_BatchEnd();
}

// 第 line 行的上緣與行高；行超出螢幕回傳 false
static bool _LCD_TextLine(uint8_t line, int16_t *y, int16_t *row_h) {
    if (line >= LCD_Text_GetLineCount()) return false;
    *row_h = (int16_t)(_LCD_Font()->line_h * g_lcd_pen.scale);       // 行在螢幕內，不會超過 LCD_HEIGHT
    *y     = (int16_t)(line * *row_h);
    return true;
}

void LCD_Text_PrintLine(uint8_t line, LCD_Align align, const char *str) {
    size_t  n;
    int32_t w, h, x = 0;
    int16_t y, row_h;
    const uint8_t max = LCD_Text_GetLineChars();

    if (str == NULL || align > LCD_ALIGN_RIGHT || !_LCD_TextLine(line, &y, &row_h)) return;
    n = strlen(str);
    if (n > max) n = max;
    _LCD_TextSize((uint16_t)n, &w, &h);                         // n <= 每行字數，w <= LCD_WIDTH
    if (align == LCD_ALIGN_CENTER)     x = (LCD_WIDTH - w) / 2;
    else if (align == LCD_ALIGN_RIGHT) x = LCD_WIDTH - w;
    _LCD_TextRow(y, row_h, x, str, (uint16_t)n, LCD_WIDTH, NULL, 0);
}

void LCD_Text_PrintfLine(uint8_t line, LCD_Align align, const char *fmt, ...) {
    char buf[LCD_PRINTF_BUF];
    va_list args;

    if (fmt == NULL) return;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    LCD_Text_PrintLine(line, align, buf);
}

uint16_t LCD_Text_MarqueePos(const char *str, uint8_t cols, uint32_t elapsed_ms) {
    size_t   n = (str == NULL) ? 0u : strlen(str);
    uint32_t cycle, t;

    if (n <= cols) return 0u;
    cycle = (uint32_t)n + LCD_MARQUEE_GAP;                      // 一輪捲幾格
    t = elapsed_ms % (LCD_MARQUEE_HOLD_MS + cycle * LCD_MARQUEE_STEP_MS);
    if (t < LCD_MARQUEE_HOLD_MS) return 0u;
    return (uint16_t)(((t - LCD_MARQUEE_HOLD_MS) / LCD_MARQUEE_STEP_MS + 1u) % cycle);   // 最後一步回到 0 = 接回開頭
}

void LCD_Text_MarqueeCopy(char *buf, uint8_t cols, const char *str, uint16_t pos) {
    size_t n, cycle, k;
    uint8_t i;

    if (buf == NULL) return;
    if (str == NULL) str = "";
    n = strlen(str);
    if (n <= cols) {
        memcpy(buf, str, n + 1u);
        return;
    }
    cycle = n + LCD_MARQUEE_GAP;
    k = pos % cycle;
    for (i = 0; i < cols; i++) {
        buf[i] = (k < n) ? str[k] : ' ';
        if (++k == cycle) k = 0;
    }
    buf[cols] = '\0';
}

void LCD_Text_PrintLineMarquee(uint8_t line, LCD_Align align, const char *str, uint16_t pos) {
    char buf[LCD_PRINTF_BUF];
    uint8_t cols = LCD_Text_GetLineChars();

    if (str == NULL) return;
    if (strlen(str) <= cols) {
        LCD_Text_PrintLine(line, align, str);
        return;
    }
    if (cols > LCD_PRINTF_MAX_CHARS) cols = LCD_PRINTF_MAX_CHARS;
    LCD_Text_MarqueeCopy(buf, cols, str, pos);
    LCD_Text_PrintLine(line, LCD_ALIGN_LEFT, buf);
}

/* 左段靠左、右段靠右；左右加起來達到每行字數 (中間至少要空一格) 時改成緊湊格式 "左:右" 靠左，再超過截斷 */
void LCD_Text_PrintLR(uint8_t line, const char *left, const char *right) {
    char    buf[LCD_PRINTF_BUF];                                // 緊湊格式 (堆疊只有 2KB：不開 LCD_WIDTH 大小)
    size_t  nl, nr, k = 0;
    int32_t w, h;
    int16_t y, row_h;
    const uint8_t max = (LCD_Text_GetLineChars() < LCD_PRINTF_MAX_CHARS) ? LCD_Text_GetLineChars() : LCD_PRINTF_MAX_CHARS;

    if (left == NULL && right == NULL) return;
    if (left == NULL)  left  = "";
    if (right == NULL) right = "";
    if (!_LCD_TextLine(line, &y, &row_h)) return;
    nl = strlen(left);
    nr = strlen(right);
    // 直接呼叫整行函式，不經過 LCD_Text_PrintLine (少一層堆疊)
    if (nr == 0) {                                              // 沒有右段：整行靠左
        if (nl > LCD_Text_GetLineChars()) nl = LCD_Text_GetLineChars();
        _LCD_TextRow(y, row_h, 0, left, (uint16_t)nl, LCD_WIDTH, NULL, 0);
        return;
    }
    if (nl + nr >= LCD_Text_GetLineChars()) {
        while (k < max && *left != '\0')  buf[k++] = *left++;
        if (k < max)                      buf[k++] = LCD_KV_COMPACT_JOIN;
        while (k < max && *right != '\0') buf[k++] = *right++;
        _LCD_TextRow(y, row_h, 0, buf, (uint16_t)k, LCD_WIDTH, NULL, 0);
        return;
    }
    _LCD_TextSize((uint16_t)nr, &w, &h);
    _LCD_TextRow(y, row_h, 0, left, (uint16_t)nl, LCD_WIDTH - w, right, (uint16_t)nr);
}

// '\t' 只能在格式化之後找：va_list 交給 vsnprintf 用過就不能再用，無法先切 fmt 再分兩段格式化
void LCD_Text_PrintfLR(uint8_t line, const char *fmt, ...) {
    char buf[LCD_PRINTF_BUF], *sep;
    va_list args;

    if (fmt == NULL) return;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    sep = strchr(buf, LCD_KV_SEPARATOR);
    if (sep == NULL || sep[1] == '\0') {                        // 沒有右段：整行靠左 (結尾的 '\t' 顯示為空白)
        LCD_Text_PrintLine(line, LCD_ALIGN_LEFT, buf);
        return;
    }
    *sep = '\0';
    LCD_Text_PrintLR(line, buf, sep + 1);
}

// 不走畫筆、裁切與字串圖：5x7 字形本身就是一個 Page 的欄資料，逐欄直接寫進顯存 (連結代價只有 5x7 字型表 + 這個函式)
void LCD_Text_PrintBasic(uint8_t line, const char *str) {
    const uint8_t *glyph;
    uint8_t ch;
    int16_t x, c;

    if (line >= LCD_PAGES || str == NULL) return;
    _LCD_BatchBegin();
    for (x = 0; x < LCD_WIDTH; x += LCD_5X7_PITCH) {
        ch = (uint8_t)*str;
        if (ch != 0) str++;                         // 字串結束後整行剩下的欄位清白
        glyph = (ch >= LCD_FONT_FIRST_CHAR && ch <= LCD_FONT5X7_LAST_CHAR)
              ? &LCD_Font5x7[(ch - LCD_FONT_FIRST_CHAR) * LCD_FONT5X7_WIDTH] : NULL;
        for (c = 0; c < LCD_5X7_PITCH && x + c < LCD_WIDTH; c++) {
            _LCD_PutByteInBounds((int16_t)(x + c), line, (glyph != NULL && c < LCD_FONT5X7_WIDTH) ? glyph[c] : 0);
        }
    }
    _LCD_BatchEnd();
}
