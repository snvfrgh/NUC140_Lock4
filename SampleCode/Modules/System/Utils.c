#include "Utils.h"
#include "Irq.h"
#include "VR1.h"            // ADC 由 VR1 模組管理
#include "NUC100Series.h"   // TIMER0 / SysTick 計數值
#include <stdlib.h>

/* ============================================================================
 * 亂數熵池 (Entropy Pool)
 *
 * 實測 (2026-10-24)：PA.7/ADC7 接 VR1 可變電阻，讀值高 8~10 位元由旋鈕位置決定，
 * 每次轉換僅最低 3~4 位元抖動 (約 1.4 bit 熵)；旋鈕轉到底時讀值固定 0、完全不抖 (2026-11-06 實測種子每次開機相同)。因此：
 *   1. 開機連續取樣 UTILS_SEED_SAMPLES 次，每筆經雪崩混合 (_Mix32) 擴散到整個 32-bit 種子
 *   2. 開機再量 UTILS_HIRC_WINDOWS 段 HIRC 對晶振的計時抖動 (與旋鈕位置無關，實測每 5ms 一段上下差數十下)
 *   3. 執行期由 Utils_RandomStir() 持續混入按鍵時間點 (TIMER0 計數值) 補足熵
 *   4. 取亂數不用 C 函式庫 rand()：MicroLIB 的 rand 是 mod 2^32 LCG，最低位 0/1 交替，
 *      % 2 永遠輪流、洗牌最後一步每次相同 (2026-12-02 E027 必定失敗)。改用熵池計數器 + _Mix32，板子與主機測試結果一致
 * ============================================================================
 */
#define UTILS_SEED_SAMPLES      128       // 開機熵池取樣次數
#define UTILS_HIRC_WINDOWS      8u        // HIRC 抖動量測段數 (開機約多花 8 x 5ms)
#define UTILS_HIRC_WINDOW_US    5000u     // 每段長度：以晶振 (HCLK) 計時，SysTick 24 位元上限內
#define UTILS_MIX_C1            0x85EBCA6BUL  // MurmurHash3 fmix32 常數
#define UTILS_MIX_C2            0xC2B2AE35UL
#define UTILS_RANDOM_STEP       0x9E3779B9UL  // 每取一次亂數熵池前進的量 (黃金比例常數，奇數：2^32 次才繞一圈)

static uint32_t s_random_seed = 0;  // 熵池目前狀態 (每取一次亂數前進一步；混入熵時也拿來 srand，給直接呼叫 rand() 的程式；可由 OpenOCD 讀取驗證)

// 中斷內收集的熵 (只在中斷內寫入、主程式關中斷取走)：中斷不碰 srand()，避免插在主程式 rand() 中途
static volatile uint32_t s_isr_entropy = 0;
static volatile bool     s_isr_entropy_pending = false;

// MurmurHash3 fmix32 雪崩混合：輸入任一位元改變，輸出約一半位元翻轉
static uint32_t _Mix32(uint32_t h) {
    h ^= h >> 16;
    h *= UTILS_MIX_C1;
    h ^= h >> 13;
    h *= UTILS_MIX_C2;
    h ^= h >> 16;
    return h;
}

