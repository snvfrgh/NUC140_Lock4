#include "LED4.h"
#include <stddef.h>
#include "Irq.h"

// ----------------------------------------------------------------------------
// 燈號狀態副本：bit0~bit3 = LED1~LED4 (PC12 左 ~ PC15 右)，1 = 亮
// 讀取一律讀副本、不讀腳位 (腳位寫入後立刻讀回可能讀到舊值，見 PD14 E007 前例)
// ----------------------------------------------------------------------------
#define LED4_ALL_MASK  (BIT0 | BIT1 | BIT2 | BIT3)

static volatile uint8_t s_led_mask = 0;

// 唯一的硬體寫入點 (不干擾動畫狀態)
// 維持逐腳位寫入：PC 埠的 PC4~PC7 由 1ms 中斷做七段掃描，整埠讀改寫會蓋掉它造成殘影
static void _LED4_Write(uint8_t lit_mask) {
    lit_mask &= LED4_ALL_MASK;
    s_led_mask = lit_mask;
    PC12 = (lit_mask & BIT0) ? 0 : 1;
    PC13 = (lit_mask & BIT1) ? 0 : 1;
    PC14 = (lit_mask & BIT2) ? 0 : 1;
    PC15 = (lit_mask & BIT3) ? 0 : 1;
}

// 4 元素影格 {led1, led2, led3, led4} (非 0 = 亮) 轉成遮罩
static uint8_t _LED4_FrameMask(const uint8_t frame[4]) {
    return (uint8_t)((frame[0] ? BIT0 : 0) | (frame[1] ? BIT1 : 0) |
                     (frame[2] ? BIT2 : 0) | (frame[3] ? BIT3 : 0));
}

// 4 位元左右鏡像 (bit0<->bit3, bit1<->bit2)
static uint8_t _LED4_ReverseBits(uint8_t mask) {
    return (uint8_t)(((mask & BIT0) << 3) | ((mask & BIT1) << 1) |
                     ((mask & BIT2) >> 1) | ((mask & BIT3) >> 3));
}

// ----------------------------------------------------------------------------
// 背景閃爍狀態 (volatile 以保證中斷安全)：全亮 on_ms -> 全滅 off_ms 為一次
// ----------------------------------------------------------------------------
static volatile bool     s_blink_active   = false;
static volatile bool     s_blink_is_on    = false;
static volatile uint32_t s_blink_on_ms    = 0;
static volatile uint32_t s_blink_off_ms   = 0;
static volatile uint32_t s_blink_timer_ms = 0;   // 目前這段剩餘毫秒
static volatile uint8_t  s_blink_left     = 0;   // 剩餘次數 (0 = 無限)

// 影格表動畫：只記「哪一組、第幾格」，換格由主程式呼叫 LED4_MoveFrame (不在中斷裡推進)
static const LED4_Frames * volatile s_anim     = NULL;
static volatile uint8_t             s_anim_idx = 0;

// 直通層優先：停止閃爍並結束影格表動畫 (不改燈號)
static void _LED4_StopAnim(void) {
    s_blink_active = false;
    s_anim         = NULL;
}

/* ============================================================================
 * 1. 直通層 (Direct)
 * ============================================================================
 */
void LED4_Init(void) {
    // 防突波初始化：先在暫存器填 1 (熄滅)，再設定輸出模式
    _LED4_Write(0);
    GPIO_SetMode(PC, BIT12 | BIT13 | BIT14 | BIT15, GPIO_PMD_OUTPUT);

    LED4_Async_Stop();
}

void LED4_AllOn(void) {
    _LED4_StopAnim();
    _LED4_Write(LED4_ALL_MASK);
}

void LED4_Clear(void) {
    _LED4_StopAnim();
    _LED4_Write(0);
}

void LED4_SetStates(bool led1, bool led2, bool led3, bool led4) {
    const uint8_t frame[4] = { led1, led2, led3, led4 };
    _LED4_StopAnim();
    _LED4_Write(_LED4_FrameMask(frame));
}

void LED4_SetFrame(const uint8_t frame[4]) {
    if (frame == NULL) return;
    _LED4_StopAnim();
    _LED4_Write(_LED4_FrameMask(frame));
}

void LED4_Set(uint8_t idx, bool on) {
    if (idx > LED4_RIGHTMOST) return;
    _LED4_StopAnim();
    uint8_t bit = (uint8_t)(BIT0 << idx);
    _LED4_Write(on ? (uint8_t)(s_led_mask | bit) : (uint8_t)(s_led_mask & (uint8_t)~bit));
}

bool LED4_IsOn(uint8_t idx) {
    if (idx > LED4_RIGHTMOST) return false;
    return (s_led_mask & (BIT0 << idx)) != 0;
}

bool LED4_IsAllOff(void) {
    return s_led_mask == 0;
}

