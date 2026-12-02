#ifndef INT1_H
#define INT1_H

/******************************************************************************
 * @file     INT1.h
 * @brief    PB.15 獨立按鍵 (INT1) 模組：輪詢防彈跳與 EINT1 硬體中斷
 *
 * @details  【架構分層】
 *           1. 直通層 (Direct)  ：直接讀腳位，沒有軟體防彈跳
 *           2. 阻塞層 (Sync)    ：等到按下並放開才返回
 *           3. 引擎層 (Async)   ：0 延遲讀背景防彈跳後的事件與按住狀態 (需開啟引擎模式)
 *           4. 背景心跳 (1ms)   ：Board_Task_1ms 已呼叫
 *           5. 硬體中斷         ：EINT1 按下 / 放開時直接呼叫 callback (相容 Lab 4.3 的事件驅動寫法)
 *           函式清單見下方「快速找功能」
 *
 * @note     【硬體】PB.15，10K 上拉、按下接地 (Active-Low)：腳位 0 = 按下。
 *           本模組的函式一律以 true = 按下回報，不用自己反相
 *
 * @note     【防彈跳】引擎層以 1ms 取樣軟體防彈跳 (演算法與 Keypad 相同)：
 *           放開需連續 5ms 確認；按下依 Keypad_SetPressMode 設定 (選單模式連續 5ms、遊戲模式約 1ms)。
 *           硬體防彈跳 (BoardConfig.h BOARD_GPIO_DEBOUNCE_*) 只作用於 EINT1 中斷，不影響引擎層
 * @note     短按與長按可同時判斷：兩者使用相同門檻，長按在按住期間觸發，短按在放開時判斷
 *
 * @note     PB.15 也可當 Keypad 的第 10 鍵 (見 Keypad.h Keypad_SetInt1AsKey)，與本模組同時使用不衝突
 *
 * @warning  INT1_Enable 的 callback 在 EINT1 中斷內執行：請保持簡短 (設旗標、改燈號、啟動非阻塞音效)，
 *           勿呼叫 Sync 阻塞函式、CLK_SysTick 延時或大量 LCD 繪圖
 * @warning  除了 INT1_Task_1ms (Board_Task_1ms 已呼叫) 與 INT1_IsDown 以外，所有函式只能在主程式呼叫
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 初始化與心跳：
 *   INT1_Init      初始化 PB.15 (開機初始化已自動呼叫)
 *   INT1_Task_1ms  背景取樣與防彈跳 (引擎模式下背景自動呼叫)
 *
 * 直接讀腳位 (不防彈跳)：
 *   INT1_IsDown  現在是不是按著
 *
 * 阻塞等待：
 *   INT1_Sync_WaitPress  等按下並放開 (按任意鍵開始)
 *
 * 按鍵事件 (需開引擎模式，讀取後移除)：
 *   INT1_Async_GetPressed   按下了一次
 *   INT1_Async_GetReleased  放開了一次
 *   INT1_Async_GetTap       短按一次 (長按不算)
 *   INT1_Async_GetEvent     依先後取出按下 / 放開，附時間戳 (節奏判定)
 *
 * 按住狀態 (需開引擎模式)：
 *   INT1_Async_IsDown          現在是否按住 (已防彈跳；連發、移動)
 *   INT1_Async_GetHoldTime_ms  已按住幾毫秒 (蓄力)
 *   INT1_Async_IsLongPressed   長按到門檻時觸發一次
 *
 * 硬體中斷 (EINT1)：
 *   INT1_Enable   按下 / 放開時直接呼叫 callback
 *   INT1_Disable  關閉中斷
 *
 * 測試用：
 *   INT1_Task_1ms_WithSample  用給定的取樣值推進防彈跳，不碰硬體
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 長按預設值
 * ---------------------------------------------------------------------------
 */
#define INT1_LONG_PRESS_DEFAULT_MS  500u   // 長按門檻傳 0 時使用

/* ---------------------------------------------------------------------------
 * 0.2 硬體中斷模式
 * ---------------------------------------------------------------------------
 */
typedef enum {
    INT1_INT_MODE_FALLING   = GPIO_INT_FALLING,   // 按下
    INT1_INT_MODE_RISING    = GPIO_INT_RISING,    // 放開
    INT1_INT_MODE_BOTH_EDGE = GPIO_INT_BOTH_EDGE  // 按下與放開
} INT1_IntMode;

/* ---------------------------------------------------------------------------
 * 0.3 事件型別與資料
 * ---------------------------------------------------------------------------
 */
typedef enum {
    INT1_EVENT_PRESS = 0,   // 按下
    INT1_EVENT_RELEASE      // 放開
} INT1_EventType;

// 一筆按鍵事件 (INT1_Async_GetEvent)
typedef struct {
    INT1_EventType type;      // INT1_EVENT_PRESS / INT1_EVENT_RELEASE
    uint32_t       time_ms;   // 第一次偵測到該狀態的時間 (系統時基 Board_GetTime_ms，已扣除防彈跳等待)
} INT1_Event;

