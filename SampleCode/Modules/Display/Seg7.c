#include "Seg7.h"
#include "Utils.h"
#include <stdarg.h>
#include <stdio.h>
#include "Irq.h"
#include "NUC100Series.h"

#define SEG7_POS_COUNT    SEG7_COUNT
#define SEG7_NIBBLE_MSK   0x0Fu     // 低 4 位元 = 一位十六進位數
#define SEG7_TIME_MAX     99u       // 時鐘的小時 / 分鐘上限 (兩位數)
#define SEG7_TEXT_LEN_MAX 0xFFF0u   // 跑馬燈字串長度上限 (len + 5 不溢位 uint16_t)

// ---------------------------------------------------------
// 內部暫存器直接驅動 (擺脫 Seven_Segment.h 依賴)
// ---------------------------------------------------------
// 0~F 筆畫遮罩 (1 = 亮)：統一使用 Seg7_Shapes.h，取代 BSP 舊表 SEG_BUF
// (BSP 舊表的 '9' 少了底橫 D，與 Seg7_GetCharMask / VRAM 系列不一致)
static const uint8_t s_hex_digit_mask[16] = {
    S7_SHAPE_0, S7_SHAPE_1, S7_SHAPE_2, S7_SHAPE_3, S7_SHAPE_4, S7_SHAPE_5, S7_SHAPE_6, S7_SHAPE_7,
    S7_SHAPE_8, S7_SHAPE_9, S7_SHAPE_A, S7_SHAPE_B, S7_SHAPE_C, S7_SHAPE_D, S7_SHAPE_E, S7_SHAPE_F};

// 腳位：位選 COM = PC4 (pos0 最右) ~ PC7 (pos3 最左)，Active-High；
//       筆畫 = PE0 ~ PE7，Active-Low，第 i 支腳就是筆畫遮罩的 bit i (S7_C = BIT0 ... S7_G = BIT7，見 Seg7_Shapes.h)
// 一律逐支腳寫 (位元帶別名)：PC 埠的 PC12~15 是 LED4，整埠讀改寫會和它互相蓋掉
#define SEG7_COM_PORT_IDX   2u      // GPIO_PIN_DATA 的埠編號：PC
#define SEG7_COM_PIN_FIRST  4u      // pos0 = PC4，pos p = PC(4 + p)
#define SEG7_COM_PINS       (BIT4 | BIT5 | BIT6 | BIT7)
#define SEG7_SEG_PORT_IDX   4u      // GPIO_PIN_DATA 的埠編號：PE
#define SEG7_SEG_PIN_COUNT  8u      // PE0 ~ PE7
#define SEG7_SEG_PINS       (BIT0 | BIT1 | BIT2 | BIT3 | BIT4 | BIT5 | BIT6 | BIT7)
#define SEG7_COM_ON         1u
#define SEG7_COM_OFF        0u
#define SEG7_SEG_LIT        0u
#define SEG7_SEG_DARK       1u
#define SEG7_COM_PIN(pos)   GPIO_PIN_DATA(SEG7_COM_PORT_IDX, SEG7_COM_PIN_FIRST + (pos))
#define SEG7_SEG_PIN(i)     GPIO_PIN_DATA(SEG7_SEG_PORT_IDX, (i))

static void CloseSevenSegment(void) {
    for (uint8_t p = 0; p < SEG7_POS_COUNT; p++) SEG7_COM_PIN(p) = SEG7_COM_OFF;
}

// 第 i 支筆畫腳：遮罩 bit i 為 1 = 亮
static void _Seg7_WriteSegments(uint8_t lit_mask) {
    for (uint8_t i = 0; i < SEG7_SEG_PIN_COUNT; i++) {
        SEG7_SEG_PIN(i) = (lit_mask & (1u << i)) ? SEG7_SEG_LIT : SEG7_SEG_DARK;
    }
}

static void OpenSevenSegment(void) {
    GPIO_SetMode(PC, SEG7_COM_PINS, GPIO_PMD_OUTPUT);
    GPIO_SetMode(PE, SEG7_SEG_PINS, GPIO_PMD_OUTPUT);
    CloseSevenSegment();            // 初始化時強制全關，避免閃爍或常亮
    _Seg7_WriteSegments(S7_NONE);
}

// 單一輸出入口：關閉全部位選 → 寫入段碼 → 開啟指定位選
// 先關位選再改段碼，可避免前一格的筆畫短暫出現在新位置 (殘影)
static void _Seg7_Output(uint8_t pos, uint8_t lit_mask) {
    CloseSevenSegment();
    _Seg7_WriteSegments(lit_mask);
    if (pos < SEG7_POS_COUNT) SEG7_COM_PIN(pos) = SEG7_COM_ON;
}

// 0~15 對應筆畫遮罩；超出範圍回傳全滅 (修正 BSP 舊表 SEG_BUF[number] 越界讀取)
static uint8_t _Seg7_HexDigitMask(uint8_t number) {
    return (number < 16) ? s_hex_digit_mask[number] : S7_NONE;
}

// ---------------------------------------------------------
// 巢狀互斥深度計數器：標記前台是否正在執行阻塞同步型顯示 (Sync)，後台 1ms 心跳在此期間主動讓位，避免 GPIO 爭用與疊影
static volatile uint8_t s_seg7_sync_depth = 0;

static inline void _Seg7_Sync_Enter(void) {
    if (s_seg7_sync_depth == 0) {
        Seg7_Async_Stop(); // 1. 最外層進入：強制停止閃爍並結束影格表動畫、字串帶
    }
    s_seg7_sync_depth++; // 2. 深度累加，後台 1ms 心跳讓位
}

