#include "Timer0.h"
#include "Irq.h"

// 用來儲存使用者傳進來的函式指標 (指標本身 volatile：中斷內讀取、主程式可改寫)
static void (* volatile Timer0_Callback_Hook)(void) = 0;

// 系統毫秒時鐘：每次中斷前進 1000 / freq_hz 毫秒，餘數累加到滿一個中斷頻率再進位 (中斷內不做除法)
static volatile uint32_t s_time_ms   = 0;   // 開機後累計毫秒數 (只增不減，Timer0 停止時暫停)
static volatile uint32_t s_time_acc  = 0;   // 餘數累加器 (單位：1/freq_hz 毫秒，恆小於 s_tick_hz)
static volatile uint32_t s_step_ms   = 0;   // 每次中斷的整數毫秒 (1000 / freq_hz)
static volatile uint32_t s_step_rem  = 0;   // 每次中斷的餘數 (1000 % freq_hz)
static volatile uint32_t s_tick_hz   = 1;   // 目前中斷頻率

// 連續計數模式：比較值每拍往後推一個週期，中斷被擋超過一拍時，用計數器算出漏了幾拍補進時基
// (週期模式每拍計數器歸零，漏掉的拍數算不出來，Board_GetTime_ms 會永久落後)
#define TIMER0_CNT_MASK  0xFFFFFFu                  // 24 位元計數器
#define TIMER0_CNT_HALF  0x800000u                  // 距離超過半圈 = 時間已經過了
#define TIMER0_CMP_MIN   2u                         // 比較值最小合法值
static uint32_t s_period_cnt = 0;                   // 每拍幾個計數；0 = 週期模式 (頻率太低，一拍超過半圈，不補拍)
static uint32_t s_next_cnt   = 0;                   // 下一拍的計數值

// 到期的拍數 (至少 1)，並把比較值設到下一個還沒到的拍；寫入期間計數器已走過就再算一次
// 回傳 0 = 還沒到 (寫比較值時剛好比對成立留下的多餘中斷)
static uint32_t _Timer0_Reschedule(void) {
    uint32_t n = 0;
    for (;;) {
        uint32_t cmp;
        while (((TIMER0->TDR - s_next_cnt) & TIMER0_CNT_MASK) < TIMER0_CNT_HALF) {
            s_next_cnt = (s_next_cnt + s_period_cnt) & TIMER0_CNT_MASK;
            n++;
        }
        cmp = (s_next_cnt < TIMER0_CMP_MIN) ? TIMER0_CMP_MIN : s_next_cnt;   // 0、1 不合法：晚幾個計數 (不累積，下一拍照 s_next_cnt 算)
        TIMER0->TCMPR = cmp;
        if (((TIMER0->TDR - cmp) & TIMER0_CNT_MASK) >= TIMER0_CNT_HALF) return n;   // 比較值還在前面：排好了
    }
}

// MCU 內建的 Timer0 中斷服務常式 (硬體會自動呼叫這個名稱)
void TMR0_IRQHandler(void) {
    if (TIMER_GetIntFlag(TIMER0) == 1) {
        TIMER_ClearIntFlag(TIMER0); // 清除中斷旗標，否則會無限卡死在這裡

        // 先推進系統時鐘 (被擋超過一拍時連漏掉的拍一起補)，背景任務讀到的就是本拍時間
        uint32_t ticks = (s_period_cnt != 0u) ? _Timer0_Reschedule() : 1u;
        if (ticks == 0u) return;
        while (ticks-- > 0u) {
            s_time_ms  += s_step_ms;
            s_time_acc += s_step_rem;
            if (s_time_acc >= s_tick_hz) {
                s_time_acc -= s_tick_hz;
                s_time_ms++;
            }
        }

        // 執行使用者的背景任務
        if (Timer0_Callback_Hook != 0) {
            Timer0_Callback_Hook();
        }
    }
}

void Timer0_Enable(uint32_t freq_hz, void (*callback)(void)) {
    // 0Hz 無法換算比較值 (原廠 TIMER_Open 會除以 0)：視為停止
    if (freq_hz == 0u) {
        Timer0_Disable();
        return;
    }

    // 把使用者的函式指標存起來
    Timer0_Callback_Hook = callback;

    // 換算每次中斷前進的毫秒數 (關中斷一次寫完，避免重新啟動時中斷讀到一半新、一半舊的設定)
    uint32_t primask = Irq_Lock();
    s_tick_hz  = freq_hz;
    s_step_ms  = 1000u / freq_hz;
    s_step_rem = 1000u % freq_hz;
    s_time_acc = 0;
    Irq_Unlock(primask);

    // 啟動 Timer0 的時脈模組 (必須先解鎖暫存器保護)
    SYS_UnlockReg();
    CLK_EnableModuleClock(TMR0_MODULE);
    CLK_SetModuleClock(TMR0_MODULE, CLK_CLKSEL1_TMR0_S_HCLK, 0);
    SYS_LockReg();
    
    // 初始化計時器與中斷：原廠函式算出除頻與每拍計數，一拍不到半圈就改連續計數 (可以補漏掉的拍)
    primask = Irq_Lock();                                   // 重新啟動時：舊的中斷不會讀到一半的新設定
    TIMER0->TCSR = TIMER_TCSR_CRST_Msk;                     // 停止並歸零 (重新啟動時從 0 數)
    TIMER_Open(TIMER0, TIMER_PERIODIC_MODE, freq_hz);
    if (TIMER0->TCMPR < TIMER0_CNT_HALF) {
        s_period_cnt  = TIMER0->TCMPR;
        s_next_cnt    = s_period_cnt;
        TIMER0->TCSR  = (TIMER0->TCSR & ~TIMER_TCSR_MODE_Msk) | TIMER_CONTINUOUS_MODE | TIMER_TCSR_TDR_EN_Msk;
    } else {
        s_period_cnt  = 0;
    }
    TIMER_EnableInt(TIMER0);
    NVIC_SetPriority(TMR0_IRQn, IRQ_PRIO_TICK);
    NVIC_EnableIRQ(TMR0_IRQn);
    
    // 開始計時
    TIMER_Start(TIMER0);
    Irq_Unlock(primask);
}

void Timer0_Disable(void) {
    // 先停止計數與中斷來源，再清除可能已在排隊的中斷，最後才卸下 Callback
    TIMER_Stop(TIMER0);
    TIMER_DisableInt(TIMER0);
    NVIC_DisableIRQ(TMR0_IRQn);
    TIMER_ClearIntFlag(TIMER0);
    NVIC_ClearPendingIRQ(TMR0_IRQn);
    Timer0_Callback_Hook = 0;
}

uint32_t Board_GetTime_ms(void) {
    return s_time_ms;   // 32 位元對齊讀取為單一指令，不需關中斷
}
