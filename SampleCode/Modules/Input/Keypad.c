/******************************************************************************
 * @file     Keypad.c
 * @brief    3x3 矩陣鍵盤模組實作 (現代雙軌制架構：Direct / Sync / Async)
 *
 * @details
 * 實作特色：
 * 1. 0 延遲非阻塞輪詢掃描：純 CPU 暫存器操作，不搶佔計時器與 SysTick。
 * 2. 完整矩陣掃描 (多鍵同按皆可偵測)；無按鍵時走快速路徑 (只讀一次感測線)。
 * 3. 9 顆鍵各自獨立防彈跳：1ms 取樣；選單模式按下 / 放開皆連續 5ms 確認，
 *    遊戲模式按下第一次偵測即成立、放開連續 5ms 確認。
 * 4. 按下 / 放開事件佇列，另有依時間排序的完整事件佇列 (Keypad_Event，附毫秒時間戳)，適合節奏判定。
 * 5. 阻塞同步層、主迴圈直接掃描與背景掃描完整互斥保護。
 * 6. 不需背景任務的邊緣偵測 (Keypad_GetPressedKey / Keypad_GetReleasedKey)。
 ******************************************************************************/

#include "Keypad.h"
#include "Irq.h"
#include "Utils.h"   // Utils_RandomStir()：按鍵時間點混入亂數熵池
#include "Timer0.h"  // Board_GetTime_ms()：系統毫秒時基 (事件時間戳來源)
#include "InputEvt.h" // 防彈跳狀態機與事件佇列 (與 INT1 共用)

#define KEYPAD_US_PER_MS         1000u
#define KEYPAD_SETTLE_LOOPS      30      // 每條掃描線拉低後的等待圈數 (拉低是強驅動，很快)
#define KEYPAD_RELEASE_MAX_LOOPS 200     // 掃描線放成 1 後，等感測線回到 1 的最長圈數 (逾時 = 感測線一直被拉低)
#define KEYPAD_EVT_QUEUE_LEN     8u      // 按下 / 放開事件佇列深度 (須為 2 的冪)
#define KEYPAD_EVENT_QUEUE_LEN   16u     // 完整事件佇列深度 (須為 2 的冪；按下與放開共用，依時間排序)
#define KEYPAD_TAP_QUEUE_LEN     8u      // 短按佇列深度 (須為 2 的冪；每次放開記錄鍵號與按住毫秒數)
#define KEYPAD_SCAN_LINES        3u      // 掃描線數 (PA3 / PA4 / PA5)，每條線上 3 顆鍵
#define KEYPAD_SCAN_PINS       (BIT3 | BIT4 | BIT5)   // 掃描線 (逐條拉低)
#define KEYPAD_SENSE_PINS      (BIT0 | BIT1 | BIT2)   // 感測線 (讀到 0 = 交點按鍵按下)

// ----------------------------------------------------------------------------
// 事件佇列 (InputEvt：背景寫入、主程式讀出) 的儲存陣列；深度於 Keypad_Init 設定
// ----------------------------------------------------------------------------
static volatile uint32_t s_press_t[KEYPAD_EVT_QUEUE_LEN],   s_release_t[KEYPAD_EVT_QUEUE_LEN];
static volatile uint8_t  s_press_c[KEYPAD_EVT_QUEUE_LEN],   s_release_c[KEYPAD_EVT_QUEUE_LEN];
static volatile uint32_t s_event_t[KEYPAD_EVENT_QUEUE_LEN], s_tap_t[KEYPAD_TAP_QUEUE_LEN];
static volatile uint8_t  s_event_c[KEYPAD_EVENT_QUEUE_LEN], s_tap_c[KEYPAD_TAP_QUEUE_LEN];
static InputEvt_Queues   s_q;

static volatile bool     s_int1_as_key = false;   // Keypad_SetInt1AsKey 開啟時才把 PB.15 當第 10 鍵讀入
static uint8_t           s_prev_pressed_key = KEYPAD_KEY_NONE;
static uint8_t           s_prev_released_key = KEYPAD_KEY_NONE;

