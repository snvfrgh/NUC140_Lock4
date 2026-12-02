/******************************************************************************
 * @file     LCD.c
 * @brief    128x64 繪圖型液晶顯示器 (LCD) 驅動模組實作：控制器、螢幕、批次、合成、灰階、畫筆
 *
 * @details  模組分成四個檔 (內部共用宣告在 LCD_Internal.h)：
 *           LCD.c       控制器與 SPI3、螢幕設定、批次與髒區、背景刷新 (PendSV)、合成、灰階、錨點、畫筆
 *           LCD_Shape.c 圖形 (線、矩形、圓、多邊形 ...) 與圖片 (貼圖、放大、旋轉)
 *           LCD_Text.c  字型與文字
 *           LCD_Obj.c   物件與清單
 *           實作重點：
 *           1. 顯存 s_vram 是背景層：立即畫 (LCD_Rect_Fill、LCD_Text_PrintLine ...) 直接改它並記錄髒區
 *           2. 批次：繪圖函式包在 _LCD_BatchBegin/End 內，最外層結束時把髒區一次送出
 *              (_LCD_FlushRect：每頁一次定址、SS 持續拉低連續送出)
 *           3. 背景刷新 (LCD_Screen_SetFPS > 0 + 引擎模式)：1ms 心跳數滿一幀觸發 PendSV，在最低優先權送畫面
 *           4. 合成：每幀把背景複製到合成緩衝 s_comp，再畫每幀掛鉤 + 物件 (依圖層) 後送出，背景不動
 *           送出流程 (Docs/LCD_Render_Redesign.md)：模式每次現算 (_LCD_FrameOn、灰階、有沒有合成)，
 *           送什麼只由 _LCD_Render 決定，呼叫者只有最外層 _LCD_BatchEnd (同步) 與 PendSV (每幀)；
 *           例外：LCD_Screen_Present (SDBusy) 自己送整張、LCD_Init 清屏、控制器指令 _LCD_Cmd (關中斷直接送)
 *           5. 畫筆 g_lcd_pen：墨色、底色、錨點、翻面、倍率、旋轉、字型；圖形、圖片、文字都照它畫
 *           6. SPI3 時脈、腳位與控制器協定 (_LCD_Cmd / _LCD_CtrlInit) 都由本模組自己處理，不依賴 BSP
 ******************************************************************************/

#include "LCD_Internal.h"
#include <string.h>
#include "Utils.h"     // Utils_Sin1024 / Utils_Cos1024
#include "Irq.h"       // Irq_Lock / Irq_Unlock (背景刷新與主程式共用 SPI3、髒區)
#include "Timer0.h"    // Board_GetTime_ms (判斷引擎心跳是不是還在跳)

/* ============================================================================
 * 0. 私有定義與底層傳輸
 * ============================================================================
 */
/* --- 顯存 (模組私有；index = x + page * 128，bit0 為該 Page 最上列) --- */
static uint8_t s_vram[LCD_FRAMEBUFFER_SIZE];

/* --- 灰階 (FRC，LCD_Screen_SetGrey)：每點 5 階 = 黑白平面 + 2 張灰階平面
 *     灰階 1 ~ 3：g0 = 階數 bit0、g1 = 階數 bit1，黑白平面為 0；黑點、白點的灰階平面都是 0
 *     繪圖寫到「目標」平面：平常是背景 (s_vram + 背景灰階平面)，合成時換成合成緩衝
 *     灰階平面第一次開灰階時才接上 (沒用灰階的程式不連結那 4KB)；關著時灰階墨色當黑色畫 */
uint8_t *g_lcd_tv = s_vram;                  // 目標黑白平面
static uint8_t *s_tg0 = NULL, *s_tg1 = NULL;    // 目標灰階平面 (灰階開著才寫)
static uint8_t *s_bg_g0 = NULL, *s_bg_g1 = NULL;        // 背景灰階平面
static uint8_t *s_comp_g0 = NULL, *s_comp_g1 = NULL;    // 合成緩衝的灰階平面
volatile bool g_lcd_grey_on = false;
static const uint8_t *s_front_v = s_vram;       // 子畫面從這裡算：沒有合成 = 背景，有合成 = 合成緩衝
static const uint8_t *s_front_g0 = NULL, *s_front_g1 = NULL;

/* --- SPI3 傳輸協定：每筆 9 bit = 1 bit D/C + 8 bit 內容 --- */
#define LCD_SPI              SPI3
#define LCD_SPI_BITS         9                 // 每筆傳輸位元數
// SPI 時脈目標值 (實際值由 _LCD_SpiSetClock 換算，不超過此值)：12.5MHz = HCLK 50MHz / ((1 + 1) * 2)，整除無誤差
// 實測 (2026-10-24)：1.00 ~ 25MHz 共 7 級畫面皆正確；取 12.5MHz 保留 2 倍餘量 (全螢幕重畫約 1.5ms，供音樂遊戲使用)
#define LCD_SPI_HZ           12500000UL
#define LCD_SPI_DATA_FLAG    0x100             // 第 9 位元：1 = 顯示資料、0 = 指令

/* --- 控制器指令 (UC1601 系列) --- */
#define LCD_CMD_SET_BIAS     0xEB // Set BR (偏壓比)
#define LCD_CMD_SET_PM       0x81 // Set PM (對比度)，後接 1 byte 數值
#define LCD_CMD_SET_MAPPING  0xC0 // LCD 掃描方向 (MX = MY = 0)
#define LCD_CMD_FRAME_RATE   0xA0 // | LC3 (Set Frame Rate：0 = 76 Hz、1 = 95 Hz)
#define LCD_CMD_DISPLAY_OFF  0xAE // 關閉顯示 (顯存保留)
#define LCD_CMD_DISPLAY_ON   0xAF // 開啟顯示
#define LCD_CMD_INVERSE_OFF  0xA6 // 正常顯示 (Set Inverse Display, DC0 = 0)
#define LCD_CMD_INVERSE_ON   0xA7 // 反白顯示 (DC0 = 1)
#define LCD_CMD_ALL_ON_OFF   0xA4 // 依顯存顯示 (Set All-Pixel-ON, DC1 = 0)
#define LCD_CMD_ALL_ON_ON    0xA5 // 全部點亮 (DC1 = 1)
#define LCD_CMD_SCROLL_LINE  0x40 // | 捲動起始列 SL (0 ~ 63)
#define LCD_SCROLL_MASK      0x3F
#define LCD_CMD_PAGE_ADDR    0xB0 // | Page 位址 (0 ~ 7)
#define LCD_CMD_COL_MSB      0x10 // | 欄位址高 4 位元
#define LCD_CMD_COL_LSB      0x00 // | 欄位址低 4 位元

/* --- 控制器欄位址映射：控制器 132 欄，畫面 x = 0 ~ 127 反向對應欄 129 ~ 2 --- */
#define LCD_CTRL_COLUMNS     132
#define LCD_COL_OF_X(x)      ((uint8_t)(LCD_WIDTH + 1 - (x)))

