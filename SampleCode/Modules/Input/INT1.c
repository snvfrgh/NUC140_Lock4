#include "INT1.h"
#include "Irq.h"
#include "Keypad.h"  // 共用 Keypad 的按下模式 (選單 / 遊戲)
#include "Timer0.h"  // Board_GetTime_ms()：系統毫秒時基 (事件時間戳來源)
#include "Utils.h"   // Utils_RandomStir() / Utils_RandomStirFromISR()：按鍵時間點混入亂數熵池
#include "BoardConfig.h"   // BOARD_GPIO_DEBOUNCE_*：全板共用的硬體防彈跳時脈設定
#include "InputEvt.h" // 防彈跳狀態機與事件佇列 (與 Keypad 共用)

// 腳位：PB.15 (線路圖 INT：10K 上拉至 VCC，按下接 GND，Active-Low)
#define INT1_PORT           PB
#define INT1_PIN_MASK       BIT15
#define INT1_PIN_NUM        15u
#define INT1_PIN            PB15     // 位元帶別名：讀到 0 = 按下

#define INT1_STIR_TAG          0x100u  // 混入熵池的事件值 (與 Keypad 鍵號 1~9 區隔)
#define INT1_EVT_QUEUE_LEN     4u      // 按下 / 放開事件佇列深度 (須為 2 的冪)
#define INT1_EVENT_QUEUE_LEN   8u      // 完整事件佇列深度 (須為 2 的冪；按下與放開共用，依時間排序)
#define INT1_TAP_QUEUE_LEN     4u      // 短按佇列深度 (須為 2 的冪；每次放開記錄按住毫秒數)
#define INT1_EVT_CODE          1u      // 佇列裡的鍵號 (單一按鍵，固定值)

// ----------------------------------------------------------------------------
// 事件佇列 (InputEvt：背景寫入、主程式讀出) 的儲存陣列；深度於 INT1_Init 設定
// ----------------------------------------------------------------------------
static volatile uint32_t s_press_t[INT1_EVT_QUEUE_LEN],   s_release_t[INT1_EVT_QUEUE_LEN];
static volatile uint8_t  s_press_c[INT1_EVT_QUEUE_LEN],   s_release_c[INT1_EVT_QUEUE_LEN];
static volatile uint32_t s_event_t[INT1_EVENT_QUEUE_LEN], s_tap_t[INT1_TAP_QUEUE_LEN];
static volatile uint8_t  s_event_c[INT1_EVENT_QUEUE_LEN], s_tap_c[INT1_TAP_QUEUE_LEN];
static InputEvt_Queues   s_q;

// ----------------------------------------------------------------------------
// 內部變數
// ----------------------------------------------------------------------------
static void (* volatile s_int1_callback)(void) = 0;
static InputEvt_Key      s_key;                         // 防彈跳狀態 (down = 已確認按住)
static volatile bool     s_int1_sync_running  = false;  // 前台阻塞互斥旗標

// 重置防彈跳狀態為目前物理狀態，並清空事件
static void _INT1_ResetState(bool is_down) {
    InputEvt_KeyReset(&s_key, is_down, Board_GetTime_ms());
    InputEvt_ClearAll(&s_q);
}

/* ============================================================================
 * 1. 底層直通層 (Direct / Hardware)
 * ============================================================================
 */
