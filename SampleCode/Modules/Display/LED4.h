#ifndef LED4_H
#define LED4_H

/******************************************************************************
 * @file     LED4.h
 * @brief    4 顆獨立 LED 模組
 *
 * @details  【架構分層】
 *           1. 直通層 (Direct)  ：0 延遲，立即改燈號；影格表動畫也在這層 (換格由程式呼叫)
 *           2. 引擎層 (Async)   ：0 延遲返回，背景閃爍由 1ms 心跳推進 (需開啟引擎模式)
 *           3. 背景心跳 (1ms)   ：Board_Task_1ms 已呼叫
 *           函式清單見下方「快速找功能」
 *           跑馬燈、霹靂燈等效果由 app 自己組：一格一格移用 LED4_Shift，照影格表播用 LED4_SetAnim + LED4_MoveFrame；
 *           什麼時候換格由程式決定 (EVERY_MS)，模組只記「目前第幾格」
 *
 * @note     【硬體】(左) PC.12 -- PC.13 -- PC.14 -- PC.15 (右)，Active-Low (VCC -> 300Ω -> LED -> 腳位，輸出 0 才亮)，模組已轉換。
 *           位置索引 0 = 最左 (LED1 / PC12) ~ 3 = 最右 (LED4 / PC15)，可用 LED4_LEFTMOST / LED4_RIGHTMOST
 *
 * @note     【狀態】燈號記在模組內部 (不回讀腳位)；請勿繞過本模組直寫 PC12~PC15，
 *           否則 LED4_IsOn / Invert / Remap / Shift 會以舊狀態運算
 *
 * @note     【預設值】時間參數傳 0 = LED4_DEFAULT_*_MS；次數參數 count 0 = 無限
 *
 * @warning  有效的直通層寫入會停止背景閃爍並結束目前影格動畫。
 *           LED4_SetAnim 接著開始新動畫，LED4_MoveFrame 延續目前動畫；查詢與無效輸入不影響播放狀態。
 *           LED4_Task_1ms 由 Board_Task_1ms 在 Timer0 中斷呼叫；其餘函式在主程式呼叫
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 開機：
 *   LED4_Init      開機呼叫一次：設定腳位、全滅
 *   LED4_Task_1ms  1ms 心跳，推進背景閃爍 (引擎模式自動呼叫，一般不用管)
 *
 * 亮燈與熄燈：
 *   LED4_AllOn / LED4_Clear  4 顆全亮 / 全滅
 *   LED4_Set                 只改某一顆，其他 3 顆不變
 *   LED4_SetStates           4 顆一次分別設定 (由左到右)
 *   LED4_SetFrame            用 {1, 0, 1, 0} 這種陣列設定 (查表換圖案)
 *   LED4_DisplayNumber       用二進位顯示 0 ~ 15 (計數器)
 *
 * 排列變化：
 *   LED4_Invert  全部反相 (亮變滅、滅變亮)
 *   LED4_Shift   整排移一格，可選循環 (跑馬燈)
 *   LED4_Remap   任意重排 4 顆的位置 (左右鏡像)
 *
 * 查狀態：
 *   LED4_IsOn      某一顆是不是亮著
 *   LED4_IsAllOff  是不是全滅
 *
 * 手動動畫 (程式自己決定什麼時候換格)：
 *   LED4_SetAnim    指定影格表，立刻顯示第 0 格
 *   LED4_MoveFrame  前進 / 後退幾格，超過頭尾繞回
 *   LED4_GetFrame   現在第幾格
 *
 * 背景閃爍 (不用自己計時)：
 *   LED4_Async_Blink   4 顆一起閃幾次 (0 = 一直閃)，閃完全滅
 *   LED4_Async_Stop    停止閃爍並全滅
 *   LED4_Async_IsBusy  是不是還在閃
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 數量與位置
 * ---------------------------------------------------------------------------
 */
/* 常數後面的 u = unsigned (無號) 常數；與 int 比較時避免 signed/unsigned 警告，值不變 */
#define LED4_COUNT       4u     // LED 顆數
#define LED4_LEFTMOST    0u     // 最左 (LED1 / PC12) 的索引
#define LED4_RIGHTMOST   3u     // 最右 (LED4 / PC15) 的索引

/* ---------------------------------------------------------------------------
 * 0.2 時間預設值
 * ---------------------------------------------------------------------------
 */
/* 時間參數傳 0 時使用的預設值 */
#define LED4_DEFAULT_BLINK_MS   200u    // Blink 的 on_ms / off_ms

/* ---------------------------------------------------------------------------
 * 0.3 方向列舉
 * ---------------------------------------------------------------------------
 */
/** 移動方向 */
typedef enum {
    LED4_DIR_LEFT_TO_RIGHT = 0,   // 燈往右移 (PC12 -> PC15)
    LED4_DIR_RIGHT_TO_LEFT = 1    // 燈往左移 (PC15 -> PC12)
} LED4_Dir;

/* ---------------------------------------------------------------------------
 * 0.4 影格動畫型別與建構巨集
 * ---------------------------------------------------------------------------
 */