// ----------------------------------------------------------------------------
// 內部非阻塞狀態機變數 (s_keys 索引 i = 鍵號 - 1)
// ----------------------------------------------------------------------------
static InputEvt_Key      s_keys[KEYPAD_TOTAL_KEYS];        // 每顆鍵獨立的防彈跳狀態
static volatile uint16_t s_down_mask           = 0;  // 已確認按住的鍵 (KEYPAD_KEY_BIT)，與 s_keys[].down 一致
static volatile uint16_t s_counting_mask       = 0;  // 尚未按住、但正在累計「連續按下」的鍵 (閒置捷徑用)
static volatile Keypad_PressMode s_press_mode  = KEYPAD_PRESS_DEBOUNCED;
static volatile bool     s_keypad_sync_running = false; // 前台阻塞互斥旗標
static volatile bool     s_main_scanning       = false; // 主迴圈正在掃描 (背景這一拍讓位)
static volatile bool     s_keypad_task_enabled = true;  // 背景 1ms 掃描致能旗標 (供 Keypad_Int 讓位)

// 遮罩中最小的鍵號 (1~9)，無按鍵回傳 KEYPAD_KEY_NONE：與舊版單鍵掃描「先掃到先回報」的順序相同
static uint8_t _Keypad_LowestKey(uint16_t mask) {
    for (uint8_t k = 1; k <= KEYPAD_KEY_COUNT; k++) {
        if (mask & KEYPAD_KEY_BIT(k)) return k;
    }
    return KEYPAD_KEY_NONE;
}

// 重置防彈跳狀態為目前物理狀態，並清空事件 (初始化 / 阻塞等候結束後使用)
static void _Keypad_ResetState(uint16_t current_mask) {
    uint32_t now = Board_GetTime_ms();
    current_mask &= KEYPAD_ALL_KEYS;
    for (uint8_t i = 0; i < KEYPAD_TOTAL_KEYS; i++) {
        InputEvt_KeyReset(&s_keys[i], (current_mask & (1u << i)) != 0, now);
    }
    s_down_mask     = current_mask;
    s_counting_mask = 0;
    s_prev_pressed_key = _Keypad_LowestKey(current_mask);
    s_prev_released_key = s_prev_pressed_key;
    InputEvt_ClearAll(&s_q);
}

/* ============================================================================
 * 1. 底層直通層 (Direct / Hardware)
 * ============================================================================
 */
void Keypad_Init(void) {
    // 依據官方線路圖 03_KEY：掃描線 PA3~PA5 與感測線 PA0~PA2 皆配置為 Quasi 準雙向 (11b)
    // 掃描線不可用推挽輸出：同一條感測線上兩鍵同時按下時，正在掃描的線輸出強 0、其他線輸出強 1，
    // 兩支輸出腳經按鍵直接短路 (感測線電位不定、腳位過電流)。準雙向的 1 只是弱上拉，強 0 必勝
    GPIO_SetMode(PA, KEYPAD_SCAN_PINS, GPIO_PMD_QUASI);
    GPIO_SetMode(PA, KEYPAD_SENSE_PINS, GPIO_PMD_QUASI);

    // 待命預設電位：掃描線送出低電位 0 (陷阱狀態)，感測線為弱上拉高電位 1
    PA3 = 0; PA4 = 0; PA5 = 0;
    PA0 = 1; PA1 = 1; PA2 = 1;

    // 狀態變數重置：引擎模式下 (例如 Keypad_Int_Disable 切回輪詢) 背景任務可能正在跑，
    // 關中斷一次改完，佇列的 head / tail / count 不會被背景插在中間改到一半；背景掃描最後才打開
    uint32_t irq = Irq_Lock();
    InputEvt_QueueInit(&s_q.press,   s_press_t,   s_press_c,   KEYPAD_EVT_QUEUE_LEN);
    InputEvt_QueueInit(&s_q.release, s_release_t, s_release_c, KEYPAD_EVT_QUEUE_LEN);
    InputEvt_QueueInit(&s_q.event,   s_event_t,   s_event_c,   KEYPAD_EVENT_QUEUE_LEN);
    InputEvt_QueueInit(&s_q.tap,     s_tap_t,     s_tap_c,     KEYPAD_TAP_QUEUE_LEN);
    s_press_mode         = KEYPAD_PRESS_DEBOUNCED;
    s_keypad_sync_running = false;
    s_main_scanning       = false;
    _Keypad_ResetState(0);
    s_keypad_task_enabled = true;
    Irq_Unlock(irq);
}

