#ifndef KEYPAD_INT_H
#define KEYPAD_INT_H

/******************************************************************************
 * @file     Keypad_Int.h
 * @brief    中斷版 3x3 矩陣鍵盤：按鍵觸發 GPIO 中斷，在中斷內呼叫使用者的 callback
 *
 * @details  【架構分層】
 *           1. 設定層 (主程式，0 延遲)：啟用 / 關閉中斷版、查是否啟用
 *           2. 中斷回呼 (GPIO 中斷內)：按下及 / 或放開時呼叫使用者的 callback(key)
 *           函式清單見下方「快速找功能」
 *
 *           與輪詢版 Keypad.h 是同一組按鍵的兩種用法，同一時間只能用一種：
 *           - 輪詢版 (Keypad.h)：Timer0 每 1ms 掃描，主迴圈讀事件佇列 (引擎模式預設)
 *           - 中斷版 (本模組)  ：題目要求「外部中斷」時使用 (如 Lab 4.3)，按鍵直接觸發 callback
 *
 *           運作方式「全 0 陷阱 + 中斷內反查」：
 *           1. 平時掃描線 PA3~PA5 全部輸出 0，任何鍵按下都會把感測線 PA0~PA2 拉低
 *           2. 感測線下降沿觸發 GPAB 中斷 (含硬體防彈跳，按下後約 3~6ms 觸發；
 *              時脈見 BoardConfig.h BOARD_GPIO_DEBOUNCE_*)
 *           3. 中斷內以 Keypad_Scan() 反查鍵號 1~9 (鍵號對應同 Keypad.h)，掃完恢復全 0
 *           4. 依 int_mode 在按下及 / 或放開時呼叫 callback
 *
 * @note     硬體：掃描線 PA3~PA5、感測線 PA0~PA2 (準雙向)；中斷為 GPIO A/B 共用的 GPAB_IRQn
 * @note     多鍵同按：回報其中最小的鍵號；按住一顆鍵時再按 / 放其他鍵不會觸發，
 *           全部放開時才算放開 (放開回呼的鍵號 = 當初按下時回報的鍵號)
 *
 * @warning  與輪詢掃描互斥：啟用期間禁止呼叫會改變掃描線的函式
 *           (Keypad_Scan / Keypad_ScanMatrix / Keypad_Sync_WaitPress / Keypad_GetPressedKey / Keypad_GetReleasedKey)，
 *           也不可呼叫 Keypad_Init / Keypad_SetTaskEnabled(true) (會重開背景掃描)，否則會破壞全 0 陷阱並引發中斷風暴；
 *           Keypad_Async_* 呼叫不會出事，但收不到新事件 (啟用前留下的事件與按住狀態不會清除)。
 *           要切回輪詢請先呼叫 Keypad_Int_Disable()
 * @warning  GPAB_IRQHandler 由本模組定義，只處理 PA 的旗標；日後若有模組要用 PB 腳位中斷，
 *           必須併入同一個處理函式 (Keypad_Int.c)，否則 PB 旗標不清會造成中斷風暴
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 啟用與關閉：
 *   Keypad_Int_Enable     改用中斷收按鍵：按下 (或放開) 時立刻呼叫你的函式
 *   Keypad_Int_Disable    關掉中斷，切回一般的輪詢掃描
 *   Keypad_Int_IsEnabled  現在是不是中斷版
 *
 * 觸發模式：
 *   Keypad_IntMode  按下 / 放開 / 兩者都觸發 (Keypad_Int_Enable 的參數)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 觸發模式列舉
 * ---------------------------------------------------------------------------
 */
/** callback 在什麼時候被呼叫 */
typedef enum {
    KEYPAD_INT_MODE_FALLING   = GPIO_INT_FALLING,   // 按下
    KEYPAD_INT_MODE_RISING    = GPIO_INT_RISING,    // 放開
    KEYPAD_INT_MODE_BOTH_EDGE = GPIO_INT_BOTH_EDGE  // 按下與放開
} Keypad_IntMode;

/* ============================================================================
 * 1. 設定層 (主程式呼叫，0 延遲)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 1.1 啟用與關閉
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  設定腳位為全 0 陷阱狀態並開啟感測線硬體防彈跳，不開中斷 (測試用)
 * @return 無
 * @note   Keypad_Int_Enable 已自動呼叫，一般程式不必呼叫；單獨呼叫只用於測試，且只能在主程式呼叫
 * @example Keypad_Int_Init();   // 測試台檢查腳位設定用
 */
void Keypad_Int_Init(void);

/**
 * @brief  啟用中斷版鍵盤：之後按鍵會在中斷內呼叫 callback(key)
 * @param  int_mode KEYPAD_INT_MODE_FALLING (按下) / KEYPAD_INT_MODE_RISING (放開) / KEYPAD_INT_MODE_BOTH_EDGE；其他值不接受
 * @param  callback 格式 void My_Func(uint8_t key)，key 為 1~9；在 GPIO 中斷內執行，請保持簡短
 *                  (設旗標、改燈號、啟動非阻塞音效)，勿呼叫 Sync_ 阻塞函式、CLK_SysTickDelay 或 LCD 繪圖；
 *                  NULL = 中斷照開但不呼叫任何函式
 * @return true = 成功啟用；false = int_mode 無效，中斷與目前設定不變
 * @note   自動停用輪詢版的背景掃描 (Keypad_Task_1ms)，可與引擎模式的 Seg7 / Buzzer / LED4 等共存
 * @note   已啟用時再呼叫：換成新的模式與 callback；當下正按住的鍵會被忽略 (放開後重新按才觸發)
 * @note   只能在主程式呼叫
 * @example
 * @code
#include "Modules/Board.h"
#include "Modules/System/Irq.h"

static volatile uint8_t s_last_key;
static void On_Key(uint8_t key) {
    s_last_key = key;
}

void App_Init(void) {
    if (!Keypad_Int_Enable(KEYPAD_INT_MODE_FALLING, On_Key)) {
        LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "KEYPAD ERROR");
    }
}

void App_Loop(void) {
    uint32_t irq = Irq_Lock();
    uint8_t key = s_last_key;
    s_last_key = 0u;
    Irq_Unlock(irq);
    if (key != 0u) {
        LCD_Text_PrintfLine(0, LCD_ALIGN_CENTER, "KEY: %u", (unsigned int)key);
    }
}
 * @endcode
 */
bool Keypad_Int_Enable(Keypad_IntMode int_mode, void (*callback)(uint8_t key));

/**
 * @brief  關閉中斷版鍵盤，切回輪詢模式 (重新初始化 Keypad 並啟用 Keypad_Task_1ms 背景掃描)
 * @return 無
 * @note   沒啟用時呼叫也安全 (等同重新初始化輪詢版鍵盤)；只能在主程式呼叫
 * @note   內部呼叫 Keypad_Init：按下模式回到選單模式 (INT1 共用這個設定，也一起改回)
 * @example Keypad_Int_Disable();   // 之後可改用 Keypad_Async_GetPressed()
 */
void Keypad_Int_Disable(void);

/* ---------------------------------------------------------------------------
 * 1.2 狀態查詢
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  查詢中斷版鍵盤是否啟用
 * @return true = 中斷版啟用；false = 未啟用
 * @note   非阻塞；只能在主程式呼叫
 * @example
 * @code
if (Keypad_Int_IsEnabled()) {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "INT KEYBOARD ON");
} else {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "INT KEYBOARD OFF");
}
 * @endcode
 */
bool Keypad_Int_IsEnabled(void);

#endif /* KEYPAD_INT_H */