static inline void _Seg7_Sync_Exit(void) {
    if (s_seg7_sync_depth > 0) {
        s_seg7_sync_depth--;
        if (s_seg7_sync_depth == 0) {
            CloseSevenSegment(); // 3. 最外層退出：清空關閉掃描腳位，避免殘影或未開 Timer0 時單格過亮殘留
        }
    }
}

// ---------------------------------------------------------
// 共用格式化：輸出 4 格點亮遮罩 (out[0] = pos0 最右 ~ out[3] = pos3 最左，1 = 亮)
// Seg7_VRAM_Set* 寫入顯存、Seg7_Show* 交給阻塞掃描，兩者共用同一份格式邏輯
// ---------------------------------------------------------
// 4 個字元 (buf[0] = pos0) 轉點亮遮罩；空白與不支援的字元為全滅
static void _Seg7_CharsToLit(const char buf[4], uint8_t out[4]) {
    for (uint8_t p = 0; p < 4; p++) {
        out[p] = Seg7_GetCharMask(buf[p]);
    }
}

// 負號放在 n 格字元 (buf[0] 最低位) 最高位數字的前一格，最多到第 n 格 (那格是數字時蓋掉，呼叫端保證是 0)
static void _Seg7_PutMinus(char buf[4], uint8_t n) {
    uint8_t top = (uint8_t)(n - 1u);
    while (top > 0 && buf[top] == ' ') top--;
    buf[(top + 1u < n) ? top + 1u : top] = '-';
}

// 十進位整數排進 n 格字元 (buf[0] 最低位，n = 1 ~ 4)：放不下時顯示上限 (正數 10^n - 1；負號佔一格，負數 10^(n-1) - 1，
// 所以 1 格的負數只剩負號)；pad 時每格都放數字，否則放到最高位為止，其餘空白；最後放負號
static void _Seg7_FmtInt(int16_t val, uint8_t n, bool pad, char buf[4]) {
    static const uint16_t s_limit[5] = { 0, 9, 99, 999, 9999 };
    const bool is_neg = (val < 0);
    uint32_t num = is_neg ? (uint32_t)(-(int32_t)val) : (uint32_t)val;   // 無號除法：M0 沒有除法指令，無號的軟體除法較快
    const uint32_t limit = is_neg ? s_limit[n - 1u] : s_limit[n];
    if (num > limit) num = limit;
    for (uint8_t p = 0; p < n; p++) {
        if (pad || p == 0 || num != 0) {
            buf[p] = (char)('0' + num % 10u);
            num /= 10u;
        } else {
            buf[p] = ' ';
        }
    }
    if (is_neg) _Seg7_PutMinus(buf, n);
}

// 十進位 4 格：正數上限 9999、負數下限 -999；不補零時負號緊貼最高位數字，補零時負號固定在 pos3
static void _Seg7_FmtNumber(int16_t val, bool padded, uint8_t out[4]) {
    char buf[4];
    _Seg7_FmtInt(val, 4, padded, buf);
    _Seg7_CharsToLit(buf, out);
}

// 指定位數：最右邊 len 格放數字 (前導 0 照放)，其餘補 fill；len 0 = 全部補 fill，超過 4 只放最後 4 位
static void _Seg7_FmtNumberLen(uint32_t val, uint8_t len, char fill, uint8_t out[4]) {
    const uint8_t fill_mask = Seg7_GetCharMask(fill);
    for (uint8_t p = 0; p < 4; p++) {
        out[p] = (p < len) ? s_hex_digit_mask[val % 10u] : fill_mask;
        val /= 10u;
    }
}

// 帶小數點的 4 位數：0~9999 (超過顯示 9999)，dot_pos 0~3 (SEG7_DOT_NONE 或任何超過 3 的值 = 不顯示點)
// 小數點那一格與其右側一定顯示數字；左側沒有數字時依 pad 補 0 或留空白
static void _Seg7_FmtNumberDot(uint16_t val, uint8_t dot_pos, bool pad, uint8_t out[4]) {
    if (val > 9999) val = 9999;
    uint16_t rest = val;
    for (uint8_t p = 0; p < 4; p++) {
        bool must_show = (p == 0) || (dot_pos <= 3 && p <= dot_pos) || (rest != 0);
        out[p] = (must_show || pad) ? s_hex_digit_mask[rest % 10] : S7_NONE;
        rest /= 10;
    }
    if (dot_pos <= 3) out[dot_pos] |= S7_DP;
}

// N 進位 (2~16)：顯示最低 4 位數，10~15 顯示 A~F；進位不合法時全滅
static void _Seg7_FmtBaseN(uint16_t val, uint8_t base, bool padded, uint8_t out[4]) {
    if (base < 2 || base > 16) {
        for (uint8_t p = 0; p < 4; p++) out[p] = S7_NONE;
        return;
    }
    char digits[4];                                   // Utils_FormatBaseN：digits[0] 為最高位
    Utils_FormatBaseN(val, base, digits, 4, padded);
    const char buf[4] = { digits[3], digits[2], digits[1], digits[0] };
    _Seg7_CharsToLit(buf, out);
}

// 時鐘 HH.MM：分鐘固定 2 位；小時十位為 0 時 pad = true 補 0、false 留空白；小時個位帶小數點作分隔
// 超過 99 顯示 99 (不然十位會變成字母或空白)
static void _Seg7_FmtTime(uint8_t hour, uint8_t minute, bool pad, uint8_t out[4]) {
    if (hour > SEG7_TIME_MAX)   hour = SEG7_TIME_MAX;
    if (minute > SEG7_TIME_MAX) minute = SEG7_TIME_MAX;
    const char buf[4] = {
        (char)('0' + minute % 10), (char)('0' + minute / 10),
        (char)('0' + hour % 10),   (pad || hour / 10 != 0) ? (char)('0' + hour / 10) : ' '
    };
    _Seg7_CharsToLit(buf, out);
    out[2] |= S7_DP;
}

