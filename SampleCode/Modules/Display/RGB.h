#ifndef RGB_H
#define RGB_H

/******************************************************************************
 * @file     RGB.h
 * @brief    RGB 混光 LED 模組 (開關式 7 色 + 全彩 PWM 調光)
 *
 * @details  【架構分層】
 *           1. 直通層 (Direct)  ：0 延遲，立即改顏色 (開關式、單通道、全彩、亮度 / Gamma)
 *           2. 阻塞層 (Sync)    ：等燈效做完才返回 (未開引擎的課堂小實驗用)
 *           3. 引擎層 (Async)   ：0 延遲返回，背景燈效由 1ms 心跳推進 (需開啟引擎模式)
 *           4. 背景心跳 (1ms)   ：Board_Task_1ms 已呼叫
 *           函式清單見下方「快速找功能」
 *
 * @note     【兩種顏色寫法】
 *           - 開關式：三個參數 (r_on, g_on, b_on)，1 = 亮、0 = 滅；RGB_COLOR_* 會展開成這三個參數
 *               RGB_Set(0, 1, 1);  RGB_Set(RGB_COLOR_CYAN);   // 兩行相同：綠 + 藍
 *           - 全彩：一個色碼 0xRRGGBB (uint32_t)，三色各 0~255；用 RGB_HEX_* 或 RGB_HEX(r, g, b)
 *               RGB_SetHex(RGB_HEX_ORANGE);
 *           開關式等於亮度 0 / 255 的全彩，兩種寫法可混用；RGB_IsOn 兩種都適用 (亮度 > 0 算亮)
 *
 * @note     【硬體】PA.14 紅、PA.13 綠、PA.12 藍，Active-Low (VCC5 共陽 -> 500Ω -> 腳位，輸出 0 才亮)，模組已轉換。
 *           三腳兼作 PWMA CH2 / CH1 / CH0 (約 1.96kHz)：實際輸出 (乘上全域亮度、Gamma 之後) 為 0 或 255 走 GPIO
 *           (保證全滅 / 全亮，腳位可直讀)，1~254 走 PWM；調暗 (RGB_SetBrightness < 255) 後設定 255 也走 PWM
 *
 * @note     【預設值】時間參數傳 0 = 使用下方 RGB_DEFAULT_*_MS；例外：RGB_Async_Pulse 的 attack_ms 0 = 瞬間點亮、
 *           次數參數 count 0 = 無限
 *
 * @warning  任何靜態設定 (Set / SetFrame / Add / Subtract / SetChannel / ReverseChannel / Clear / SetHex / SetAnim) 或新燈效都會立即取代進行中的燈效；
 *           影格動畫也一樣：除了 RGB_MoveFrame，其他寫入顏色的呼叫 (含燈效、RGB_Sync_*) 都會結束動畫
 * @warning  RGB_Task_1ms 由 Board_Task_1ms 在 Timer0 中斷呼叫；其餘函式在主程式呼叫。
 *           直通設定與查詢 (Set / SetFrame / Add / Subtract / SetChannel / GetChannel / ReverseChannel / Clear / IsOn /
 *           SetAnim / MoveFrame / GetFrame) 不等待、不除法，可在按鍵中斷回呼使用；
 *           直通設定整段關中斷 (很短)，主程式與回呼交錯時以後執行完的為準、不混色；
 *           回呼插在主程式啟動 RGB_Async_* 的途中時，燈效放棄啟動，保留回呼的顏色
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 初始化與心跳：
 *   RGB_Init      初始化腳位與 PWM (開機初始化已自動呼叫)
 *   RGB_Task_1ms  推進背景燈效 (引擎模式下背景自動呼叫)
 *
 * 開關式顏色 (亮 / 滅、混色)：
 *   RGB_Set       設定三色 (RGB_Set(RGB_COLOR_RED))，沒點到的顏色熄滅
 *   RGB_SetFrame  用 {R, G, B} 陣列設定 (查表換色)
 *   RGB_Add       加上某些顏色，其他維持
 *   RGB_Subtract  拿掉某些顏色，其他維持
 *   RGB_Clear     全滅並停止燈效
 *
 * 單一顏色：
 *   RGB_SetChannel      設定紅 / 綠 / 藍其中一色的亮度
 *   RGB_GetChannel      讀回某一色的亮度
 *   RGB_ReverseChannel  某一色亮滅反轉
 *   RGB_IsOn            某一色目前有沒有亮
 *
 * 全彩色碼：
 *   RGB_SetHex    用 0xRRGGBB 設定顏色 (RGB_HEX_ORANGE)
 *   RGB_GetHex    讀回目前顏色
 *   RGB_HsvToHex  色相 / 飽和 / 明度轉色碼 (做彩虹、色環)
 *
 * 手動動畫 (程式自己決定什麼時候換格)：
 *   RGB_SetAnim    指定顏色表，立刻顯示第 0 格
 *   RGB_MoveFrame  前進 / 後退幾格，超過頭尾繞回 (輪流換色、紅綠燈)
 *   RGB_GetFrame   現在第幾格
 *
 * 亮度與校正：
 *   RGB_SetBrightness   全域亮度，所有顏色等比例調暗
 *   RGB_GetBrightness   讀回全域亮度
 *   RGB_SetGamma        Gamma 校正開關 (預設開：數值和肉眼感受的亮度成正比)
 *   RGB_IsGammaEnabled  Gamma 校正是否開啟
 *
 * 阻塞燈效 (做完才返回)：
 *   RGB_Sync_Blink   閃爍幾次
 *   RGB_Sync_FadeTo  漸變到某個顏色
 *
 * 背景燈效 (立即返回，需開引擎模式)：
 *   RGB_Async_Blink    背景閃爍
 *   RGB_Async_FadeTo   背景漸變到某個顏色
 *   RGB_Async_Breathe  呼吸燈
 *   RGB_Async_Pulse    脈衝閃光 (節拍、打擊回饋)
 *   RGB_Async_Rainbow  彩虹循環
 *   RGB_Async_Stop     停止燈效並熄滅
 *   RGB_Async_IsBusy   燈效是否還在跑
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 顏色通道索引
 * ---------------------------------------------------------------------------
 */
