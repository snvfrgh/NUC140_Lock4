#ifndef KEYPAD_H
#define KEYPAD_H

/******************************************************************************
 * @file     Keypad.h
 * @brief    3x3 矩陣鍵盤模組 (輪詢掃描)
 *
 * @details  【架構分層】
 *           1. 直通層 (Direct)  ：直接掃描硬體，不需背景任務 (Scan 系列不防彈跳；GetPressedKey / GetReleasedKey 呼叫時自己等 5ms 確認)
 *           2. 阻塞層 (Sync)    ：等到按下並放開才返回
 *           3. 引擎層 (Async)   ：0 延遲讀背景防彈跳後的事件佇列與按住狀態 (需開啟引擎模式；含多鍵遊戲設定)
 *           4. 背景心跳 (1ms)   ：Board_Task_1ms 已呼叫
 *           函式清單見下方「快速找功能」
 *           中斷法鍵盤另見 Keypad_Int.h (與本模組的掃描互斥，見下方 @warning)
 *
 * @note     【硬體】線路圖 03_KEY：K1~K9 直接接腳，無防鬼鍵二極體、無外接上拉
 *           掃描線 (準雙向，逐條拉低)：PA.3, PA.4, PA.5；感測線 (準雙向弱上拉)：PA.2, PA.1, PA.0
 *                         [PA3]   [PA4]   [PA5]
 *             [PA2]       Key 1   Key 4   Key 7
 *             [PA1]       Key 2   Key 5   Key 8
 *             [PA0]       Key 3   Key 6   Key 9
 *           一次完整掃描約 25us；沒有按鍵時只讀一次感測線
 *
 * @note     【鍵號】1~9 = 矩陣鍵；KEYPAD_KEY_INT1 (10) = PB.15，只有 Keypad_SetInt1AsKey(true) 後才會出現。
 *           函式回傳 KEYPAD_KEY_NONE (0) 代表沒有按鍵 / 沒有事件；參數傳 KEYPAD_KEY_ANY (0) 代表任意鍵。
 *           多鍵同按：背景引擎與 Keypad_ScanMatrix 可偵測全部按住的鍵；Keypad_Scan 等單鍵函式只回報最小鍵號。
 *           三鍵排成直角時硬體會讀出第四角的鬼鍵 (見下方多鍵遊戲說明)
 *
 * @note     【按下模式】選單模式 (預設) 按下需連續 5ms 確認；遊戲模式第一次偵測即成立 (約 1ms)。
 *           放開兩種模式都是連續 5ms 確認。INT1 模組也依這個設定 (Keypad_SetPressMode 一次設定兩者)
 *
 * @warning  與 Keypad_Int 互斥：呼叫 Keypad_Int_Enable 後，不可再呼叫 Keypad_Scan / Keypad_ScanMatrix /
 *           Keypad_GetPressedKey / Keypad_GetReleasedKey / Keypad_Sync_WaitPress (會改動掃描線，引發中斷風暴而當機)，
 *           也不可呼叫 Keypad_Init / Keypad_SetTaskEnabled(true) (會重開背景掃描)；
 *           Keypad_Async_* 不會出事，但收不到新事件 (啟用前留下的事件與按住狀態不會清除)
 * @warning  除了 Keypad_Task_1ms (Board_Task_1ms 已呼叫) 與 Keypad_GetPressMode 以外，所有函式只能在主程式呼叫，勿放進中斷或 Timer0 回呼
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 初始化與心跳：
 *   Keypad_Init            初始化掃描腳位 (開機初始化已自動呼叫)
 *   Keypad_Task_1ms        背景掃描與防彈跳 (引擎模式下背景自動呼叫)
 *   Keypad_SetTaskEnabled  暫停 / 恢復背景掃描 (測試與模組整合用)
 *
 * 直接掃描 (不需引擎，在主迴圈輪詢；開了引擎改用下方按鍵事件)：
 *   Keypad_Scan            現在按著哪一鍵 (不防彈跳，多鍵時回報最小鍵號)
 *   Keypad_ScanMatrix      現在按著的所有鍵 (遮罩，不防彈跳)
 *   Keypad_GetPressedKey   剛按下的鍵 (和上一次呼叫比較，有變化時等 5ms 確認)
 *   Keypad_GetReleasedKey  剛放開的鍵 (同上)
 *
 * 阻塞等待：
 *   Keypad_Sync_WaitPress  等任意鍵按下並放開，回傳鍵號 (按任意鍵開始)
 *
 * 按鍵事件 (需開引擎模式，讀取後移除；沒開引擎改用上方 Keypad_GetPressedKey / Keypad_GetReleasedKey)：
 *   Keypad_Async_GetPressed   按下了哪一鍵
 *   Keypad_Async_GetReleased  放開了哪一鍵
 *   Keypad_Async_GetTap       短按了哪一鍵 (長按不算)
 *   Keypad_Async_GetEvent     依先後取出按下 / 放開，附時間戳 (節奏判定)
 *
 * 按住狀態 (需開引擎模式)：
 *   Keypad_Async_IsDown          某一鍵現在是否按住 (連發、移動)
 *   Keypad_Async_GetDownMask     現在按住的所有鍵 (遮罩，多鍵同按)
 *   Keypad_Async_GetHoldTime_ms  某一鍵已按住幾毫秒 (蓄力)
 *   Keypad_Async_IsLongPressed   長按到門檻時觸發一次
 *
 * 按下模式 (同時套用 INT1)：
 *   Keypad_SetPressMode  選單模式 (防誤觸) / 遊戲模式 (反應快)
 *   Keypad_GetPressMode  讀回目前模式
 *
 * 多鍵遊戲：
 *   Keypad_IsGhostSafe         一組鍵同時按會不會出現鬼鍵
 *   Keypad_SetInt1AsKey        PB.15 當第 10 鍵
 *   Keypad_IsInt1AsKeyEnabled  PB.15 是否當第 10 鍵
 *
 * 九宮格位置 (巨集)：
 *   KEYPAD_ROW / KEYPAD_COL  鍵號轉行、欄 0~2
 *   KEYPAD_DX / KEYPAD_DY    鍵號轉方向 -1 / 0 / +1 (當方向鍵：按 3 = 右上)
 *   KEYPAD_KEY_AT            行、欄轉鍵號
 *
 * 測試用：
 *   Keypad_Task_1ms_WithMask  用給定的按鍵遮罩推進防彈跳，不碰硬體
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* --- 0.1 鍵號、遮罩與長按預設值 --- */
#define KEYPAD_KEY_COUNT    9u                                // 矩陣鍵數 (Key 1~9)
#define KEYPAD_KEY_INT1     10u                               // 第 10 鍵 = PB.15 獨立按鍵 (只在 Keypad_SetInt1AsKey 開啟時出現)
#define KEYPAD_TOTAL_KEYS   10u
#define KEYPAD_KEY_NONE     0u                                // 回傳值：沒有按鍵 / 沒有事件
#define KEYPAD_KEY_ANY      0u                                // 參數：任意鍵
#define KEYPAD_KEY_BIT(k)   ((uint16_t)(1u << ((k) - 1u)))   // k 必須為 1~10；取得該鍵的遮罩位元
#define KEYPAD_ALL_KEYS     ((uint16_t)((1u << KEYPAD_KEY_COUNT) - 1u))   // 矩陣 Key 1~9 的遮罩
#define KEYPAD_LONG_PRESS_DEFAULT_MS  500u   // 長按門檻預設值：IsLongPressed / GetTap 傳 0 時使用

