#include "RGB.h"
#include "Irq.h"

/* 腳位 = 硬體電位 (寫 0 才亮)；模組內部使用 */
#define RGB_PIN_R   PA14
#define RGB_PIN_G   PA13
#define RGB_PIN_B   PA12

// ----------------------------------------------------------------------------
// 內部非阻塞狀態機變數 (宣告為 volatile 以確保中斷安全)
// ----------------------------------------------------------------------------
static volatile bool     s_rgb_is_busy     = false;
static volatile uint8_t  s_rgb_seq         = 0;         // 直通設定每次 +1：啟動到一半的 RGB_Async_* 用它得知被按鍵中斷回呼插入過
static const RGB_Frames * volatile s_anim  = NULL;      // 影格表動畫 (NULL = 沒有動畫)
static volatile uint8_t  s_anim_idx        = 0;         // 影格表動畫目前第幾格
static volatile bool     s_rgb_state_is_on = false;
static volatile uint32_t s_rgb_timer       = 0;
static volatile uint8_t  s_rgb_rem_count  = 0;         // 剩餘亮燈次數 (s_rgb_forever 時不使用)
static volatile bool     s_rgb_forever    = false;     // count 0 = 無限閃爍
static volatile uint32_t s_rgb_on_ms      = 0;
static volatile uint32_t s_rgb_off_ms     = 0;
static volatile bool     s_rgb_r          = false;
static volatile bool     s_rgb_g          = false;
static volatile bool     s_rgb_b          = false;

// 背景燈效種類：開關式 (Blink) 沿用上方變數；全彩燈效走下方漸變引擎
#define RGB_FX_ONOFF     0
#define RGB_FX_FADE      1
#define RGB_FX_BREATHE   2
#define RGB_FX_PULSE     3
#define RGB_FX_RAINBOW   4

#define RGB_FX_PHASE_UP    0      // 往目標色前進 (漸亮 / 漸變 / 攻擊段)
#define RGB_FX_PHASE_DOWN  1      // 往熄滅前進 (漸暗 / 衰減段)

static volatile uint8_t  s_fx_mode        = RGB_FX_ONOFF;
static volatile uint8_t  s_fx_phase       = RGB_FX_PHASE_UP;
static volatile uint8_t  s_fx_loops_left  = 0;         // 剩餘循環次數 (0 = 無限)
static volatile uint32_t s_fx_color       = 0;         // 燈效主色
static volatile uint32_t s_fx_seg_ms      = 0;         // 每段長度 (毫秒)
static volatile uint32_t s_fx_hue_acc     = 0;         // 彩虹目前色相 (16.16 定點數，0 ~ 1536)
static volatile uint32_t s_fx_hue_step    = 0;         // 彩虹每毫秒色相增量 (16.16 定點數)
static volatile int32_t  s_fx_acc[3];                  // 各通道目前亮度 (16.16 定點數)
static volatile int32_t  s_fx_step[3];                 // 每毫秒增量 (16.16 定點數)
static volatile uint32_t s_fx_left_ms     = 0;         // 本段漸變剩餘毫秒
static volatile uint32_t s_fx_target      = 0;         // 本段漸變終點色碼

// ----------------------------------------------------------------------------
// 硬體 PWM (PWMA：PA12 = PWM0 藍、PA13 = PWM1 綠、PA14 = PWM2 紅)
// 時脈 HXT 12MHz / 預除 24 = 500kHz，CNR = 254 → 255 計數一週期，約 1.96kHz (肉眼與相機皆不閃)
// 輸出反相：LED 為 Active-Low，反相後 CMR 越大越亮，亮度 L (1~254) 對應 CMR = L - 1
// ----------------------------------------------------------------------------
#define RGB_PWM_CH_B        PWM_CH0
#define RGB_PWM_CH_G        PWM_CH1
#define RGB_PWM_CH_R        PWM_CH2
#define RGB_PWM_PRESCALER   23      // 實際除以 (23 + 1) = 24
#define RGB_PWM_CNR         254     // 週期 = CNR + 1 = 255 計數