/** 單一顏色通道索引 */
typedef enum {
    RGB_CH_R = 0,
    RGB_CH_G = 1,
    RGB_CH_B = 2
} RGB_Channel;

/* ---------------------------------------------------------------------------
 * 0.2 時間預設值
 * ---------------------------------------------------------------------------
 */
/* 時間參數傳 0 時使用的預設值 */
#define RGB_DEFAULT_BLINK_MS    200u    // Blink 的 on_ms / off_ms
#define RGB_DEFAULT_FADE_MS     500u    // FadeTo 的漸變時間
#define RGB_DEFAULT_BREATHE_MS  2000u   // Breathe 一次呼吸的週期
#define RGB_DEFAULT_DECAY_MS    300u    // Pulse 的衰減時間
#define RGB_DEFAULT_RAINBOW_MS  3000u   // Rainbow 繞色環一圈

/* ---------------------------------------------------------------------------
 * 0.3 開關式顏色巨集 (展開成 r_on, g_on, b_on 三個參數)
 * ---------------------------------------------------------------------------
 * RGB_Set(RGB_COLOR_RED);                         // 等於 RGB_Set(1, 0, 0)
 * RGB_Async_Blink(RGB_COLOR_GREEN, 100, 100, 3);  // 等於 RGB_Async_Blink(0, 1, 0, 100, 100, 3)
 * ---------------------------------------------------------------------------
 */
#define RGB_COLOR_RED    1, 0, 0
#define RGB_COLOR_GREEN  0, 1, 0
#define RGB_COLOR_BLUE   0, 0, 1
#define RGB_COLOR_YELLOW 1, 1, 0
#define RGB_COLOR_CYAN   0, 1, 1
#define RGB_COLOR_PURPLE 1, 0, 1
#define RGB_COLOR_WHITE  1, 1, 1

/* ---------------------------------------------------------------------------
 * 0.4 全彩色碼 (0xRRGGBB，與網頁色碼相同；搭配 RGB_SetHex 與全彩燈效)
 * ---------------------------------------------------------------------------
 * 預設開啟 Gamma 校正，數值為肉眼感受亮度，可直接沿用網頁色碼
 * ---------------------------------------------------------------------------
 */