// 非負浮點數四捨五入到 decimals (0~3) 位、不含小數點排進 4 格字元 (buf[0] 最低位)，超過 limit 時顯示 limit；
// 補零全顯示；不補零時個位必顯示，小數點前後需要的位數也要顯示 (例如 0.12)
static void _Seg7_FloatDigits(float val, uint8_t decimals, uint16_t limit, bool padded, char buf[4]) {
    static const float    s_scale[4]   = { 1.0f, 10.0f, 100.0f, 1000.0f };
    static const uint16_t s_min_val[4] = { 0, 10, 100, 1000 };
    const float scaled = val * s_scale[decimals] + 0.5f;
    const uint16_t int_val = (scaled >= (float)limit) ? limit : (uint16_t)scaled;   // 先比大小再轉型：超出 uint16_t 的浮點轉型為未定義行為
    uint16_t rest = int_val;
    for (uint8_t p = 0; p < 4; p++) {
        const bool show = padded || p == 0 || int_val >= s_min_val[p] || decimals >= p;
        buf[p] = show ? (char)('0' + rest % 10) : ' ';
        rest /= 10;
    }
}

// 浮點數：四捨五入到 decimals (0~3) 位，正數上限 9999、負數上限 999 (皆不含小數點，負號佔一格)，超過時顯示上限；
// 小數點掛在 pos = decimals
static void _Seg7_FmtFloat(float val, uint8_t decimals, bool padded, uint8_t out[4]) {
    if (val != val) {                                 // NaN (例 0.0f / 0.0f)：顯示 "----" (轉型成整數是未定義行為)
        for (uint8_t p = 0; p < 4; p++) out[p] = S7_SHAPE_BAR_MID;
        return;
    }
    const bool is_negative = (val < 0.0f);
    if (decimals > 3) decimals = 3;

    char buf[4];
    _Seg7_FloatDigits(is_negative ? -val : val, decimals, is_negative ? 999u : 9999u, padded, buf);
    if (is_negative) _Seg7_PutMinus(buf, 4);         // pos3 已有數字時必為 0 (負數上限 999)，直接覆蓋
    _Seg7_CharsToLit(buf, out);
    if (decimals > 0) out[decimals] |= S7_DP;
}

// 字串：最多 4 字元，不滿 4 字時依 align 靠左或靠右
static void _Seg7_FmtString(const char *str, Seg7_Align align, uint8_t out[4]) {
    char buf[4] = {' ', ' ', ' ', ' '};
    uint8_t len = 0;
    while (str[len] != '\0' && len < 4) len++;
    for (uint8_t i = 0; i < len; i++) {
        buf[(align == SEG7_ALIGN_RIGHT) ? (uint8_t)(len - 1 - i) : (uint8_t)(3 - i)] = str[i];
    }
    _Seg7_CharsToLit(buf, out);
}

// ---------------------------------------------------------
// 共用阻塞掃描：4 格輪流點亮 (pos3 -> pos0，每格 3ms，一輪 12ms)，持續 duration_ms
// 進出自動讓位 (_Seg7_Sync_Enter / Exit)：背景 1ms 掃描暫停、背景動畫停止，結束時清空
// duration_ms 0 = SEG7_DEFAULT_SHOW_MS；不足一幀時掃一幀
// ---------------------------------------------------------
#define SEG7_SCAN_SLOT_US    3000u
#define SEG7_SCAN_FRAME_MS   12u

static void _Seg7_ScanFor(const uint8_t lit[4], uint32_t duration_ms) {
    _Seg7_Sync_Enter();
    if (duration_ms == 0) duration_ms = SEG7_DEFAULT_SHOW_MS;
    uint32_t count = duration_ms / SEG7_SCAN_FRAME_MS;
    if (count == 0) count = 1;                       // 至少一幀，方便放在 while(1) 內連續呼叫
    for (uint32_t i = 0; i < count; i++) {
        for (int8_t pos = 3; pos >= 0; pos--) {
            CloseSevenSegment();
            if (lit[pos] != S7_NONE) {
                _Seg7_Output((uint8_t)pos, lit[pos]);
            }
            CLK_SysTickDelay(SEG7_SCAN_SLOT_US);
        }
    }
    _Seg7_Sync_Exit();
}

void Seg7_Init(void) {
    s_seg7_sync_depth = 0;
    OpenSevenSegment();
    Seg7_Clear();
}

void Seg7_ShowDigit(uint8_t pos, uint8_t digit) {
    _Seg7_Output(pos, _Seg7_HexDigitMask(digit));   // 0~9 數字、10~15 顯示 A~F，超出範圍全滅
}

// ============================================
// 終極字元與跑馬燈功能
// ============================================