static void _RGB_PwmInit(void) {
    CLK_EnableModuleClock(PWM01_MODULE);
    CLK_EnableModuleClock(PWM23_MODULE);
    CLK_SetModuleClock(PWM01_MODULE, CLK_CLKSEL_PWM01_HXT, 0);
    CLK_SetModuleClock(PWM23_MODULE, CLK_CLKSEL_PWM23_HXT, 0);

    PWM_SET_PRESCALER(PWMA, RGB_PWM_CH_B, RGB_PWM_PRESCALER);  // CH0 / CH1 共用
    PWM_SET_PRESCALER(PWMA, RGB_PWM_CH_R, RGB_PWM_PRESCALER);  // CH2 / CH3 共用
    PWM_SET_DIVIDER(PWMA, RGB_PWM_CH_B, PWM_CLK_DIV_1);
    PWM_SET_DIVIDER(PWMA, RGB_PWM_CH_G, PWM_CLK_DIV_1);
    PWM_SET_DIVIDER(PWMA, RGB_PWM_CH_R, PWM_CLK_DIV_1);

    // 先設反相 + 自動重載，再寫 CNR / CMR (實測：未設自動重載前寫入的 CNR 讀回為 0、計數器不跑)
    PWMA->PCR |= PWM_PCR_CH0INV_Msk | PWM_PCR_CH0MOD_Msk |
                 PWM_PCR_CH1INV_Msk | PWM_PCR_CH1MOD_Msk |
                 PWM_PCR_CH2INV_Msk | PWM_PCR_CH2MOD_Msk;
    PWM_SET_CNR(PWMA, RGB_PWM_CH_B, RGB_PWM_CNR);
    PWM_SET_CNR(PWMA, RGB_PWM_CH_G, RGB_PWM_CNR);
    PWM_SET_CNR(PWMA, RGB_PWM_CH_R, RGB_PWM_CNR);
    PWM_SET_CMR(PWMA, RGB_PWM_CH_B, 0);
    PWM_SET_CMR(PWMA, RGB_PWM_CH_G, 0);
    PWM_SET_CMR(PWMA, RGB_PWM_CH_R, 0);

    // 最後啟動計數；腳位仍為 GPIO，要等 _RGB_ApplyLevel 切換多功能腳位才會輸出
    PWMA->POE |= PWM_POE_POE0_Msk | PWM_POE_POE1_Msk | PWM_POE_POE2_Msk;
    PWMA->PCR |= PWM_PCR_CH0EN_Msk | PWM_PCR_CH1EN_Msk | PWM_PCR_CH2EN_Msk;
}

// ----------------------------------------------------------------------------
// 亮度輸出層：三色各 0~255，索引用 RGB_Channel (0 = 紅、1 = 綠、2 = 藍)
// ----------------------------------------------------------------------------
#define RGB_LEVEL_MAX  255

static volatile uint8_t s_rgb_level[3] = { 0, 0, 0 };   // 目前設定亮度 (使用者看到的值)

static const uint32_t s_rgb_pwm_mfp[3] = { SYS_GPA_MFP_PA14_PWM2, SYS_GPA_MFP_PA13_PWM1, SYS_GPA_MFP_PA12_PWM0 };
static const uint8_t  s_rgb_pwm_ch[3]  = { RGB_PWM_CH_R, RGB_PWM_CH_G, RGB_PWM_CH_B };

static volatile uint8_t s_rgb_master   = RGB_LEVEL_MAX;   // 全域亮度 (0~255)
static volatile bool    s_rgb_gamma_on = true;            // Gamma 校正開關

// Gamma 2.2 校正表 (亮度數值 -> PWM 佔空比)：讓數值變化與肉眼感受成正比
// 非 0 輸入至少輸出 1，避免暗色整段消失；8 位元 PWM 下 1~24 皆輸出最低亮度 1
static const uint8_t s_rgb_gamma[256] = {
      0,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,
      1,   1,   1,   1,   1,   1,   1,   1,   1,   2,   2,   2,   2,   2,   2,   2,
      3,   3,   3,   3,   3,   4,   4,   4,   4,   5,   5,   5,   5,   6,   6,   6,
      6,   7,   7,   7,   8,   8,   8,   9,   9,   9,  10,  10,  11,  11,  11,  12,
     12,  13,  13,  13,  14,  14,  15,  15,  16,  16,  17,  17,  18,  18,  19,  19,
     20,  20,  21,  22,  22,  23,  23,  24,  25,  25,  26,  26,  27,  28,  28,  29,
     30,  30,  31,  32,  33,  33,  34,  35,  35,  36,  37,  38,  39,  39,  40,  41,
     42,  43,  43,  44,  45,  46,  47,  48,  49,  49,  50,  51,  52,  53,  54,  55,
     56,  57,  58,  59,  60,  61,  62,  63,  64,  65,  66,  67,  68,  69,  70,  71,
     73,  74,  75,  76,  77,  78,  79,  81,  82,  83,  84,  85,  87,  88,  89,  90,
     91,  93,  94,  95,  97,  98,  99, 100, 102, 103, 105, 106, 107, 109, 110, 111,
    113, 114, 116, 117, 119, 120, 121, 123, 124, 126, 127, 129, 130, 132, 133, 135,
    137, 138, 140, 141, 143, 145, 146, 148, 149, 151, 153, 154, 156, 158, 159, 161,
    163, 165, 166, 168, 170, 172, 173, 175, 177, 179, 181, 182, 184, 186, 188, 190,
    192, 194, 196, 197, 199, 201, 203, 205, 207, 209, 211, 213, 215, 217, 219, 221,
    223, 225, 227, 229, 231, 234, 236, 238, 240, 242, 244, 246, 248, 251, 253, 255
};

