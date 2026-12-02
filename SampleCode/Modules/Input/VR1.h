#ifndef VR1_H
#define VR1_H

/******************************************************************************
 * @file     VR1.h
 * @brief    VR1 可變電阻旋鈕模組 (PA.7 / ADC7)
 *
 * @details  【架構分層】
 *           1. 底層直通層 (Direct)：當場轉換 ADC 並等它完成 (數微秒)，另有不碰硬體的換算 (把讀值換成段位、音量)
 *           3. 引擎層 (Async)    ：讀背景濾波後的值，0 延遲、旋鈕不動時不跳；另有「轉了才回報」的選單游標
 *           4. 背景心跳 (1ms)    ：Board_Task_1ms 每 1ms 取樣一次推進濾波
 *           沒有第 2 層 (Sync_)：讀一次只要數微秒，不需要另外的阻塞版本
 *           函式清單見下方「快速找功能」
 *
 * @note     【硬體規格】
 *           VR1 分壓接到 PA.7 (ADC 通道 7)，12-bit 讀值 0~4095；ADC 時脈 HXT 12MHz，單次轉換約 3us。
 *           實測 (2026-11-05) 為 B 型直線旋鈕：轉到 1/4、1/2、3/4 時約 25%、52%、81%。
 *           左到底 0；右到底只到約 4093，判斷到底請用 VR1_END_MIN。
 *           旋鈕不動時單次讀值約在 6 格內跳動 (例：2180~2186)。
 *
 * @note     【資源】
 *           ADC 只有一組，Utils_RandomInit 開機取亂數種子時也會用到。
 *           讀取前會檢查 ADC 是否開著、是否只開通道 7，被別人關掉或改了通道時自動重開
 *           (只檢查這兩項：時脈、轉換模式、PA.7 腳位被改不會發現)。
 *           要拿 ADC 讀其他通道時，先 VR1_SetTaskEnabled(false)，用完再設回 true。
 *
 * @warning  VR1_Init / VR1_ReadRaw / VR1_Read / VR1_Async_Get 只能在主程式呼叫，勿放進中斷或 Timer0 回呼
 *           (會和背景任務搶同一個 ADC)；VR1_Map 是純計算，任何地方都能呼叫
 ******************************************************************************/

#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 讀旋鈕 (0 ~ 4095)：
 *   VR1_Async_Get   背景濾波後的值，旋鈕不動時不跳 (引擎模式；七段、LCD 顯示讀值)
 *   VR1_Read        當場讀 4 次取平均 (阻塞版 lab、沒開引擎模式)
 *   VR1_ReadRaw     當場讀 1 次、不濾波 (看原始雜訊)
 *
 * 換成段位、速度、音量：
 *   VR1_Map              讀值換到 a ~ b，直線時每段一樣寬 (VR1_Map(v, 0, 2, ...) = 三段開關；b < a 反向)
 *   VR1_Async_GetMapped  同 VR1_Map，直接用背景濾波後的值 (VR 分三段調速度)
 *
 * 轉了才做事：
 *   VR1_Async_GetChanged  旋鈕動過才回 true 並給新值 (有變才重畫)
 *   VR1_Async_KnobReset   旋鈕當選單游標：記下目前位置 (進畫面、換選單時呼叫)
 *   VR1_Async_GetKnob     游標轉過死區才開始回報第幾項 (不會蓋掉按鍵的選擇)
 *
 * 開機與心跳 (一般不用管)：
 *   VR1_Init                 開 ADC7 (讀取時發現沒開會自動呼叫)
 *   VR1_Task_1ms             1ms 心跳，推進背景濾波 (引擎模式自動呼叫)
 *   VR1_SetTaskEnabled       暫停 / 恢復背景取樣 (ADC 拿去讀別的通道時)
 *   VR1_Task_1ms_WithSample  測試用：餵一筆假讀值推進濾波
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* --- 0.1 讀值範圍與門檻 --- */
#define VR1_ADC_MAX     4095u   // 12-bit 滿刻度
#define VR1_END_MIN     4090u   // 讀值大於等於此值視為右到底 (實測最大約 4093)
#define VR1_KNOB_DEAD_STEPS 2   // VR1_Async_GetKnob：至少轉過這麼多格才開始跟 (濾掉 ADC 抖動與換畫面當下的位置)