// ASCII 轉筆畫遮罩 (1 = 亮)；英文字母大小寫共用同一個字形
uint8_t Seg7_GetCharMask(char c) {
    static const uint8_t s_letter_masks[26] = {
        S7_SHAPE_A, S7_SHAPE_B, S7_SHAPE_C, S7_SHAPE_D, S7_SHAPE_E, S7_SHAPE_F, S7_SHAPE_G,
        S7_SHAPE_H, S7_SHAPE_I, S7_SHAPE_J, S7_SHAPE_K, S7_SHAPE_L, S7_SHAPE_M, S7_SHAPE_N,
        S7_SHAPE_O, S7_SHAPE_P, S7_SHAPE_Q, S7_SHAPE_R, S7_SHAPE_S, S7_SHAPE_T, S7_SHAPE_U,
        S7_SHAPE_V, S7_SHAPE_W, S7_SHAPE_X, S7_SHAPE_Y, S7_SHAPE_Z};

    if (c >= '0' && c <= '9') return s_hex_digit_mask[c - '0'];
    if (c >= 'A' && c <= 'Z') return s_letter_masks[c - 'A'];
    if (c >= 'a' && c <= 'z') return s_letter_masks[c - 'a'];
    if (c == '-') return S7_SHAPE_BAR_MID;
    if (c == '_') return S7_SHAPE_BAR_BOT;
    return S7_NONE;                             // 空白與不支援的字元全滅
}

// 在指定格子顯示任何英數字
void Seg7_ShowChar(uint8_t pos, char c) {
    _Seg7_Output(pos, Seg7_GetCharMask(c));
}

// 字串帶窗口：從帶子位置 start 起取 4 個字 (start 在最左格 pos3)，輸出 4 格點亮遮罩
//   TAPE_PADDED：前後各接 4 格空白 (跑馬燈進退場)，帶子位置 0 ~ len + 4
//   TAPE_WRAP  ：頭尾相接 (start 須在 0 ~ len - 1)
//   TAPE_CLAMP ：超出字串的部分為空白
enum { TAPE_PADDED = 0, TAPE_WRAP, TAPE_CLAMP };

static void _Seg7_TapeWindow(const char *str, uint16_t len, int32_t start, uint8_t mode, uint8_t out[4]) {
    for (uint8_t k = 0; k < 4; k++) {
        int32_t i = start + k;
        char c = ' ';
        if (mode == TAPE_WRAP) {
            if (len > 0) c = str[(uint32_t)i % len];
        } else {
            if (mode == TAPE_PADDED) i -= 4;
            if (i >= 0 && i < (int32_t)len) c = str[i];
        }
        out[3 - k] = Seg7_GetCharMask(c);
    }
}

// ============================================
// 自訂形狀封裝 (Custom Shapes)
// ============================================
void Seg7_ShowCustomShape(uint8_t pos, uint8_t shape_mask) {
    _Seg7_Output(pos, shape_mask);              // shape_mask：1 = 亮 (S7_A ~ S7_G、S7_DP)
}

// ----------------------------------------------------------------------------
// 2. 阻塞同步層 (Sync / Blocking)：格式化成 4 格遮罩後交給 _Seg7_ScanFor 掃描
// ----------------------------------------------------------------------------
void Seg7_Sync_ShowNumber(int16_t val, bool pad, uint32_t duration_ms) {
    uint8_t lit[4];
    _Seg7_FmtNumber(val, pad, lit);
    _Seg7_ScanFor(lit, duration_ms);
}

void Seg7_Sync_ShowNumberDot(uint16_t val, uint8_t dot_pos, bool pad, uint32_t duration_ms) {
    uint8_t lit[4];
    _Seg7_FmtNumberDot(val, dot_pos, pad, lit);
    _Seg7_ScanFor(lit, duration_ms);
}

void Seg7_Sync_ShowFloat(float val, uint8_t decimals, bool pad, uint32_t duration_ms) {
    uint8_t lit[4];
    _Seg7_FmtFloat(val, decimals, pad, lit);
    _Seg7_ScanFor(lit, duration_ms);
}

void Seg7_Sync_ShowHex(uint16_t val, bool pad, uint32_t duration_ms) {
    Seg7_Sync_ShowBaseN(val, 16, pad, duration_ms);
}

void Seg7_Sync_ShowBinary(int16_t val, bool pad, uint32_t duration_ms) {
    Seg7_Sync_ShowBaseN((uint16_t)val & SEG7_NIBBLE_MSK, 2, pad, duration_ms);   // 低 4 位元 (負數為二補數)
}

void Seg7_Sync_ShowBaseN(uint16_t val, uint8_t base, bool pad, uint32_t duration_ms) {
    uint8_t lit[4];
    _Seg7_FmtBaseN(val, base, pad, lit);             // 進位不合法 (非 2~16) 時全滅
    _Seg7_ScanFor(lit, duration_ms);
}

void Seg7_Sync_ShowTime(uint8_t hour, uint8_t minute, bool pad, uint32_t duration_ms) {
    uint8_t lit[4];
    _Seg7_FmtTime(hour, minute, pad, lit);
    _Seg7_ScanFor(lit, duration_ms);
}

void Seg7_Sync_ShowString(const char *str, Seg7_Align align, uint32_t duration_ms) {
    if (!str) return;
    uint8_t lit[4];
    _Seg7_FmtString(str, align, lit);
    _Seg7_ScanFor(lit, duration_ms);
}

void Seg7_Sync_Show4Shapes(uint8_t s3, uint8_t s2, uint8_t s1, uint8_t s0, uint32_t duration_ms) {
    const uint8_t lit[4] = { s0, s1, s2, s3 };       // 1 = 亮 (S7_A ~ S7_G、S7_DP)
    _Seg7_ScanFor(lit, duration_ms);
}

