#ifndef IRQ_H
#define IRQ_H

/******************************************************************************
 * @file     Irq.h
 * @brief    關中斷區段 (主程式與 1ms 心跳 / 中斷共用變數時的保護)、全板中斷優先權表
 *
 * @details  【架構分層】
 *           1. 中斷優先權常數 (編譯期)：全板每個中斷的等級只在這裡定，各模組啟用中斷時拿來設定
 *           2. 關中斷區段 (0 延遲，主程式與中斷都可呼叫)：一次讀完或寫完好幾個共用變數時包住，
 *              不要直接呼叫 CMSIS 的 __disable_irq / __get_PRIMASK / __set_PRIMASK
 *           函式清單見下方「快速找功能」
 *
 * @note     【為什麼不用 CMSIS 原本的】本 BSP (NUC100 BSP 3.x) 附的舊版 CMSIS，這幾個函式的組合語言
 *           沒有宣告 "memory"，編譯器不把它們當屏障，可能把變數的讀寫挪到中斷重新打開之後
 *           (真的發生過，經過見 Docs/Hardware/README.md「模組實測紀錄」)。
 *           這裡在關中斷之後、開中斷之前各加一道編譯器屏障，區段內的讀寫一定留在區段內。
 *           BSP 原檔不改 (換 BSP 或重建環境時才不會被蓋回去)。
 *
 * @note     可巢狀：Irq_Unlock 恢復成 Irq_Lock 之前的狀態 (原本就關著就繼續關著)。
 *           區段內只做幾行讀寫，不要等待或呼叫耗時的函式。
 *
 * @warning  Modules/Board.h 沒有引入本檔，要用時自己 #include "Irq.h"
 ******************************************************************************/

#include <stdint.h>
#include "NUC100Series.h"

/* ============================================================================
 * 快速找功能
 *
 * 保護共用變數 (主程式和中斷都會改的變數)：
 *   Irq_Lock    關中斷，回傳原本的狀態
 *   Irq_Unlock  恢復成 Irq_Lock 之前的狀態
 *
 * 中斷優先權 (啟用中斷時設定)：
 *   IRQ_PRIO_PULSE       最高：音樂脈衝 (TIMER2)，可以插隊其他所有中斷
 *   IRQ_PRIO_TICK        引擎心跳 (Timer0)
 *   IRQ_PRIO_INPUT       按鍵中斷，和心跳同一級
 *   IRQ_PRIO_BACKGROUND  最低：背景工作 (LCD 刷新、SD 等待動畫)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 中斷優先權
 * ---------------------------------------------------------------------------
 */
/* Cortex-M0 只有 0 ~ 3 四級，數字越小越優先；同一級彼此不插隊 (共用變數不必多一層保護)。
 * 新增中斷時依性質放進其中一級，不要高過 Timer0 (除非像音樂脈衝一樣需要 us 級準度)
 * 用法：NVIC_SetPriority(TMR0_IRQn, IRQ_PRIO_TICK); */
#define IRQ_PRIO_PULSE        0u              // 音樂脈衝 (Buzzer_Music TIMER2)：脈衝寬度要準到 us，可插隊其他所有中斷
#define IRQ_PRIO_TICK         1u              // 引擎心跳 (Timer0)
#define IRQ_PRIO_INPUT        IRQ_PRIO_TICK   // 按鍵中斷 (Keypad_Int GPAB、INT1 EINT1)：與心跳同一級
#define IRQ_PRIO_BACKGROUND   3u              // 背景工作 (LCD 刷新 PendSV、SDBusy 動畫 TIMER1)：耗時，不擋上面任何一個

/* ============================================================================
 * 1. 關中斷區段 (0 延遲；主程式與中斷都可呼叫)
 * ============================================================================
 */

/**
 * @brief  關中斷，回傳原本的狀態 (交給 Irq_Unlock)
 * @return 呼叫前的 PRIMASK：0 = 原本開著、1 = 原本就關著 (巢狀時)；只用來傳給 Irq_Unlock
 * @note   0 延遲；之後的讀寫不會被編譯器挪到關中斷之前；主程式與中斷都可呼叫
 * @note   關著的期間所有中斷 (含音樂脈衝) 都延後，區段要短
 * @example
 * @code
#include "Modules/Board.h"
#include "Irq.h"

static volatile uint32_t s_hits;   // Timer0 回呼裡 ++s_hits

uint32_t App_TakeHits(void) {
    uint32_t irq = Irq_Lock();
    uint32_t hits = s_hits;        // 讀出並歸零之間，回呼不會插進來
    s_hits = 0u;
    Irq_Unlock(irq);
    return hits;
}
 * @endcode
 */
static inline uint32_t Irq_Lock(void) {
    uint32_t state = __get_PRIMASK();
    __disable_irq();
    __ASM volatile ("" ::: "memory");     // 編譯器屏障：之後的讀寫不可挪到關中斷之前
    return state;
}

/**
 * @brief  恢復成 Irq_Lock 之前的中斷狀態
 * @param  state Irq_Lock 的回傳值 (不要自己填數字)
 * @return 無
 * @note   0 延遲；之前的讀寫不會被編譯器挪到開中斷之後；主程式與中斷都可呼叫
 * @note   巢狀時內層 Unlock 不會打開中斷，要等最外層 Unlock 才恢復
 * @example
 * @code
#include "Irq.h"

void App_Nested(void) {
    uint32_t outer = Irq_Lock();   // 原本開著：outer = 0
    uint32_t inner = Irq_Lock();   // 已經關著：inner = 1
    Irq_Unlock(inner);             // 仍然關著
    Irq_Unlock(outer);             // 回到開著
}
 * @endcode
 */
static inline void Irq_Unlock(uint32_t state) {
    __ASM volatile ("" ::: "memory");     // 編譯器屏障：之前的讀寫不可挪到開中斷之後
    __set_PRIMASK(state);
}

#endif /* IRQ_H */