typedef struct {
    const uint8_t (*frames)[4];  // 每一格 {LED1, LED2, LED3, LED4} (非 0 = 亮)
    uint8_t        count;        // 幾格 (1 ~ 255)
} LED4_Frames;

/* 編譯時檢查：arr 必須是 uint8_t [N][4] 陣列本身、1 ~ 255 格；格數由 sizeof 自動算，不用自己數
 * (傳指標或每格不是 4 個元素會編譯失敗；錯誤訊息含 led4_frames_not_array / led4_frames_not_4_leds / led4_frames_count_out_of_range) */
#define LED4_FRAMES(arr)                                                                                    \
    { (arr) + 0 * sizeof(struct {                                                                           \
          int led4_frames_not_array : __builtin_types_compatible_p(__typeof__(arr), __typeof__(&(arr)[0])) ? -1 : 1; \
          int led4_frames_not_4_leds : (sizeof((arr)[0][0]) == 1u && sizeof((arr)[0]) == 4u) ? 1 : -1;     \
          int led4_frames_count_out_of_range : (sizeof(arr) / sizeof((arr)[0]) - 1u < 255u) ? 1 : -1; }), \
      (uint8_t)(sizeof(arr) / sizeof((arr)[0])) }

/* ============================================================================
 * 1. 直通層 (Direct：0 延遲，立即生效)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 1.1 初始化與基本控制
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  設定腳位、停止動畫並全滅
 * @return 無
 * @note   0 延遲；Board_Init 已呼叫，通常不必自己寫；僅主程式呼叫
 * @example LED4_Init();
 */
void LED4_Init(void);

/**
 * @brief  4 顆全亮
 * @return 無
 * @note   0 延遲；立即停止閃爍與影格動畫；僅主程式呼叫
 * @example LED4_AllOn();
 */
void LED4_AllOn(void);

/**
 * @brief  4 顆全滅
 * @return 無
 * @note   0 延遲；與 LED4_Async_Stop 效果相同 (都是停效果 + 全滅)，僅主程式呼叫
 * @example LED4_Clear();
 */
void LED4_Clear(void);

/**
 * @brief  分別設定 4 顆燈 (由左到右)
 * @param  led1, led2, led3, led4 1 (true) = 亮、0 (false) = 滅
 * @return 無
 * @note   0 延遲；停止閃爍與影格動畫；僅主程式呼叫
 * @example LED4_SetStates(1, 0, 1, 1);
 */
void LED4_SetStates(bool led1, bool led2, bool led3, bool led4);

/**
 * @brief  以 {LED1, LED2, LED3, LED4} 陣列設定 (適合查表換圖案)
 * @param  frame 四個元素，非 0 = 亮；NULL = 什麼都不做 (閃爍照樣在跑)
 * @return 無
 * @note   0 延遲；有效 frame 會停止目前效果；僅主程式呼叫
 * @example
 * @code
static const uint8_t kFrames[][4] = {
    {1, 0, 0, 1},
    {0, 1, 1, 0},
};
LED4_SetFrame(kFrames[0]);
 * @endcode
 */
void LED4_SetFrame(const uint8_t frame[4]);

/**
 * @brief  只設定某一顆，其他 3 顆不變 (與 LED4_IsOn 同一種索引)
 * @param  idx 0 (LED4_LEFTMOST) ~ 3 (LED4_RIGHTMOST)；超出範圍不動作
 * @param  on  true = 亮、false = 滅
 * @return 無
 * @note   0 延遲；有效索引會停止目前效果；僅主程式呼叫
 * @example
 * @code
LED4_Clear();
LED4_Set(LED4_LEFTMOST, true);
 * @endcode
 */
void LED4_Set(uint8_t idx, bool on);

/* ---------------------------------------------------------------------------
 * 1.2 狀態查詢
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  查某一顆是否亮著
 * @param  idx 0 (LED4_LEFTMOST) ~ 3 (LED4_RIGHTMOST)；超出範圍回傳 false
 * @return true = 亮
 * @note   0 延遲；讀取當下畫面，不停止效果；僅主程式呼叫
 * @example if (LED4_IsOn(LED4_RIGHTMOST)) LED4_AllOn();
 */
bool LED4_IsOn(uint8_t idx);

/**
 * @brief  查 4 顆是否全滅
 * @return true = 全滅
 * @note   0 延遲；讀取當下畫面，不停止效果；僅主程式呼叫
 * @example if (LED4_IsAllOff()) LED4_SetStates(1, 0, 0, 0);   // 全滅時從最左亮起
 */
bool LED4_IsAllOff(void);

/* ---------------------------------------------------------------------------
 * 1.3 數字與圖案變換
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  以二進位顯示數字的低 4 位元 (最左 PC12 為最高位)
 * @param  num 0~15 直接顯示；負數顯示 4 位元二補數 (例 -3 -> 1101)；超出範圍只取低 4 位元
 * @return 無
 * @note   0 延遲；停止閃爍與影格動畫；僅主程式呼叫
 * @example LED4_DisplayNumber(5);   // 0101
 */
void LED4_DisplayNumber(int32_t num);