// 讀取三條感測線 (PA2 / PA1 / PA0) -> 該掃描線上三顆鍵的遮罩位元
static uint16_t _Keypad_ReadSense(uint8_t first_key) {
    uint16_t bits = 0;
    if (PA2 == 0) bits |= KEYPAD_KEY_BIT(first_key);
    if (PA1 == 0) bits |= KEYPAD_KEY_BIT(first_key + 1);
    if (PA0 == 0) bits |= KEYPAD_KEY_BIT(first_key + 2);
    return bits;
}

// 三條掃描線放成 1，等三條感測線都回到 1 再返回
// 準雙向的 1 只是弱上拉，被按住的鍵連著的線升得慢；沒等它升回來就拉低下一條線，
// 會把上一條線 (或待命時拉低的線) 上的鍵誤讀到這一條 (實測：按 9 偶爾讀成 3 + 9)
// 回傳 false = 逾時 (感測線一直被其他東西拉低)
static bool _Keypad_ReleaseScanLines(void) {
    PA3 = 1; PA4 = 1; PA5 = 1;
    for (uint16_t n = 0; n < KEYPAD_RELEASE_MAX_LOOPS; n++) {
        if (PA0 == 1 && PA1 == 1 && PA2 == 1) return true;
    }
    return false;
}

// 拉低一條掃描線 (先等所有線放回 1)，讀這條線上三顆鍵；放回逾時則把 *released 設為 false
static uint16_t _Keypad_ScanLine(volatile uint32_t *line, uint8_t first_key, bool *released) {
    if (!_Keypad_ReleaseScanLines()) *released = false;
    *line = 0;
    for (volatile int d = 0; d < KEYPAD_SETTLE_LOOPS; d++); // 等候感測線放電穩定
    return _Keypad_ReadSense(first_key);
}

// 完整矩陣掃描 (背景任務直接呼叫；主迴圈經由 Keypad_ScanMatrix / Keypad_Scan 呼叫)
// 依據線路圖 03_KEY：掃描線 PA3 / PA4 / PA5 逐條拉低，讀三條感測線，同時按住的多顆鍵都會回報
// 每拉低一條線前先等所有線放回 1 (_Keypad_ReleaseScanLines)；任一次逾時則這次掃描作廢：
// *mask = 0 並回傳 false (背景把這一拍當成沒取樣，不會因此判定放開)
static bool _Keypad_ScanMatrixRaw(uint16_t *out_mask) {
    *out_mask = 0;
    // 快速路徑：待命時三條掃描線皆為 0，任一鍵按下都會把對應感測線拉低；全為 1 代表無按鍵
    if (PA0 == 1 && PA1 == 1 && PA2 == 1) {
        return true;
    }

    bool released = true;
    uint16_t mask = _Keypad_ScanLine(&PA3, 1, &released);   // PA3：Key 1 / 2 / 3
    mask |= _Keypad_ScanLine(&PA4, 4, &released);           // PA4：Key 4 / 5 / 6
    mask |= _Keypad_ScanLine(&PA5, 7, &released);           // PA5：Key 7 / 8 / 9

    // 復位待命低電位輸出 (符合 App_Test_Keypad E005 斷言與中斷陷阱)
    PA3 = 0; PA4 = 0; PA5 = 0;
    PA0 = 1; PA1 = 1; PA2 = 1;
    if (released) *out_mask = mask;
    return released;
}

uint16_t Keypad_ScanMatrix(void) {
    // 主迴圈掃描期間背景任務讓位一拍：避免 1ms 中斷插在掃描中途改寫掃描線，造成讀到錯誤鍵值
    uint16_t mask;
    s_main_scanning = true;
    (void)_Keypad_ScanMatrixRaw(&mask);         // 逾時回報無按鍵
    s_main_scanning = false;
    return mask;
}

uint8_t Keypad_Scan(void) {
    return _Keypad_LowestKey(Keypad_ScanMatrix());
}

/* ============================================================================
 * 2. 阻塞同步層 (Sync / Blocking)
 * ============================================================================
 */