#define RGB_HEX(r, g, b)      ((((uint32_t)(r) & 0xFFu) << 16) | (((uint32_t)(g) & 0xFFu) << 8) | ((uint32_t)(b) & 0xFFu))
#define RGB_HEX_R(hex)        ((uint8_t)(((hex) >> 16) & 0xFFu))
#define RGB_HEX_G(hex)        ((uint8_t)(((hex) >> 8) & 0xFFu))
#define RGB_HEX_B(hex)        ((uint8_t)((hex) & 0xFFu))

#define RGB_HEX_OFF           0x000000u
#define RGB_HEX_RED           0xFF0000u
#define RGB_HEX_ORANGE        0xFF8000u
#define RGB_HEX_YELLOW        0xFFFF00u
#define RGB_HEX_LIME          0x80FF00u
#define RGB_HEX_GREEN         0x00FF00u
#define RGB_HEX_SPRING        0x00FF80u
#define RGB_HEX_CYAN          0x00FFFFu
#define RGB_HEX_SKY           0x0080FFu
#define RGB_HEX_BLUE          0x0000FFu
#define RGB_HEX_VIOLET        0x8000FFu
#define RGB_HEX_PURPLE        0xFF00FFu    // 紅 + 藍，與 RGB_COLOR_PURPLE 相同
#define RGB_HEX_PINK          0xFF4080u
#define RGB_HEX_WARM_WHITE    0xFFB060u
#define RGB_HEX_WHITE         0xFFFFFFu

/* ---------------------------------------------------------------------------
 * 0.5 影格動畫型別與建構巨集
 * ---------------------------------------------------------------------------
 */
typedef struct {
    const uint32_t *colors;   // 每一格的色碼 0xRRGGBB (RGB_HEX_*)
    uint8_t         count;    // 幾格 (1 ~ 255)
} RGB_Frames;

/* 編譯時檢查：arr 必須是 uint32_t [N] 陣列本身、1 ~ 255 格；格數由 sizeof 自動算，不用自己數
 * (傳指標或元素不是 4 bytes 會編譯失敗；錯誤訊息含 rgb_frames_not_array / rgb_frames_not_hex / rgb_frames_count_out_of_range) */
#define RGB_FRAMES(arr)                                                                                         { (arr) + 0 * sizeof(struct {                                                                                     int rgb_frames_not_array : __builtin_types_compatible_p(__typeof__(arr), __typeof__(&(arr)[0])) ? -1 : 1;           int rgb_frames_not_hex : (sizeof((arr)[0]) == 4u) ? 1 : -1;                                                 int rgb_frames_count_out_of_range : (sizeof(arr) / sizeof((arr)[0]) - 1u < 255u) ? 1 : -1; }),        (uint8_t)(sizeof(arr) / sizeof((arr)[0])) }

/* ============================================================================
 * 1. 直通層 (Direct：0 延遲，立即生效)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 1.1 初始化與開關式控制
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  設定腳位與 PWM，停止燈效並全滅
 * @return 無
 * @note   0 延遲；Board_Init 已呼叫；全域亮度與 Gamma 設定不會被重置；僅主程式呼叫
 * @example RGB_Init();
 */
void RGB_Init(void);

/**
 * @brief  開關式設定三色，沒點到的顏色熄滅
 * @param  r_on, g_on, b_on 1 (true) = 亮、0 (false) = 滅；可直接寫 RGB_COLOR_*
 * @return 無
 * @note   會停止進行中的燈效
 *         0 延遲；可在按鍵中斷回呼呼叫
 * @example RGB_Set(0, 1, 1);   // 綠 + 藍，等於 RGB_Set(RGB_COLOR_CYAN)
 */
void RGB_Set(bool r_on, bool g_on, bool b_on);

/**
 * @brief  以 {R, G, B} 陣列設定 (適合查表換色)
 * @param  frame 三個元素，非 0 = 亮；NULL 不動作
 * @return 無
 * @note   0 延遲；NULL 不改變目前狀態；可在按鍵中斷回呼呼叫
 * @example
 * @code
static const uint8_t kFrames[][3] = {
    {RGB_COLOR_RED},
    {RGB_COLOR_CYAN},
};
RGB_SetFrame(kFrames[0]);
 * @endcode
 */