void INT1_Init(void) {
    // PB.15 設為純輸入模式 (線路圖 03_KEY：外部電阻 RINT1 上拉，按下接地)
    GPIO_SetMode(INT1_PORT, INT1_PIN_MASK, GPIO_PMD_INPUT);

    // 開啟硬體防彈跳濾波：只作用於 EINT1 中斷觸發 (INT1_Enable)，不影響下方輪詢層直接讀腳位
    // 時脈為全板共用設定 (定義於 BoardConfig.h，Keypad_Int 使用相同值)
    GPIO_SET_DEBOUNCE_TIME(BOARD_GPIO_DEBOUNCE_SRC, BOARD_GPIO_DEBOUNCE_CLKSEL);
    GPIO_ENABLE_DEBOUNCE(INT1_PORT, INT1_PIN_MASK);

    // 狀態變數重置：引擎模式下 (例如 INT1_Enable) 背景任務可能正在跑，關中斷一次改完，佇列不會被改到一半
    uint32_t irq = Irq_Lock();
    InputEvt_QueueInit(&s_q.press,   s_press_t,   s_press_c,   INT1_EVT_QUEUE_LEN);
    InputEvt_QueueInit(&s_q.release, s_release_t, s_release_c, INT1_EVT_QUEUE_LEN);
    InputEvt_QueueInit(&s_q.event,   s_event_t,   s_event_c,   INT1_EVENT_QUEUE_LEN);
    InputEvt_QueueInit(&s_q.tap,     s_tap_t,     s_tap_c,     INT1_TAP_QUEUE_LEN);
    s_int1_sync_running = false;
    _INT1_ResetState(INT1_IsDown());
    Irq_Unlock(irq);
}

bool INT1_IsDown(void) {
    return (INT1_PIN == 0);   // Active-Low 轉換：腳位 0 = 按下 -> true
}

/* ============================================================================
 * 2. 阻塞同步層 (Sync / Blocking)
 * ============================================================================
 */
void INT1_Sync_WaitPress(void) {
    // 前台阻塞開始，後台 1ms 心跳完全讓位
    s_int1_sync_running = true;

    // 1. 等候玩家按下按鍵 (PB15 == 0)
    while (!INT1_IsDown()) {
        // 迴圈空轉等候按下
    }

    // 2. 延時 20ms 避開按下瞬間彈跳
    CLK_SysTickLongDelay(INPUT_EVT_SYNC_DEBOUNCE_US);

    // 3. 等候玩家完全放開按鍵 (PB15 == 1)
    while (INT1_IsDown()) {
        // 迴圈空轉等候放開
    }

    // 4. 延時 20ms 避開放開瞬間彈跳
    CLK_SysTickLongDelay(INPUT_EVT_SYNC_DEBOUNCE_US);

    // 5. 同步硬體與背景去彈跳狀態機 (防呆防誤判)
    _INT1_ResetState(INT1_IsDown());

    // 前台阻塞結束，歸還控制權給背景心跳
    s_int1_sync_running = false;

    Utils_RandomStir(INT1_STIR_TAG);   // 按鍵時間點混入亂數熵池
}

/* ============================================================================
 * 3. 現代遊戲引擎非阻塞層 (Async / Engine)
 * ============================================================================
 */
bool INT1_Async_GetPressed(void) {
    bool evt = InputEvt_QueuePop(&s_q.press, NULL, NULL);
    if (evt) Utils_RandomStir(INT1_STIR_TAG);   // 主迴圈取得事件的時間點混入亂數熵池
    return evt;
}

bool INT1_Async_GetReleased(void) {
    return InputEvt_QueuePop(&s_q.release, NULL, NULL);
}

bool INT1_Async_GetTap(uint32_t long_ms) {
    uint32_t hold_ms;
    if (long_ms == 0) long_ms = INT1_LONG_PRESS_DEFAULT_MS;
    while (InputEvt_QueuePop(&s_q.tap, NULL, &hold_ms)) {
        if (hold_ms < long_ms) {
            Utils_RandomStir(INT1_STIR_TAG);   // 與 INT1_Async_GetPressed 相同
            return true;
        }
        // 按住達到長按門檻的放開不算短按，丟棄後繼續看下一筆
    }
    return false;
}

bool INT1_Async_GetEvent(INT1_Event *ev) {
    uint8_t code;
    uint32_t time_ms;
    if (!InputEvt_QueuePop(&s_q.event, &code, &time_ms)) return false;

    INT1_EventType type = (code & INPUT_EVT_CODE_PRESS) ? INT1_EVENT_PRESS : INT1_EVENT_RELEASE;

    if (type == INT1_EVENT_PRESS) Utils_RandomStir(INT1_STIR_TAG);   // 與 INT1_Async_GetPressed 相同
    if (ev != NULL) {
        ev->type    = type;
        ev->time_ms = time_ms;
    }
    return true;
}