/* --- 背光腳位 PD.14 (0 = 超亮、1 = 暗) 與上電復位等待 --- */
#define LCD_BL_PORT          PD
#define LCD_BL_BIT           BIT14
#define LCD_BL_PIN           PD14
#define LCD_RESET_WAIT_US    50000u            // LCD RC 復位電路 (C11 4.7uF) 約 47ms


/* --- 控制器設定 (控制器只能寫不能讀，送指令時同步記下，供 LCD_Get* 查詢；LCD_Init 還原) --- */
static bool    s_display_on  = true;
static uint8_t s_contrast    = LCD_CONTRAST_DEFAULT;
static LCD_ScanRate s_frame_rate = LCD_SCAN_RATE_76;
static bool    s_inverse_on  = false;
static bool    s_all_on      = false;
static uint8_t s_scroll_line = 0;

/* --- 底層傳輸 (取代 BSP lcdWriteCommand / lcdWriteData / lcdSetAddr / init_LCD / clear_LCD / draw_LCD) --- */
// 送出單筆 9-bit 傳輸 (不動 SS)：寫入 → 觸發 → 等待完成
static void _LCD_SpiWrite(uint16_t frame) {
    SPI_WRITE_TX0(LCD_SPI, frame);
    SPI_TRIGGER(LCD_SPI);
    while (SPI_IS_BUSY(LCD_SPI));
}

static void _LCD_Cmd(uint8_t cmd) {             // 單筆指令 (自帶 SS 拉低 / 釋放)
    uint32_t irq = Irq_Lock();                  // 背景刷新 (PendSV) 也用 SPI3：一筆指令送完前不可被插隊 (只送 1 筆約 1us；呼叫端限主程式，見 LCD.h)
    SPI_SET_SS0_LOW(LCD_SPI);
    _LCD_SpiWrite(cmd);
    SPI_SET_SS0_HIGH(LCD_SPI);
    Irq_Unlock(irq);
}

// 串流中送出位址 / 資料 (呼叫端負責在整段串流前後拉低 / 釋放 SS)
static void _LCD_StreamAddr(uint8_t page, uint8_t col) {   // Page 0 ~ 7、控制器欄 0 ~ 131
    _LCD_SpiWrite((uint8_t)(LCD_CMD_PAGE_ADDR | page));
    _LCD_SpiWrite((uint8_t)(LCD_CMD_COL_MSB | ((col >> 4) & LCD_NIBBLE_MASK)));
    _LCD_SpiWrite((uint8_t)(LCD_CMD_COL_LSB | (col & LCD_NIBBLE_MASK)));
}
static void _LCD_StreamData(uint8_t data) { _LCD_SpiWrite((uint16_t)(LCD_SPI_DATA_FLAG | data)); }

// 設定 SPI3 時脈 (時脈來源 HCLK，於 LCD_Init 設定)
// ※ StdDriver SPI_Open() 假設有 CNTRL2.BCn 位元 (f = 來源 / (DIVIDER + 1))，
//   但 NUC140VE3CN 無此位元 (實測寫入後讀回仍為 0)，
//   硬體實際為 f = 來源 / ((DIVIDER + 1) * 2)，導致 SPI_Open(1MHz) 實際只有 500kHz。
//   此處依實際公式重算 DIVIDER，並無條件進位，確保實際時脈不超過目標值。
static void _LCD_SpiSetClock(uint32_t hz) {
    uint32_t div = (SystemCoreClock + 2 * hz - 1) / (2 * hz);   // ceil(來源 / (2 * hz))
    if (div > 0) div -= 1;
    if (div > (SPI_DIVIDER_DIVIDER_Msk >> SPI_DIVIDER_DIVIDER_Pos))
        div = SPI_DIVIDER_DIVIDER_Msk >> SPI_DIVIDER_DIVIDER_Pos;
    LCD_SPI->DIVIDER = (LCD_SPI->DIVIDER & ~SPI_DIVIDER_DIVIDER_Msk) |
                       (div << SPI_DIVIDER_DIVIDER_Pos);
}

// SPI3 主控模式 + 控制器初始化 (指令序列與官方 init_LCD() 相同)
static void _LCD_CtrlInit(void) {
    SPI_Open(LCD_SPI, SPI_MASTER, SPI_MODE_0, LCD_SPI_BITS, LCD_SPI_HZ);
    _LCD_SpiSetClock(LCD_SPI_HZ);               // 修正 SPI_Open 在本晶片上的時脈 (見上方說明)
    SPI_DisableAutoSS(LCD_SPI);                 // SS 由程式手動控制
    _LCD_Cmd(LCD_CMD_SET_BIAS);
    _LCD_Cmd(LCD_CMD_SET_PM);
    _LCD_Cmd(LCD_CONTRAST_DEFAULT);
    _LCD_Cmd(LCD_CMD_SET_MAPPING);
    _LCD_Cmd(LCD_CMD_DISPLAY_ON);
}

// 清空顯存與控制器全部 132 欄 x 8 Page (含畫面外的 4 欄)：每頁一次定址 + 連續 132 筆
static void _LCD_ClearAll(void) {
    uint8_t page, col;
    memset(s_vram, 0, sizeof(s_vram));
    for (page = 0; page < LCD_PAGES; page++) {
        SPI_SET_SS0_LOW(LCD_SPI);
        _LCD_StreamAddr(page, 0);
        for (col = 0; col < LCD_CTRL_COLUMNS; col++) _LCD_StreamData(0);
        SPI_SET_SS0_HIGH(LCD_SPI);
    }
}

// 將顯存矩形區域 (x0 ~ x1、Page p0 ~ p1) 送到螢幕：每頁一次定址 + 連續寫入
// 欄位址每寫一筆自動 +1，而畫面 x 與欄位址反向，故由 x1 往 x0 遞減送出
// 全屏約 1000 筆，傳輸迴圈直接操作暫存器：每筆寫同一個啟動值，省下函式呼叫與 CNTRL 讀改寫
static void _LCD_FlushRect(const uint8_t *buf,
                           int16_t x0, int16_t x1, int16_t p0, int16_t p1) {
    int16_t x, page;
    for (page = p0; page <= p1; page++) {
        const uint8_t *src = &buf[x1 + page * LCD_WIDTH];
        uint32_t go;

        SPI_SET_SS0_LOW(LCD_SPI);
        _LCD_StreamAddr((uint8_t)page, LCD_COL_OF_X(x1));
        go = LCD_SPI->CNTRL | SPI_CNTRL_GO_BUSY_Msk;
        for (x = x1; x >= x0; x--) {
            SPI_WRITE_TX0(LCD_SPI, (uint32_t)LCD_SPI_DATA_FLAG | *src--);
            LCD_SPI->CNTRL = go;
            while (SPI_IS_BUSY(LCD_SPI));
        }
        SPI_SET_SS0_HIGH(LCD_SPI);
    }
}