// 設定亮度 -> 實際佔空比：先乘全域亮度，再查 Gamma 表 (中斷內可用：只有乘法、位移、查表)
static uint8_t _RGB_Duty(uint8_t level) {
    uint8_t scaled = (uint8_t)(((uint16_t)level * (s_rgb_master + 1)) >> 8);   // master = 255 時原值不變
    if (level != 0 && scaled == 0 && s_rgb_master != 0) scaled = 1;              // 調暗後不讓有色通道直接消失 (全域亮度 0 則全滅)
    return s_rgb_gamma_on ? s_rgb_gamma[scaled] : scaled;
}

// 單一通道硬體輸出 (唯一的硬體寫入點，不干擾動畫狀態)
// 0 / 255 走 GPIO：保證全滅 / 全亮，且腳位電位可直讀；1~254 走硬體 PWM
// Active-Low：GPIO 輸出 0 為亮；維持逐腳位寫入 (PA3~PA5 由 1ms 中斷做鍵盤掃描，整埠讀改寫會蓋掉它)
// GPA_MFP 與 VR1 (PA7) 共用：讀改寫包在 Irq_Lock 內，按鍵中斷回呼呼叫 RGB_Set 時不會蓋掉另一色剛改的位元
static void _RGB_OutputChannel(uint8_t idx, uint8_t level) {
    uint8_t duty = _RGB_Duty(level);
    uint32_t irq;
    if (duty == 0 || duty == RGB_LEVEL_MAX) {
        // 先備好 GPIO 電位再切回 GPIO 功能，切換瞬間不閃
        uint8_t pin_level = (duty == 0) ? 1 : 0;
        if (idx == RGB_CH_R)      RGB_PIN_R = pin_level;
        else if (idx == RGB_CH_G) RGB_PIN_G = pin_level;
        else                      RGB_PIN_B = pin_level;
        irq = Irq_Lock();
        SYS->GPA_MFP &= ~s_rgb_pwm_mfp[idx];
        Irq_Unlock(irq);
    } else {
        PWM_SET_CMR(PWMA, s_rgb_pwm_ch[idx], duty - 1);   // 反相輸出：亮的比例 = (CMR + 1) / 255
        irq = Irq_Lock();
        SYS->GPA_MFP |= s_rgb_pwm_mfp[idx];
        Irq_Unlock(irq);
    }
}

static void _RGB_ApplyLevel(uint8_t r, uint8_t g, uint8_t b) {
    s_rgb_level[RGB_CH_R] = r;
    s_rgb_level[RGB_CH_G] = g;
    s_rgb_level[RGB_CH_B] = b;
    _RGB_OutputChannel(RGB_CH_R, r);
    _RGB_OutputChannel(RGB_CH_G, g);
    _RGB_OutputChannel(RGB_CH_B, b);
}

// 開關式輸出：true 代表全亮、false 代表全滅
static void _RGB_Write(bool r_on, bool g_on, bool b_on) {
    _RGB_ApplyLevel(r_on ? RGB_LEVEL_MAX : 0, g_on ? RGB_LEVEL_MAX : 0, b_on ? RGB_LEVEL_MAX : 0);
}

// 直通設定的共同開頭：關中斷、停燈效、序號 +1；呼叫端寫完顏色後 Irq_Unlock
// 關中斷期間只有乘法與查表 (不除法)，三色約數 us (未實測)；主程式與按鍵中斷回呼交錯時不會混色
// 代價：這段期間音樂脈衝中斷 (TIMER2) 也要等，脈衝邊緣最多晚這麼久
static uint32_t _RGB_StaticBegin(void) {
    uint32_t irq = Irq_Lock();
    s_rgb_is_busy = false;
    s_rgb_seq++;
    s_anim        = NULL;   // 直通設定也結束影格動畫 (RGB_SetAnim 之後才重新記上)
    return irq;
}

// 影格動畫顯示第 idx 格 (呼叫端已關中斷)
static void _RGB_AnimShow(const RGB_Frames *anim, uint8_t idx) {
    const uint32_t hex = anim->colors[idx];
    s_anim_idx = idx;
    _RGB_ApplyLevel(RGB_HEX_R(hex), RGB_HEX_G(hex), RGB_HEX_B(hex));
}

/* ============================================================================
 * 1. 靜態直通層 (Immediate / Static)
 * 核心準則：靜態呼叫擁有最高控制權，自動中斷任何正在執行的背景非阻塞動畫！
 * ============================================================================
 */
void RGB_Init(void) {
    // 防突波初始化：先在暫存器填 1 (熄滅)，再設定 PA12, PA13, PA14 為輸出模式
    _RGB_Write(0, 0, 0);
    GPIO_SetMode(PA, BIT12 | BIT13 | BIT14, GPIO_PMD_OUTPUT);
    _RGB_PwmInit();

    // 初始化內部變數並全滅
    RGB_Async_Stop();
}