void RGB_SetFrame(const uint8_t frame[3]);

/**
 * @brief  疊加顏色：參數為 1 的顏色開到全亮，參數為 0 的顏色維持原狀
 * @param  r_on, g_on, b_on 1 = 開、0 = 不動；可直接寫 RGB_COLOR_*
 * @return 無
 * @note   會停止進行中的燈效
 *         0 延遲；可在按鍵中斷回呼呼叫
 * @example RGB_Add(RGB_COLOR_BLUE);   // 原本紅 -> 變紫
 */
void RGB_Add(bool r_on, bool g_on, bool b_on);

/**
 * @brief  移除指定顏色：參數為 1 的顏色熄滅，參數為 0 的顏色維持原狀
 * @param  r_remove, g_remove, b_remove true = 熄滅該色、false = 不動；可直接寫 RGB_COLOR_*
 * @return 無
 * @note   會停止進行中的燈效
 *         0 延遲；可在按鍵中斷回呼呼叫
 * @example RGB_Subtract(RGB_COLOR_RED);   // 移除紅色，保留綠、藍
 */
void RGB_Subtract(bool r_remove, bool g_remove, bool b_remove);

/**
 * @brief  全部熄滅並停止燈效
 * @return 無
 * @note   0 延遲；可在按鍵中斷回呼呼叫
 * @example RGB_Clear();
 */
void RGB_Clear(void);

/* ---------------------------------------------------------------------------
 * 1.2 單通道設定與查詢
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  設定單一色通道亮度，其他顏色維持原亮度
 * @param  ch RGB_CH_R / RGB_CH_G / RGB_CH_B；其他值不動作
 * @param  level 亮度 0~255；0 = 熄滅、255 = 全亮
 * @return 無
 * @note   會停止進行中的燈效
 *         0 延遲；可在按鍵中斷回呼呼叫
 * @example RGB_SetChannel(RGB_CH_R, 128);
 */
void RGB_SetChannel(RGB_Channel ch, uint8_t level);

/**
 * @brief  讀回單一色通道的設定亮度
 * @param  ch RGB_CH_R / RGB_CH_G / RGB_CH_B；其他值回傳 0
 * @return 亮度 0~255；讀的是設定值，不受 RGB_SetBrightness 影響
 * @note   0 延遲；不改變顏色；可在按鍵中斷回呼呼叫
 * @example
 * @code
uint8_t red_level = RGB_GetChannel(RGB_CH_R);
if (red_level > 0u) {
    RGB_SetChannel(RGB_CH_R, (uint8_t)(red_level / 2u));
}
 * @endcode
 */
uint8_t RGB_GetChannel(RGB_Channel ch);

/**
 * @brief  反轉單一色通道的開關狀態，其他顏色維持原亮度
 * @param  ch RGB_CH_R / RGB_CH_G / RGB_CH_B；其他值不動作
 * @return 無
 * @note   亮度 0 變 255；任何非 0 亮度變 0。會停止進行中的燈效；0 延遲，可在按鍵中斷回呼呼叫
 * @example RGB_ReverseChannel(RGB_CH_R);
 */
void RGB_ReverseChannel(RGB_Channel ch);

/**
 * @brief  查某一色目前是否亮著
 * @param  ch RGB_CH_R / RGB_CH_G / RGB_CH_B；其他值回傳 false
 * @return true = 該色亮度 > 0 (開關式、全彩、燈效進行中都適用)
 * @note   讀的是設定值，不受 RGB_SetBrightness 影響；0 延遲，可在按鍵中斷回呼呼叫
 * @example if (RGB_IsOn(RGB_CH_R)) RGB_ReverseChannel(RGB_CH_R);   // 紅色亮著時關掉
 */
bool RGB_IsOn(RGB_Channel ch);

