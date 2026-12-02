#ifndef TIMER0_H
#define TIMER0_H

/******************************************************************************
 * @file     Timer0.h
 * @brief    硬體計時器 0 (Timer0)：週期中斷、系統毫秒時基、軟體計時器
 *
 * @details  【架構分層】
 *           1. 硬體計時器 (主程式設定)：以指定頻率在 Timer0 中斷呼叫回呼 (引擎模式用它以 1000Hz 推進各模組心跳)
 *           2. 系統時基 (主程式與中斷都可讀)：開機後累計毫秒數，由 Timer0 中斷推進
 *           3. 軟體計時器 (0 延遲輪詢)：「每 N 毫秒做一次」，依系統時基算真實時間，放在主迴圈或 Timer0 回呼都可以
 *           函式清單見下方「快速找功能」
 *
 * @note     硬體：Timer0 時脈來源為 HCLK (50MHz)，原廠 TIMER_Open 再除 4 為 12.5MHz 計數；
 *           頻率除不盡時實際頻率有微小誤差 (例 3000Hz：每拍 4166 個計數，實際約 3000.48Hz)，
 *           Board_GetTime_ms 仍以設定的頻率換算毫秒
 * @note     命名：巨集 EVERY_MS 保留短名 (規則 R6 例外)；
 *           Board_GetTime_ms 用 Board_ 前綴 (規則 R1 例外)，見 Modules/README.md 第 0 節
 *
 * @warning  回呼函式在 Timer0 中斷內執行：請保持簡短 (寫顯存、改變數、啟動非阻塞效果)，
 *           勿呼叫 Sync_ 阻塞函式、CLK_SysTickDelay 或 LCD 繪圖
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 週期中斷：
 *   Timer0_Enable   每秒呼叫你的函式 N 次 (例 1000 = 每 1ms 一次)
 *   Timer0_Disable  停止 Timer0、卸下你的函式
 *
 * 讀時間：
 *   Board_GetTime_ms  開機到現在幾毫秒 (量經過時間、計時)
 *
 * 每 N 毫秒做一次 (閃爍、動畫節奏，不用 delay)：
 *   EVERY_MS        寫成 EVERY_MS(名字, 500) { ... }，每 500ms 執行一次大括號裡的程式
 *   Timer0_EveryMs  函式版：計時變數自己宣告，可以在執行中改間隔
 * ============================================================================
 */

/* ============================================================================
 * 1. 硬體計時器 (Timer0 週期中斷)
 * ============================================================================
 */

/**
 * @brief  啟動 Timer0，每秒呼叫 callback freq_hz 次
 * @param  freq_hz  觸發頻率 (Hz)，1 以上；例 1000 = 每 1ms 一次。
 *                  0 = 等同 Timer0_Disable() (停止並卸下回呼)
 * @param  callback 回呼函式，格式 void My_Func(void)，在 Timer0 中斷內執行；
 *                  NULL = 只推進系統時基 Board_GetTime_ms，不呼叫任何函式
 * @return 無
 * @note   已在執行時再呼叫：換成新的頻率與回呼並重新開始計數，系統時基不會歸零
 * @note   引擎模式已用 1000Hz 接上 Board_Task_1ms；這時再呼叫會換掉它，除非新的回呼自己呼叫 Board_Task_1ms，
 *         否則各模組心跳 (Seg7 掃描、防彈跳、背景效果) 停止
 * @note   只能在主程式呼叫
 * @example
 * @code
#include "Modules/Board.h"

static volatile uint32_t s_tick_count;
static void App_Tick(void) {
    ++s_tick_count;
}

void App_Init(void) {
    Timer0_Enable(1000u, App_Tick);
}
 * @endcode
 */
void Timer0_Enable(uint32_t freq_hz, void (*callback)(void));

/**
 * @brief  停止 Timer0 並卸下回呼 (之後可再呼叫 Timer0_Enable 重新啟動)
 * @return 無
 * @note   引擎模式下呼叫會停止全部 *_Task_1ms 背景推進 (Seg7 掃描、Buzzer / RGB / LED4 效果、
 *         Keypad / INT1 防彈跳)，系統時基 Board_GetTime_ms 也會暫停；
 *         例如改由程式自己掃描七段前呼叫，避免兩者同時驅動七段而閃爍；
 *         不會關掉當下的輸出 (蜂鳴器繼續發同一個音、RGB 與七段停在當下狀態)
 * @note   沒在執行時呼叫也安全 (什麼都不做)；只能在主程式呼叫
 * @example Timer0_Disable();
 */
void Timer0_Disable(void);

/* ============================================================================
 * 2. 系統時基
 * ============================================================================
 */