void Seg7_Sync_ScrollText(const char *str, Seg7_Dir dir, uint32_t step_ms) {
    if (!str) return;
    if (step_ms == 0) step_ms = SEG7_DEFAULT_SCROLL_STEP_MS;
    uint16_t len = 0;
    while (str[len] != '\0' && len < SEG7_TEXT_LEN_MAX) len++;
    const uint16_t steps = (uint16_t)(len + 5u);   // 進場 4 格空白 + 字串 + 退場 4 格空白，窗口共 len + 5 個位置

    _Seg7_Sync_Enter();                             // 整輪期間背景掃描讓位，幀與幀之間不閃回 VRAM
    for (uint16_t i = 0; i < steps; i++) {
        const int32_t start = (dir == SEG7_DIR_RIGHT_TO_LEFT) ? (int32_t)i : (int32_t)(steps - 1u - i);
        uint8_t lit[4];
        _Seg7_TapeWindow(str, len, start, TAPE_PADDED, lit);
        _Seg7_ScanFor(lit, step_ms);
    }
    _Seg7_Sync_Exit();
}

// ============================================
// 外圈繞圈路徑 (Circle Path，見 Seg7_Shapes.h)
// ============================================
const uint8_t S7_CIRCLE_PATH[S7_CIRCLE_PATH_LEN] = {S7_A, S7_B, S7_C, S7_D, S7_E, S7_F};

// ============================================
// 顯存 (VRAM) 與非阻塞中斷掃描引擎
// ============================================
// 四格顯存緩衝區 (pos 0: 最右, pos 3: 最左，值為點亮遮罩，1=亮)
static volatile uint8_t s_seg7_vram[4] = {0, 0, 0, 0};
// 4 格點亮遮罩寫入顯存
static void _Seg7_VRAM_Write(const uint8_t lit[4]) {
    for (uint8_t p = 0; p < 4; p++) {
        s_seg7_vram[p] = lit[p];
    }
}

static const uint8_t s_seg7_blank[4] = { S7_NONE, S7_NONE, S7_NONE, S7_NONE };

// ----------------------------------------------------------------------------
// 顯示狀態
//   影格表動畫 (SetAnim)：只記「哪一組、第幾格」，換格由主程式呼叫 Seg7_VRAM_MoveFrame (不在中斷裡推進)
//   閃爍 (Blink)：疊加層，只在輸出時決定指定格子亮滅，不改顯存
//   字串帶 (SetTape)：手動移動的窗口
// 開始新設定前先把 active 關掉，設定完最後才打開，避免中斷讀到一半的設定
// 指標本身也須 volatile：中斷會讀取，-Os 下非 volatile 的指標寫入可能被挪到開啟旗標之後
// ----------------------------------------------------------------------------
static const Seg7_Frames * volatile s_anim = NULL;
static volatile uint8_t             s_anim_idx = 0;

static volatile uint8_t  s_blink_pos_mask = 0;
static volatile uint32_t s_blink_on_ms = 0;
static volatile uint32_t s_blink_off_ms = 0;
static volatile uint32_t s_blink_timer_ms = 0;
static volatile uint8_t  s_blink_count = 0;
static volatile bool     s_blink_is_on = true;
static volatile bool     s_blink_active = false;

static const char * volatile s_tape_str = NULL;
static volatile uint16_t s_tape_len = 0;
static volatile uint16_t s_tape_pos = 0;
static volatile bool     s_tape_wrap = false;
static volatile bool     s_tape_active = false;

// 結束影格表動畫與字串帶 (閃爍不動)：所有 Seg7_VRAM_* 寫入的第一步
static void _Seg7_StopContent(void) {
    s_anim        = NULL;
    s_tape_active = false;
}

// 閃爍 (疊加層) 過 1 ms：亮 on_ms → 滅 off_ms 為一次，閃完 count 次恢復常亮
static void _Seg7_BlinkTick(void) {
    if (!s_blink_active) return;
    s_blink_timer_ms++;
    if (s_blink_is_on) {
        if (s_blink_timer_ms >= s_blink_on_ms) {
            s_blink_timer_ms = 0;
            s_blink_is_on = false;
        }
    } else if (s_blink_timer_ms >= s_blink_off_ms) {
        s_blink_timer_ms = 0;
        s_blink_is_on = true;
        if (s_blink_count > 0 && --s_blink_count == 0) {
            s_blink_active = false;
        }
    }
}

void Seg7_Task_1ms(void) {
    static uint8_t scan_pos = 0;

    // 互斥保護：若前台正在跑阻塞式顯示 (Sync)，後台 1ms 心跳暫停輸出，避免 GPIO 腳位衝突與疊影！
    if (s_seg7_sync_depth > 0) {
        return;
    }
    scan_pos = (uint8_t)((scan_pos + 1u) % SEG7_POS_COUNT); // 0 -> 1 -> 2 -> 3 循環

    _Seg7_BlinkTick();

    // 硬體輸出：閃爍熄滅期間，被選到的格子送全滅
    uint8_t out_mask = s_seg7_vram[scan_pos];
    if (s_blink_active && !s_blink_is_on && (s_blink_pos_mask & (1u << scan_pos))) {
        out_mask = S7_NONE;
    }
    Seg7_ShowCustomShape(scan_pos, out_mask);
}

void Seg7_Clear(void) {
    Seg7_Async_Stop();
    s_seg7_vram[0] = 0;
    s_seg7_vram[1] = 0;
    s_seg7_vram[2] = 0;
    s_seg7_vram[3] = 0;
    CloseSevenSegment();
}

void Seg7_VRAM_Set(uint8_t pos, uint8_t shape_mask) {
    _Seg7_StopContent();
    if (pos < 4) {
        s_seg7_vram[pos] = shape_mask;
    }
}