void RGB_Set(bool r_on, bool g_on, bool b_on) {
    // 防打架機制：主動設置靜態顏色時，自動終止背景異步任務
    uint32_t irq = _RGB_StaticBegin();
    _RGB_Write(r_on, g_on, b_on);
    Irq_Unlock(irq);
}

void RGB_SetFrame(const uint8_t frame[3]) {
    if (frame == NULL) return;
    RGB_Set(frame[0], frame[1], frame[2]);
}

void RGB_Add(bool r_on, bool g_on, bool b_on) {
    uint32_t irq = _RGB_StaticBegin();

    // 只有當傳入 1 時才把該色開到全亮，不影響其他顏色
    _RGB_ApplyLevel(r_on ? RGB_LEVEL_MAX : s_rgb_level[RGB_CH_R],
                    g_on ? RGB_LEVEL_MAX : s_rgb_level[RGB_CH_G],
                    b_on ? RGB_LEVEL_MAX : s_rgb_level[RGB_CH_B]);
    Irq_Unlock(irq);
}

void RGB_Subtract(bool r_remove, bool g_remove, bool b_remove) {
    uint32_t irq = _RGB_StaticBegin();

    _RGB_ApplyLevel(r_remove ? 0 : s_rgb_level[RGB_CH_R],
                    g_remove ? 0 : s_rgb_level[RGB_CH_G],
                    b_remove ? 0 : s_rgb_level[RGB_CH_B]);
    Irq_Unlock(irq);
}

void RGB_SetChannel(RGB_Channel ch, uint8_t level) {
    if ((uint32_t)ch > (uint32_t)RGB_CH_B) return;

    uint32_t irq = _RGB_StaticBegin();
    s_rgb_level[ch] = level;
    _RGB_OutputChannel((uint8_t)ch, level);
    Irq_Unlock(irq);
}

uint8_t RGB_GetChannel(RGB_Channel ch) {
    if ((uint32_t)ch > (uint32_t)RGB_CH_B) return 0;
    return s_rgb_level[ch];
}

void RGB_ReverseChannel(RGB_Channel ch) {
    uint8_t level;
    uint32_t irq;

    if ((uint32_t)ch > (uint32_t)RGB_CH_B) return;

    irq = _RGB_StaticBegin();
    level = (s_rgb_level[ch] == 0) ? RGB_LEVEL_MAX : 0;
    s_rgb_level[ch] = level;
    _RGB_OutputChannel((uint8_t)ch, level);
    Irq_Unlock(irq);
}

bool RGB_IsOn(RGB_Channel ch) {
    if ((uint32_t)ch > (uint32_t)RGB_CH_B) return false;
    return s_rgb_level[ch] != 0;
}

// ----------------------------------------------------------------------------
// HSV 轉換 (純整數、無除法，中斷內可用)
// 內部色相 0~1535：6 個色區 x 每區 256 階
// ----------------------------------------------------------------------------
#define RGB_HUE_SECTOR_STEPS  256u
#define RGB_HUE_FULL          (6u * RGB_HUE_SECTOR_STEPS)   // 1536
#define RGB_DEGREES_FULL      360u

// x / 255 精確整數版 (0 <= x <= 255 * 255)
static uint8_t _RGB_Div255(uint32_t x) {
    return (uint8_t)((x + 1u + (x >> 8)) >> 8);
}

static uint32_t _RGB_HsvToHexRaw(uint16_t hue, uint8_t sat, uint8_t val) {
    uint8_t sector = (uint8_t)(hue / RGB_HUE_SECTOR_STEPS);   // 除以 2 的冪，編譯為位移
    uint8_t frac   = (uint8_t)(hue % RGB_HUE_SECTOR_STEPS);
    uint8_t p = _RGB_Div255((uint32_t)val * (RGB_LEVEL_MAX - sat));
    uint8_t q = _RGB_Div255((uint32_t)val * (RGB_LEVEL_MAX - _RGB_Div255((uint32_t)sat * frac)));
    uint8_t t = _RGB_Div255((uint32_t)val * (RGB_LEVEL_MAX - _RGB_Div255((uint32_t)sat * (RGB_LEVEL_MAX - frac))));

    switch (sector) {
        case 0:  return RGB_HEX(val, t, p);
        case 1:  return RGB_HEX(q, val, p);
        case 2:  return RGB_HEX(p, val, t);
        case 3:  return RGB_HEX(p, q, val);
        case 4:  return RGB_HEX(t, p, val);
        default: return RGB_HEX(val, p, q);
    }
}

// 色相角度 (任意值，自動取 360 餘數) -> 內部色相 0~1535
static uint16_t _RGB_DegToHue(uint16_t hue_deg) {
    return (uint16_t)((uint32_t)(hue_deg % RGB_DEGREES_FULL) * RGB_HUE_FULL / RGB_DEGREES_FULL);
}