// HIRC (內部 22MHz RC，隨溫度、電壓飄) 對晶振計時：同一段時間 HIRC 跑幾下，每次開機低位都不同
// 借用 TIMER3 (HIRC 計數) 與 SysTick (HCLK 計時)，量完把兩者的設定還原；TIMER3 原本在跑的話計數會被清零
static uint32_t _MixHircJitter(uint32_t pool) {
    uint32_t tmr3_on  = CLK->APBCLK & CLK_APBCLK_TMR3_EN_Msk;
    uint32_t tmr3_sel = CLK->CLKSEL1 & CLK_CLKSEL1_TMR3_S_Msk;
    uint32_t tcsr     = TIMER3->TCSR;
    uint32_t tcmpr    = TIMER3->TCMPR;
    uint32_t st_ctrl  = SysTick->CTRL;
    uint32_t st_load  = SysTick->LOAD;

    CLK_EnableModuleClock(TMR3_MODULE);
    CLK_SetModuleClock(TMR3_MODULE, CLK_CLKSEL1_TMR3_S_HIRC, 0);
    for (uint32_t i = 0; i < UTILS_HIRC_WINDOWS; i++) {
        TIMER3->TCSR = TIMER_TCSR_CRST_Msk;                 // 停止並清零計數
        TIMER_SET_CMP_VALUE(TIMER3, TIMER_TCMP_TCMP_Msk);   // 比較值設最大，時間窗內不會繞回
        SysTick->CTRL = 0;
        SysTick->LOAD = CyclesPerUs * UTILS_HIRC_WINDOW_US - 1u;
        SysTick->VAL  = 0;
        TIMER3->TCSR  = TIMER_CONTINUOUS_MODE | TIMER_TCSR_TDR_EN_Msk | TIMER_TCSR_CEN_Msk;
        SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;
        while (!(SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk)) {
        }
        pool = _Mix32(pool ^ TIMER_GetCounter(TIMER3) ^ (i << 24));
    }

    SysTick->CTRL = 0;
    SysTick->LOAD = st_load;
    SysTick->VAL  = 0;
    SysTick->CTRL = st_ctrl;
    TIMER3->TCSR  = TIMER_TCSR_CRST_Msk;
    TIMER3->TCMPR = tcmpr;
    TIMER3->TCSR  = tcsr;
    CLK->CLKSEL1  = (CLK->CLKSEL1 & ~CLK_CLKSEL1_TMR3_S_Msk) | tmr3_sel;
    if (!tmr3_on) CLK_DisableModuleClock(TMR3_MODULE);
    return pool;
}

// 取完種子不關 ADC，之後讀旋鈕不必重開
void Utils_RandomInit(void) {
    uint32_t pool = 0;

    for (uint32_t i = 0; i < UTILS_SEED_SAMPLES; i++) {
        pool = _Mix32(pool ^ VR1_ReadRaw() ^ (i << 16));   // 每筆抖動擴散至全部 32 位元
    }
    pool = _MixHircJitter(pool);   // 旋鈕轉到底時 VR1 不抖，靠 HIRC 抖動保證每次開機種子不同

    s_random_seed = pool;
    srand(s_random_seed);
}

// 事件發生當下的計時雜訊：TIMER0 計數 (引擎模式 1ms 週期內的位置) 與 SysTick 計數 (延時函式使用中)
// 兩者並用：純中斷實驗常未啟動 Timer0，此時 TIMER0->TDR 恆為 0
static uint32_t _TimeNoise(void) {
    return (TIMER0->TDR << 8) ^ SysTick->VAL;
}

// 把中斷內收集的熵併入熵池 (關中斷取走，避免與中斷寫入交錯)
static void _FoldIsrEntropy(void) {
    uint32_t primask = Irq_Lock();
    bool     pending = s_isr_entropy_pending;
    uint32_t entropy = s_isr_entropy;
    s_isr_entropy         = 0;
    s_isr_entropy_pending = false;
    Irq_Unlock(primask);

    if (pending) {
        s_random_seed = _Mix32(s_random_seed ^ entropy);
        srand(s_random_seed);
    }
}

void Utils_RandomStir(uint32_t event_value) {
    _FoldIsrEntropy();
    // 混入事件值與當下計時雜訊 (主迴圈讀取事件的時間點相對計時週期為隨機)
    s_random_seed = _Mix32(s_random_seed ^ event_value ^ _TimeNoise());
    srand(s_random_seed);
}

void Utils_RandomStirFromISR(uint32_t event_value) {
    s_isr_entropy = _Mix32(s_isr_entropy ^ event_value ^ _TimeNoise());
    s_isr_entropy_pending = true;
}

// 下一個 32-bit 亂數：熵池前進一步再雪崩混合 (每個位元都隨機，低位不會像 LCG 一樣有短週期)
static uint32_t _NextRandom(void) {
    s_random_seed += UTILS_RANDOM_STEP;
    return _Mix32(s_random_seed);
}

