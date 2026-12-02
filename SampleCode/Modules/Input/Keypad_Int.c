#include "Keypad_Int.h"
#include "Keypad.h"
#include "Irq.h"            // IRQ_PRIO_INPUT：全板中斷優先權表
#include "BoardConfig.h"   // BOARD_GPIO_DEBOUNCE_*：全板共用的硬體防彈跳時脈設定
#include "Utils.h"   // Utils_RandomStirFromISR()：按鍵時間點混入亂數熵池 (中斷安全版)

#define KEYPAD_INT_SCAN_PINS    (BIT3 | BIT4 | BIT5)   // 掃描線 (輸出，待命全 0 = 陷阱狀態)
#define KEYPAD_INT_SENSE_PINS   (BIT0 | BIT1 | BIT2)   // 感測線 (輸入，中斷 + 硬體防彈跳)
#define KEYPAD_INT_STIR_TAG     0x200u                 // 熵池事件標記 (與 INT1 的 0x100 區隔)

static void (* volatile Keypad_Callback)(uint8_t) = 0;
static volatile uint8_t  pending_key = KEYPAD_KEY_NONE;   // 按下後記住的鍵；非 NONE = 正在等全部放開
static volatile Keypad_IntMode current_trigger_mode = KEYPAD_INT_MODE_FALLING;
static volatile bool s_enabled = false;

// 三條感測線改為監聽指定邊沿
static void _Keypad_Int_ListenFor(uint32_t edge) {
    GPIO_EnableInt(PA, 0, edge);
    GPIO_EnableInt(PA, 1, edge);
    GPIO_EnableInt(PA, 2, edge);
}

// 三條感測線停止中斷，清掉旗標與已在排隊的中斷 (呼叫端已關中斷)
// 先清腳位旗標再清 NVIC 排隊：反過來的話，還沒清的旗標可能讓中斷又排進去
static void _Keypad_Int_Quiet(void) {
    GPIO_DisableInt(PA, 0);
    GPIO_DisableInt(PA, 1);
    GPIO_DisableInt(PA, 2);
    PA->ISRC = KEYPAD_INT_SENSE_PINS;
    NVIC_DisableIRQ(GPAB_IRQn);          // GPAB 為 GPIO A/B 共用中斷：目前無其他模組使用 PB 腳位中斷
    NVIC_ClearPendingIRQ(GPAB_IRQn);
}

void Keypad_Int_Init(void) {
    // 掃描線用準雙向 (與 Keypad.c 相同)：多鍵同時按下時不會讓兩支輸出腳經按鍵短路
    GPIO_SetMode(PA, KEYPAD_INT_SCAN_PINS, GPIO_PMD_QUASI);
    PA3 = 0; PA4 = 0; PA5 = 0;

    GPIO_SetMode(PA, KEYPAD_INT_SENSE_PINS, GPIO_PMD_QUASI);

    // 硬體防彈跳時脈：全板共用設定 (定義於 BoardConfig.h，INT1 使用相同值)
    GPIO_SET_DEBOUNCE_TIME(BOARD_GPIO_DEBOUNCE_SRC, BOARD_GPIO_DEBOUNCE_CLKSEL);
    GPIO_ENABLE_DEBOUNCE(PA, KEYPAD_INT_SENSE_PINS);
}

bool Keypad_Int_Enable(Keypad_IntMode int_mode, void (*callback)(uint8_t key)) {
    if (int_mode != KEYPAD_INT_MODE_FALLING &&
        int_mode != KEYPAD_INT_MODE_RISING &&
        int_mode != KEYPAD_INT_MODE_BOTH_EDGE) {
        return false;
    }

    // 防呆讓位機制：自動關閉 Keypad_Task_1ms 的背景輪詢掃描，避免在中斷模式下引發中斷風暴
    Keypad_SetTaskEnabled(false);

    uint32_t irq = Irq_Lock();
    _Keypad_Int_Quiet();

    Keypad_Int_Init();
    Keypad_Callback = callback;
    pending_key = KEYPAD_KEY_NONE;
    current_trigger_mode = int_mode;
    s_enabled = false;

    // 不論使用者想要什麼模式，我們一開始一定要先監聽 FALLING (按下) 才能抓到人
    PA->ISRC = KEYPAD_INT_SENSE_PINS;
    _Keypad_Int_ListenFor(GPIO_INT_FALLING);
    NVIC_SetPriority(GPAB_IRQn, IRQ_PRIO_INPUT);
    s_enabled = true;
    NVIC_EnableIRQ(GPAB_IRQn);
    Irq_Unlock(irq);
    return true;
}

