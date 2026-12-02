#include "VR1.h"
#include "Irq.h"
#include "NUC100Series.h"   // 已含 ADC / SYS / CLK / GPIO 驅動標頭

#define VR1_CHANNEL       7u        // VR1 接於 PA.7 / ADC 通道 7
#define VR1_CHANNEL_MSK   BIT7
#define VR1_TIMEOUT       50000u    // 單次轉換等待上限 (防硬體異常卡死)
#define VR1_AVG_SAMPLES   4u        // VR1_Read 每次平均的轉換次數
#define VR1_FILT_FRAC     4u        // 濾波值多留 4 位小數，緩慢逼近時不會卡在差一格
#define VR1_FILT_SHIFT    4u        // 每次往新讀值靠近 1/16 (約 16ms 時間常數)
#define VR1_FILT_HALF     (1u << (VR1_FILT_FRAC - 1u))
#define VR1_DEADBAND      4u        // 輸出值至少差這麼多才更新 (實測不動時單次讀值跳動約 6 格)
#define VR1_TRACK_IDLE    32u       // 轉動中濾波值停住這麼多拍 (2 個時間常數) 就鎖住；逼近中最慢約 16 拍動一格
#define VR1_Q12_SHIFT     12u       // 曲線計算用 Q12 定點數：1.0 = 4096
#define VR1_Q12_ONE       (1 << VR1_Q12_SHIFT)
#define VR1_SMOOTH_K      3         // S 曲線 3x^2 - 2x^3 的係數
#define VR1_SQRT_BITS     26u       // 開根號的輸入最大為 2^24 (x = 1.0 的 Q24)，起始位元取 2^24

static volatile bool s_task_enabled = true;
static volatile bool s_has_value;       // 背景已取得第一筆讀值
static int32_t s_filt;                  // 濾波值 (左移 VR1_FILT_FRAC 位)
static volatile uint16_t s_out;         // 對外輸出值 (濾波後再經死區)
static volatile bool s_changed;         // s_out 變過，等主程式用 VR1_Async_GetChanged 取走
static int8_t s_track;                  // 轉動中的方向 (+1 / -1)；0 = 鎖住，只有超過死區才再動
static uint8_t s_track_idle;            // 追蹤中濾波值連續沒動的拍數

// ADC 開著且只開通道 7 才能直接讀；其他程式可能關掉 ADC 或改通道 (Utils_RandomInit 取完種子不關)
static bool _VR1_IsOpen(void) {
    return (ADC->ADCR & ADC_ADCR_ADEN_Msk) != 0 &&
           (ADC->ADCHER & ADC_ADCHER_CHEN_Msk) == VR1_CHANNEL_MSK;
}

// 以官方巨集配置 ADC7：HXT 12MHz 時脈、PA.7 切為類比輸入並關閉數位路徑、單次轉換模式
void VR1_Init(void) {
    CLK_EnableModuleClock(ADC_MODULE);
    CLK_SetModuleClock(ADC_MODULE, CLK_CLKSEL1_ADC_S_HXT, CLK_CLKDIV_ADC(1));  // 12MHz < ADC 上限 16MHz

    uint32_t irq = Irq_Lock();                 // GPA_MFP 與 RGB 共用、ALT_MFP 與 Buzzer 共用：讀改寫不可被插隊
    SYS->GPA_MFP = (SYS->GPA_MFP & ~SYS_GPA_MFP_PA7_Msk) | SYS_GPA_MFP_PA7_ADC7;
    SYS->ALT_MFP = (SYS->ALT_MFP & ~SYS_ALT_MFP_PA7_Msk) | SYS_ALT_MFP_PA7_ADC7;
    Irq_Unlock(irq);
    GPIO_DISABLE_DIGITAL_PATH(PA, BIT7);   // 類比腳關閉數位輸入緩衝

    ADC_Open(ADC, ADC_ADCR_DIFFEN_SINGLE_END, ADC_SINGLE_MODE, VR1_CHANNEL_MSK);
    ADC_POWER_ON(ADC);
}

// 只關中斷包住「檢查 + 清旗標 + 啟動」，等待在外面 (硬體異常時逾時不會讓中斷停擺數 ms)
// 等待中背景任務插進來清旗標再啟動也無妨：它啟動的同樣是通道 7，約 3us 後旗標又會立起
// 超時則回傳當下暫存器內容
uint16_t VR1_ReadRaw(void) {
    uint32_t timeout = VR1_TIMEOUT;
    uint32_t primask = Irq_Lock();
    if (!_VR1_IsOpen()) VR1_Init();
    ADC_CLR_INT_FLAG(ADC, ADC_ADF_INT);
    ADC_START_CONV(ADC);
    Irq_Unlock(primask);

    while (!ADC_GET_INT_FLAG(ADC, ADC_ADF_INT) && --timeout);
    return (uint16_t)ADC_GET_CONVERSION_DATA(ADC, VR1_CHANNEL);
}