/* ============================================================================
 * 1. 直通層 (Direct：直接讀腳位，沒有軟體防彈跳)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 1.1 初始化
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  設定 PB.15 為輸入、開啟硬體防彈跳，並重置引擎層狀態 (清空事件)
 * @return 無
 * @note   非阻塞；僅主程式呼叫。Board_Init 已呼叫；INT1_Enable 也會呼叫
 * @example INT1_Init();
 */
void INT1_Init(void);

/* ---------------------------------------------------------------------------
 * 1.2 即時實體狀態
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  立即讀取 PB.15 目前電位
 * @return true = 按下 (0V)；false = 放開
 * @note   非阻塞；沒有防彈跳；可在中斷內呼叫
 * @example if (INT1_IsDown()) LED4_AllOn(); else LED4_Clear();   // 主迴圈輪詢並顯示即時按住狀態
 */
bool INT1_IsDown(void);

/* ============================================================================
 * 2. 阻塞層 (Sync：等到條件成立才返回)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 2.1 等待按下並放開
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  等玩家按下 PB.15 並放開
 * @return 無
 * @note   阻塞直到按下並放開 (時間不定)，按下與放開後各等 20ms 避開彈跳；不可在中斷呼叫
 * @note   期間背景任務讓位，結束時清空事件，並把當下時間混入亂數熵池 (Utils_RandomStir)
 * @note   進來時 PB.15 還按著會直接等它放開就返回；Keypad_SetInt1AsKey 開著時，
 *         Keypad 背景仍會把這次按下 / 放開記成 KEYPAD_KEY_INT1 事件 (不會清掉)
 * @example
 * @code
INT1_Sync_WaitPress();
LED4_Invert();
 * @endcode
 */
void INT1_Sync_WaitPress(void);

/* ============================================================================
 * 3. 引擎層 (Async：讀 INT1_Task_1ms 背景防彈跳的結果，0 延遲；需開啟引擎模式)
 * 事件有三種讀法，各自獨立：同一次按下，每種都各收到一次，混用不會互相吃掉事件
 *   - INT1_Async_GetPressed / GetReleased：只要知道有沒有 (按下、放開各 4 筆佇列)
 *   - INT1_Async_GetTap  ：短按 (放開時按住未達長按門檻) (4 筆佇列)
 *   - INT1_Async_GetEvent：按下與放開依時間排序，附時間戳 (8 筆佇列)
 * 佇列滿時丟棄最舊的事件
 *
 * 短按、長按要使用相同門檻：IsLongPressed 在按住期間觸發，GetTap 在放開時判斷
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 3.1 讀取按鍵事件
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  取出一筆按下事件 (讀取後移除)；每按一次只會取得一次
 * @return true = 有按下事件；false = 沒有
 * @note   取到事件時把當下時間混入亂數熵池 (Utils_RandomStir)
 * @note   非阻塞；僅主程式呼叫
 * @example if (INT1_Async_GetPressed()) LED4_AllOn();   // 收到按下事件時亮燈
 */
bool INT1_Async_GetPressed(void);

/**
 * @brief  取出一筆放開事件 (讀取後移除)
 * @return true = 有放開事件；false = 沒有
 * @note   非阻塞；僅主程式呼叫
 * @example if (INT1_Async_GetReleased()) LED4_Clear();   // 收到放開事件時熄燈
 */
bool INT1_Async_GetReleased(void);

/**
 * @brief  取出一筆短按 (讀取後移除)：放開時按住未達 long_ms 才算，按到長按門檻的那次放開會被略過
 * @param  long_ms 長按門檻毫秒數，請填與 INT1_Async_IsLongPressed 相同的值；0 = INT1_LONG_PRESS_DEFAULT_MS
 * @return true = 有短按；false = 沒有
 * @note   在放開時才成立 (要等放開才知道不是長按)；只要按下就反應請用 INT1_Async_GetPressed
 * @note   取到短按時把當下時間混入亂數熵池 (Utils_RandomStir)
 * @note   非阻塞；僅主程式呼叫
 * @example if (INT1_Async_GetTap(1000u)) LED4_Invert();   // 短按時切換 LED 狀態
 */
bool INT1_Async_GetTap(uint32_t long_ms);

/**
 * @brief  依時間順序取出一筆按下或放開事件 (讀取後移除)，附時間戳
 * @param  ev [out] 事件內容；傳 NULL 只丟棄一筆
 * @return true = 取得一筆；false = 佇列為空 (ev 不變)
 * @note   取到按下事件時混入亂數熵池 (同 INT1_Async_GetPressed)
 * @note   非阻塞；僅主程式呼叫
 * @example
 * @code
INT1_Event ev;
if (INT1_Async_GetEvent(&ev)) {
    if (ev.type == INT1_EVENT_PRESS) {
        LED4_AllOn();
    } else {
        LED4_Clear();
    }
}
 * @endcode
 */