/**
 * @brief  4 顆全部反相 (亮變滅、滅變亮)
 * @return 無
 * @note   0 延遲；停止閃爍與影格動畫；僅主程式呼叫
 * @example LED4_Invert();
 */
void LED4_Invert(void);

/**
 * @brief  任意重排：新的第 0~3 顆分別取原本第 p0~p3 顆的狀態
 * @param  p0, p1, p2, p3 0~3；任一超出範圍則不動作
 * @return 無
 * @note   0 延遲；有效索引會停止閃爍與影格動畫；僅主程式呼叫
 * @example LED4_Remap(3, 2, 1, 0);   // 左右鏡像
 */
void LED4_Remap(uint8_t p0, uint8_t p1, uint8_t p2, uint8_t p3);

/**
 * @brief  目前的燈號整排移一格
 * @param  dir  LED4_DIR_LEFT_TO_RIGHT = 往右移、LED4_DIR_RIGHT_TO_LEFT = 往左移
 * @param  wrap true = 循環 (移出的那顆補到另一端)；false = 移出丟掉，空出的位置補滅
 * @return 無
 * @note   0 延遲；停止閃爍與影格動畫；僅主程式呼叫
 * @example
 * @code
LED4_SetStates(1u, 0u, 1u, 1u);
LED4_Shift(LED4_DIR_RIGHT_TO_LEFT, true);   // 1 0 1 1 -> 0 1 1 1
 * @endcode
 */
void LED4_Shift(LED4_Dir dir, bool wrap);

/* ---------------------------------------------------------------------------
 * 1.4 手動影格動畫 API
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  開始影格表動畫：立刻顯示第 0 格 (停止閃爍)
 * @param  anim 影格表；只記指標，要一直存在 (static const)；NULL、frames 為 NULL 或 count 為 0 不動作 (閃爍也不停)
 * @return 無
 * @note   0 延遲；之後換格用 LED4_MoveFrame；其他直通層寫入、閃爍、LED4_Async_Stop 都會結束動畫；僅主程式呼叫
 * @example
 * @code
static const uint8_t kRun[][4] = {
    {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1},
};
static const LED4_Frames kRunAnim = LED4_FRAMES(kRun);
LED4_SetAnim(&kRunAnim);
LED4_MoveFrame(1);  // 手動切到下一格
 * @endcode
 */
void LED4_SetAnim(const LED4_Frames *anim);

/**
 * @brief  影格表動畫前進 / 後退幾格並顯示，超出頭尾繞回
 * @param  delta 1 = 下一格、-1 = 上一格、2 = 跳兩格
 * @return 無
 * @note   0 延遲；沒有動畫 (沒 SetAnim，或已被其他寫入結束) 時不動作；僅主程式呼叫
 * @example LED4_MoveFrame(1);   // 前提：已呼叫 LED4_SetAnim
 */
void LED4_MoveFrame(int16_t delta);

/**
 * @brief  影格表動畫目前第幾格
 * @return 0 ~ count - 1；沒有動畫回傳 -1
 * @note   0 延遲；-1 表示目前沒有動畫；僅主程式呼叫
 * @example if (LED4_GetFrame() >= 0) LED4_MoveFrame(1);   // 有影格動畫才前進
 */
int16_t LED4_GetFrame(void);

/* ============================================================================
 * 2. 引擎層 (Async：0 延遲返回，由 LED4_Task_1ms 在背景推進；需開啟引擎模式)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 2.1 閃爍操作
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  背景 4 顆同步閃爍：全亮 on_ms -> 全滅 off_ms 為一次 (結束影格表動畫)
 * @param  on_ms, off_ms 亮、滅時間；0 = LED4_DEFAULT_BLINK_MS
 * @param  count 次數；0 = 無限。閃完全滅
 * @return 無
 * @note   0 延遲；需先啟動引擎模式；僅主程式呼叫
 * @example LED4_Async_Blink(80, 80, 6);
 */
void LED4_Async_Blink(uint32_t on_ms, uint32_t off_ms, uint8_t count);

/**
 * @brief  停止閃爍、結束影格表動畫並全滅
 * @return 無
 * @note   0 延遲；沒有閃爍時也會全滅；僅主程式呼叫
 * @example LED4_Async_Stop();
 */
void LED4_Async_Stop(void);

/* ---------------------------------------------------------------------------
 * 2.2 閃爍狀態查詢
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  查是否正在背景閃爍
 * @return true = 閃爍中，含最後一次的 off_ms (燈已全滅但還沒結束)；影格表動畫由程式換格，不算
 * @note   0 延遲；不改變燈號；僅主程式呼叫
 * @example if (!LED4_Async_IsBusy()) LED4_Async_Blink(0, 0, 3);
 */
bool LED4_Async_IsBusy(void);

/* ============================================================================
 * 3. 背景心跳 (1ms)
 * ============================================================================
 */

/**
 * @brief  推進背景閃爍一毫秒
 * @return 無
 * @note   Board_Task_1ms 已呼叫；自訂 Timer0 回呼才需要自己呼叫，勿重複
 * @example LED4_Task_1ms();
 */
void LED4_Task_1ms(void);

#endif /* LED4_H */