int Utils_GetRandomNumber(int min, int max) {
    _FoldIsrEntropy();
    if (max < min) return min;
    uint64_t span = (uint64_t)((int64_t)max - (int64_t)min) + 1;      // 1 ~ 2^32，不溢位
    uint32_t r = _NextRandom();
    return (int)((int64_t)min + (int64_t)(r % span));
}

int Utils_GetRandomDigits(uint8_t len, uint8_t min_digit, uint8_t max_digit) {
    if (len < 1u) len = 1u;
    if (len > 9u) len = 9u;                         // int 放得下 9 位十進位
    if (max_digit > 9u) max_digit = 9u;
    if (min_digit > 9u) min_digit = 9u;
    if (min_digit > max_digit) {                    // 給反了就對調
        uint8_t t = min_digit;
        min_digit = max_digit;
        max_digit = t;
    }
    int value = 0;
    for (uint8_t i = 0; i < len; i++) {             // 一位一位抽，每位各自在範圍內
        value = value * 10 + Utils_GetRandomNumber(min_digit, max_digit);
    }
    return value;
}

void Utils_Shuffle(uint8_t *arr, uint8_t n) {
    if (arr == NULL) return;
    for (uint8_t i = n; i > 1u; i--) {   // 最後一格和 [0, i-1] 隨機一格交換 (可以換到自己)
        uint8_t j = (uint8_t)Utils_GetRandomNumber(0, i - 1);
        uint8_t t = arr[i - 1u];
        arr[i - 1u] = arr[j];
        arr[j] = t;
    }
}

bool Utils_IsPrime(int n) {
    // 1. 過濾極端值：小於等於 1 不是質數
    if (n <= 1) return false;
    
    // 2. 特例處理：2 和 3 是質數
    if (n == 2 || n == 3) return true;
    
    // 3. 快速過濾：排除所有 2 的倍數與 3 的倍數
    if (n % 2 == 0 || n % 3 == 0) return false;
    
    // 4. 6k ± 1 最佳化演算法 (NTNU Algo 推薦的高效法)
    // 所有的質數 (大於3) 都一定落在 6k-1 或 6k+1 的位置上
    // 我們每次將步伐加大 6 (也就是 i += 6)，一次檢查 i 與 i+2
    // 且一樣只需要測試到 √n 即可 (以 i <= n / i 判斷，避免 i * i 在 n 接近 INT_MAX 時溢位)
    for (int i = 5; i <= n / i; i += 6) {
        if (n % i == 0 || n % (i + 2) == 0) {
            return false;
        }
    }
    
    return true;
}

int Utils_GCD(int a, int b) {
    // 以無號運算取絕對值 (INT_MIN 不溢位)
    uint32_t x = (a < 0) ? (0u - (uint32_t)a) : (uint32_t)a;
    uint32_t y = (b < 0) ? (0u - (uint32_t)b) : (uint32_t)b;
    while (y != 0) {
        uint32_t temp = y;
        y = x % y;
        x = temp;
    }
    return (int)x;   // 只有結果是 2^31 時放不進 int (見標頭 @return)
}

// 絕對值：以無號運算取，INT_MIN 不溢位
static uint32_t _Utils_Abs(int n) {
    return (n < 0) ? (0u - (uint32_t)n) : (uint32_t)n;
}

int Utils_GetDigitSum(int n) {
    uint32_t u = _Utils_Abs(n);
    int sum = 0;
    while (u > 0) {
        sum += (int)(u % 10);
        u /= 10;
    }
    return sum;
}

bool Utils_IsPalindrome(int n) {
    if (n < 0) return false; // 負數通常不算迴文
    int64_t original = n;
    int64_t reversed = 0;    // 反轉值可能超過 INT_MAX (例如 1999999999)，以 64-bit 計算
    while (n > 0) {
        reversed = reversed * 10 + (n % 10);
        n /= 10;
    }
    return original == reversed;
}

uint8_t Utils_CountDigits(int n) {
    uint32_t u = _Utils_Abs(n);
    uint8_t len = 1;   // 0 也算 1 位
    while (u >= 10u) {
        u /= 10u;
        len++;
    }
    return len;
}