uint32_t RGB_HsvToHex(uint16_t hue_deg, uint8_t sat, uint8_t val) {
    return _RGB_HsvToHexRaw(_RGB_DegToHue(hue_deg), sat, val);
}

void RGB_SetHex(uint32_t rgb_hex) {
    uint32_t irq = _RGB_StaticBegin();
    _RGB_ApplyLevel(RGB_HEX_R(rgb_hex), RGB_HEX_G(rgb_hex), RGB_HEX_B(rgb_hex));
    Irq_Unlock(irq);
}

void RGB_SetAnim(const RGB_Frames *anim) {
    if (anim == NULL || anim->colors == NULL || anim->count == 0) return;
    uint32_t irq = _RGB_StaticBegin();   // 停燈效、序號 +1 (和其他直通設定一樣後到的贏)
    _RGB_AnimShow(anim, 0);
    s_anim = anim;
    Irq_Unlock(irq);
}

void RGB_MoveFrame(int16_t delta) {
    const RGB_Frames *anim = s_anim;
    if (anim == NULL) return;
    const int32_t n = anim->count;
    const uint16_t step = (uint16_t)(((int32_t)delta % n + n) % n);   // 取餘數 (M0 沒有除法指令) 在關中斷之外算好
    const uint32_t irq = Irq_Lock();
    if (s_anim == anim) {   // 期間被按鍵中斷回呼換成別的寫入：不動作 (後到的贏)
        // 有動畫代表沒有燈效在跑 (啟動燈效會結束動畫)，換格不必停燈效
        uint16_t idx = (uint16_t)(s_anim_idx + step);
        if (idx >= (uint16_t)n) idx = (uint16_t)(idx - n);
        _RGB_AnimShow(anim, (uint8_t)idx);
    }
    Irq_Unlock(irq);
}

int16_t RGB_GetFrame(void) {
    const uint32_t irq = Irq_Lock();
    const int16_t idx = (s_anim == NULL) ? -1 : (int16_t)s_anim_idx;
    Irq_Unlock(irq);
    return idx;
}

uint32_t RGB_GetHex(void) {
    uint32_t irq = Irq_Lock();
    uint32_t rgb_hex = RGB_HEX(s_rgb_level[RGB_CH_R], s_rgb_level[RGB_CH_G], s_rgb_level[RGB_CH_B]);
    Irq_Unlock(irq);
    return rgb_hex;
}

// 全域亮度 / Gamma 改變後，以目前設定亮度重新輸出 (不中斷背景燈效)
// 關中斷包住：避免與 1ms 燈效更新交錯，留下一半新一半舊的通道
static void _RGB_Refresh(void) {
    uint32_t primask = Irq_Lock();
    _RGB_OutputChannel(RGB_CH_R, s_rgb_level[RGB_CH_R]);
    _RGB_OutputChannel(RGB_CH_G, s_rgb_level[RGB_CH_G]);
    _RGB_OutputChannel(RGB_CH_B, s_rgb_level[RGB_CH_B]);
    Irq_Unlock(primask);
}

void RGB_SetBrightness(uint8_t brightness) {
    s_rgb_master = brightness;
    _RGB_Refresh();
}

uint8_t RGB_GetBrightness(void) {
    return s_rgb_master;
}

void RGB_SetGamma(bool enable) {
    s_rgb_gamma_on = enable;
    _RGB_Refresh();
}

bool RGB_IsGammaEnabled(void) {
    return s_rgb_gamma_on;
}

void RGB_Clear(void) {
    uint32_t irq = _RGB_StaticBegin();
    _RGB_Write(0, 0, 0);
    Irq_Unlock(irq);
}

/* ============================================================================
 * 2. 阻塞同步層 (Sync / Blocking)
 * ============================================================================
 */
void RGB_Sync_Blink(bool r_on, bool g_on, bool b_on, uint32_t on_ms, uint32_t off_ms, uint8_t count) {
    if (on_ms == 0)  on_ms  = RGB_DEFAULT_BLINK_MS;
    if (off_ms == 0) off_ms = RGB_DEFAULT_BLINK_MS;

    uint8_t left = count;
    do {
        RGB_Set(r_on, g_on, b_on);                 // 同時停止背景燈效
        CLK_SysTickLongDelay(on_ms * 1000);        // 鎖死 CPU
        RGB_Clear();
        CLK_SysTickLongDelay(off_ms * 1000);
    } while (count == 0 || --left > 0);
}