uint16_t VR1_Read(void) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < VR1_AVG_SAMPLES; i++) {
        sum += VR1_ReadRaw();
    }
    return (uint16_t)(sum / VR1_AVG_SAMPLES);
}

/* ============================================================================
 * 非阻塞層：背景每 1ms 取一筆，一階低通濾波後再過死區
 * 只用死區的話，濾波值慢慢逼近目標時，輸出在差距小於 4 格那一刻就停了，
 * 會停在離實際值差 3 格的邊緣，之後雜訊往回跳 1 格就跨過死區，旋鈕沒動也回報一次。
 * 所以超過死區後改成「同方向每格都跟」，直到濾波值往回走或停住 32ms 才鎖住。
 * ============================================================================
 */
static uint16_t _VR1_Clamp(int32_t v) {
    if (v < 0) return 0;
    if (v > (int32_t)VR1_ADC_MAX) return VR1_ADC_MAX;
    return (uint16_t)v;
}

void VR1_Task_1ms_WithSample(uint16_t raw) {
    int32_t target = (int32_t)raw << VR1_FILT_FRAC;
    int32_t diff;
    uint16_t filtered;

    if (!s_has_value) {
        s_filt = target;                       // 第一筆直接採用，不從 0 慢慢爬
    } else {
        int32_t gap = target - s_filt;
        int32_t step = gap >> VR1_FILT_SHIFT;  // 負數右移為算術右移 (ArmClang)
        if (step == 0 && gap > 0) step = 1;    // 差距小到右移成 0 時至少走一步，才會真的到達目標
        s_filt += step;
    }
    filtered = _VR1_Clamp((s_filt + (int32_t)VR1_FILT_HALF) >> VR1_FILT_FRAC);
    diff = (int32_t)filtered - (int32_t)s_out;

    if (s_has_value && filtered >= VR1_END_MIN && s_out >= VR1_END_MIN && filtered <= s_out) {
        // 已經在右底：只往上跟 (記到這次轉到底讀到的最大值)，往下的跳動不理會
        // 右底不是單一個值 (VR1_END_MIN ~ 4095)，每一拍都更新的話雜訊會一直回報變動：
        // 2026-11-16 實測 ±3 的雜訊 5 秒回報 407 次 (中段 0 次；左底只有 0 一個值，沒有這個問題)
        s_track = 0;
        return;
    }
    if (!s_has_value || filtered == 0 || filtered >= VR1_END_MIN) {
        // 第一筆與兩端一定更新，否則死區會讓輸出停在 1 或 4091 碰不到底
        s_track = 0;
    } else if (diff >= (int32_t)VR1_DEADBAND || diff <= -(int32_t)VR1_DEADBAND) {
        // 超過死區：開始轉動，記下方向
        s_track = (diff > 0) ? 1 : -1;
    } else if (s_track == 0) {
        return;                                // 鎖住時死區內的跳動不理會
    } else if (diff * s_track < 0 || (diff == 0 && ++s_track_idle >= VR1_TRACK_IDLE)) {
        // 濾波值往回走，或停住超過 2 個時間常數：已追到實際值，鎖住
        s_track = 0;
        return;
    } else if (diff == 0) {
        return;                                // 追蹤中濾波值沒動，等下一拍
    }
    s_track_idle = 0;
    // 追蹤中同方向每格都跟上，停下時輸出就是濾波追到的位置，不會停在死區邊緣
    if (filtered != s_out) s_changed = true;
    s_out = filtered;
    s_has_value = true;
}

// 讀上一拍啟動的轉換結果，再啟動下一次；轉換約 3us，下一拍一定已完成
void VR1_Task_1ms(void) {
    if (!s_task_enabled) return;
    if (!_VR1_IsOpen()) {
        VR1_Init();
    } else if (ADC_GET_INT_FLAG(ADC, ADC_ADF_INT)) {
        VR1_Task_1ms_WithSample((uint16_t)ADC_GET_CONVERSION_DATA(ADC, VR1_CHANNEL));
    }
    ADC_CLR_INT_FLAG(ADC, ADC_ADF_INT);
    ADC_START_CONV(ADC);
}