/* --- 0.2 按下模式 (Keypad_SetPressMode) --- */
typedef enum {
    KEYPAD_PRESS_DEBOUNCED = 0,   // 選單模式：按下需連續 5ms 確認 (預設，防誤觸)
    KEYPAD_PRESS_EAGER     = 1    // 遊戲模式：按下第一次偵測即成立 (延遲約 1ms，音樂遊戲用)
} Keypad_PressMode;

/* --- 0.3 按鍵事件 (Keypad_Async_GetEvent) --- */
typedef enum {
    KEYPAD_EVENT_PRESS = 0,       // 按下
    KEYPAD_EVENT_RELEASE          // 放開
} Keypad_EventType;

// 一筆按鍵事件
typedef struct {
    uint8_t          key;       // 鍵號 1~9，或 KEYPAD_KEY_INT1
    Keypad_EventType type;      // KEYPAD_EVENT_PRESS / KEYPAD_EVENT_RELEASE
    uint32_t         time_ms;   // 系統毫秒時基，已扣除防彈跳等待
} Keypad_Event;

/* --- 0.4 九宮格位置 --- */
/* 板上排列 (只適用 Key 1~9)：  1 2 3   第 0 行 (上排)
 *                             4 5 6   第 1 行
 *                             7 8 9   第 2 行 (下排)
 *                     欄：    0 1 2   (左欄 ~ 右欄)
 * 當方向鍵：KEYPAD_DX(k) / KEYPAD_DY(k) (左 / 上 = -1、中 = 0、右 / 下 = +1；按 5 = 不動，按 3 = 右上)
 *   LCD_Obj_MoveBy(ball, KEYPAD_DX(key), KEYPAD_DY(key));   // 按 1~9 往該方向移一步 */