/* --- 背景自動刷新 (重構階段 1)：引擎 1ms 心跳數滿一幀就觸發 PendSV，在最低優先權把髒區送到螢幕 ---
 * g_lcd_fps = 0 (預設)：與舊版相同，每次繪圖結束立刻送出
 * g_lcd_fps > 0       ：繪圖只改顯存、記髒區，PendSV 每幀送一次；主程式正在畫 (批次深度 > 0) 時跳過，下一個 1ms 再試 */
#define LCD_MS_PER_SECOND    1000u
volatile uint8_t  g_lcd_fps = 0;
static volatile uint16_t s_frame_ms = 0;      // 一幀幾 ms
static volatile uint16_t s_frame_elapsed = 0; // 這一幀已過幾 ms
// 到期旗標 (1ms 心跳設、PendSV 取走)：該送下一幀 / 下一張灰階子畫面了
#define LCD_DUE_FRAME  0x01u
#define LCD_DUE_GREY   0x02u
static volatile uint8_t  s_due = 0;
static volatile bool     s_engine_seen = false; // LCD_Task_1ms 被呼叫過 (引擎模式有接上)
static volatile uint32_t s_beat_ms = 0;          // 最後一次 LCD_Task_1ms 的系統毫秒
#define LCD_HEARTBEAT_STALE_MS 3u                // 超過這麼久沒心跳 = 引擎沒在推進 LCD (Timer0 停了或改接別的回呼)
// 合成 (背景 + 掛鉤 + 物件)：設定掛鉤或建立物件後才指向 _LCD_ComposeFrame，
// 用函式指標讓沒用到的程式不連結合成程式、1KB 備份緩衝與物件表
void (*volatile g_lcd_compose)(bool frame) = NULL;
void (*volatile g_lcd_obj_render)(void) = NULL;   // 第一個物件建立後指向 _LCD_ObjRenderAll
static LCD_DrawHook volatile s_draw_hook = NULL;      // 每幀掛鉤 (LCD_Screen_SetDrawHook)
volatile bool g_lcd_scene_dirty = false;           // 物件有變動 (背景沒變也要重新合成)
volatile bool g_lcd_composing = false;             // 正在合成 (掛鉤裡呼叫物件函式會被忽略；灰階子畫面等合成完才送)

// 引擎心跳還在跳：Timer0 在跑，而且最近幾 ms 內有呼叫 LCD_Task_1ms
// (只看「呼叫過」不夠：開過引擎後 Timer0 改接別的回呼，Timer0 還在跑但已經沒人推進 LCD)
static bool _LCD_HeartbeatAlive(void) {
    const uint32_t beat = s_beat_ms;            // 先讀心跳再讀時間：中間插進一拍也只會讓差值變小
    return s_engine_seen && (TIMER0->TCSR & TIMER_TCSR_CEN_Msk) != 0 && Board_GetTime_ms() - beat <= LCD_HEARTBEAT_STALE_MS;
}

/* --- 模式：每次現算 (不存變數)，心跳停了 / 恢復，下一次判斷就跟著變 ---
 *   幀觸發：_LCD_FrameOn() = 有設幀率且心跳活著 → PendSV 每幀送 (FRAME)；否則主程式最外層繪圖結束時同步送 (SYNC)
 *   輸出  ：g_lcd_grey_on → 灰階子畫面跟著心跳節拍送 (不看幀率)，繪圖結束不送
 *   內容  ：g_lcd_compose != NULL (有掛鉤或物件) → 背景 + 掛鉤 + 物件合成後送；否則只送背景髒區 */
static bool _LCD_FrameOn(void) {
    return g_lcd_fps != 0 && _LCD_HeartbeatAlive();
}

// 取走到期旗標 (mask 裡有設的位元)：讀和清在關中斷內一起做，1ms 心跳不會插在中間
static uint8_t _LCD_TakeDue(uint8_t mask) {
    const uint32_t irq = Irq_Lock();
    const uint8_t v = (uint8_t)(s_due & mask);
    s_due = (uint8_t)(s_due & ~v);
    Irq_Unlock(irq);
    return v;
}

static void _LCD_GreyDrop(void);
static inline void _LCD_Render(bool tick) __attribute__((always_inline));

/* --- 批次繪圖：先改顯存、記錄髒區，最外層結束時一次送出 (可巢狀) --- */
volatile uint8_t g_lcd_batch_depth = 0;    // PendSV 會讀：> 0 代表主程式畫到一半
int16_t g_lcd_dirty_x0 = LCD_WIDTH, g_lcd_dirty_x1 = -1;     // x0 > x1 代表無髒區
int16_t g_lcd_dirty_p0 = LCD_PAGES, g_lcd_dirty_p1 = -1;

static void _LCD_DirtyReset(void) {
    g_lcd_dirty_x0 = LCD_WIDTH; g_lcd_dirty_x1 = -1;
    g_lcd_dirty_p0 = LCD_PAGES; g_lcd_dirty_p1 = -1;
}

// 最外層結束：同步模式 (SYNC) 在這裡送，深度保持 1 直到送完 (PendSV 看到 > 0 不會插進來同時用 SPI)，送完才歸零；
// 每幀模式不送，但剛才因為正在畫而被跳過的幀 / 子畫面，畫完立刻再觸發 (主程式一直在畫也不會餓死畫面)
void _LCD_BatchEnd(void) {
    if (g_lcd_batch_depth == 0) return;             // 未配對的多餘呼叫：忽略 (防止深度下溢成 255 後永不送出)
    LCD_BARRIER();
    if (g_lcd_batch_depth > 1) {
        g_lcd_batch_depth--;
        return;
    }
    if (g_lcd_grey_on && !_LCD_HeartbeatAlive()) _LCD_GreyDrop();   // 心跳停了子畫面送不出去：灰階自動關掉，改直接送
    if (!_LCD_FrameOn()) _LCD_Render(false);
    LCD_BARRIER();
    g_lcd_batch_depth = 0;
    if ((_LCD_FrameOn() && (s_due & LCD_DUE_FRAME)) || (s_due & LCD_DUE_GREY)) SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;
}

// 整片顯存已直接改寫 (未逐點標記髒區)：標記全屏髒區；批次外立即送出，批次內等最外層 End 才送
static void _LCD_InvalidateAll(void) {
    _LCD_BatchBegin();
    g_lcd_dirty_x0 = 0; g_lcd_dirty_x1 = LCD_WIDTH - 1;
    g_lcd_dirty_p0 = 0; g_lcd_dirty_p1 = LCD_PAGES - 1;
    _LCD_BatchEnd();
}