/* ---------------------------------------------------------------------------
 * 1.3 全彩設定與轉換
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  以色碼設定全彩顏色
 * @param  rgb_hex 0xRRGGBB，可用 RGB_HEX_*、RGB_HEX(r, g, b) 或 RGB_HsvToHex(...)；超過 0xFFFFFF 的位元忽略
 * @return 無
 * @note   會停止進行中的燈效
 *         0 延遲；僅主程式呼叫
 * @example RGB_SetHex(RGB_HEX(255, 128, 0));   // 橘
 */
void RGB_SetHex(uint32_t rgb_hex);

/**
 * @brief  讀回目前顏色
 * @return 色碼 0xRRGGBB (燈效進行中為當下顏色)；用 RGB_HEX_R / G / B 拆出各色亮度
 * @note   讀的是設定值，不受 RGB_SetBrightness 影響；0 延遲，僅主程式呼叫
 * @example
 * @code
uint32_t color = RGB_GetHex();
if (RGB_HEX_R(color) > 0u) {
    RGB_SetHex(RGB_HEX_BLUE);
}
 * @endcode
 */
uint32_t RGB_GetHex(void);

/**
 * @brief  HSV 轉色碼 (只計算，不輸出)
 * @param  hue_deg 色相角度 0~359 (超過自動取餘數；0 紅 / 120 綠 / 240 藍)
 * @param  sat, val 飽和度、明度 0~255
 * @return 色碼 0xRRGGBB
 * @note   純計算、不輸出；0 延遲，僅主程式呼叫
 * @example RGB_SetHex(RGB_HsvToHex(30, 255, 255));   // 橘
 */
uint32_t RGB_HsvToHex(uint16_t hue_deg, uint8_t sat, uint8_t val);

/* ---------------------------------------------------------------------------
 * 1.4 輸出亮度與 Gamma 校正
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  全域亮度，等比例調暗所有輸出 (含燈效)
 * @param  brightness 0~255 (預設 255)；0 = 全滅
 * @return 無
 * @note   很暗時比例會失真：縮放後不到 1 的有色通道保留 1 (例：亮度 1 時橘色 0xFF8000 的紅、綠都變 1，看起來偏黃)
 * @note   立即生效、不中斷燈效；RGB_GetChannel / RGB_GetHex / RGB_IsOn 讀回的仍是設定值
 *         0 延遲；僅主程式呼叫
 * @example RGB_SetBrightness(64);
 */
void RGB_SetBrightness(uint8_t brightness);

/**
 * @brief  讀回全域亮度
 * @return 0~255
 * @note   0 延遲；不改變輸出；僅主程式呼叫
 * @example
 * @code
uint8_t brightness = RGB_GetBrightness();
if (brightness > 64u) {
    RGB_SetBrightness(64u);
}
 * @endcode
 */
uint8_t RGB_GetBrightness(void);

/**
 * @brief  Gamma 2.2 校正開關
 * @param  enable true (預設) = 數值與肉眼感受亮度成正比；false = 數值與 PWM 佔空比成正比
 * @return 無
 * @note   立即生效、不中斷燈效
 *         0 延遲；僅主程式呼叫
 * @example RGB_SetGamma(false);
 */
void RGB_SetGamma(bool enable);

/**
 * @brief  查 Gamma 校正是否開啟
 * @return true = 開啟
 * @note   0 延遲；不改變輸出；僅主程式呼叫
 * @example if (RGB_IsGammaEnabled()) RGB_SetGamma(false);   // 需要 PWM 線性時關閉校正
 */
bool RGB_IsGammaEnabled(void);

/* ---------------------------------------------------------------------------
 * 1.5 手動影格動畫 (顏色表輪流換)
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  開始顏色表動畫：立刻顯示第 0 格 (停止燈效)
 * @param  anim 顏色表；只記指標，要一直存在 (static const)；NULL、colors 為 NULL 或 count 為 0 不動作 (燈效也不停)
 * @return 無
 * @note   0 延遲；之後換格用 RGB_MoveFrame；其他直通設定、RGB_Sync_*、RGB_Async_* 都會結束動畫
 *         定時換格：主迴圈 EVERY_MS 裡呼叫 RGB_MoveFrame(1)；可在按鍵中斷回呼呼叫
 * @example
 * @code
static const uint32_t kWin[] = { RGB_HEX_RED, RGB_HEX_GREEN, RGB_HEX_BLUE };
static const RGB_Frames kWinAnim = RGB_FRAMES(kWin);
RGB_SetAnim(&kWinAnim);
EVERY_MS(win, 200) {
    RGB_MoveFrame(1);   // 每 200ms 換下一個顏色，藍之後回到紅
}
 * @endcode
 */