#define KEYPAD_GRID_SIZE    3u                                                   // 每行、每欄幾顆
#define KEYPAD_ROW(k)       ((int)(((k) - 1u) / KEYPAD_GRID_SIZE))              // k 必須為 1~9；回傳行號 0~2
#define KEYPAD_COL(k)       ((int)(((k) - 1u) % KEYPAD_GRID_SIZE))              // k 必須為 1~9；回傳欄號 0~2
#define KEYPAD_DX(k)        (KEYPAD_COL(k) - 1)                                 // k 必須為 1~9；左欄 -1、中欄 0、右欄 +1
#define KEYPAD_DY(k)        (KEYPAD_ROW(k) - 1)                                 // k 必須為 1~9；上排 -1、中排 0、下排 +1 (LCD y 往下為正)
#define KEYPAD_KEY_AT(row, col) ((uint8_t)((row) * KEYPAD_GRID_SIZE + (col) + 1u))   // row/col 必須為 0~2

/* ============================================================================
 * 1. 直通層 (Direct：直接掃描硬體，沒有軟體防彈跳，不需背景任務)
 * ============================================================================
 */

/**
 * @brief  設定掃描線與感測線腳位並重置所有狀態 (清空事件、按下模式回到選單模式、背景掃描開啟)
 * @return 無
 * @note   按下模式和 INT1 共用：INT1 也會回到選單模式
 * @note   Board_Init 已呼叫；PB.15 第 10 鍵設定 (Keypad_SetInt1AsKey) 不會被清除
 * @example Keypad_Init();
 */
void Keypad_Init(void);

/**
 * @brief  立即掃描一次，回傳按住的最小鍵號
 * @return 1~9；沒有按鍵回傳 KEYPAD_KEY_NONE
 * @note   約 25us；可與背景掃描並用 (掃描期間背景讓位一拍)
 * @example
 * @code
uint8_t key = Keypad_Scan();
if (key != KEYPAD_KEY_NONE) {
    LED4_DisplayNumber((int16_t)key);
}
 * @endcode
 */
uint8_t Keypad_Scan(void);

/**
 * @brief  立即掃描整個矩陣，回傳所有按住的鍵
 * @return 按鍵遮罩，KEYPAD_KEY_BIT(k) 代表 Key k 按住；沒有按鍵回傳 0
 * @note   約 25us；三鍵排成直角時會多讀出鬼鍵；掃描逾時 (硬體異常) 也回傳 0
 * @example
 * @code
uint16_t keys = Keypad_ScanMatrix();
if ((keys & KEYPAD_KEY_BIT(5)) != 0u) {
    LED4_AllOn();
}
 * @endcode
 */
uint16_t Keypad_ScanMatrix(void);