// 背景刷新：主程式不在繪圖中才送髒區 (中途送會送出畫到一半的圖形)；跳過的幀由 LCD_Task_1ms 下一個 1ms 再觸發
// 合成超過一幀 (畫的東西太多)：合成途中又到期的那一幀直接跳過，從現在重新數一整幀，
// 主程式至少有一幀的時間可以跑 (不然 PendSV 一幀接一幀，主程式永遠輪不到)
static void _LCD_FrameOverrun(void) {
    uint32_t irq = Irq_Lock();                  // 1ms 心跳 (Timer0) 也會改這兩個值

    if (s_due & LCD_DUE_FRAME) {
        s_due = (uint8_t)(s_due & ~LCD_DUE_FRAME);
        s_frame_elapsed = 0;
    }
    Irq_Unlock(irq);
}

/* --- 灰階 FRC：4 張子畫面一輪，每張停留約一個 LCD 掃描週期 (約 13.065ms，實測會飄，可用 LCD_Screen_SetGreyPeriod 微調)
 *     灰階 k = 一輪裡 k 張是黑的；偶數列、奇數列相位差半圈，再加 2x2 交錯相位 (大面積不閃)
 *     1ms 心跳把時間累加成 0.1us 單位，超過週期就在 PendSV 送一張：平均週期不累積誤差，每張最多晚約 1ms
 *     有合成時，送完一張子畫面才合成 (合成緩衝不會在送到一半時被改) */
#define LCD_GREY_LEVELS  3                      // 灰階 1 ~ 3
#define LCD_ROWS_NONE    0x00                   // Page 資料：沒有列
#define LCD_ROWS_EVEN    0x55                   // 偶數列 (bit0、2、4、6)
#define LCD_ROWS_ODD     0xAA                   // 奇數列
static const uint8_t LCD_GREY_LEVEL_ROWS[LCD_GREY_LEVELS][LCD_GREY_SUBFRAMES] = {   // 灰階 1 ~ 3 在各相位的 Page 資料
    { LCD_ROWS_EVEN,     LCD_ROWS_NONE, LCD_ROWS_ODD,      LCD_ROWS_NONE },
    { LCD_ROWS_EVEN,     LCD_ROWS_EVEN, LCD_ROWS_ODD,      LCD_ROWS_ODD  },
    { LCD_PAGE_ALL_ROWS, LCD_ROWS_EVEN, LCD_PAGE_ALL_ROWS, LCD_ROWS_ODD  },
};
static const uint8_t LCD_GREY_PHASE[2][2] = { { 0, 2 }, { 3, 1 } };   // [Page 奇偶][欄奇偶] 的相位差：整片不閃、沒有固定移動方向
#define LCD_GREY_US10_PER_MS  10000u            // 1ms = 10000 個 0.1us
#define LCD_HEARTBEAT_WAIT_US 2000u             // 開灰階時等第一個 1ms 心跳最多多久
static volatile uint32_t s_grey_period = LCD_GREY_PERIOD_DEFAULT;   // 子畫面週期 (0.1us)
static uint32_t s_grey_acc = 0;                 // 累計還沒用掉的時間 (0.1us，只在 1ms 心跳裡改)
static uint8_t  s_grey_sub = 0;                 // 下一張是第幾張 (0 ~ 3)
static uint8_t  s_grey_contrast = LCD_CONTRAST_DEFAULT;   // 開灰階前的對比度 (關掉時還原)

// 送一張子畫面：每個 byte = 黑點 | 各灰階在這一張的列 (同一個 Page 只有欄奇偶兩種相位)
static void _LCD_GreySend(void) {
    const uint8_t *v = s_front_v, *g0 = s_front_g0, *g1 = s_front_g1;
    uint8_t lv[2][LCD_GREY_LEVELS], ph, k, a, b, odd;
    int16_t x, page;
    uint16_t i;

    for (page = 0; page < LCD_PAGES; page++) {
        uint32_t go;
        for (odd = 0; odd < 2; odd++) {
            ph = (uint8_t)((s_grey_sub + LCD_GREY_PHASE[page & 1][odd]) % LCD_GREY_SUBFRAMES);
            for (k = 0; k < LCD_GREY_LEVELS; k++) lv[odd][k] = LCD_GREY_LEVEL_ROWS[k][ph];
        }
        SPI_SET_SS0_LOW(LCD_SPI);
        _LCD_StreamAddr((uint8_t)page, LCD_COL_OF_X(LCD_WIDTH - 1));
        go = LCD_SPI->CNTRL | SPI_CNTRL_GO_BUSY_Msk;
        for (x = LCD_WIDTH - 1; x >= 0; x--) {                  // 欄位址和 x 反向 (同 _LCD_FlushRect)
            i   = (uint16_t)(x + page * LCD_WIDTH);
            a   = g0[i];
            b   = g1[i];
            odd = (uint8_t)(x & 1);
            SPI_WRITE_TX0(LCD_SPI, (uint32_t)LCD_SPI_DATA_FLAG |
                          (uint8_t)(v[i] | (lv[odd][0] & a & (uint8_t)~b) | (lv[odd][1] & b & (uint8_t)~a) | (lv[odd][2] & a & b)));
            LCD_SPI->CNTRL = go;
            while (SPI_IS_BUSY(LCD_SPI));
        }
        SPI_SET_SS0_HIGH(LCD_SPI);
    }
    s_grey_sub = (uint8_t)((s_grey_sub + 1u) % LCD_GREY_SUBFRAMES);
}

// 灰階子畫面到期就送一張：主程式同步合成到一半、或沒有合成而主程式正在改背景 (批次內) 時不送
// (等它結束，_LCD_BatchEnd 會再觸發)；有合成時子畫面來源是合成緩衝，批次中照送
static inline bool _LCD_GreyTick(void) __attribute__((always_inline));
static inline bool _LCD_GreyTick(void) {
    if (g_lcd_composing || (g_lcd_batch_depth != 0 && s_front_v == s_vram)) return false;
    if (!_LCD_TakeDue(LCD_DUE_GREY)) return false;
    _LCD_GreySend();
    return true;
}

// 背景刷新的一幀 (主程式不在批次內)：物件自動捲動 → 渲染 (跑掛鉤)；合成太久就跳過途中到期的那一幀
static inline void _LCD_FrameTick(void) __attribute__((always_inline));
static inline void _LCD_FrameTick(void) {
    g_lcd_batch_depth = 1;                          // 同同步合成：掛鉤裡的繪圖不會走到最外層 (不會在合成中再合成一次)
    LCD_BARRIER();
    _LCD_Render(true);
    LCD_BARRIER();
    g_lcd_batch_depth = 0;                          // 掛鉤裡沒配對的 BeginUpdate 也一起歸零 (畫面不會永久停住)
    if (g_lcd_compose != NULL) _LCD_FrameOverrun();
}

void PendSV_Handler(void) {
    if (g_lcd_grey_on && !_LCD_GreyTick()) return;  // 灰階：只在剛送完子畫面的同一拍做幀 (長合成落在兩張子畫面之間)
    if (_LCD_FrameOn() && g_lcd_batch_depth == 0 && _LCD_TakeDue(LCD_DUE_FRAME)) _LCD_FrameTick();
}