void RGB_Sync_FadeTo(uint32_t rgb_hex, uint32_t duration_ms) {
    s_rgb_is_busy = false;   // 停止背景燈效，但保留目前顏色作為起點
    s_anim        = NULL;    // 也結束影格動畫
    if (duration_ms == 0) duration_ms = RGB_DEFAULT_FADE_MS;
    const uint8_t to[3]   = { RGB_HEX_R(rgb_hex), RGB_HEX_G(rgb_hex), RGB_HEX_B(rgb_hex) };
    const uint8_t from[3] = { s_rgb_level[RGB_CH_R], s_rgb_level[RGB_CH_G], s_rgb_level[RGB_CH_B] };

    for (uint32_t t = 1; t < duration_ms; t++) {
        CLK_SysTickDelay(1000);   // 每 1ms 一步 (鎖死 CPU)
        uint8_t now[3];
        for (uint8_t i = 0; i < 3; i++) {
            now[i] = (uint8_t)((int32_t)from[i] + ((int32_t)to[i] - (int32_t)from[i]) * (int32_t)t / (int32_t)duration_ms);
        }
        _RGB_ApplyLevel(now[RGB_CH_R], now[RGB_CH_G], now[RGB_CH_B]);
    }
    CLK_SysTickDelay(1000);
    _RGB_ApplyLevel(to[RGB_CH_R], to[RGB_CH_G], to[RGB_CH_B]);
}

/* ============================================================================
 * 3. 現代非阻塞層 (Async / Engine)
 * 防競爭準則：「先關門、設好參數、最後才開門」，避免中途被 1ms ISR 插隊誤讀；
 * 開門時關中斷檢查序號：設定期間按鍵中斷回呼做過直通設定，就放棄啟動、保留回呼的顏色
 * ============================================================================
 */
/* ----------------------------------------------------------------------------
 * 全彩漸變引擎：所有全彩燈效都拆成「從目前顏色線性漸變到終點色」的段落
 * 每段開始時算好每毫秒增量 (含除法，只在段落交界做一次)，1ms 中斷內只做加法
 * ----------------------------------------------------------------------------
 */
#define RGB_FX_FRAC_BITS  16
#define RGB_FX_HALF       (1L << (RGB_FX_FRAC_BITS - 1))

static uint8_t _RGB_FxLevelOf(uint8_t idx) {
    return (uint8_t)((s_fx_acc[idx] + RGB_FX_HALF) >> RGB_FX_FRAC_BITS);
}

// 開始一段漸變：從 from 出發，duration_ms 毫秒後到達 target (0 視為 1ms)
static void _RGB_FxSegmentFrom(uint32_t from, uint32_t target, uint32_t duration_ms) {
    const uint8_t start[3] = { RGB_HEX_R(from), RGB_HEX_G(from), RGB_HEX_B(from) };
    const uint8_t to[3]    = { RGB_HEX_R(target), RGB_HEX_G(target), RGB_HEX_B(target) };
    if (duration_ms == 0) duration_ms = 1;
    for (uint8_t i = 0; i < 3; i++) {
        s_fx_acc[i]  = (int32_t)start[i] << RGB_FX_FRAC_BITS;
        // 差值可能為負：用乘法而非左移 (負數左移在 C99 為未定義行為)；除法向 0 截斷，累加不會超過終點
        s_fx_step[i] = ((int32_t)to[i] - (int32_t)start[i]) * (1L << RGB_FX_FRAC_BITS) / (int32_t)duration_ms;
    }
    s_fx_target  = target;
    s_fx_left_ms = duration_ms;
}

// 從目前設定亮度出發的一段漸變
static void _RGB_FxSegment(uint32_t target, uint32_t duration_ms) {
    _RGB_FxSegmentFrom(RGB_HEX(s_rgb_level[RGB_CH_R], s_rgb_level[RGB_CH_G], s_rgb_level[RGB_CH_B]), target, duration_ms);
}

// 段落結束：依燈效種類決定下一段，或結束
static void _RGB_FxNext(void) {
    switch (s_fx_mode) {
        case RGB_FX_BREATHE:
            if (s_fx_phase == RGB_FX_PHASE_UP) {
                s_fx_phase = RGB_FX_PHASE_DOWN;
                _RGB_FxSegment(RGB_HEX_OFF, s_fx_seg_ms);
            } else if (s_fx_loops_left == 0 || --s_fx_loops_left > 0) {
                s_fx_phase = RGB_FX_PHASE_UP;
                _RGB_FxSegment(s_fx_color, s_fx_seg_ms);
            } else {
                s_rgb_is_busy = false;   // 呼吸完畢：停在熄滅
            }
            break;
        case RGB_FX_PULSE:
            if (s_fx_phase == RGB_FX_PHASE_UP) {
                s_fx_phase = RGB_FX_PHASE_DOWN;
                _RGB_FxSegment(RGB_HEX_OFF, s_fx_seg_ms);   // 衰減段
            } else {
                s_rgb_is_busy = false;
            }
            break;
        default:
            s_rgb_is_busy = false;   // 單段漸變：停在終點色
            break;
    }
}

// 只重寫亮度真的改變的通道
static void _RGB_ApplyHexIfChanged(uint32_t rgb_hex) {
    const uint8_t to[3] = { RGB_HEX_R(rgb_hex), RGB_HEX_G(rgb_hex), RGB_HEX_B(rgb_hex) };
    for (uint8_t i = 0; i < 3; i++) {
        if (s_rgb_level[i] != to[i]) {
            s_rgb_level[i] = to[i];
            _RGB_OutputChannel(i, to[i]);
        }
    }
}