void Seg7_VRAM_Append(uint8_t pos, uint8_t shape_mask) {
    _Seg7_StopContent();
    if (pos < 4) {
        s_seg7_vram[pos] |= shape_mask;
    }
}

void Seg7_VRAM_Erase(uint8_t pos, uint8_t shape_mask) {
    _Seg7_StopContent();
    if (pos < 4) {
        s_seg7_vram[pos] &= ~shape_mask;
    }
}

void Seg7_VRAM_Set4(uint8_t s3, uint8_t s2, uint8_t s1, uint8_t s0) {
    _Seg7_StopContent();
    s_seg7_vram[3] = s3;
    s_seg7_vram[2] = s2;
    s_seg7_vram[1] = s1;
    s_seg7_vram[0] = s0;
}

// 一格影格 {pos3, pos2, pos1, pos0} 寫進顯存 (顯存索引 0 = pos0)
static void _Seg7_VramFrame(const uint8_t frame[SEG7_COUNT]) {
    s_seg7_vram[3] = frame[0];
    s_seg7_vram[2] = frame[1];
    s_seg7_vram[1] = frame[2];
    s_seg7_vram[0] = frame[3];
}

void Seg7_VRAM_SetFrame(const uint8_t frame[SEG7_COUNT]) {
    if (frame == NULL) return;
    _Seg7_StopContent();
    _Seg7_VramFrame(frame);
}

// 影格表動畫：顯示第 idx 格 (不經 _Seg7_StopContent，動畫繼續)
static void _Seg7_AnimShow(const Seg7_Frames *anim, uint8_t idx) {
    s_anim_idx = idx;
    _Seg7_VramFrame(anim->frames[idx]);
}

void Seg7_VRAM_SetAnim(const Seg7_Frames *anim) {
    if (anim == NULL || anim->frames == NULL || anim->count == 0) return;
    _Seg7_StopContent();
    _Seg7_AnimShow(anim, 0);
    s_anim = anim;
}

void Seg7_VRAM_MoveFrame(int16_t delta) {
    // 關中斷：按鍵回呼可能在中途 SetAnim 換成格數較少的另一組，格數與指標要一起讀
    const uint32_t irq = Irq_Lock();
    const Seg7_Frames *anim = s_anim;
    if (anim != NULL) {
        const int32_t n = anim->count;
        _Seg7_AnimShow(anim, (uint8_t)((((int32_t)s_anim_idx + delta) % n + n) % n));
    }
    Irq_Unlock(irq);
}

int16_t Seg7_VRAM_GetFrame(void) {
    return (s_anim == NULL) ? -1 : (int16_t)s_anim_idx;
}

uint8_t Seg7_VRAM_Get(uint8_t pos) {
    if (pos < 4) {
        return s_seg7_vram[pos];
    }
    return 0;
}

/* ============================================================================
 * 顯存幾何變換與位元置換 (Transformations, 對齊 LED4)
 * ============================================================================
 */
void Seg7_VRAM_Reverse(void) {
        _Seg7_StopContent();
        uint8_t t0 = s_seg7_vram[0];
        uint8_t t1 = s_seg7_vram[1];
        s_seg7_vram[0] = s_seg7_vram[3];
        s_seg7_vram[1] = s_seg7_vram[2];
        s_seg7_vram[2] = t1;
        s_seg7_vram[3] = t0;
}

void Seg7_VRAM_Swap(uint8_t pos_a, uint8_t pos_b) {
        if (pos_a > 3 || pos_b > 3 || pos_a == pos_b) return;
        _Seg7_StopContent();
        uint8_t temp = s_seg7_vram[pos_a];
        s_seg7_vram[pos_a] = s_seg7_vram[pos_b];
        s_seg7_vram[pos_b] = temp;
}

void Seg7_VRAM_Invert(void) {
        _Seg7_StopContent();
        s_seg7_vram[0] = ~s_seg7_vram[0];
        s_seg7_vram[1] = ~s_seg7_vram[1];
        s_seg7_vram[2] = ~s_seg7_vram[2];
        s_seg7_vram[3] = ~s_seg7_vram[3];
}

/* ============================================================================
 * 4. 背景特效引擎 (Async)
 * ============================================================================
 */
void Seg7_Async_Blink(uint8_t pos_mask, uint32_t on_ms, uint32_t off_ms, uint8_t count) {
    pos_mask &= SEG7_POS_ALL;
    if (pos_mask == 0) return;
    s_blink_active   = false;                         // 先關再改參數，避免中斷讀到一半的設定
    s_blink_pos_mask = pos_mask;
    s_blink_on_ms    = (on_ms == 0)  ? SEG7_DEFAULT_BLINK_MS : on_ms;
    s_blink_off_ms   = (off_ms == 0) ? SEG7_DEFAULT_BLINK_MS : off_ms;
    s_blink_timer_ms = 0;
    s_blink_count    = count;
    s_blink_is_on    = true;
    s_blink_active   = true;
}

void Seg7_Async_StopBlink(void) {
    s_blink_active = false;
    s_blink_is_on  = true;
}

void Seg7_Async_Stop(void) {
    _Seg7_StopContent();
    Seg7_Async_StopBlink();
}

bool Seg7_Async_IsBusy(void) {
    return s_blink_active;
}

void Seg7_VRAM_SetChar(uint8_t pos, char c) {
    _Seg7_StopContent();
    if (pos < 4) {
        s_seg7_vram[pos] = Seg7_GetCharMask(c);
    }
}

void Seg7_VRAM_SetDigit(uint8_t pos, uint8_t digit) {
    Seg7_VRAM_Set(pos, _Seg7_HexDigitMask(digit));   // 0~9、10~15 顯示 A~F，超出範圍全滅 (同 Seg7_ShowDigit)
}