uint8_t Utils_GetDigit(int n, int8_t i) {
    uint32_t u = _Utils_Abs(n);
    int16_t len = Utils_CountDigits(n);
    int16_t from_right = (i < 0) ? (int16_t)(-i - 1) : (int16_t)(len - 1 - i);   // 換成從個位數起 (0 = 個位)
    if (from_right < 0 || from_right >= len) return UTILS_DIGIT_INVALID;
    while (from_right-- > 0) u /= 10u;
    return (uint8_t)(u % 10u);
}

int Utils_ReverseDigits(int n) {
    uint32_t u = _Utils_Abs(n);
    int64_t r = 0;   // 反轉後可能超過 int (1000000009 -> 9000000001)，以 64-bit 計算再夾限
    while (u > 0) {
        r = r * 10 + (int64_t)(u % 10u);
        u /= 10u;
    }
    if (n < 0) r = -r;
    if (r > INT32_MAX) return INT32_MAX;
    if (r < INT32_MIN) return INT32_MIN;
    return (int)r;
}

long Utils_Map(long x, long in_min, long in_max, long out_min, long out_max) {
    if (in_max == in_min) return out_min;   // 輸入區間退化，避免除以零
    return (long)(((int64_t)x - in_min) * ((int64_t)out_max - out_min) / ((int64_t)in_max - in_min) + out_min);
}

int Utils_Mod(int val, int max) {
    if (max <= 0) return 0;
    int r = val % max;
    return (r < 0) ? (r + max) : r;
}

// 整數正弦表：sin(0 ~ 90 度) x 1024
static const int16_t s_sin1024[91] = {
       0,   18,   36,   54,   71,   89,  107,  125,  143,  160,  178,  195,  213,
     230,  248,  265,  282,  299,  316,  333,  350,  367,  384,  400,  416,  433,
     449,  465,  481,  496,  512,  527,  543,  558,  573,  587,  602,  616,  630,
     644,  658,  672,  685,  698,  711,  724,  737,  749,  761,  773,  784,  796,
     807,  818,  828,  839,  849,  859,  868,  878,  887,  896,  904,  912,  920,
     928,  935,  943,  949,  956,  962,  968,  974,  979,  984,  989,  994,  998,
    1002, 1005, 1008, 1011, 1014, 1016, 1018, 1020, 1022, 1023, 1023, 1024, 1024,
};

int16_t Utils_Sin1024(int16_t deg) {
    int16_t d = (int16_t)(((deg % 360) + 360) % 360);
    if (d <= 90)  return s_sin1024[d];
    if (d <= 180) return s_sin1024[180 - d];
    if (d <= 270) return (int16_t)-s_sin1024[d - 180];
    return (int16_t)-s_sin1024[360 - d];
}

int16_t Utils_Cos1024(int16_t deg) {
    return Utils_Sin1024((int16_t)(deg % 360 + 90));
}

uint8_t Utils_CharToDigit(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
    return UTILS_DIGIT_INVALID;
}

char Utils_DigitToChar(uint8_t d) {
    if (d < 10) return (char)('0' + d);
    if (d < 16) return (char)('A' + (d - 10));
    return '?';
}

void Utils_ExtractDigitsBaseN(uint32_t val, uint8_t base, uint8_t *out_digits, uint8_t max_len) {
    if (!out_digits || max_len == 0 || base < 2 || base > 16) return;
    for (uint8_t i = 0; i < max_len; i++) {
        out_digits[i] = (uint8_t)(val % base);
        val /= base;
    }
}

uint32_t Utils_ParseBaseN(const char *str, uint8_t base) {
    if (!str || base < 2 || base > 16) return 0;
    while (*str == ' ' || *str == '\t') str++;
    uint32_t result = 0;
    while (*str) {
        uint8_t d = Utils_CharToDigit(*str);
        if (d >= base) break;
        result = result * base + d;
        str++;
    }
    return result;
}

void Utils_FormatBaseN(uint32_t val, uint8_t base, char *out_buf, uint8_t max_len, bool pad_zero) {
    if (!out_buf || max_len == 0 || base < 2 || base > 16) return;
    uint32_t temp = val;
    for (uint8_t i = 0; i < max_len; i++) {
        uint8_t pos = (max_len - 1) - i;
        if (i == 0 || temp > 0) {
            uint8_t d = (uint8_t)(temp % base);
            out_buf[pos] = Utils_DigitToChar(d);
            temp /= base;
        } else {
            out_buf[pos] = pad_zero ? '0' : ' ';
        }
    }
}