bool INT1_Async_GetEvent(INT1_Event *ev);

/* ---------------------------------------------------------------------------
 * 3.2 查詢按住狀態
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  查詢 PB.15 目前是否按住 (已防彈跳的連續狀態，移動 / 連發用)
 * @return true = 按住
 * @note   非阻塞；僅主程式呼叫
 * @example if (INT1_Async_IsDown()) LED4_AllOn(); else LED4_Clear();   // 持續顯示按住狀態
 */
bool INT1_Async_IsDown(void);

/**
 * @brief  取得 PB.15 已按住的毫秒數 (蓄力、長按判定)
 * @return 按住的毫秒數；沒按住回傳 0
 * @note   非阻塞；僅主程式呼叫；回傳同一拍的狀態快照
 * @example if (INT1_Async_GetHoldTime_ms() >= 1000u) LED4_AllOn();   // 按住至少 1 秒時亮燈
 */
uint32_t INT1_Async_GetHoldTime_ms(void);

/* ---------------------------------------------------------------------------
 * 3.3 單次長按觸發
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  單次長按判定：按住時間剛達到門檻時回傳一次 true，放開前不再重複
 * @param  threshold_ms 長按門檻毫秒數；0 = INT1_LONG_PRESS_DEFAULT_MS
 * @return true = 剛達到門檻 (每次按住只有一次)；其餘 false
 * @note   要在按住期間持續呼叫才會觸發 (只在呼叫時判斷)
 * @note   不影響其他讀法：這次按住放開時，GetReleased / GetEvent 照樣收到；只有 GetTap 不算短按
 * @note   非阻塞；僅主程式呼叫
 * @example if (INT1_Async_IsLongPressed(1000u)) LED4_Invert();   // 長按門檻剛成立時切換一次
 */
bool INT1_Async_IsLongPressed(uint32_t threshold_ms);

/* ============================================================================
 * 4. 背景心跳 (Board_Task_1ms 已自動呼叫，應用程式不必自己呼叫)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 4.1 背景取樣
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  讀一次 PB.15，推進防彈跳與事件
 * @return 無
 * @note   非阻塞；由 Board_Task_1ms 在 Timer0 中斷內呼叫，應用程式不必自行呼叫
 * @example Board_EnableEngineMode();   // 自動啟動包含 INT1_Task_1ms 的背景心跳
 */
void INT1_Task_1ms(void);

/* ---------------------------------------------------------------------------
 * 4.2 測試用注入取樣
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  以外部提供的取樣值推進防彈跳一拍，不碰硬體 (測試用)
 * @param  raw_down true = 這一拍讀到按下
 * @return 無
 * @note   時間戳取系統時基，不推進時鐘
 * @note   非阻塞；僅測試主程式呼叫，勿與 INT1_Task_1ms 同時更新
 * @example INT1_Task_1ms_WithSample(true);
 */
void INT1_Task_1ms_WithSample(bool raw_down);

/* ============================================================================
 * 5. 硬體中斷 (EINT1：按下或放開時直接呼叫 callback，與引擎層可同時使用)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 5.1 啟用與停用 EINT1
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  開啟 EINT1 中斷，觸發時呼叫 callback
 * @param  int_mode INT1_INT_MODE_FALLING (按下) / INT1_INT_MODE_RISING (放開) / INT1_INT_MODE_BOTH_EDGE；其他值不接受
 * @param  callback 中斷內呼叫的函式；NULL = 只開中斷不呼叫 (仍會混入亂數熵池)
 * @return true = 成功啟用；false = int_mode 無效，EINT1 狀態不變
 * @note   會先呼叫 INT1_Init，因此引擎層的事件會被清空
 * @note   硬體防彈跳每 3.2ms 取樣，按下後約 3~6ms 觸發 (BoardConfig.h BOARD_GPIO_DEBOUNCE_*)
 * @note   非阻塞；僅主程式呼叫；callback 在 EINT1 中斷內執行
 * @example
 * @code
#include "Modules/Board.h"
#include "Irq.h"

static volatile bool s_pressed;
static bool s_enabled;

static void On_INT1(void) {
    s_pressed = true;
}

void App_Init(void) {
    s_enabled = INT1_Enable(INT1_INT_MODE_FALLING, On_INT1);
}

void App_Task(void) {
    uint32_t irq = Irq_Lock();
    bool pressed = s_pressed;
    s_pressed = false;
    Irq_Unlock(irq);

    if (s_enabled && pressed) {
        LED4_Invert();
    }
}
 * @endcode
 */
bool INT1_Enable(INT1_IntMode int_mode, void (*callback)(void));

/**
 * @brief  關閉 EINT1 中斷並清掉 callback (引擎層 INT1_Task_1ms 不受影響)
 * @return 無
 * @note   非阻塞；僅主程式呼叫
 * @example INT1_Disable();
 */
void INT1_Disable(void);

#endif /* INT1_H */