uint8_t Keypad_Sync_WaitPress(void) {
    uint8_t key = KEYPAD_KEY_NONE;

    // 前台阻塞開始，後台 1ms 心跳完全讓位，避免 GPIO 重入衝突
    s_keypad_sync_running = true;

    // 1. 等候玩家按下任意鍵
    while ((key = Keypad_Scan()) == KEYPAD_KEY_NONE) {
        // 迴圈空轉等候
    }

    // 2. 延時 20ms 避開按下瞬間彈跳，再確認鍵值 (若已放開則沿用第一次讀到的鍵，保證回傳 1~9)
    CLK_SysTickLongDelay(INPUT_EVT_SYNC_DEBOUNCE_US);
    uint8_t confirm = Keypad_Scan();
    if (confirm != KEYPAD_KEY_NONE) key = confirm;

    // 3. 等候玩家完全放開按鍵
    while (Keypad_Scan() != KEYPAD_KEY_NONE) {
        // 迴圈空轉等候放開
    }

    // 4. 延時 20ms 避開放開瞬間彈跳
    CLK_SysTickLongDelay(INPUT_EVT_SYNC_DEBOUNCE_US);

    // 同步硬體與背景去彈跳狀態機
    _Keypad_ResetState(Keypad_ScanMatrix());

    // 前台阻塞結束，歸還控制權給背景心跳
    s_keypad_sync_running = false;

    Utils_RandomStir(key);   // 按鍵時間點混入亂數熵池
    return key;
}

/* ============================================================================
 * 3. 現代遊戲引擎非阻塞層 (Async / Engine)
 * ============================================================================
 */
bool Keypad_SetPressMode(Keypad_PressMode mode) {
    if (mode != KEYPAD_PRESS_DEBOUNCED && mode != KEYPAD_PRESS_EAGER) return false;
    s_press_mode = mode;
    return true;
}

Keypad_PressMode Keypad_GetPressMode(void) {
    return s_press_mode;
}

uint8_t Keypad_Async_GetPressed(void) {
    uint8_t key = KEYPAD_KEY_NONE;
    if (InputEvt_QueuePop(&s_q.press, &key, NULL)) {
        Utils_RandomStir(key);   // 主迴圈取得事件的時間點混入亂數熵池
    }
    return key;
}

uint8_t Keypad_Async_GetReleased(void) {
    uint8_t key = KEYPAD_KEY_NONE;
    (void)InputEvt_QueuePop(&s_q.release, &key, NULL);
    return key;
}

uint8_t Keypad_Async_GetTap(uint32_t long_ms) {
    uint8_t  key;
    uint32_t hold_ms;
    if (long_ms == 0) long_ms = KEYPAD_LONG_PRESS_DEFAULT_MS;
    while (InputEvt_QueuePop(&s_q.tap, &key, &hold_ms)) {
        if (hold_ms < long_ms) {
            Utils_RandomStir(key);   // 與 Keypad_Async_GetPressed 相同：取得按鍵的時間點混入亂數熵池
            return key;
        }
        // 按住達到長按門檻的放開不算短按，丟棄後繼續看下一筆
    }
    return KEYPAD_KEY_NONE;
}

bool Keypad_Async_GetEvent(Keypad_Event *ev) {
    uint8_t  code;
    uint32_t time_ms;
    if (!InputEvt_QueuePop(&s_q.event, &code, &time_ms)) return false;

    uint8_t key = (uint8_t)(code & (uint8_t)~INPUT_EVT_CODE_PRESS);
    bool is_press = (code & INPUT_EVT_CODE_PRESS) != 0;
    if (is_press) Utils_RandomStir(key);   // 與 Keypad_Async_GetPressed 相同：按下事件混入亂數熵池
    if (ev != NULL) {
        ev->key     = key;
        ev->type    = is_press ? KEYPAD_EVENT_PRESS : KEYPAD_EVENT_RELEASE;
        ev->time_ms = time_ms;
    }
    return true;
}

uint16_t Keypad_Async_GetDownMask(void) {
    return s_down_mask;
}

/* ----------------------------------------------------------------------------
 * 多鍵遊戲：鍵號 k 位於掃描線 (k-1)/3、感測線 (k-1)%3
 * 無防鬼鍵二極體：若選定的鍵在兩條掃描線上共用兩條以上感測線 (構成矩形)，按其中三顆時第四顆會被誤判
 * ----------------------------------------------------------------------------
 */