void LED4_DisplayNumber(int32_t num) {
    _LED4_StopAnim();
    // 數值高位在左 (PC12 = 8、PC15 = 1)，與狀態遮罩 bit0 = LED1 (左) 方向相反，故鏡像
    // 負數轉 uint32_t 後低 4 位元即為 4 位元二補數
    _LED4_Write(_LED4_ReverseBits((uint8_t)((uint32_t)num & LED4_ALL_MASK)));
}

void LED4_Invert(void) {
    _LED4_StopAnim();
    _LED4_Write((uint8_t)~s_led_mask);
}

void LED4_Remap(uint8_t p0, uint8_t p1, uint8_t p2, uint8_t p3) {
    if (p0 > LED4_RIGHTMOST || p1 > LED4_RIGHTMOST || p2 > LED4_RIGHTMOST || p3 > LED4_RIGHTMOST) return;
    _LED4_StopAnim();
    uint8_t mask = s_led_mask;
    _LED4_Write((uint8_t)((((mask >> p0) & BIT0) << 0) | (((mask >> p1) & BIT0) << 1) |
                          (((mask >> p2) & BIT0) << 2) | (((mask >> p3) & BIT0) << 3)));
}

void LED4_Shift(LED4_Dir dir, bool wrap) {
    _LED4_StopAnim();
    uint8_t mask = s_led_mask;
    uint8_t out;
    if (dir == LED4_DIR_LEFT_TO_RIGHT) {
        // 往右 = 往高位元 (bit0 = 最左)；最右那顆 (bit3) 移出
        out  = (uint8_t)((mask & BIT3) ? BIT0 : 0);
        mask = (uint8_t)(mask << 1);
    } else {
        // 往左 = 往低位元；最左那顆 (bit0) 移出
        out  = (uint8_t)((mask & BIT0) ? BIT3 : 0);
        mask = (uint8_t)(mask >> 1);
    }
    if (wrap) mask |= out;
    _LED4_Write(mask);
}

// 影格表動畫：顯示第 idx 格 (不經 _LED4_StopAnim，動畫繼續)
static void _LED4_AnimShow(const LED4_Frames *anim, uint8_t idx) {
    s_anim_idx = idx;
    _LED4_Write(_LED4_FrameMask(anim->frames[idx]));
}

void LED4_SetAnim(const LED4_Frames *anim) {
    if (anim == NULL || anim->frames == NULL || anim->count == 0) return;
    _LED4_StopAnim();
    _LED4_AnimShow(anim, 0);
    s_anim = anim;
}

void LED4_MoveFrame(int16_t delta) {
    // 關中斷：按鍵回呼可能在中途 SetAnim 換成格數較少的另一組，格數與指標要一起讀
    const uint32_t irq = Irq_Lock();
    const LED4_Frames *anim = s_anim;
    if (anim != NULL) {
        const int32_t n = anim->count;
        _LED4_AnimShow(anim, (uint8_t)((((int32_t)s_anim_idx + delta) % n + n) % n));
    }
    Irq_Unlock(irq);
}

int16_t LED4_GetFrame(void) {
    return (s_anim == NULL) ? -1 : (int16_t)s_anim_idx;
}

/* ============================================================================
 * 2. 引擎層 (Async)
 * ============================================================================
 */
void LED4_Async_Blink(uint32_t on_ms, uint32_t off_ms, uint8_t count) {
    s_blink_active   = false;   // 先關門再改參數，避免中斷讀到改到一半的設定
    s_anim           = NULL;
    s_blink_on_ms    = (on_ms == 0)  ? LED4_DEFAULT_BLINK_MS : on_ms;
    s_blink_off_ms   = (off_ms == 0) ? LED4_DEFAULT_BLINK_MS : off_ms;
    s_blink_timer_ms = s_blink_on_ms;
    s_blink_left     = count;
    s_blink_is_on    = true;
    _LED4_Write(LED4_ALL_MASK);  // 立即全亮
    s_blink_active   = true;     // 最後開門
}

void LED4_Async_Stop(void) {
    _LED4_StopAnim();
    _LED4_Write(0);
}

bool LED4_Async_IsBusy(void) {
    return s_blink_active;
}

/* ============================================================================
 * 3. 背景心跳 (1ms) - 遵守 ISR 零重運算規範 (<0.5us)
 * ============================================================================
 */
void LED4_Task_1ms(void) {
    if (!s_blink_active) return;
    if (s_blink_timer_ms > 1) {
        s_blink_timer_ms--;
        return;
    }
    // 這一段時間到：亮 -> 滅，或滅 -> 下一次亮 / 閃完
    if (s_blink_is_on) {
        s_blink_is_on    = false;
        s_blink_timer_ms = s_blink_off_ms;
        _LED4_Write(0);
    } else if (s_blink_left == 0 || --s_blink_left > 0) {
        s_blink_is_on    = true;
        s_blink_timer_ms = s_blink_on_ms;
        _LED4_Write(LED4_ALL_MASK);
    } else {
        s_blink_active = false;   // 閃完：停在全滅
    }
}