/**
 * @brief  取得系統毫秒時鐘 (全系統共用時基，Keypad / INT1 事件時間戳皆使用此時基)
 * @return 開機後累計毫秒數：由 Timer0 中斷推進，與掛載的 Callback 無關，
 *         任何中斷頻率都換算為精確毫秒 (1000Hz 時每次中斷 +1)；只增不減，Timer0_Disable 後暫停
 * @note   名稱用 Board_ 而非 Timer0_：它是全板共用的時基，計數器放在 Timer0 中斷裡推進，
 *         所以實作在本模組 (模組命名規則 R1 的唯一例外，見 Modules/README.md 第 0 節)
 * @note   Timer0 中斷被更高優先權的中斷擋住超過一拍時，下一次中斷會把漏掉的拍補進時基 (時間不落後)，
 *         但回呼只呼叫一次 (不連續補呼叫)；頻率低到一拍超過約 0.67 秒 (約 1.5Hz 以下) 時不補
 * @note   可在中斷與主程式呼叫；約 49.7 天溢位一次，比較時間請用相減 (now - t0)，溢位時結果仍正確
 * @example
 * @code
void App_Loop(void) {
    static uint32_t last_ms = 0u;
    uint32_t now_ms = Board_GetTime_ms();
    if (now_ms - last_ms >= 500u) {
        last_ms = now_ms;
        LED4_Invert();
    }
}
 * @endcode
 */
uint32_t Board_GetTime_ms(void);

/* ============================================================================
 * 3. 軟體計時器 (每 N 毫秒做一次)
 *
 * 依系統時基 Board_GetTime_ms 算真實經過的毫秒，所以放在哪裡都準：
 *   - 主迴圈 while(1)：適合畫 LCD 等較慢的工作，與迴圈跑多快無關
 *   - Timer0 回呼裡  ：適合寫顯存、改變數等輕量工作，Timer0 不是 1000Hz 也準
 *     (中斷先推進時基再呼叫回呼，回呼內讀到的就是本拍時間)
 * 第一次呼叫只開始計時，滿一個間隔才第一次觸發 (同 JavaScript setInterval)；
 * 要開始就先做一次，請在進迴圈前自己呼叫一次
 *
 * 巨集版 EVERY_MS：一行搞定；name 在同一個函式內必須唯一 (展開為 static 變數 _every_<name>)，
 *                  放在 switch 的 case 裡要用大括號包起來：case 1: { EVERY_MS(a, 100) { LED4_Invert(); } break; }
 * 函式版 Timer0_EveryMs：計時變數自己宣告，可在執行期改間隔，或設回 0 重新計時
 * ============================================================================
 */

/**
 * @brief  軟體計時器：每經過 interval_ms 毫秒回傳 true 一次
 * @param  last_ms     自己宣告的計時變數 (static uint32_t，初值 0)；0 = 尚未開始，設回 0 即重新計時；不可為 NULL
 * @param  interval_ms 間隔毫秒數；0 = 每次呼叫都回傳 true (沒有「預設間隔」可用，R4 例外)
 * @return true = 這次到了間隔
 * @note   第一次呼叫 (或設回 0 後) 只記下現在時間並回傳 false，滿 interval_ms 才第一次回傳 true
 * @note   平常以 *last_ms += interval 推進，偶爾晚幾 ms 下一次自動補回 (長時間平均準確)；
 *         落後超過一個間隔 (程式卡住，或放在 if 裡一陣子沒被呼叫) 時只觸發一次並改以現在時間為基準，
 *         不會連續補觸發
 * @note   主程式與 Timer0 回呼都可呼叫；需已啟動 Timer0 (Board_EnableEngineMode 或 Timer0_Enable)，
 *         時基沒在跑時永遠不會觸發 (interval_ms = 0 除外)
 * @example
 * @code
void App_Loop(void) {
    static uint32_t last_ms = 0u;
    if (Timer0_EveryMs(&last_ms, 30u)) {
        LED4_Invert();
    }
}
 * @endcode
 */
static inline bool Timer0_EveryMs(uint32_t *last_ms, uint32_t interval_ms) {
    uint32_t now = Board_GetTime_ms();
    if (interval_ms == 0) return true;
    if (*last_ms == 0) {                                  // 尚未開始：從現在起算
        *last_ms = now;
        return false;
    }
    if (now - *last_ms < interval_ms) return false;
    *last_ms += interval_ms;
    if (now - *last_ms >= interval_ms) *last_ms = now;   // 落後太多：重新對時
    return true;
}

/**
 * @brief  巨集版：每經過 interval_ms 毫秒執行一次大括號內的程式 (等同 Timer0_EveryMs，計時變數自動產生)
 * @param  name        計時變數名稱 (同一個函式內唯一，不加引號)
 * @param  interval_ms 間隔毫秒數 (規則同 Timer0_EveryMs)
 * @note   主迴圈與 Timer0 回呼都可用；需已啟動 Timer0
 * @example while (1) { EVERY_MS(blink, 500) { LED4_Invert(); } }
 */
#define EVERY_MS(name, interval_ms) \
    static uint32_t _every_##name = 0; \
    if (Timer0_EveryMs(&_every_##name, (interval_ms)))

#endif /* TIMER0_H */