void VR1_SetTaskEnabled(bool enabled) {
    s_task_enabled = enabled;
}

// 背景還沒取到值 (引擎模式沒開或剛啟動) 時改用阻塞讀取
uint16_t VR1_Async_Get(void) {
    return s_has_value ? s_out : VR1_Read();
}

// 關中斷包住讀取與清除，避免背景剛好在中間更新而漏掉一次
bool VR1_Async_GetChanged(uint16_t *value) {
    bool changed;
    uint32_t primask = Irq_Lock();
    changed = s_changed;
    s_changed = false;
    if (changed && value != NULL) *value = s_out;
    Irq_Unlock(primask);
    return changed;
}

// 選單游標：上次回報的位置；s_knob_follow = 已轉過死區，之後每格都跟
static int32_t s_knob_last;
static bool    s_knob_follow;

void VR1_Async_KnobReset(int32_t max) {
    s_knob_last   = VR1_Async_GetMapped(0, max, VR1_CURVE_LINEAR);
    s_knob_follow = false;
}

bool VR1_Async_GetKnob(int32_t max, int32_t *pos) {
    int32_t now  = VR1_Async_GetMapped(0, max, VR1_CURVE_LINEAR);
    int32_t diff = now - s_knob_last;
    int32_t dead = (max > VR1_KNOB_DEAD_STEPS) ? VR1_KNOB_DEAD_STEPS : max;
    if (now == s_knob_last || (!s_knob_follow && diff < dead && diff > -dead)) return false;
    s_knob_follow = true;
    s_knob_last   = now;
    *pos = now;
    return true;
}

/* ============================================================================
 * 映射曲線：先把讀值換成 0~1 (Q12)，套曲線，再縮放到 out_min~out_max
 * ============================================================================
 */
// 逐位元整數開根號，輸入最多 VR1_SQRT_BITS 位元
static uint32_t _VR1_Sqrt(uint32_t n) {
    uint32_t root = 0;
    for (uint32_t bit = 1u << (VR1_SQRT_BITS - 2u); bit != 0; bit >>= 2) {
        if (n >= root + bit) {
            n -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
    }
    return root;
}

// 右到底只到約 4093，所以以 VR1_END_MIN 當作 1.0，轉到底一定拿得到 out_max
static int32_t _VR1_ToQ12(uint16_t value) {
    if (value >= VR1_END_MIN) return VR1_Q12_ONE;
    return (int32_t)(((uint32_t)value * VR1_Q12_ONE + VR1_END_MIN / 2u) / VR1_END_MIN);
}

static int32_t _VR1_Curve(int32_t x, VR1_Curve curve) {
    int32_t sq = (x * x) >> VR1_Q12_SHIFT;
    switch (curve) {
        case VR1_CURVE_SQUARE: return sq;
        case VR1_CURVE_SQRT:   return (int32_t)_VR1_Sqrt((uint32_t)x << VR1_Q12_SHIFT);
        // 先截斷 x^2 再乘遞減的 (3 - 2x) 會不單調，所以用 64 位元一次算完再右移
        case VR1_CURVE_SMOOTH: return (int32_t)(((int64_t)x * x * (VR1_SMOOTH_K * VR1_Q12_ONE - 2 * x)) >> (2u * VR1_Q12_SHIFT));
        default:               return x;   // VR1_CURVE_LINEAR 與未知值
    }
}

// 等分：結果共 count 種值，曲線輸出 0~1 切成 count 段一樣寬，第 i 段 = out_min 往 out_max 走 i 步
// (四捨五入的話頭尾兩段只有中間段的一半寬，旋鈕當段位開關時兩端很難轉到)
int32_t VR1_Map(uint16_t value, int32_t out_min, int32_t out_max, VR1_Curve curve) {
    int64_t span = (int64_t)out_max - out_min;
    int64_t count = ((span >= 0) ? span : -span) + 1;
    int64_t step = ((int64_t)_VR1_Curve(_VR1_ToQ12(value), curve) * count) >> VR1_Q12_SHIFT;
    if (step > count - 1) step = count - 1;   // 1.0 (轉到底) 落在最後一段
    return (int32_t)((span >= 0) ? out_min + step : out_min - step);
}

int32_t VR1_Async_GetMapped(int32_t out_min, int32_t out_max, VR1_Curve curve) {
    return VR1_Map(VR1_Async_Get(), out_min, out_max, curve);
}