// 渲染：準備這一幀的內容並送出，唯一決定送什麼的地方
// tick = true：PendSV 的一幀 (跑掛鉤)；false：同步模式下主程式最外層繪圖結束 (不跑掛鉤)；呼叫端已把批次深度設成 1
// 內聯進兩個呼叫端：不多一層堆疊框 (合成 + 掛鉤的呼叫鏈很深，堆疊 2KB 不寬裕)
static inline void _LCD_Render(bool tick) {
    if (g_lcd_compose != NULL) {                    // 有掛鉤 / 物件：合成整個畫面後送 (沒掛鉤、背景與物件都沒變就不送)
        if ((tick && s_draw_hook != NULL) || g_lcd_scene_dirty || g_lcd_dirty_x0 <= g_lcd_dirty_x1) g_lcd_compose(tick);
        return;
    }
    if (g_lcd_dirty_x0 > g_lcd_dirty_x1) return;    // 背景沒有變動
    if (!g_lcd_grey_on) _LCD_FlushRect(s_vram, g_lcd_dirty_x0, g_lcd_dirty_x1, g_lcd_dirty_p0, g_lcd_dirty_p1);   // 灰階：子畫面會送
    _LCD_DirtyReset();
}

bool _LCD_SectorHas(const LCD_Sector *s, int32_t px, int32_t py) {
    const int32_t dx = px - s->xc, dy = py - s->yc;
    const int32_t from_s = s->sx * dy - s->sy * dx;                 // S x P
    const int32_t to_e   = dx * s->ey - dy * s->ex;                 // P x E

    if (!s->big) return from_s >= 0 && to_e >= 0;
    return !(from_s < 0 && to_e < 0);
}
LCD_Mask g_lcd_mask;

// 第 page 頁 x 欄的 8 列哪些在遮罩內 (位元 1 = 在)
uint8_t _LCD_MaskBits(int32_t x, int32_t page) {
    const int32_t dx = 2 * x - g_lcd_mask.sec.xc;
    int32_t py = 2 * page * LCD_PAGE_ROWS, rest, dy;
    uint8_t bits = 0, i;

    if (g_lcd_mask.type == LCD_MASK_CIRCLE) {
        rest = g_lcd_mask.rr - dx * dx;
        if (rest < 0) return 0;
        for (i = 0; i < LCD_PAGE_ROWS; i++, py += 2) {
            dy = py - g_lcd_mask.sec.yc;
            if (dy * dy <= rest) bits |= (uint8_t)(1u << i);
        }
        return bits;
    }
    for (i = 0; i < LCD_PAGE_ROWS; i++, py += 2)
        if (_LCD_SectorHas(&g_lcd_mask.sec, 2 * x, py)) bits |= (uint8_t)(1u << i);
    return bits;
}

/* 灰階開著時，寫完黑白平面後補寫灰階平面：第 i 個 byte 的位元 m 改成墨色 ink
 * 反轉：黑 <-> 白、灰階 k <-> 4 - k (1 <-> 3，2 不變)；寫入端已把黑白平面反轉過，灰的點要翻回 0
 * 不內聯 (灰階函式都是)：寫入端的堆疊框不因灰階變大 (同步合成時呼叫鏈很深，堆疊 2KB 不寬裕) */
__attribute__((noinline)) void _LCD_GreyPut(uint16_t i, uint8_t m, uint8_t ink) {
    uint8_t g0 = s_tg0[i], g1 = s_tg1[i], k;

    if (m == 0 || ink == LCD_PAPER_NONE) return;
    if (ink == LCD_INK_INVERT) {
        g_lcd_tv[i] ^= (uint8_t)((g0 | g1) & m);
        g1 ^= (uint8_t)(g0 & m);
    } else {
        k  = (ink >= LCD_INK_GREY1) ? (uint8_t)(ink - LCD_INK_GREY1 + 1u) : 0u;
        g0 = (uint8_t)((g0 & (uint8_t)~m) | ((k & 1u) ? m : 0u));
        g1 = (uint8_t)((g1 & (uint8_t)~m) | ((k & 2u) ? m : 0u));
    }
    s_tg0[i] = g0;
    s_tg1[i] = g1;
}

// 圖片的一個 byte：bits 為 1 的列寫墨色、0 的列寫底色 (只寫 rows 裡、遮罩內的列)；inks = 墨色 | 底色 << 8 (4 個參數都放暫存器)
__attribute__((noinline)) void _LCD_GreyPutImage(uint16_t i, uint8_t bits, uint8_t rows, uint16_t inks) {
    const uint8_t w = (uint8_t)(rows & _LCD_MaskOrAll(i % LCD_WIDTH, i / LCD_WIDTH));

    _LCD_GreyPut(i, (uint8_t)(bits & w), (uint8_t)inks);
    _LCD_GreyPut(i, (uint8_t)(~bits & w), (uint8_t)(inks >> 8));
}

// 灰階開著時畫一個點 (黑白平面 + 灰階平面一起改)
__attribute__((noinline)) void _LCD_GreyPlot(uint16_t i, uint8_t m, uint8_t ink) {
    switch (_LCD_InkV(ink)) {
    case LCD_INK_INVERT: g_lcd_tv[i] ^= m; break;
    case LCD_INK_BLACK:  g_lcd_tv[i] |= m; break;
    default:             g_lcd_tv[i] &= (uint8_t)~m; break;
    }
    _LCD_GreyPut(i, m, ink);
}
#define LCD_CLIP_SCREEN   { 0, 0, LCD_WIDTH - 1, LCD_HEIGHT - 1 }
LCD_Clip g_lcd_clip = LCD_CLIP_SCREEN;
const LCD_PenState LCD_PEN_DEFAULT = { LCD_INK_BLACK, LCD_INK_WHITE, LCD_ANCHOR_TL, LCD_FLIP_NONE, 1, 0, NULL, LCD_PATTERN_SOLID };
LCD_PenState g_lcd_pen = { LCD_INK_BLACK, LCD_INK_WHITE, LCD_ANCHOR_TL, LCD_FLIP_NONE, 1, 0, NULL, LCD_PATTERN_SOLID };

/* ============================================================================
 * 1. 底層直通層 (Direct / Hardware)
 * ============================================================================
 */