/* --- 0.2 映射曲線：VR1_Map / VR1_Async_GetMapped 的 curve 參數 (x = 旋鈕位置 0~1) --- */
typedef enum {
    VR1_CURVE_LINEAR = 0,   // y = x：轉多少變多少
    VR1_CURVE_SQUARE,       // y = x^2：前段細、後段粗，適合音量、亮度 (模擬 A 型對數旋鈕)
    VR1_CURVE_SQRT,         // y = √x：前段粗、後段細 (模擬 C 型反對數旋鈕)
    VR1_CURVE_SMOOTH        // y = 3x^2 - 2x^3：兩端細、中間快 (S 曲線)
} VR1_Curve;

/* ============================================================================
 * 1. 底層直通層 (Direct：輪詢等待轉換完成，只能在主程式呼叫)
 * ============================================================================
 */

/**
 * @brief  開啟 ADC7 (HXT 12MHz、PA.7 類比輸入、單次轉換) 並保持開啟
 * @return 無
 * @note   VR1_ReadRaw / VR1_Read / VR1_Task_1ms 發現 ADC 沒開時會自動呼叫，通常不必手動呼叫
 * @note   只能在主程式呼叫
 * @example VR1_Init();
 */
void VR1_Init(void);

/**
 * @brief  單次轉換，不濾波
 * @return 0~4095；硬體異常等不到轉換完成時，回傳暫存器裡的上一筆值
 * @note   約 3us；只有檢查與啟動轉換時短暫關中斷 (避免和背景任務同時啟動)，等待轉換時中斷照常
 * @example
 * @code
uint16_t raw = VR1_ReadRaw();
LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "RAW: %u", (unsigned int)raw);
 * @endcode
 */
uint16_t VR1_ReadRaw(void);

/**
 * @brief  連續 4 次轉換取平均，壓低最低位抖動
 * @return 0~4095
 * @note   約 12us (4 次 VR1_ReadRaw)
 * @example
 * @code
uint16_t value = VR1_Read();
if (value >= VR1_END_MIN) {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "RIGHT END");
} else {
    LCD_Text_PrintfLine(0, LCD_ALIGN_CENTER, "%u", (unsigned int)value);
}
 * @endcode
 */
uint16_t VR1_Read(void);

/**
 * @brief  把讀值經曲線換算到 out_min ~ out_max：曲線輸出等分成 (|out_max - out_min| + 1) 段，
 *         VR1_CURVE_LINEAR 時旋鈕上每段一樣寬，其他曲線依曲線疏密
 * @param  value   0~4095 讀值；大於等於 VR1_END_MIN 視為轉到底，一定得到 out_max
 * @param  out_min value = 0 時的結果
 * @param  out_max 轉到底時的結果；可以小於 out_min (反向)；任意 int32 都可以 (內部用 64 位元算)
 * @param  curve   VR1_Curve 其中之一；未知值當作 VR1_CURVE_LINEAR
 * @return out_min ~ out_max 之間的值
 * @note   純計算不碰硬體，中斷內也可呼叫
 * @example
 * @code
uint16_t value = VR1_Read();
int32_t zone = VR1_Map(value, 0, 2, VR1_CURVE_LINEAR);     // 三段開關：0 / 1 / 2 各佔 1/3
int32_t vol  = VR1_Map(value, 0, 100, VR1_CURVE_SQUARE);   // 音量 0~100、前段細
Seg7_VRAM_SetNumber((int16_t)(zone + 1), false);           // 七段顯示段位 1 ~ 3
LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "VOL: %ld", (long)vol);
 * @endcode
 */
int32_t VR1_Map(uint16_t value, int32_t out_min, int32_t out_max, VR1_Curve curve);

/* ============================================================================
 * 3. 引擎層 (Async：讀 VR1_Task_1ms 背景濾波後的值，0 延遲)
 * 每 1ms 取樣一次，低通濾波 (約 16ms 時間常數) 後再過 4 格死區：旋鈕不動時數值不跳，
 * 轉到兩端時一定回到 0 與 VR1_END_MIN 以上。
 * 和目前輸出差 4 格以上才開始動；轉動中同方向每格都跟，濾波值往回走或停住 32ms 就鎖住
 * ============================================================================
 */

/**
 * @brief  讀取背景濾波後的值
 * @return 0~4095
 * @note   背景還沒取到值 (引擎模式沒開或剛啟動) 時改用 VR1_Read() 阻塞讀取約 12us，只能在主程式呼叫
 * @example Seg7_VRAM_SetNumber((int16_t)VR1_Async_Get(), false);
 */
uint16_t VR1_Async_Get(void);