bool INT1_Async_IsDown(void) {
    return s_key.down;
}

uint32_t INT1_Async_GetHoldTime_ms(void) {
    uint32_t irq = Irq_Lock();
    uint32_t hold_ms = s_key.down ? s_key.hold_ms : 0;
    Irq_Unlock(irq);
    return hold_ms;
}

bool INT1_Async_IsLongPressed(uint32_t threshold_ms) {
    if (threshold_ms == 0) threshold_ms = INT1_LONG_PRESS_DEFAULT_MS;

    uint32_t irq = Irq_Lock();
    bool fired = false;
    if (s_key.down && s_key.hold_ms >= threshold_ms && !s_key.long_fired) {
        s_key.long_fired = true;
        fired = true;
    }
    Irq_Unlock(irq);
    return fired;
}

/* ============================================================================
 * 4. 背景心跳任務 (Heartbeat Hook)
 * 1ms 取樣 (與 Keypad 相同演算法)：
 *   - 選單模式：連續 INPUT_EVT_DEBOUNCE_MS 次偵測到按下才成立 (約 5~6ms)
 *   - 遊戲模式 (Keypad_SetPressMode(KEYPAD_PRESS_EAGER))：第一次偵測到按下即成立 (約 1ms)
 *   - 放開 (兩模式相同)：連續 INPUT_EVT_DEBOUNCE_MS 次偵測到放開才成立
 * 事件時間戳為「本段連續狀態第一次偵測到」的時間 (系統時基 Board_GetTime_ms)
 * ============================================================================
 */
void INT1_Task_1ms_WithSample(bool raw_down) {
    uint8_t needed = (Keypad_GetPressMode() == KEYPAD_PRESS_EAGER) ? 1u : INPUT_EVT_DEBOUNCE_MS;
    InputEvt_Edge edge = InputEvt_KeyStep(&s_key, raw_down, needed, Board_GetTime_ms());
    InputEvt_PushEdge(&s_q, &s_key, INT1_EVT_CODE, edge);
}

void INT1_Task_1ms(void) {
    // 互斥保護：若前台正在跑阻塞式按鍵等候 (Sync)，完全讓位
    if (s_int1_sync_running) {
        return;
    }
    INT1_Task_1ms_WithSample(INT1_IsDown());
}

/* ============================================================================
 * 5. 硬體中斷層 (Hardware Interrupt, 向下相容)
 * ============================================================================
 */
bool INT1_Enable(INT1_IntMode int_mode, void (*callback)(void)) {
    if (int_mode != INT1_INT_MODE_FALLING &&
        int_mode != INT1_INT_MODE_RISING &&
        int_mode != INT1_INT_MODE_BOTH_EDGE) {
        return false;
    }

    INT1_Init();
    s_int1_callback = callback;
    INT1_PORT->ISRC = INT1_PIN_MASK;
    GPIO_EnableEINT1(INT1_PORT, INT1_PIN_NUM, (uint32_t)int_mode);
    NVIC_SetPriority(EINT1_IRQn, IRQ_PRIO_INPUT);
    NVIC_EnableIRQ(EINT1_IRQn);
    return true;
}

void INT1_Disable(void) {
    GPIO_DisableEINT1(INT1_PORT, INT1_PIN_NUM);
    INT1_PORT->ISRC = INT1_PIN_MASK;
    NVIC_DisableIRQ(EINT1_IRQn);
    NVIC_ClearPendingIRQ(EINT1_IRQn);
    s_int1_callback = 0;
}

void EINT1_IRQHandler(void) {
    if (INT1_PORT->ISRC & INT1_PIN_MASK) {
        INT1_PORT->ISRC = INT1_PIN_MASK; // 清除 PB15 中斷旗標 (寫 1 清除)
        Utils_RandomStirFromISR(INT1_STIR_TAG);   // 中斷內不呼叫 srand，只暫存熵
        if (s_int1_callback != 0) {
            s_int1_callback();
        }
    }
}