bool Keypad_Int_IsEnabled(void) {
    return s_enabled;
}

void Keypad_Int_Disable(void) {
    uint32_t irq = Irq_Lock();
    _Keypad_Int_Quiet();
    GPIO_DISABLE_DEBOUNCE(PA, KEYPAD_INT_SENSE_PINS);

    Keypad_Callback = 0;
    pending_key = KEYPAD_KEY_NONE;
    s_enabled = false;
    Irq_Unlock(irq);

    Keypad_Init();                       // 恢復輪詢腳位與狀態，並重新啟用 Keypad_Task_1ms 背景掃描
}

// 注意：GPAB 為 GPIO A/B 共用中斷，本處理函式只處理並清除 PA 的旗標。
// 若日後有模組啟用 PB 腳位中斷，須在此一併處理 PB->ISRC，否則旗標不清會造成中斷風暴。
void GPAB_IRQHandler(void) {
    uint32_t isr = PA->ISRC;

    if (isr & KEYPAD_INT_SENSE_PINS) {

        // 用「正在等哪一種邊沿」判斷按下 / 放開，不看當下電位：
        // 按住一顆鍵時放開另一顆，會有上升沿但感測線仍有低電位，看電位會誤判成又按了一次
        if (pending_key == KEYPAD_KEY_NONE) { // 等的是 FALLING (按下)
            // 與輪詢版共用同一套掃描 (每條掃描線拉低後等候穩定、掃完整個矩陣後回報最小鍵號)，
            // 掃描結束後掃描線自動恢復全 0 陷阱狀態
            uint8_t key = Keypad_Scan();

            if (key != KEYPAD_KEY_NONE) {
                Utils_RandomStirFromISR(KEYPAD_INT_STIR_TAG | key);   // 中斷內不呼叫 srand，只暫存熵

                if (current_trigger_mode == KEYPAD_INT_MODE_FALLING || current_trigger_mode == KEYPAD_INT_MODE_BOTH_EDGE) {
                    // 下降沿 / 雙邊沿模式：按下瞬間執行 Callback
                    if (Keypad_Callback) Keypad_Callback(key);
                }
                // 關鍵防風暴機制：記錄按下的鍵並切換為監聽放開 (RISING)，
                // 避免掃描復位全 0 陷阱時因硬體濾波延遲引發自激中斷風暴！
                pending_key = key;
                _Keypad_Int_ListenFor(GPIO_INT_RISING);
            }

        } else if (PA0 == 1 && PA1 == 1 && PA2 == 1) { // 等的是 RISING，而且所有鍵都放開了
            if (current_trigger_mode == KEYPAD_INT_MODE_RISING || current_trigger_mode == KEYPAD_INT_MODE_BOTH_EDGE) {
                // 執行放開時的 Callback
                if (Keypad_Callback != 0) Keypad_Callback(pending_key);
            }
            pending_key = KEYPAD_KEY_NONE;

            // 雙向對稱復位：手指完全離開按鍵後，改回監聽 FALLING (迎接下一次按下)
            _Keypad_Int_ListenFor(GPIO_INT_FALLING);
        }
        // 其他：放開的是另一顆鍵，還有鍵按著 -> 不回報，繼續等全部放開

        PA->ISRC = KEYPAD_INT_SENSE_PINS; // 清除旗標 (含掃描過程自己造成的假旗標)
    } else {
        PA->ISRC = isr;
    }
}