// 起訖格 (順序不拘) 排成 low ≤ high，各自夾到 0 ~ 3
static void _Seg7_Range(uint8_t start_pos, uint8_t end_pos, uint8_t *low, uint8_t *high) {
    const uint8_t hi = (start_pos >= end_pos) ? start_pos : end_pos;
    const uint8_t lo = (start_pos >= end_pos) ? end_pos : start_pos;
    *high = (hi > 3) ? 3 : hi;
    *low  = (lo > 3) ? 3 : lo;
}

// 規則同 Seg7_VRAM_SetNumber，寬度換成範圍的格數 (_Seg7_FmtInt)；只寫範圍內的格子
void Seg7_VRAM_SetRangeNumber(uint8_t start_pos, uint8_t end_pos, int16_t val, bool pad) {
    uint8_t low_pos, high_pos;
    char buf[4];
    _Seg7_StopContent();
    _Seg7_Range(start_pos, end_pos, &low_pos, &high_pos);
    _Seg7_FmtInt(val, (uint8_t)(high_pos - low_pos + 1u), pad, buf);
    for (uint8_t p = low_pos; p <= high_pos; p++) {
        s_seg7_vram[p] = Seg7_GetCharMask(buf[p - low_pos]);
    }
}

void Seg7_VRAM_SetRangeHex(uint8_t start_pos, uint8_t end_pos, uint16_t val, bool pad) {
    uint8_t low_pos, high_pos;
    _Seg7_StopContent();
    _Seg7_Range(start_pos, end_pos, &low_pos, &high_pos);

    uint16_t num = val;                               // 放不下時只顯示低位
    for (uint8_t p = low_pos; p <= high_pos; p++) {
        if (pad || p == low_pos || num != 0) {
            Seg7_VRAM_SetDigit(p, (uint8_t)(num & SEG7_NIBBLE_MSK));
        } else {
            Seg7_VRAM_SetChar(p, ' ');
        }
        num >>= 4;
    }
}

void Seg7_VRAM_SetString(const char *str, Seg7_Align align) {
    _Seg7_StopContent();
    if (!str) {
        Seg7_Clear();
        return;
    }
    uint8_t lit[4];
    _Seg7_FmtString(str, align, lit);
    _Seg7_VRAM_Write(lit);
}

void Seg7_VRAM_Printf(Seg7_Align align, const char *fmt, ...) {
    char buf[SEG7_COUNT + 1];                         // 七段只有 4 格：vsnprintf 只留前 4 字
    va_list args;
    if (!fmt) {
        Seg7_VRAM_SetString(NULL, align);
        return;
    }
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    Seg7_VRAM_SetString(buf, align);
}

void Seg7_VRAM_SetNumber(int16_t val, bool pad) {
    _Seg7_StopContent();
    uint8_t lit[4];
    _Seg7_FmtNumber(val, pad, lit);
    _Seg7_VRAM_Write(lit);
}

void Seg7_VRAM_SetNumberLen(uint32_t val, uint8_t len, char fill) {
    _Seg7_StopContent();
    uint8_t lit[4];
    _Seg7_FmtNumberLen(val, len, fill, lit);
    _Seg7_VRAM_Write(lit);
}

void Seg7_VRAM_SetNumberDot(uint16_t val, uint8_t dot_pos, bool pad) {
    _Seg7_StopContent();
    uint8_t lit[4];
    _Seg7_FmtNumberDot(val, dot_pos, pad, lit);
    _Seg7_VRAM_Write(lit);
}

void Seg7_VRAM_SetFloat(float val, uint8_t decimals, bool pad) {
    _Seg7_StopContent();
    uint8_t lit[4];
    _Seg7_FmtFloat(val, decimals, pad, lit);
    _Seg7_VRAM_Write(lit);
}

void Seg7_VRAM_SetBaseN(uint16_t val, uint8_t base, bool pad) {
    _Seg7_StopContent();
    uint8_t lit[4];                                   // 進位不合法時 _Seg7_FmtBaseN 給全滅 (閃爍不停，同其他寫入)
    _Seg7_FmtBaseN(val, base, pad, lit);
    _Seg7_VRAM_Write(lit);
}

void Seg7_VRAM_SetHex(uint16_t val, bool pad) {
    Seg7_VRAM_SetBaseN(val, 16, pad);
}

void Seg7_VRAM_SetBinary(int16_t val, bool pad) {
    Seg7_VRAM_SetBaseN((uint16_t)val & SEG7_NIBBLE_MSK, 2, pad);   // 低 4 位元 (負數為二補數)
}

void Seg7_VRAM_SetTime(uint8_t hour, uint8_t minute, bool pad) {
    _Seg7_StopContent();
    uint8_t lit[4];
    _Seg7_FmtTime(hour, minute, pad, lit);
    _Seg7_VRAM_Write(lit);
}

// 筆畫遮罩轉回字元：忽略小數點；熄滅為 ' '；同形時數字優先；找不到為 '?'
static char _Seg7_MaskToChar(uint8_t mask) {
    static const char s_chars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-_";
    mask &= (uint8_t)~S7_DP;
    if (mask == S7_NONE) return ' ';
    for (uint8_t i = 0; s_chars[i] != '\0'; i++) {
        if (Seg7_GetCharMask(s_chars[i]) == mask) return s_chars[i];
    }
    return '?';
}