/**
 * @brief  按下瞬間回傳鍵號：每次呼叫掃描一次，和上一次呼叫的結果比較
 * @return 剛按下的鍵號 1~9；其餘回傳 KEYPAD_KEY_NONE
 * @note   只在「沒有鍵 → 有鍵」時回報：按住一顆再按另一顆、換手 (放 5 留 3) 都不回報
 * @note   防彈跳：掃描結果和上一次呼叫不同時，等 5ms 再掃一次，兩次一樣才算 (按一下只會回報一次)；
 *         所以按下的那一刻這個函式會多花 5ms，其他時候約 25us。不需引擎模式，適合 Blocking 實驗
 *         (引擎模式請改用 Keypad_Async_GetPressed：不會讓主迴圈停 5ms)
 * @example
 * @code
uint8_t key = Keypad_GetPressedKey();
if (key != KEYPAD_KEY_NONE) {
    LED4_DisplayNumber((int16_t)key);
}
 * @endcode
 */
uint8_t Keypad_GetPressedKey(void);

/**
 * @brief  放開瞬間回傳鍵號 (規則同 Keypad_GetPressedKey)
 * @return 全部鍵都放開的那一次回傳鍵號 1~9 (放開前最後掃到的最小鍵號)；其餘回傳 KEYPAD_KEY_NONE
 * @note   有變化時最多阻塞 5ms；只可在主程式呼叫 (勿放進 Timer0 回呼)。不需引擎模式，適合 Blocking 實驗
 *         (引擎模式請改用 Keypad_Async_GetReleased：不會讓主迴圈停 5ms)
 * @example
 * @code
uint8_t key = Keypad_GetReleasedKey();
if (key == 1u) {
    LED4_Clear();
} else if (key != KEYPAD_KEY_NONE) {
    LED4_Invert();
}
 * @endcode
 */
uint8_t Keypad_GetReleasedKey(void);

/* ============================================================================
 * 2. 阻塞層 (Sync：等到條件成立才返回)
 * ============================================================================
 */

/**
 * @brief  等玩家按下任意鍵並放開 (適合「按任意鍵開始」)
 * @return 按下的鍵號 1~9
 * @note   阻塞到按下並放開；按下與放開後各等 20ms 避開彈跳；期間背景掃描讓位，結束時清空事件，並把當下時間混入亂數熵池。不可在中斷呼叫
 * @note   進來時鍵還按著 (上一個畫面沒放開) 會直接等它放開就返回；只看 1~9 鍵，PB.15 第 10 鍵不算
 * @example
 * @code
uint8_t key = Keypad_Sync_WaitPress();
LED4_DisplayNumber((int16_t)key);
 * @endcode
 */
uint8_t Keypad_Sync_WaitPress(void);

/* ============================================================================
 * 3. 引擎層 (Async：讀 Keypad_Task_1ms 背景防彈跳的結果，0 延遲；需開啟引擎模式)
 * 9 顆鍵各自防彈跳，多鍵同按都能偵測。
 * 事件有三種讀法，各自獨立：同一次按下，每種都各收到一次，混用不會互相吃掉事件
 *   - Keypad_Async_GetPressed / GetReleased：只要鍵號 (按下、放開各 8 筆佇列)
 *   - Keypad_Async_GetTap  ：短按 (放開時按住未達長按門檻) 的鍵號 (8 筆佇列)
 *   - Keypad_Async_GetEvent：按下與放開依時間排序，附時間戳 (16 筆佇列)
 * 佇列滿時丟棄最舊的事件
 *
 * 同一顆鍵短按、長按做不同事：IsLongPressed 在達門檻時觸發一次，GetTap 等放開後判斷；
 * 兩者使用相同門檻，完整範例見 Keypad_Async_IsLongPressed
 * 音樂遊戲的 note / hold 判定用 Keypad_Async_GetEvent (按下、放開時間戳，由 ev.key 對應到自己的軌道)
 * 加 Keypad_Async_GetDownMask (持續按住)，範例見 Apps/Games/App_Rhythm4K.c
 * ============================================================================
 */

