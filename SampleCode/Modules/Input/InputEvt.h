#ifndef INPUTEVT_H
#define INPUTEVT_H

/******************************************************************************
 * @file     InputEvt.h
 * @brief    按鍵共用核心 (模組內部用)：1ms 防彈跳狀態機與事件佇列，Keypad 與 INT1 共用
 *
 * @details  應用程式不直接呼叫，請用 Keypad.h / INT1.h。
 *           - InputEvt_Key ：一顆鍵的防彈跳狀態；背景每 1ms 呼叫一次 InputEvt_KeyStep
 *           - InputEvt_Queues：按下 / 放開 / 完整事件 / 短按 四個佇列 (背景寫入、主程式讀出)
 *           佇列的儲存陣列由呼叫端提供 (各模組深度不同，不浪費 RAM)
 ******************************************************************************/

#include <stdint.h>
#include <stdbool.h>

#define INPUT_EVT_DEBOUNCE_MS       5u       // 連續 5 次 (5ms) 取樣一致才認定狀態切換 (遊戲模式的按下除外)
#define INPUT_EVT_SYNC_DEBOUNCE_US  20000u   // Sync_WaitPress 按下 / 放開後各等 20ms 避開彈跳
#define INPUT_EVT_CODE_PRESS        0x80u    // 完整事件佇列的編碼：最高位元 = 按下，低位元 = 鍵號

typedef enum {
    INPUT_EDGE_NONE = 0,
    INPUT_EDGE_PRESS,
    INPUT_EDGE_RELEASE
} InputEvt_Edge;

// 一顆鍵的防彈跳狀態 (背景寫入；主程式只讀 down / hold_ms，寫 long_fired)
typedef struct {
    volatile bool     down;         // 已確認按住
    volatile bool     long_fired;   // 單次長按已觸發 (放開前不再觸發)
    volatile uint8_t  down_count;   // 未按住時：連續偵測到按下的毫秒數
    volatile uint8_t  up_count;     // 按住時：連續偵測到放開的毫秒數
    volatile uint32_t since_ms;     // 本段連續狀態第一次出現的時間 (= 事件時間戳)
    volatile uint32_t hold_ms;      // 按住持續毫秒數
    volatile uint32_t press_ms;     // 本次按下的時間戳 (放開時算出按住多久)
} InputEvt_Key;

// 事件佇列：環狀緩衝，滿了丟最舊的
typedef struct {
    volatile uint32_t *time_ms;     // 呼叫端提供的陣列 (cap 格)
    volatile uint8_t  *code;        // 呼叫端提供的陣列 (cap 格)
    volatile uint8_t   head;        // 下一個寫入位置
    volatile uint8_t   tail;        // 下一個讀出位置
    volatile uint8_t   count;       // 目前筆數
    uint8_t            cap;         // 深度 (2 的冪)；0 = 尚未初始化，不記錄
} InputEvt_Queue;

typedef struct {
    InputEvt_Queue press;           // 按下：code = 鍵號
    InputEvt_Queue release;         // 放開：code = 鍵號
    InputEvt_Queue event;           // 按下與放開依時間排序：code = 鍵號 | INPUT_EVT_CODE_PRESS (按下時)
    InputEvt_Queue tap;             // 每次放開：code = 鍵號，time_ms = 按住毫秒數 (不是時間戳)
} InputEvt_Queues;

/**
 * @brief  設定佇列的儲存陣列與深度並清空 (Init 時呼叫，呼叫端負責關中斷)
 * @param  q        要設定的佇列
 * @param  time_buf 時間陣列 (cap 格)
 * @param  code_buf 鍵號陣列 (cap 格)
 * @param  cap      2 的冪，等於兩個陣列的格數；0 = 不記錄
 * @return 無
 */
void InputEvt_QueueInit(InputEvt_Queue *q, volatile uint32_t *time_buf, volatile uint8_t *code_buf, uint8_t cap);

/**
 * @brief  讀出最舊的一筆 (主程式呼叫，內部關中斷)
 * @param  q             要讀的佇列
 * @param  code, time_ms 接收鍵號 / 時間；可為 NULL
 * @return true = 有讀到
 */
bool InputEvt_QueuePop(InputEvt_Queue *q, uint8_t *code, uint32_t *time_ms);

/**
 * @brief  清空四個佇列 (呼叫端負責關中斷)
 * @param  qs 四個佇列
 * @return 無
 */
void InputEvt_ClearAll(InputEvt_Queues *qs);

/**
 * @brief  重置一顆鍵為目前的物理狀態 (呼叫端負責關中斷)
 * @param  k       要重置的鍵
 * @param  is_down 現在是否按著；按著的話按住時間從 now 起算
 * @param  now     系統毫秒
 * @return 無
 */
void InputEvt_KeyReset(InputEvt_Key *k, bool is_down, uint32_t now);

/**
 * @brief  1ms 取樣推進一次防彈跳 (背景呼叫)
 * @param  k           這顆鍵的防彈跳狀態
 * @param  raw         這一拍讀到按下
 * @param  needed_down 連續幾次按下才成立 (選單模式 INPUT_EVT_DEBOUNCE_MS、遊戲模式 1)；上限 INPUT_EVT_DEBOUNCE_MS，0 等同 1；放開固定 INPUT_EVT_DEBOUNCE_MS 次
 * @param  now         系統毫秒
 * @return 這一拍成立的邊緣；成立時 k->since_ms 為事件時間戳
 */
InputEvt_Edge InputEvt_KeyStep(InputEvt_Key *k, bool raw, uint8_t needed_down, uint32_t now);

/**
 * @brief  把 InputEvt_KeyStep 回傳的邊緣送進四個佇列 (背景呼叫)
 * @param  qs   四個佇列
 * @param  k    這顆鍵 (取事件時間戳與按住時間)
 * @param  code 鍵號 (1 ~ 0x7F)
 * @param  edge InputEvt_KeyStep 的回傳值；INPUT_EDGE_NONE 不動作
 * @return 無
 */
void InputEvt_PushEdge(InputEvt_Queues *qs, const InputEvt_Key *k, uint8_t code, InputEvt_Edge edge);

#endif /* INPUTEVT_H */