bool Keypad_IsGhostSafe(uint16_t key_mask) {
    uint8_t sense_of_line[KEYPAD_SCAN_LINES] = { 0, 0, 0 };
    for (uint8_t k = 1; k <= KEYPAD_KEY_COUNT; k++) {
        if (key_mask & KEYPAD_KEY_BIT(k)) {
            sense_of_line[(k - 1u) / KEYPAD_SCAN_LINES] |= (uint8_t)(1u << ((k - 1u) % KEYPAD_SCAN_LINES));
        }
    }
    for (uint8_t a = 0; a < KEYPAD_SCAN_LINES; a++) {
        for (uint8_t b = (uint8_t)(a + 1u); b < KEYPAD_SCAN_LINES; b++) {
            uint8_t common = (uint8_t)(sense_of_line[a] & sense_of_line[b]);
            if (common & (uint8_t)(common - 1u)) return false;   // 共用兩條以上感測線 = 矩形
        }
    }
    return true;
}

void Keypad_SetInt1AsKey(bool enabled) {
    s_int1_as_key = enabled;
}

bool Keypad_IsInt1AsKeyEnabled(void) {
    return s_int1_as_key;
}

bool Keypad_Async_IsDown(uint8_t key) {
    if (key >= 1 && key <= KEYPAD_TOTAL_KEYS) {
        return (s_down_mask & KEYPAD_KEY_BIT(key)) != 0;
    }
    // KEYPAD_KEY_ANY (0) 與其他超出範圍的值：檢查是否有「任意鍵」被按住
    return (s_down_mask != 0);
}

// KEYPAD_KEY_ANY 代表「目前按住的最小鍵號」(多鍵同按時與舊版單鍵回報一致；PB.15 第 10 鍵僅在無矩陣鍵時才會被選到)
static uint8_t _Keypad_ResolveKey(uint8_t key) {
    if (key >= 1 && key <= KEYPAD_TOTAL_KEYS) return key;
    uint8_t k = _Keypad_LowestKey(s_down_mask);
    if (k == KEYPAD_KEY_NONE && (s_down_mask & KEYPAD_KEY_BIT(KEYPAD_KEY_INT1))) k = KEYPAD_KEY_INT1;
    return k;
}

uint32_t Keypad_Async_GetHoldTime_ms(uint8_t key) {
    uint32_t irq = Irq_Lock();
    uint8_t k = _Keypad_ResolveKey(key);
    uint32_t hold_ms = 0;
    if (k != KEYPAD_KEY_NONE && (s_down_mask & KEYPAD_KEY_BIT(k))) {
        hold_ms = s_keys[k - 1].hold_ms;
    }
    Irq_Unlock(irq);
    return hold_ms;
}

bool Keypad_Async_IsLongPressed(uint8_t key, uint32_t threshold_ms) {
    if (threshold_ms == 0) threshold_ms = KEYPAD_LONG_PRESS_DEFAULT_MS;
    uint32_t irq = Irq_Lock();
    uint8_t k = _Keypad_ResolveKey(key);
    bool fired = false;
    if (k != KEYPAD_KEY_NONE && (s_down_mask & KEYPAD_KEY_BIT(k))) {
        InputEvt_Key *key_state = &s_keys[k - 1];
        if (key_state->hold_ms >= threshold_ms && !key_state->long_fired) {
            key_state->long_fired = true;
            fired = true;
        }
    }
    Irq_Unlock(irq);
    return fired;
}

/* ============================================================================
 * 4. 背景心跳任務 (Heartbeat Hook)
 * 1ms 取樣，每顆鍵獨立判定：
 *   - 選單模式：連續 INPUT_EVT_DEBOUNCE_MS 次偵測到按下才成立 (約 5~6ms)
 *   - 遊戲模式：第一次偵測到按下即成立 (約 1ms)
 *   - 放開 (兩模式相同)：連續 INPUT_EVT_DEBOUNCE_MS 次偵測到放開才成立；按下後的彈跳因此不會誤判為放開
 * 事件時間戳皆為「本段連續狀態第一次偵測到」的時間
 * ============================================================================
 */
void Keypad_SetTaskEnabled(bool enabled) {
    s_keypad_task_enabled = enabled;
}