#define RGB_FX_HUE_WRAP  ((uint32_t)RGB_HUE_FULL << RGB_FX_FRAC_BITS)

// 彩虹：色相每毫秒前進固定量，繞一圈算一次
static void _RGB_RainbowTick(void) {
    s_fx_hue_acc += s_fx_hue_step;
    if (s_fx_hue_acc >= RGB_FX_HUE_WRAP) {
        s_fx_hue_acc -= RGB_FX_HUE_WRAP;
        if (s_fx_loops_left != 0 && --s_fx_loops_left == 0) {
            _RGB_ApplyLevel(0, 0, 0);
            s_rgb_is_busy = false;   // 轉完指定圈數：停在熄滅
            return;
        }
    }
    _RGB_ApplyHexIfChanged(_RGB_HsvToHexRaw((uint16_t)(s_fx_hue_acc >> RGB_FX_FRAC_BITS), RGB_LEVEL_MAX, RGB_LEVEL_MAX));
}

// 1ms 推進一步；只有亮度真的改變的通道才重寫硬體
static void _RGB_FxTick(void) {
    if (s_fx_mode == RGB_FX_RAINBOW) {
        _RGB_RainbowTick();
        return;
    }
    if (s_fx_left_ms > 1) {
        s_fx_left_ms--;
        for (uint8_t i = 0; i < 3; i++) {
            uint8_t before = _RGB_FxLevelOf(i);
            s_fx_acc[i] += s_fx_step[i];
            uint8_t after = _RGB_FxLevelOf(i);
            if (after != before) {
                s_rgb_level[i] = after;
                _RGB_OutputChannel(i, after);
            }
        }
    } else {
        // 最後一步直接落在終點色，消除定點數累積誤差
        s_fx_left_ms = 0;
        _RGB_ApplyLevel(RGB_HEX_R(s_fx_target), RGB_HEX_G(s_fx_target), RGB_HEX_B(s_fx_target));
        _RGB_FxNext();
    }
}

#define RGB_FX_NO_FRAME  0xFFFFFFFFu   // _RGB_FxOpen：開門時不寫第一幀

// 燈效啟動第一步：關門，記下直通設定序號
static uint8_t _RGB_FxClose(void) {
    s_rgb_is_busy = false;
    s_anim        = NULL;    // 啟動燈效結束影格動畫
    return s_rgb_seq;
}

// 燈效啟動最後一步：參數 (含除法) 在門外算好，這裡只在關中斷下檢查序號、寫第一幀、開門
// 序號變了代表期間有回呼做直通設定：放棄啟動，等於回呼在啟動之後才執行 (後到的贏)
static void _RGB_FxOpen(uint8_t seq, uint32_t first_hex) {
    uint32_t irq = Irq_Lock();
    if (s_rgb_seq == seq) {
        if (first_hex != RGB_FX_NO_FRAME) {
            _RGB_ApplyLevel(RGB_HEX_R(first_hex), RGB_HEX_G(first_hex), RGB_HEX_B(first_hex));
        }
        s_rgb_is_busy = true;
    }
    Irq_Unlock(irq);
}

void RGB_Async_FadeTo(uint32_t rgb_hex, uint32_t duration_ms) {
    const uint8_t seq = _RGB_FxClose();   // 先關門
    if (duration_ms == 0) duration_ms = RGB_DEFAULT_FADE_MS;
    s_fx_mode = RGB_FX_FADE;
    _RGB_FxSegment(rgb_hex, duration_ms);
    _RGB_FxOpen(seq, RGB_FX_NO_FRAME);    // 最後開門
}

void RGB_Async_Breathe(uint32_t rgb_hex, uint32_t period_ms, uint8_t count) {
    const uint8_t seq = _RGB_FxClose();
    if (period_ms == 0) period_ms = RGB_DEFAULT_BREATHE_MS;
    s_fx_mode       = RGB_FX_BREATHE;
    s_fx_color      = rgb_hex;
    s_fx_seg_ms     = period_ms / 2;
    s_fx_loops_left = count;
    s_fx_phase      = RGB_FX_PHASE_UP;
    _RGB_FxSegment(rgb_hex, s_fx_seg_ms);
    _RGB_FxOpen(seq, RGB_FX_NO_FRAME);
}