void Utils_ConvertBase(const char *in_str, uint8_t in_base, char *out_buf, uint8_t out_base, uint8_t max_len, bool pad_zero) {
    uint32_t val = Utils_ParseBaseN(in_str, in_base);
    Utils_FormatBaseN(val, out_base, out_buf, max_len, pad_zero);
}

uint16_t Utils_BinToDecVisual(uint8_t bin_val) {
    uint16_t result = 0;
    uint16_t multiplier = 1;
    for (uint8_t i = 0; i < 4; i++) {
        if (bin_val & (1 << i)) {
            result += multiplier;
        }
        multiplier *= 10;
    }
    return result;
}

uint8_t Utils_DecVisualToBin(uint16_t dec_visual) {
    uint8_t result = 0;
    for (uint8_t i = 0; i < 4; i++) {
        if ((dec_visual % 10) == 1) {
            result |= (1 << i);
        }
        dec_visual /= 10;
    }
    return result;
}

/* ============================================================================
 * 數字輸入欄
 * ============================================================================
 */
static const int32_t s_pow10[UTILS_NUM_MAX_LEN + 1] = {
    1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000
};

// 最多幾位：宣告時給 0 或超過 9 的值也不會越界
static uint8_t _Utils_NumMaxLen(const Utils_NumInput *in) {
    if (in->max_len == 0) return 1;
    return (in->max_len > UTILS_NUM_MAX_LEN) ? UTILS_NUM_MAX_LEN : in->max_len;
}

bool Utils_NumInput_Push(Utils_NumInput *in, uint8_t digit) {
    uint8_t max_len;
    if (in == NULL || digit > 9) return false;
    max_len = _Utils_NumMaxLen(in);
    if (in->len >= max_len) {
        if (in->full != UTILS_NUM_FULL_SHIFT) return false;
        in->value %= s_pow10[max_len - 1];   // 擠掉最左邊那位
        in->len = max_len - 1;
    }
    in->value = in->value * 10 + digit;
    in->len++;
    return true;
}

bool Utils_NumInput_Pop(Utils_NumInput *in) {
    if (in == NULL || in->len == 0) return false;
    in->value /= 10;
    in->len--;
    return true;
}

void Utils_NumInput_Clear(Utils_NumInput *in) {
    if (in == NULL) return;
    in->value = 0;
    in->len = 0;
}

void Utils_NumInput_Set(Utils_NumInput *in, int32_t value) {
    uint8_t max_len;
    if (in == NULL) return;
    if (value < 0) {
        Utils_NumInput_Clear(in);
        return;
    }
    max_len = _Utils_NumMaxLen(in);
    value %= s_pow10[max_len];   // 只留最後 max_len 位 (max_len 1 ~ 9，s_pow10[9] = 10^9)
    in->value = value;
    in->len = 1;
    while (in->len < UTILS_NUM_MAX_LEN && value >= s_pow10[in->len]) in->len++;
}

bool Utils_NumInput_IsEmpty(const Utils_NumInput *in) {
    return in == NULL || in->len == 0;
}

// 第 i 位 (左邊數起) 在數值裡的位值 = 10^(len - 1 - i)；呼叫前已確認 i < len (len 最多 9)
uint8_t Utils_NumInput_GetDigit(const Utils_NumInput *in, uint8_t i) {
    if (in == NULL || i >= in->len) return UTILS_DIGIT_INVALID;
    return (uint8_t)((in->value / s_pow10[in->len - 1u - i]) % 10);
}

bool Utils_NumInput_SetDigit(Utils_NumInput *in, uint8_t i, uint8_t digit) {
    int32_t place;
    if (in == NULL || i >= in->len || digit > 9) return false;
    place = s_pow10[in->len - 1u - i];
    in->value += ((int32_t)digit - (in->value / place) % 10) * place;   // 換掉那一位，位數不變
    return true;
}