/**
 * @brief  等同 VR1_Map(VR1_Async_Get(), out_min, out_max, curve)；旋鈕不動時結果不跳
 * @param  out_min, out_max, curve 同 VR1_Map
 * @return out_min ~ out_max 之間的值
 * @note   限制同 VR1_Async_Get
 * @example
 * @code
static const uint32_t kPeriod_ms[3] = { 1000u, 500u, 50u };
int32_t zone = VR1_Async_GetMapped(0, 2, VR1_CURVE_LINEAR);   // 旋鈕分三段調速度
EVERY_MS(step, kPeriod_ms[zone]) {
    LED4_Shift(LED4_DIR_LEFT_TO_RIGHT, true);
}
 * @endcode
 */
int32_t VR1_Async_GetMapped(int32_t out_min, int32_t out_max, VR1_Curve curve);

/**
 * @brief  旋鈕轉動過才回報一次 (讀取後清除)，適合「有變才重畫」
 * @param  value [out] 目前的值 (同 VR1_Async_Get)，只有回傳 true 時才寫入；可傳 NULL
 * @return true = 上次呼叫後值變過；false = 沒變 (引擎模式沒開時永遠是 false)
 * @note   輸出值每變一次就算 (轉動中可能每 1ms 都有)；只關心換算後的格數時，請自己比較 VR1_Async_GetMapped 的結果
 * @note   讀取與清除在關中斷下完成，不會漏掉背景的更新
 * @example
 * @code
uint16_t value;
if (VR1_Async_GetChanged(&value)) {
    LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "VR1: %u", (unsigned int)value);
}
 * @endcode
 */
bool VR1_Async_GetChanged(uint16_t *value);

/**
 * @brief  旋鈕當選單游標 (第幾項)：記下目前位置，之後要轉過 VR1_KNOB_DEAD_STEPS 格 VR1_Async_GetKnob 才開始回報
 * @param  max 最後一項的編號 (項目數 - 1)，旋鈕等分成 max + 1 段 (VR1_CURVE_LINEAR)
 * @return 無
 * @note   進畫面、按鍵移動游標、項目數變了都要呼叫：旋鈕不會蓋掉按鍵或存檔的選擇
 * @note   只有一組狀態：同一時間只給一個選單用。限制同 VR1_Async_Get
 * @example VR1_Async_KnobReset(3);
 */
void VR1_Async_KnobReset(int32_t max);

/**
 * @brief  旋鈕真的轉了才回報位置：轉過死區之後，每變一格回報一次
 * @param  max 同 VR1_Async_KnobReset
 * @param  pos [out] 現在的位置 0 ~ max (最左 = 0)，只有回傳 true 時寫入；不可傳 NULL
 * @return true = 位置變了
 * @note   死區 = VR1_KNOB_DEAD_STEPS 與 max 取小的 (只有 2 ~ 3 項也轉得動)
 * @example
 * @code
int32_t pos;
if (VR1_Async_GetKnob(3, &pos)) {
    LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "ITEM: %ld", (long)pos);
}
 * @endcode
 */
bool VR1_Async_GetKnob(int32_t max, int32_t *pos);

/* ============================================================================
 * 4. 背景心跳 (Board_Task_1ms 已自動呼叫，應用程式不必自己呼叫)
 * ============================================================================
 */

/**
 * @brief  讀上一拍啟動的轉換結果推進濾波，再啟動下一次轉換
 * @return 無
 * @note   在 Timer0 中斷內執行，不等待轉換完成；VR1_SetTaskEnabled(false) 時直接返回；ADC 被關掉或改通道時先重開
 * @example VR1_Task_1ms();
 */
void VR1_Task_1ms(void);

/**
 * @brief  開關背景取樣 (預設開)
 * @param  enabled false = 背景不再碰 ADC (要把 ADC 拿去讀其他通道時使用)；true = 恢復取樣
 * @return 無
 * @note   關閉期間 VR1_Async_* 回傳最後一次的值；但背景還沒取到過值 (例：沒開引擎模式) 時，
 *         VR1_Async_* 會當場讀 ADC，ADC 不是只開通道 7 就重設回通道 7 (蓋掉你的通道設定)
 * @example
 * @code
VR1_SetTaskEnabled(false);
uint16_t raw = VR1_ReadRaw();
VR1_SetTaskEnabled(true);
LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "ADC7: %u", (unsigned int)raw);
 * @endcode
 */
void VR1_SetTaskEnabled(bool enabled);

/**
 * @brief  以外部提供的讀值推進濾波一拍，不碰 ADC (測試用)
 * @param  raw 0~4095 讀值
 * @return 無
 * @note   測試用；只可在主程式呼叫 (背景心跳開著時會和它搶著推進，先 VR1_SetTaskEnabled(false))
 * @example VR1_Task_1ms_WithSample(2048);
 */
void VR1_Task_1ms_WithSample(uint16_t raw);

#endif /* VR1_H */