void RGB_Async_Pulse(uint32_t rgb_hex, uint32_t attack_ms, uint32_t decay_ms) {
    const uint8_t seq = _RGB_FxClose();
    uint32_t first = RGB_FX_NO_FRAME;
    if (decay_ms == 0) decay_ms = RGB_DEFAULT_DECAY_MS;
    s_fx_mode   = RGB_FX_PULSE;
    s_fx_seg_ms = decay_ms;
    if (attack_ms == 0) {
        // 瞬間點亮，直接進入衰減段：衰減從主色算起，主色在開門時才寫到硬體
        s_fx_phase = RGB_FX_PHASE_DOWN;
        _RGB_FxSegmentFrom(rgb_hex, RGB_HEX_OFF, decay_ms);
        first = rgb_hex;
    } else {
        s_fx_phase = RGB_FX_PHASE_UP;
        _RGB_FxSegment(rgb_hex, attack_ms);
    }
    _RGB_FxOpen(seq, first);
}

void RGB_Async_Rainbow(uint32_t period_ms, uint8_t count) {
    const uint8_t seq = _RGB_FxClose();
    if (period_ms == 0) period_ms = RGB_DEFAULT_RAINBOW_MS;
    s_fx_mode       = RGB_FX_RAINBOW;
    s_fx_loops_left = count;
    s_fx_hue_acc    = 0;
    s_fx_hue_step   = RGB_FX_HUE_WRAP / period_ms;
    _RGB_FxOpen(seq, RGB_HEX(RGB_LEVEL_MAX, 0, 0));   // 從紅色出發
}

// 開關式燈效：亮 on_ms -> 滅 off_ms 重複，共亮 count 次 (0 = 無限)
void RGB_Async_Blink(bool r_on, bool g_on, bool b_on, uint32_t on_ms, uint32_t off_ms, uint8_t count) {
    // 1. 先關門 (防 Race Condition)
    const uint8_t seq = _RGB_FxClose();

    // 2. 配置參數
    s_fx_mode         = RGB_FX_ONOFF;
    s_rgb_r           = r_on;
    s_rgb_g           = g_on;
    s_rgb_b           = b_on;
    s_rgb_rem_count   = count;
    s_rgb_forever     = (count == 0);
    s_rgb_on_ms       = (on_ms == 0)  ? RGB_DEFAULT_BLINK_MS : on_ms;
    s_rgb_off_ms      = (off_ms == 0) ? RGB_DEFAULT_BLINK_MS : off_ms;
    s_rgb_state_is_on = true;
    s_rgb_timer       = s_rgb_on_ms;

    // 3. 最後才開門 (同時點亮第一幀)，啟動背景心跳計時
    _RGB_FxOpen(seq, RGB_HEX(r_on ? RGB_LEVEL_MAX : 0, g_on ? RGB_LEVEL_MAX : 0, b_on ? RGB_LEVEL_MAX : 0));
}

void RGB_Async_Stop(void) {
    uint32_t irq = _RGB_StaticBegin();
    s_rgb_timer       = 0;
    s_rgb_rem_count   = 0;
    s_rgb_forever     = false;
    s_rgb_state_is_on = false;

    _RGB_Write(0, 0, 0);
    Irq_Unlock(irq);
}

bool RGB_Async_IsBusy(void) {
    return s_rgb_is_busy;
}

/* ============================================================================
 * 4. 背景心跳任務 (Heartbeat Hook)
 * 開關式燈效每次亮燈後都接一段 off_ms (含最後一次)，保證連續動畫不黏著
 * 實測 (50MHz, -Os) 單次最壞：閒置 1 次判斷；彩虹約 7us；三色漸變約 8.5us；
 * 全彩燈效段落交界 (含 3 次軟體除法) 約 48us，僅在每段開始時發生一次
 * ============================================================================
 */
void RGB_Task_1ms(void) {
    // 1. 若當前沒有燈效，直接 1 條指令退出，完全不耗 CPU
    if (!s_rgb_is_busy) {
        return;
    }

    // 全彩燈效交給漸變引擎
    if (s_fx_mode != RGB_FX_ONOFF) {
        _RGB_FxTick();
        return;
    }

    // 2. 純減數計時
    if (s_rgb_timer > 0) {
        s_rgb_timer--;
    }

    // 3. 到期時執行單步狀態轉移
    if (s_rgb_timer == 0) {
        if (s_rgb_state_is_on) {
            // 亮燈區間結束 -> 熄滅硬體，進入 off_ms (最後一次也保留，當作冷卻)
            _RGB_Write(0, 0, 0);
            s_rgb_state_is_on = false;
            if (!s_rgb_forever && s_rgb_rem_count > 0) {
                s_rgb_rem_count--;
            }
            s_rgb_timer = s_rgb_off_ms;
        } else {
            // 暗燈區間 (包含中繼間隔與最終冷卻) 結束
            if (s_rgb_forever || s_rgb_rem_count > 0) {
                // 還有下一輪 -> 再次點亮
                _RGB_Write(s_rgb_r, s_rgb_g, s_rgb_b);
                s_rgb_state_is_on = true;
                s_rgb_timer = s_rgb_on_ms;
            } else {
                // 最後一段冷卻時間倒數完畢 -> 任務完成，釋放忙碌狀態
                s_rgb_is_busy = false;
            }
        }
    }
}