/**
 * @brief  設定按下模式 (同時套用到 Keypad 與 INT1)
 * @param  mode KEYPAD_PRESS_DEBOUNCED (預設) 或 KEYPAD_PRESS_EAGER；其他值不支援
 * @return true = 設定成功；false = mode 無效且目前設定不變
 * @note   Keypad_Init 會設回 KEYPAD_PRESS_DEBOUNCED
 * @example Keypad_SetPressMode(KEYPAD_PRESS_EAGER);   // 音樂遊戲
 */
bool Keypad_SetPressMode(Keypad_PressMode mode);

/**
 * @brief  讀取目前的按下模式
 * @return KEYPAD_PRESS_DEBOUNCED 或 KEYPAD_PRESS_EAGER
 * @note   中斷內也可呼叫 (INT1_Task_1ms 會讀它)
 * @example
 * @code
if (Keypad_GetPressMode() != KEYPAD_PRESS_EAGER) {
    Keypad_SetPressMode(KEYPAD_PRESS_EAGER);
}
 * @endcode
 */
Keypad_PressMode Keypad_GetPressMode(void);

/**
 * @brief  取出一筆按下事件 (讀取後移除)；每按一次只會取得一次
 * @return 鍵號 1~9 (Keypad_SetInt1AsKey 開啟時也可能是 KEYPAD_KEY_INT1)；沒有事件回傳 KEYPAD_KEY_NONE
 * @note   非阻塞，只可在主程式呼叫；取到事件時把當下時間混入亂數熵池
 * @note   需開引擎模式 (事件由背景掃描產生)；沒開引擎收不到新事件，Blocking 實驗改用 Keypad_GetPressedKey
 * @example
 * @code
uint8_t key = Keypad_Async_GetPressed();
if (key != KEYPAD_KEY_NONE) {
    LED4_DisplayNumber((int16_t)key);
}
 * @endcode
 */
uint8_t Keypad_Async_GetPressed(void);

/**
 * @brief  取出一筆放開事件 (讀取後移除)
 * @return 鍵號 (範圍同 Keypad_Async_GetPressed)；沒有事件回傳 KEYPAD_KEY_NONE
 * @note   非阻塞，只可在主程式呼叫；需開引擎模式，沒開引擎改用 Keypad_GetReleasedKey
 * @example
 * @code
uint8_t key = Keypad_Async_GetReleased();
if (key == 1u) {
    LED4_Clear();
} else if (key != KEYPAD_KEY_NONE) {
    LED4_Invert();
}
 * @endcode
 */
uint8_t Keypad_Async_GetReleased(void);

/**
 * @brief  取出一筆短按 (讀取後移除)：放開時按住未達 long_ms 才算，按到長按門檻的那次放開會被略過
 * @param  long_ms 長按門檻毫秒數，請填與 Keypad_Async_IsLongPressed 相同的值；0 = KEYPAD_LONG_PRESS_DEFAULT_MS
 * @return 鍵號 (範圍同 Keypad_Async_GetPressed)；沒有短按回傳 KEYPAD_KEY_NONE
 * @note   非阻塞，只可在主程式呼叫；放開時才成立。取到短按時把當下時間混入亂數熵池
 * @example
 * @code
uint8_t key = Keypad_Async_GetTap(600u);
if (key == 1u) {
    LED4_AllOn();
} else if (key != KEYPAD_KEY_NONE) {
    LED4_Invert();
}
 * @endcode
 */
uint8_t Keypad_Async_GetTap(uint32_t long_ms);

/**
 * @brief  依時間順序取出一筆按下或放開事件 (讀取後移除)，附時間戳，適合節奏判定或要知道先後順序時
 * @param  ev [out] 事件內容；傳 NULL 丟棄一筆
 * @return true = 取得一筆；false = 佇列為空 (ev 不變)
 * @note   非阻塞，只可在主程式呼叫；取到按下事件時混入亂數熵池
 * @example
 * @code
Keypad_Event ev;
if (Keypad_Async_GetEvent(&ev)) {
    if (ev.type == KEYPAD_EVENT_PRESS) {
        LED4_DisplayNumber((int32_t)ev.key);
    } else {
        LED4_Clear();
    }
}
 * @endcode
 */