// 整排移一格並從另一端推入 in_mask，回傳被擠出去那格的遮罩
static uint8_t _Seg7_VRAM_ShiftMask(Seg7_Dir dir, uint8_t in_mask) {
    uint8_t out;
    if (dir == SEG7_DIR_RIGHT_TO_LEFT) {              // 往左移：pos3 擠出、pos0 推入
        out = s_seg7_vram[3];
        s_seg7_vram[3] = s_seg7_vram[2];
        s_seg7_vram[2] = s_seg7_vram[1];
        s_seg7_vram[1] = s_seg7_vram[0];
        s_seg7_vram[0] = in_mask;
    } else {                                          // 往右移：pos0 擠出、pos3 推入
        out = s_seg7_vram[0];
        s_seg7_vram[0] = s_seg7_vram[1];
        s_seg7_vram[1] = s_seg7_vram[2];
        s_seg7_vram[2] = s_seg7_vram[3];
        s_seg7_vram[3] = in_mask;
    }
    return out;
}

void Seg7_VRAM_Shift(Seg7_Dir dir, bool wrap) {
    _Seg7_StopContent();
    uint8_t out = _Seg7_VRAM_ShiftMask(dir, S7_NONE);
    if (wrap) {
        s_seg7_vram[(dir == SEG7_DIR_RIGHT_TO_LEFT) ? 0 : 3] = out;   // 擠出去的補到另一端
    }
}

// 一組上下對應的筆畫：往上移時 low 移到 high，往下移時 high 移到 low
static inline uint8_t _Seg7_MoveV(uint8_t m, uint8_t low, uint8_t high, bool up) {
    if (up) return (m & low) ? high : 0u;
    return (m & high) ? low : 0u;
}

// 一格的筆畫上下移一排 (小數點不動)：橫線 A / G / D 三排、直線上半 F B 與下半 E C 兩排；wrap 時頂端與底端互相繞回
static uint8_t _Seg7_ShiftMaskV(uint8_t m, Seg7_VDir dir, bool wrap) {
    const bool up = (dir == SEG7_DIR_UP);
    uint8_t out = (uint8_t)(m & S7_DP);
    out |= _Seg7_MoveV(m, S7_G, S7_A, up) | _Seg7_MoveV(m, S7_D, S7_G, up)
         | _Seg7_MoveV(m, S7_E, S7_F, up) | _Seg7_MoveV(m, S7_C, S7_B, up);
    if (wrap) {
        out |= _Seg7_MoveV(m, S7_A, S7_D, up) | _Seg7_MoveV(m, S7_F, S7_E, up) | _Seg7_MoveV(m, S7_B, S7_C, up);
    }
    return out;
}

void Seg7_VRAM_ShiftVertical(Seg7_VDir dir, bool wrap) {
    if (dir != SEG7_DIR_UP && dir != SEG7_DIR_DOWN) return;
    _Seg7_StopContent();
    for (uint8_t p = 0; p < 4u; p++) {
        s_seg7_vram[p] = _Seg7_ShiftMaskV(s_seg7_vram[p], dir, wrap);
    }
}

char Seg7_VRAM_PushChar(Seg7_Dir dir, char c) {
    _Seg7_StopContent();
    return _Seg7_MaskToChar(_Seg7_VRAM_ShiftMask(dir, Seg7_GetCharMask(c)));
}

char Seg7_VRAM_GetChar(uint8_t pos) {
    if (pos > 3) return ' ';
    return _Seg7_MaskToChar(s_seg7_vram[pos]);
}

// ----------------------------------------------------------------------------
// 字串帶 (Tape)：長字串放在帶子上，顯示器是 4 格窗口，手動左右移動
// ----------------------------------------------------------------------------
static void _Seg7_TapeShow(void) {
    uint8_t lit[4];
    _Seg7_TapeWindow(s_tape_str, s_tape_len, (int32_t)s_tape_pos, s_tape_wrap ? TAPE_WRAP : TAPE_CLAMP, lit);
    _Seg7_VRAM_Write(lit);
}

void Seg7_VRAM_SetTape(const char *str, bool wrap) {
    _Seg7_StopContent();
    if (str == NULL || str[0] == '\0') {
        _Seg7_VRAM_Write(s_seg7_blank);
        return;
    }
    uint16_t len = 0;
    while (str[len] != '\0' && len < SEG7_TEXT_LEN_MAX) len++;
    s_tape_str    = str;
    s_tape_len    = len;
    s_tape_pos    = 0;
    s_tape_wrap   = wrap;
    s_tape_active = true;
    _Seg7_TapeShow();
}

bool Seg7_VRAM_MoveTape(Seg7_Dir dir) {
    if (!s_tape_active) return false;
    const uint16_t len = s_tape_len;
    const uint16_t pos = s_tape_pos;
    if (dir == SEG7_DIR_RIGHT_TO_LEFT) {           // 字往左走：看後面的字
        if (s_tape_wrap) {
            s_tape_pos = (uint16_t)((pos + 1u) % len);
        } else {
            if ((uint32_t)pos + 4u >= len) return false;   // 最後一個字已在最右格
            s_tape_pos = (uint16_t)(pos + 1u);
        }
    } else {                                        // 字往右走：看前面的字
        if (s_tape_wrap) {
            s_tape_pos = (pos == 0) ? (uint16_t)(len - 1u) : (uint16_t)(pos - 1u);
        } else {
            if (pos == 0) return false;             // 第一個字已在最左格
            s_tape_pos = (uint16_t)(pos - 1u);
        }
    }
    _Seg7_TapeShow();
    return true;
}

uint16_t Seg7_VRAM_GetTapePos(void) {
    return s_tape_pos;
}

bool Seg7_VRAM_IsTapeActive(void) {
    return s_tape_active;
}