void LCD_Init(void) {
    CLK_EnableModuleClock(SPI3_MODULE);         // 0. SPI3 時脈 (來源 HCLK) 與腳位：PD8=SS0、PD9=CLK、PD11=MOSI0 (LCD 只寫不讀，不需 MISO)
    CLK_SetModuleClock(SPI3_MODULE, CLK_CLKSEL1_SPI3_S_HCLK, 0);
    SYS->GPD_MFP = (SYS->GPD_MFP & ~(SYS_GPD_MFP_PD8_Msk | SYS_GPD_MFP_PD9_Msk | SYS_GPD_MFP_PD11_Msk))
                 | SYS_GPD_MFP_PD8_SPI3_SS0 | SYS_GPD_MFP_PD9_SPI3_CLK | SYS_GPD_MFP_PD11_SPI3_MOSI0;
    GPIO_SetMode(LCD_BL_PORT, LCD_BL_BIT, GPIO_PMD_OUTPUT);   // 1. 背光腳位 PD.14
    LCD_Screen_SetBacklight(true);                     //    預設超亮
    LCD_Screen_SetFPS(0);                       //    重新初始化時先停背景刷新 (之後的初始化直接送 SPI)
    g_lcd_grey_on  = false;                         //    灰階關掉 (灰階平面留著，下次開時清空)
    s_due = 0;
    s_engine_seen = false;
    NVIC_SetPriority(PendSV_IRQn, IRQ_PRIO_BACKGROUND);   // 最低：音樂脈衝與引擎 Timer0 都能打斷畫面刷新
    CLK_SysTickLongDelay(LCD_RESET_WAIT_US);    // 2. 等候 LCD RC 復位電路穩定
    _LCD_CtrlInit();                            // 3. SPI3 主控模式 + 控制器初始化 (Bias, Display ON)
    s_display_on = true;
    g_lcd_batch_depth = 0;                          //    批次狀態歸零 (重新初始化時，未配對的 Begin 不會讓畫面停止更新)
    _LCD_DirtyReset();
    LCD_Screen_SetContrast(LCD_CONTRAST_DEFAULT);      // 4. 預設對比度
    LCD_Screen_SetScanRate(LCD_SCAN_RATE_76);        //    預設幀率 (MCU 重置不會重置 LCD，上一支程式改過的幀率會殘留)
    LCD_Screen_SetInvert(false);                      //    硬體顯示模式回到預設 (不受上一支程式殘留影響)
    LCD_Screen_SetAllOn(false);
    LCD_Screen_SetScrollLine(0);
    LCD_Pen_Reset();                            //    畫筆回到預設
    _LCD_ClearAll();                          // 5. 清空螢幕與顯存
}

// 清顯存、標記全屏髒區，送出照一般規則：同步模式在最外層結束時立刻送整張，批次內 / 背景刷新等之後送
void LCD_Screen_Clear(void) {
    _LCD_BatchBegin();                          // 包在批次內：不會送出清到一半的畫面
    memset(g_lcd_tv, 0, LCD_FRAMEBUFFER_SIZE);  // 目前的繪圖目標：平常是背景，在掛鉤裡是這一幀的合成緩衝
    if (g_lcd_grey_on) {
        memset(s_tg0, 0, LCD_FRAMEBUFFER_SIZE);
        memset(s_tg1, 0, LCD_FRAMEBUFFER_SIZE);
    }
    _LCD_InvalidateAll();
    _LCD_BatchEnd();
}

void LCD_Screen_SetBacklight(bool on) {
    LCD_BL_PIN = on ? 0 : 1;                    // 0 超亮 / 1 暗 (硬體基本亮度)
}

bool LCD_Screen_GetBacklight(void) {
    return (LCD_BL_PORT->DOUT & LCD_BL_BIT) == 0;   // 讀輸出暫存器 (寫入後立刻反映；PD14 讀的是腳位輸入，要等電位穩定)
}

void LCD_Screen_SetPower(bool on) {
    _LCD_Cmd(on ? LCD_CMD_DISPLAY_ON : LCD_CMD_DISPLAY_OFF);
    s_display_on = on;
}

bool LCD_Screen_GetPower(void) {
    return s_display_on;
}

void LCD_Screen_SetContrast(uint8_t contrast) {
    uint32_t irq = Irq_Lock();                  // 兩筆是同一個指令：中間被背景刷新插入位址指令會被當成對比值
    _LCD_Cmd(LCD_CMD_SET_PM);                  // Set PM：0x81 + 8-bit 數值
    _LCD_Cmd(contrast);
    Irq_Unlock(irq);
    s_contrast = contrast;
}

uint8_t LCD_Screen_GetContrast(void) {
    return s_contrast;
}

void LCD_Screen_SetScanRate(LCD_ScanRate rate) {
    if (rate > LCD_SCAN_RATE_95) return;
    _LCD_Cmd((uint8_t)(LCD_CMD_FRAME_RATE | rate));
    s_frame_rate = rate;
}

LCD_ScanRate LCD_Screen_GetScanRate(void) {
    return s_frame_rate;
}

void LCD_Screen_SetInvert(bool on) {
    _LCD_Cmd(on ? LCD_CMD_INVERSE_ON : LCD_CMD_INVERSE_OFF);
    s_inverse_on = on;
}

bool LCD_Screen_GetInvert(void) {
    return s_inverse_on;
}

void LCD_Screen_SetAllOn(bool on) {
    _LCD_Cmd(on ? LCD_CMD_ALL_ON_ON : LCD_CMD_ALL_ON_OFF);
    s_all_on = on;
}

bool LCD_Screen_GetAllOn(void) {
    return s_all_on;
}

void LCD_Screen_SetScrollLine(uint8_t line) {
    s_scroll_line = (uint8_t)(line & LCD_SCROLL_MASK);
    _LCD_Cmd((uint8_t)(LCD_CMD_SCROLL_LINE | s_scroll_line));
}

uint8_t LCD_Screen_GetScrollLine(void) {
    return s_scroll_line;
}

const uint8_t *LCD_Screen_GetFrameBuffer(void) {
    return s_vram;
}

// 背景刷新是建立物件時自動開的 (_LCD_AutoFpsOn)；任何人呼叫 LCD_Screen_SetFPS 就變成「自己設的」，之後不自動關
static bool s_fps_auto = false;

// 建立物件時：背景刷新沒開就開 LCD_FPS_AUTO (物件要自動重畫)
void _LCD_AutoFpsOn(void) {
    if (g_lcd_fps != 0) return;
    LCD_Screen_SetFPS(LCD_FPS_AUTO);
    s_fps_auto = true;
}

// 不再合成時 (最後一個物件刪掉、掛鉤取消)：自動開的背景刷新關回去；還有掛鉤 / 物件要每幀重畫就不關
void _LCD_AutoFpsRelease(void) {
    if (s_fps_auto && g_lcd_compose == NULL) LCD_Screen_SetFPS(0);
}

void LCD_Screen_SetFPS(uint8_t fps) {
    uint32_t irq;

    s_fps_auto = false;
    if (fps > LCD_FPS_MAX) fps = LCD_FPS_MAX;
    irq = Irq_Lock();                           // 一次改完，PendSV / 心跳不會讀到一半新、一半舊
    s_frame_ms      = (uint16_t)(fps ? LCD_MS_PER_SECOND / fps : 0);
    s_frame_elapsed = 0;
    s_due           = (uint8_t)(s_due & ~LCD_DUE_FRAME);
    g_lcd_fps           = fps;
    Irq_Unlock(irq);
    if (fps == 0) {                             // 關閉：還沒送出的髒區立刻送出
        _LCD_BatchBegin();
        _LCD_BatchEnd();
    }
}