bool Keypad_Async_GetEvent(Keypad_Event *ev);

/**
 * @brief  查詢按鍵目前是否按住 (連續狀態，移動 / 連發用)
 * @param  key 鍵號 1~9 / KEYPAD_KEY_INT1；KEYPAD_KEY_ANY 或其他值 = 任意鍵
 * @return true = 按住
 * @note   非阻塞，只可在主程式呼叫
 * @example if (Keypad_Async_IsDown(4u)) LED4_AllOn(); else LED4_Clear();
 */
bool Keypad_Async_IsDown(uint8_t key);

/**
 * @brief  取得目前按住的所有鍵
 * @return 按鍵遮罩，KEYPAD_KEY_BIT(k) 代表 Key k 按住
 * @note   非阻塞，只可在主程式呼叫
 * @example
 * @code
uint16_t down = Keypad_Async_GetDownMask();
if ((down & KEYPAD_KEY_BIT(5)) != 0u) {
    LED4_AllOn();
}
 * @endcode
 */
uint16_t Keypad_Async_GetDownMask(void);

/**
 * @brief  取得按鍵已按住的毫秒數 (蓄力、長按判定)
 * @param  key 鍵號 1~9 / KEYPAD_KEY_INT1；KEYPAD_KEY_ANY 或其他非鍵號值 = 目前按住的最小鍵號
 * @return 按住的毫秒數；沒按住回傳 0
 * @note   非阻塞，只可在主程式呼叫
 * @example
 * @code
uint32_t hold_ms = Keypad_Async_GetHoldTime_ms(5u);
if (hold_ms >= 1000u) {
    LED4_AllOn();
}
 * @endcode
 */
uint32_t Keypad_Async_GetHoldTime_ms(uint8_t key);

/**
 * @brief  單次長按判定：按住時間剛達到門檻時回傳一次 true，放開前不再重複
 * @param  key          鍵號 1~9 / KEYPAD_KEY_INT1；KEYPAD_KEY_ANY 或其他非鍵號值 = 目前按住的最小鍵號
 * @param  threshold_ms 長按門檻毫秒數；0 = KEYPAD_LONG_PRESS_DEFAULT_MS
 * @return true = 剛達到門檻 (每次按住只有一次)；其餘 false
 * @note   非阻塞，只可在主程式呼叫；要在按住期間持續呼叫才會觸發
 * @note   不影響其他讀法：這次按住放開時，GetReleased / GetEvent 照樣收到；只有 GetTap 不算短按
 * @example
 * @code
if (Keypad_Async_IsLongPressed(9u, 600u)) {
    LED4_AllOn();   // 長按
} else if (Keypad_Async_GetTap(600u) == 9u) {
    LED4_Clear();   // 短按
}
 * @endcode
 */
bool Keypad_Async_IsLongPressed(uint8_t key, uint32_t threshold_ms);

/* ----------------------------------------------------------------------------
 * 多鍵同按的遊戲 (音樂遊戲等)：本板無防鬼鍵二極體
 * 三顆鍵排成直角 (兩條掃描線 x 兩條感測線) 時第四角會被讀成按下；遊戲選鍵前用 Keypad_IsGhostSafe 檢查
 * 已驗證不會互相產生鬼鍵的 4 鍵組合：1、2、8、9 與 2、3、7、8
 * PB.15 也可當第 10 鍵 (Keypad_SetInt1AsKey)，它不在矩陣內，不會有鬼鍵
 * 建議搭配 Keypad_SetPressMode(KEYPAD_PRESS_EAGER)；只適用輪詢模式 (Keypad_Task_1ms)
 *
 * 【已知限制：選定以外的鍵被按住時】
 *   「選定的鍵之間無鬼鍵」只在「只按選定的鍵」時成立。矩陣讀到的是被按住的鍵所串起來的整個連通區塊，
 *   若同時按住其他鍵，可能把選定的鍵也串進去，使未按的選定鍵被讀成「按下」：
 *     例：選 1289，按住 1 再按 3/5/6/7 -> 6 條線全部連通，9 顆鍵皆讀成按下，
 *         2/8/9 被當成已按住，之後真的去按也不會產生按下事件 (放開其他鍵後恢復)
 *   這是電路物理限制，無法完全以軟體解決 (此時真正按下的鍵在電路上無從分辨)。
 *   遊戲中請只按選定的鍵 (可拔除或貼住其他鍵帽)；正常遊玩下任意雙押 / 四押皆可正確偵測。
 * ----------------------------------------------------------------------------
 */