void Keypad_Task_1ms_WithMask(uint16_t raw_mask) {
    raw_mask &= (uint16_t)(KEYPAD_ALL_KEYS | (s_int1_as_key ? KEYPAD_KEY_BIT(KEYPAD_KEY_INT1) : 0u));

    // 閒置捷徑：沒有任何鍵按著、也沒有鍵在累計，且這次取樣無按鍵 -> 無事可做
    if (raw_mask == 0 && s_down_mask == 0 && s_counting_mask == 0) {
        return;
    }

    uint8_t needed_down = (s_press_mode == KEYPAD_PRESS_EAGER) ? 1u : INPUT_EVT_DEBOUNCE_MS;
    uint16_t down = s_down_mask;
    uint16_t counting = s_counting_mask;
    uint32_t now = Board_GetTime_ms();

    for (uint8_t i = 0; i < KEYPAD_TOTAL_KEYS; i++) {
        uint16_t bit = (uint16_t)(1u << i);
        InputEvt_Key *k = &s_keys[i];
        InputEvt_Edge edge = InputEvt_KeyStep(k, (raw_mask & bit) != 0, needed_down, now);

        if (k->down) down |= bit; else down &= (uint16_t)~bit;
        if (k->down_count != 0) counting |= bit; else counting &= (uint16_t)~bit;
        InputEvt_PushEdge(&s_q, k, (uint8_t)(i + 1u), edge);
    }
    s_counting_mask = counting;
    s_down_mask = down;
}

void Keypad_Task_1ms(void) {
    // 互斥保護：背景掃描被停用 (例如啟用了 Keypad_Int)、前台正在跑阻塞式按鍵等候 (Sync)、
    // 或主迴圈正在掃描 (中斷插在其掃描中途) 時，完全讓位
    if (!s_keypad_task_enabled || s_keypad_sync_running || s_main_scanning) {
        return;
    }
    uint16_t raw;
    if (!_Keypad_ScanMatrixRaw(&raw)) return;   // 掃描作廢：這一拍不推進防彈跳 (不會誤判成放開)
    if (s_int1_as_key && PB15 == 0) {
        // PB.15 當第 10 鍵 (Active-Low，INT1_Init 已設為輸入)
        raw |= KEYPAD_KEY_BIT(KEYPAD_KEY_INT1);
    }
    Keypad_Task_1ms_WithMask(raw);
}

/* ============================================================================
 * 1. 直通層：不需背景任務的邊緣偵測 (每次呼叫掃描一次，與上一次呼叫比較；有變化時隔 5ms 再確認一次)
 * ============================================================================
 */
// 直通層邊緣偵測共用：掃描一次；和上一次呼叫的結果 (prev) 不同時，等 INPUT_EVT_DEBOUNCE_MS 再掃一次確認，
// 兩次一樣才算真的變了，不一樣 = 接點彈跳，當作沒變 (回傳 prev，下一次呼叫再判斷)
// 沒有按鍵變化時不等待；只有按下 / 放開的那一刻多花 5ms
static uint8_t _Keypad_ScanConfirmed(uint8_t prev) {
    uint8_t key = Keypad_Scan();
    if (key == prev) return key;
    CLK_SysTickDelay(INPUT_EVT_DEBOUNCE_MS * KEYPAD_US_PER_MS);
    return (Keypad_Scan() == key) ? key : prev;
}

uint8_t Keypad_GetReleasedKey(void) {
    uint8_t current_key = _Keypad_ScanConfirmed(s_prev_released_key);
    uint8_t triggered_key = KEYPAD_KEY_NONE;

    if (current_key == KEYPAD_KEY_NONE && s_prev_released_key != KEYPAD_KEY_NONE) {
        triggered_key = s_prev_released_key;
    }
    s_prev_released_key = current_key;
    return triggered_key;
}

uint8_t Keypad_GetPressedKey(void) {
    uint8_t current_key = _Keypad_ScanConfirmed(s_prev_pressed_key);
    uint8_t triggered_key = KEYPAD_KEY_NONE;

    if (current_key != KEYPAD_KEY_NONE && s_prev_pressed_key == KEYPAD_KEY_NONE) {
        triggered_key = current_key;
    }
    s_prev_pressed_key = current_key;
    return triggered_key;
}