uint8_t LCD_Screen_GetFPS(void) {
    return g_lcd_fps;
}

// 一批變動：跟批次繪圖同一個機制 (深度 > 0 時背景刷新跳過，最外層結束時剛才跳過的幀立刻補送)
void LCD_Screen_BeginUpdate(void) {
    _LCD_BatchBegin();
}

void LCD_Screen_EndUpdate(void) {
    _LCD_BatchEnd();
}

bool LCD_Screen_IsUpdating(void) {
    return g_lcd_batch_depth != 0;
}

/* --- 每幀掛鉤：顯存本身就是背景層 (主程式的立即畫一直留著)；每幀把背景抄進合成緩衝，在合成緩衝上跑掛鉤、畫物件，
 *     再整個送出，所以掛鉤畫的東西只留這一幀，主程式永遠看不到 (灰階開著時由 FRC 子畫面送出合成緩衝) --- */
static uint8_t s_comp[LCD_FRAMEBUFFER_SIZE];

/* 繪圖目標暫時換成一小段暫存 (物件逐點碰撞用)：line 當第 0 頁的開頭，只能畫在裁切框內 (呼叫端把裁切框設在
 * 第 0 頁、line 的長度以內)；灰階開著時灰階平面寫進 grey (同長度，內容不用)，背景與灰階平面都不動 */
void _LCD_TargetScratch(uint8_t *line, uint8_t *grey) {
    g_lcd_tv = line;
    s_tg0 = grey;
    s_tg1 = grey;
}

// 繪圖目標換回背景
void _LCD_TargetBack(void) {
    g_lcd_tv = s_vram;
    s_tg0 = s_bg_g0;
    s_tg1 = s_bg_g1;
}

// 合成一個畫面：背景 → 掛鉤 → 物件，畫在合成緩衝 (繪圖目標換過去)，背景不動
// frame = true：背景刷新的一幀 (PendSV，主程式不在繪圖中)；false：沒有背景刷新，主程式繪圖結束時同步合成 (不跑掛鉤)
// 掛鉤每幀從預設畫筆開始，物件用自己建立時的畫筆，主程式的畫筆前後不變
void _LCD_ComposeFrame(bool frame) {
    const LCD_DrawHook hook = frame ? s_draw_hook : NULL;
    void (*const objs)(void) = g_lcd_obj_render;
    const LCD_PenState pen = g_lcd_pen;

    if (g_lcd_composing) return;                // 保險：合成中不再合成 (內層會把繪圖目標換回背景)
    g_lcd_composing   = true;
    LCD_BARRIER();                              // 合成緩衝的寫入不可挪到旗標之前 (PendSV 看旗標決定能不能送子畫面)
    g_lcd_scene_dirty = false;
    memcpy(s_comp, s_vram, sizeof(s_vram));
    g_lcd_tv = s_comp;
    if (g_lcd_grey_on) {
        memcpy(s_comp_g0, s_bg_g0, LCD_FRAMEBUFFER_SIZE);
        memcpy(s_comp_g1, s_bg_g1, LCD_FRAMEBUFFER_SIZE);
        s_tg0 = s_comp_g0;
        s_tg1 = s_comp_g1;
    }
    if (hook != NULL) {
        g_lcd_pen = LCD_PEN_DEFAULT;
        hook();
    }
    if (objs != NULL) objs();
    g_lcd_pen = pen;
    g_lcd_tv  = s_vram;
    s_tg0 = s_bg_g0;
    s_tg1 = s_bg_g1;
    if (!g_lcd_grey_on) {
        _LCD_FlushRect(s_comp, 0, LCD_WIDTH - 1, 0, LCD_PAGES - 1);
    } else {                                    // 子畫面改從合成緩衝算 (PendSV 送完一張才合成，不會送到一半)
        s_front_v  = s_comp;
        s_front_g0 = s_comp_g0;
        s_front_g1 = s_comp_g1;
    }
    _LCD_DirtyReset();
    LCD_BARRIER();                              // 繪圖目標、子畫面指標都換好才清旗標
    g_lcd_composing = false;
}

bool LCD_Screen_SetGrey(bool on) {
    static uint8_t planes[4][LCD_FRAMEBUFFER_SIZE];   // 背景 g0、g1，合成 g0、g1 (第一次開灰階才連結這 4KB)
    uint32_t irq;

    if (on == g_lcd_grey_on) return true;
    if (on) {
        // 沒有 1ms 心跳送不了子畫面：Timer0 要在跑，而且接的是引擎 (LCD_Task_1ms 被呼叫過；Lab 自己接回呼的 Timer0 不算)
        // 剛開引擎模式就開灰階時第一個心跳可能還沒到：等兩個心跳的時間再判斷
        if ((TIMER0->TCSR & TIMER_TCSR_CEN_Msk) == 0) return false;
        if (!_LCD_HeartbeatAlive()) CLK_SysTickDelay(LCD_HEARTBEAT_WAIT_US);
        if (!_LCD_HeartbeatAlive()) return false;
        _LCD_BatchBegin();
        memset(planes, 0, sizeof(planes));
        s_bg_g0 = planes[0];   s_bg_g1 = planes[1];
        s_comp_g0 = planes[2]; s_comp_g1 = planes[3];
        s_tg0 = s_bg_g0;       s_tg1 = s_bg_g1;
        s_front_v = s_vram;    s_front_g0 = s_bg_g0;   s_front_g1 = s_bg_g1;
        s_grey_contrast = s_contrast;
        LCD_Screen_SetContrast(LCD_GREY_CONTRAST);
        irq = Irq_Lock();
        s_grey_acc = 0;
        s_grey_sub = 0;
        s_due = (uint8_t)(s_due & ~LCD_DUE_GREY);
        g_lcd_grey_on  = true;
        Irq_Unlock(irq);
        g_lcd_scene_dirty = true;                   // 有合成時重新合成一次 (合成緩衝要有灰階平面)
        _LCD_BatchEnd();
        return true;
    }
    _LCD_BatchBegin();                          // 關掉：灰的點併成黑點，整個畫面重送
    _LCD_GreyDrop();
    _LCD_InvalidateAll();
    _LCD_BatchEnd();
    return true;
}

// 關灰階 (呼叫端在批次內，之後要整個畫面重送)：灰的點併成黑點 (灰階墨色關著時本來就當黑色)，對比度還原
static void _LCD_GreyDrop(void) {
    uint16_t i;

    g_lcd_grey_on = false;
    (void)_LCD_TakeDue(LCD_DUE_GREY);
    for (i = 0; i < LCD_FRAMEBUFFER_SIZE; i++) s_vram[i] |= (uint8_t)(s_bg_g0[i] | s_bg_g1[i]);
    LCD_Screen_SetContrast(s_grey_contrast);
    g_lcd_scene_dirty = true;
    g_lcd_dirty_x0 = 0; g_lcd_dirty_x1 = LCD_WIDTH - 1;
    g_lcd_dirty_p0 = 0; g_lcd_dirty_p1 = LCD_PAGES - 1;
}