void RGB_SetAnim(const RGB_Frames *anim);

/**
 * @brief  顏色表動畫前進 / 後退幾格並顯示，超出頭尾繞回
 * @param  delta 1 = 下一格、-1 = 上一格、2 = 跳兩格
 * @return 無
 * @note   0 延遲；沒有動畫 (沒 SetAnim，或已被其他寫入結束) 時不動作；可在按鍵中斷回呼呼叫
 * @example RGB_MoveFrame(1);   // 前提：已呼叫 RGB_SetAnim
 */
void RGB_MoveFrame(int16_t delta);

/**
 * @brief  顏色表動畫目前第幾格
 * @return 0 ~ count - 1；沒有動畫回傳 -1
 * @note   0 延遲；-1 表示目前沒有動畫；可在按鍵中斷回呼呼叫
 * @example if (RGB_GetFrame() >= 0) RGB_MoveFrame(1);   // 有顏色表動畫才前進
 */
int16_t RGB_GetFrame(void);

/* ============================================================================
 * 2. 阻塞層 (Sync：等效果做完才返回，課堂小實驗用)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 2.1 開關式閃爍
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  【阻塞】開關式閃爍：亮 on_ms -> 滅 off_ms，重複 count 次
 * @param  r_on, g_on, b_on 顏色，可直接寫 RGB_COLOR_*
 * @param  on_ms, off_ms 亮、滅時間；0 = RGB_DEFAULT_BLINK_MS
 * @param  count 次數；0 = 無限 (永不返回)
 * @return 無
 * @note   阻塞 count x (on_ms + off_ms)，結束時熄滅；開始前停止進行中的燈效
 *         count 為 0 時不返回；不可在中斷呼叫
 * @example RGB_Sync_Blink(RGB_COLOR_YELLOW, 250, 250, 3);
 */
void RGB_Sync_Blink(bool r_on, bool g_on, bool b_on, uint32_t on_ms, uint32_t off_ms, uint8_t count);

/* ---------------------------------------------------------------------------
 * 2.2 全彩漸變
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  【阻塞】從目前顏色線性漸變到 rgb_hex
 * @param  rgb_hex 目標色碼
 * @param  duration_ms 漸變時間；0 = RGB_DEFAULT_FADE_MS
 * @return 無
 * @note   阻塞 duration_ms，結束後停在 rgb_hex；開始前停止進行中的燈效
 *         不可在中斷呼叫
 * @example RGB_Sync_FadeTo(RGB_HEX_BLUE, 1000);
 */
void RGB_Sync_FadeTo(uint32_t rgb_hex, uint32_t duration_ms);

/* ============================================================================
 * 3. 引擎層 (Async：0 延遲返回，由 RGB_Task_1ms 在背景推進；需開啟引擎模式)
 * 全彩燈效的漸變以 Gamma 校正後的感受亮度呈線性
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 3.1 開關式閃爍
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  背景開關式閃爍：亮 on_ms -> 滅 off_ms，重複 count 次
 * @param  r_on, g_on, b_on 顏色，可直接寫 RGB_COLOR_*
 * @param  on_ms, off_ms 亮、滅時間；0 = RGB_DEFAULT_BLINK_MS
 * @param  count 次數；0 = 無限 (用 RGB_Async_Stop 或任何靜態設定停止)
 * @return 無
 * @note   最後一次熄滅後仍保留 off_ms：燈已滅，但這段期間 RGB_Async_IsBusy() 仍回傳 true，連續播放不會黏在一起
 *         0 延遲；需啟動引擎模式，僅主程式呼叫
 * @example RGB_Async_Blink(RGB_COLOR_RED, 100, 100, 3);   // 紅燈連閃 3 次
 */
void RGB_Async_Blink(bool r_on, bool g_on, bool b_on, uint32_t on_ms, uint32_t off_ms, uint8_t count);