/**
 * @brief  檢查一組鍵同時按下時，組內是否不會產生鬼鍵 (不構成「兩條掃描線 x 兩條感測線」的矩形)
 * @param  key_mask 按鍵遮罩 (只看 Key 1~9；PB.15 與其他高位元忽略)
 * @return true = 不會產生鬼鍵
 * @note   純計算，不阻塞；只可在主程式呼叫
 * @example
 * @code
uint16_t game_keys = KEYPAD_KEY_BIT(1) | KEYPAD_KEY_BIT(2) | KEYPAD_KEY_BIT(8) | KEYPAD_KEY_BIT(9);
if (Keypad_IsGhostSafe(game_keys)) {
    Keypad_SetPressMode(KEYPAD_PRESS_EAGER);
}
 * @endcode
 */
bool Keypad_IsGhostSafe(uint16_t key_mask);

/**
 * @brief  開關「PB.15 當第 10 鍵」(鍵號 KEYPAD_KEY_INT1)
 * @param  enabled true = 背景任務每 1ms 一併讀取 PB.15，與矩陣鍵共用時鐘、防彈跳與事件順序；false = 不讀 (預設)
 * @return 無
 * @note   不影響 INT1 模組 (兩邊同時收到事件)；Keypad_Init 不會改這個設定
 * @example Keypad_SetInt1AsKey(true);   // 4K 軌道用 1、2、8 加 PB.15
 */
void Keypad_SetInt1AsKey(bool enabled);

/**
 * @brief  查詢 PB.15 是否作為 Keypad 第 10 鍵
 * @return true = 已啟用；false = 未啟用
 * @note   非阻塞，只可在主程式呼叫；Keypad_Init 不會改變此設定
 * @example if (Keypad_IsInt1AsKeyEnabled() && Keypad_Async_IsDown(KEYPAD_KEY_INT1)) LED4_AllOn();
 */
bool Keypad_IsInt1AsKeyEnabled(void);

/* ============================================================================
 * 4. 背景心跳 (Board_Task_1ms 已自動呼叫，應用程式不必自己呼叫)
 * ============================================================================
 */

/**
 * @brief  掃描一次矩陣 (Keypad_SetInt1AsKey 開啟時一併讀取 PB.15)，推進防彈跳與事件
 * @return 無
 * @note   在 Timer0 中斷內執行；背景掃描停用、Sync 等待中、主程式正在掃描或掃描逾時時直接返回 (這一拍不推進)
 * @example Keypad_Task_1ms();
 */
void Keypad_Task_1ms(void);

/**
 * @brief  開關背景掃描 (預設開；測試與模組整合用)
 * @param  enabled false = Keypad_Task_1ms 不再掃描 (Keypad_Int_Enable 會自動呼叫)；true = 恢復
 * @return 無
 * @note   只可在主程式呼叫；一般應用不需直接使用
 * @example Keypad_SetTaskEnabled(false);
 */
void Keypad_SetTaskEnabled(bool enabled);

/**
 * @brief  以外部提供的按鍵遮罩推進防彈跳一拍，不碰硬體 (測試用)
 * @param  raw_mask 按鍵遮罩 (KEYPAD_KEY_BIT)；KEYPAD_KEY_INT1 的位元只在 Keypad_SetInt1AsKey 開啟時採用
 * @return 無
 * @note   測試用；只可在主程式呼叫。時間戳取系統時基，不推進時鐘
 * @example Keypad_Task_1ms_WithMask(KEYPAD_KEY_BIT(5));
 */
void Keypad_Task_1ms_WithMask(uint16_t raw_mask);

#endif /* KEYPAD_H */