bool LCD_Screen_GetGrey(void) {
    return g_lcd_grey_on;
}

void LCD_Screen_SetGreyPeriod(uint32_t period) {
    if (period < LCD_GREY_PERIOD_MIN || period > LCD_GREY_PERIOD_MAX) return;
    s_grey_period = period;
}

uint32_t LCD_Screen_GetGreyPeriod(void) {
    return s_grey_period;
}

// 要不要合成：有每幀掛鉤或有物件才合成；都沒有就回到「只送背景的髒區」
// (LCD_Screen_SetDrawHook 與最後一個物件被刪掉時呼叫；不再合成時，呼叫端要把整個背景重送一次蓋掉最後一幀合成的畫面)
void _LCD_ComposeUpdate(void) {
    uint32_t irq = Irq_Lock();                  // 合成函式與子畫面來源一起換，PendSV 不會讀到一半

    g_lcd_compose = (s_draw_hook != NULL || g_lcd_obj_render != NULL) ? _LCD_ComposeFrame : NULL;
    if (g_lcd_compose == NULL) {                // 不再合成：灰階子畫面改回從背景算 (不然一直送最後一幀合成緩衝)
        s_front_v  = s_vram;
        s_front_g0 = s_bg_g0;
        s_front_g1 = s_bg_g1;
    }
    Irq_Unlock(irq);
}

void LCD_Screen_SetDrawHook(LCD_DrawHook hook) {
    uint32_t irq = Irq_Lock();                  // 掛鉤與合成函式一起換，PendSV 不會讀到一半

    s_draw_hook = hook;
    _LCD_ComposeUpdate();
    Irq_Unlock(irq);
    if (hook == NULL) {
        _LCD_InvalidateAll();                   // 取消：整個背景重送一次，把最後一幀掛鉤畫的東西蓋掉
        _LCD_AutoFpsRelease();                  // 也沒有物件了：物件自動開的背景刷新關回去
    }
}

// 整張畫面直接換掉並立刻送出：不看批次、背景刷新與合成 (呼叫端先用 LCD_Screen_BeginUpdate 把它們擋住)
void LCD_Screen_Present(const uint8_t *frame) {
    if (frame == NULL) return;
    memcpy(s_vram, frame, sizeof(s_vram));      // 顯存跟著換：LCD_Screen_GetFrameBuffer 與螢幕內容一致
    _LCD_FlushRect(s_vram, 0, LCD_WIDTH - 1, 0, LCD_PAGES - 1);
    _LCD_DirtyReset();
}

void LCD_Task_1ms(void) {
    s_beat_ms     = Board_GetTime_ms();
    s_engine_seen = true;
    if (g_lcd_grey_on) {
        s_grey_acc += LCD_GREY_US10_PER_MS;
        if (s_grey_acc >= s_grey_period) {
            s_grey_acc -= s_grey_period;
            s_due = (uint8_t)(s_due | LCD_DUE_GREY);
            SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;
        }
    }
    if (g_lcd_fps == 0) return;
    if (++s_frame_elapsed >= s_frame_ms) {
        s_frame_elapsed = 0;
        s_due = (uint8_t)(s_due | LCD_DUE_FRAME);
    }
    if (s_due & LCD_DUE_FRAME) SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;   // 上一次被跳過的幀也會在這裡重新觸發
}

/* ============================================================================
 * 2. 錨點換算
 * ============================================================================
 */
// 錨點編號 = 列 * LCD_ANCHOR_COLS + 欄 (欄：左 0 / 中 1 / 右 2；列：上 0 / 中 1 / 下 2)，往左上退 寬高 x 欄 (列) / 2
void LCD_AnchorToTopLeft(int16_t *x, int16_t *y, int16_t w, int16_t h, LCD_Anchor anchor) {
    int32_t col = anchor % LCD_ANCHOR_COLS, row = anchor / LCD_ANCHOR_COLS;   // 有號運算，寬高為負時也不會轉成無號

    if (x == NULL || y == NULL || anchor > LCD_ANCHOR_BR) return;
    *x = (int16_t)(*x - (int32_t)w * col / 2);
    *y = (int16_t)(*y - (int32_t)h * row / 2);
}

/* ============================================================================
 * 3. 畫筆 (圖形、圖片、文字都照它畫；字型在 LCD_Text.c)
 * ============================================================================
 */
void LCD_Pen_SetInk(LCD_Ink ink) {
    if (ink == LCD_PAPER_NONE || ink > LCD_INK_GREY3) return;   // LCD_PAPER_NONE 只能給底色用
    g_lcd_pen.ink = (uint8_t)ink;
}

LCD_Ink LCD_Pen_GetInk(void) {
    return (LCD_Ink)g_lcd_pen.ink;
}

void LCD_Pen_SetPaper(LCD_Ink paper) {
    if (paper > LCD_INK_GREY3) return;
    g_lcd_pen.paper = (uint8_t)paper;
}

LCD_Ink LCD_Pen_GetPaper(void) {
    return (LCD_Ink)g_lcd_pen.paper;
}

void LCD_Pen_SetAnchor(LCD_Anchor anchor) {
    if (anchor > LCD_ANCHOR_BR) return;
    g_lcd_pen.anchor = (uint8_t)anchor;
}

LCD_Anchor LCD_Pen_GetAnchor(void) {
    return (LCD_Anchor)g_lcd_pen.anchor;
}

void LCD_Pen_SetFlip(uint8_t flip) {
    if (flip > LCD_FLIP_HV) return;
    g_lcd_pen.flip = flip;
}

uint8_t LCD_Pen_GetFlip(void) {
    return g_lcd_pen.flip;
}

void LCD_Pen_SetScale(uint8_t scale) {
    if (scale == 0) return;
    g_lcd_pen.scale = scale;
}

uint8_t LCD_Pen_GetScale(void) {
    return g_lcd_pen.scale;
}


void LCD_Pen_SetRotate(int16_t deg) {
    g_lcd_pen.rotate = (int16_t)(((deg % LCD_FULL_TURN) + LCD_FULL_TURN) % LCD_FULL_TURN);
}

int16_t LCD_Pen_GetRotate(void) {
    return g_lcd_pen.rotate;
}

void LCD_Pen_SetPattern(LCD_Pattern pattern) {
    if ((uint32_t)pattern > LCD_PATTERN_QUARTER) return;
    g_lcd_pen.pattern = (uint8_t)pattern;
}

LCD_Pattern LCD_Pen_GetPattern(void) {
    return (LCD_Pattern)g_lcd_pen.pattern;
}

void LCD_Pen_Reset(void) {
    g_lcd_pen = LCD_PEN_DEFAULT;
}