/* ---------------------------------------------------------------------------
 * 3.2 全彩背景燈效
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  從目前顏色漸變到 rgb_hex，完成後停在該色並結束忙碌
 * @param  rgb_hex 目標色碼
 * @param  duration_ms 漸變時間；0 = RGB_DEFAULT_FADE_MS (要立即換色用 RGB_SetHex)
 * @return 無
 * @note   本 API 只執行單次漸變；輪播的時序與下一個目標色由應用程式決定
 *         0 延遲；需啟動引擎模式，僅主程式呼叫
 * @example RGB_Async_FadeTo(RGB_HEX_ORANGE, 300);
 */
void RGB_Async_FadeTo(uint32_t rgb_hex, uint32_t duration_ms);

/**
 * @brief  呼吸燈：前半週期由目前顏色漸亮到 rgb_hex，後半週期漸暗到熄滅
 * @param  rgb_hex 最亮時的顏色
 * @param  period_ms 一次呼吸的週期；0 = RGB_DEFAULT_BREATHE_MS
 * @param  count 呼吸次數；0 = 無限。結束後停在熄滅
 * @return 無
 * @note   0 延遲；需啟動引擎模式，僅主程式呼叫
 * @example RGB_Async_Breathe(RGB_HEX_SKY, 0, 0);
 */
void RGB_Async_Breathe(uint32_t rgb_hex, uint32_t period_ms, uint8_t count);

/**
 * @brief  脈衝閃光 (音樂節拍 / 打擊回饋)：attack_ms 內由目前顏色亮到 rgb_hex，再於 decay_ms 內衰減到熄滅
 * @param  rgb_hex 最亮時的顏色
 * @param  attack_ms 上升時間；0 = 瞬間點亮 (預設值規則的例外)
 * @param  decay_ms 衰減時間；0 = RGB_DEFAULT_DECAY_MS
 * @return 無
 * @note   連續快速呼叫時，新脈衝從當下亮度接續，不會先暗一下
 *         0 延遲；需啟動引擎模式，僅主程式呼叫
 * @example RGB_Async_Pulse(RGB_HEX_WHITE, 0, 0);
 */
void RGB_Async_Pulse(uint32_t rgb_hex, uint32_t attack_ms, uint32_t decay_ms);

/**
 * @brief  彩虹：從紅色出發，色相繞色環 (紅 -> 黃 -> 綠 -> 青 -> 藍 -> 紫 -> 紅)
 * @param  period_ms 繞一圈的時間；0 = RGB_DEFAULT_RAINBOW_MS
 * @param  count 圈數；0 = 無限。結束後停在熄滅
 * @return 無
 * @note   整體亮度用 RGB_SetBrightness 調整
 *         0 延遲；需啟動引擎模式，僅主程式呼叫
 * @example RGB_Async_Rainbow(0, 0);
 */
void RGB_Async_Rainbow(uint32_t period_ms, uint8_t count);

/* ---------------------------------------------------------------------------
 * 3.3 停止與狀態查詢
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  停止背景燈效並熄滅
 * @return 無
 * @note   0 延遲；沒有燈效時也會熄滅 (RGB 只有一顆燈，燈效就是全部輸出)；僅主程式呼叫
 * @example RGB_Async_Stop();
 */
void RGB_Async_Stop(void);

/**
 * @brief  查是否有背景燈效進行中
 * @return true = 進行中 (含 Blink 最後一段 off_ms)；false = 閒置
 * @note   0 延遲；不改變燈效；僅主程式呼叫
 * @example if (!RGB_Async_IsBusy()) RGB_Async_Blink(RGB_COLOR_GREEN, 0, 0, 1);
 */
bool RGB_Async_IsBusy(void);

/* ============================================================================
 * 4. 背景心跳 (1ms)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 4.1 背景任務
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  推進背景燈效一毫秒
 * @return 無
 * @note   Board_Task_1ms 已呼叫；自訂 Timer0 回呼才需要自己呼叫，勿重複。
 *         閒置時只做一次判斷；全彩燈效段落交界最壞約 48us
 * @example RGB_Task_1ms();
 */
void RGB_Task_1ms(void);

#endif /* RGB_H */
