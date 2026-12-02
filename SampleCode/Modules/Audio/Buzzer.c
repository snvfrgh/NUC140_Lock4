#include "Buzzer.h"
#include "Buzzer_Internal.h"
#include "NUC100Series.h"   // 已含 PWM 驅動標頭
#include <stddef.h>
#include "Irq.h"

#ifndef PWM_CH_0_MASK
#define PWM_CH_0_MASK (1UL)
#endif

// ============================================================================
// 1. 音符頻率表 (Hz) 與半週期表 (us)：標準 88 鍵 + 延伸高音 C#8 ~ F#9
// ============================================================================
const uint16_t Buzzer_NoteFreqHz[NOTE_COUNT + 1] = {
       0,   28,   29,   31,   33,   35,   37,   39,   41,   44,   46,   49,
      52,   55,   58,   62,   65,   69,   73,   78,   82,   87,   92,   98,
     104,  110,  117,  123,  131,  139,  147,  156,  165,  175,  185,  196,
     208,  220,  233,  247,  262,  277,  294,  311,  330,  349,  370,  392,
     415,  440,  466,  494,  523,  554,  587,  622,  659,  698,  740,  784,
     831,  880,  932,  988, 1047, 1109, 1175, 1245, 1319, 1397, 1480, 1568,
    1661, 1760, 1865, 1976, 2093, 2217, 2349, 2489, 2637, 2794, 2960, 3136,
    3322, 3520, 3729, 3951, 4186,
    4435, 4699, 4978, 5274, 5588, 5920, 6272, 6645, 7040, 7459, 7902, 8372,
    8870, 9397, 9956, 10548, 11175, 11840,
};

const uint16_t Buzzer_NoteHalfPeriodUs[NOTE_COUNT + 1] = {
        0, 18182, 17161, 16198, 15289, 14431, 13621, 12856, 12135, 11454, 10811, 10204,
     9631,  9091,  8581,  8099,  7645,  7215,  6810,  6428,  6067,  5727,  5405,  5102,
     4816,  4545,  4290,  4050,  3822,  3608,  3405,  3214,  3034,  2863,  2703,  2551,
     2408,  2273,  2145,  2025,  1911,  1804,  1703,  1607,  1517,  1432,  1351,  1276,
     1204,  1136,  1073,  1012,   956,   902,   851,   804,   758,   716,   676,   638,
      602,   568,   536,   506,   478,   451,   426,   402,   379,   358,   338,   319,
      301,   284,   268,   253,   239,   225,   213,   201,   190,   179,   169,   159,
      150,   142,   134,   127,   119,
      113,   106,   100,    95,    89,    84,    80,    75,    71,    67,    63,    60,
       56,    53,    50,    47,    45,    42,
};

// ----------------------------------------------------------------------------
// 狀態機定義與內部雙音軌變數 (volatile 以保證中斷安全)
// ----------------------------------------------------------------------------
typedef enum {
    SFX_NONE = 0,
    SFX_BEEP,
    SFX_PATTERN_ON,
    SFX_PATTERN_OFF,
    SFX_TONE
} SFX_State;

typedef enum {
    BGM_STOPPED = 0,
    BGM_PLAYING_NOTE,
    BGM_NOTE_GAP
} BGM_State;

// 簡單音效軌變數 (Beep / Beeps / PlayTone，高優先級)
static volatile SFX_State   s_sfx_state       = SFX_NONE;
static volatile uint32_t    s_sfx_timer_ms    = 0;
static volatile uint8_t     s_sfx_rem_count   = 0;     // Beeps 剩餘聲數 (0 = 無限)
static volatile uint32_t    s_sfx_on_ms       = 0;
static volatile uint32_t    s_sfx_off_ms      = 0;

// 背景音樂軌變數 (低優先級，可被音效搶佔並自動接回)
// 樂譜指標本身也須 volatile：中斷會讀取，-Os 下非 volatile 的指標寫入可能被挪動順序
static const uint8_t  * volatile s_bgm_notes     = NULL;
static const uint16_t * volatile s_bgm_durations = NULL;
static volatile uint16_t    s_bgm_length      = 0;
static volatile uint16_t    s_bgm_idx         = 0;
static volatile uint32_t    s_bgm_timer_ms    = 0;
static volatile uint16_t    s_bgm_gap_ms      = 0;
static volatile uint8_t     s_bgm_loops_left  = 0;     // 剩餘播放次數 (0 = 無限)
static volatile BGM_State   s_bgm_state       = BGM_STOPPED;
static volatile bool        s_bgm_paused      = false;  // 暫停：時間軸停住、靜音、讓出蜂鳴器 (s_bgm_state 保留)

// ----------------------------------------------------------------------------
// 硬體底層驅動 (PB.11 PWM4 = PWMB 通道 0) - 內部私有直通，不干擾非阻塞狀態機
// 線路：GPB11 -> R3 -> PNP Q1 基極 -> 蜂鳴器 BZ1 (主動式：直流即發聲，內建振盪)
//       料號標 5V 2400Hz，但實測共振為 2960Hz ±10Hz (手機調音 App 量直流常響，蜂鳴器上的貼紙保留)
//       PWM 播放音符 = 以音符頻率開關蜂鳴器；實測可用範圍 C3 ~ F#9 (C3 ~ B3 偏弱；需搭配下方「校正音色」)
// ----------------------------------------------------------------------------
#define BUZZER_PWM            PWMB
#define BUZZER_PWM_CH         PWM_CH0
#define BUZZER_CNR_MAX        0x10000u   // CNR 16 位元：一週期最多 65536 計數
#define BUZZER_PRESCALE_MIN   2u         // PPR 寫 0 會停止計數器，預除至少 2
#define BUZZER_PRESCALE_MAX   256u       // PPR 8 位元：最多除以 256 (HCLK 50MHz 時最低約 3Hz)

// 主程式啟動音效 / 音樂時用短暫關中斷 (Irq_Lock)：避免 1ms 中斷插在「設狀態」與「寫硬體」之間
// (例：狀態已設為 BEEP、計時器尚未設定時中斷進來判定結束，主程式隨後打開蜂鳴器 -> 卡住一直響)

// 切回 GPIO 功能並輸出指定電位 (Active-Low：0 發聲 / 1 靜音)
static void _Buzzer_PinGpio(uint8_t level) {
    PB11 = level;
    SYS->ALT_MFP &= ~SYS_ALT_MFP_PB11_Msk;
    SYS->GPB_MFP &= ~SYS_GPB_MFP_PB11_Msk;
}

// ----------------------------------------------------------------------------
// 校正音色 (人工試聽校正，蜂鳴器貼紙保留；套用在所有 PWM 發聲：音符、StartFreq、音框音效)
//  1. C7 以下：每週期只響 1/k 週期。耳朵聽到的是最靠近共振 (BUZZER_RESONANCE_HZ) 的第 k 次諧波，
//     k 是 2 的次方 (2、4、8、16) 時與原音同名 (聽起來對)，其他 k 是別的音名 (高低亂跳、沙啞)；
//     響 1/k 週期可讓第 k 次諧波強度歸零，所以 k 取「最靠近共振、編號不是 2 的次方」的那一個
//  2. F#7 ~ B7：音符本身落在共振附近，突然變大聲，發聲比例降到 10%
//  3. 其他 (C7 ~ F7、C8 以上)：照舊 50%
// 實測結果：C3 ~ F#9 可用 (C3 ~ B3 偏弱、第 4 八度專心聽才正確，主旋律建議 C5 以上)；C1 ~ B2 無法發出正確音高
// ----------------------------------------------------------------------------
#define BUZZER_RESONANCE_HZ      2700u      // 諧波消除的目標共振 (2026-11-22 由手機量到的 2960 改成 2700)
#define BUZZER_CAL_SHAPE_BELOW   NOTE_C7    // 低於這個音用 1/k 脈衝
#define BUZZER_CAL_SOFT_FROM     NOTE_FS7   // 從這個音起降低音量
#define BUZZER_CAL_SOFT_UNTIL    NOTE_C8    // 到這個音之前 (不含)
#define BUZZER_CAL_SOFT_DUTY     10u        // 共振附近的發聲比例 (%)
#define BUZZER_PERCENT           100u

static volatile bool s_cal_tone = true;     // 校正音色開關 (Buzzer_SetCalibratedTone)

// ----------------------------------------------------------------------------
// 全域音量 (Buzzer_SetGlobalVolume)：縮短每週期響的時間
// 實測 (2026-11-08 筆電麥克風錄音，C4~C7)：響的時間縮成原本的 100% ~ 30% 音量幾乎不變，
// 20% 約 -3dB、10% 約 -9dB、5% 約 -15dB；5% 以下接近背景雜音
// 下表把音量 0~100 每 10 一格對到「響的時間剩幾‰」，各格聽起來約差 1.7dB (離線依實測曲線算出)；
// 表與表之間取直線中間值。91~99 落在上面那段平坦區，聽起來接近 100
// ----------------------------------------------------------------------------
#define BUZZER_VOLUME_MAX        100u       // 音量上限 (開機預設)
#define BUZZER_VOLUME_STEP       10u        // 換算表每格間隔
#define BUZZER_PERMILLE          1000u      // 響的時間比例單位 ‰
#define BUZZER_US_PER_MS         1000u

static const uint16_t s_volume_permille_table[BUZZER_VOLUME_MAX / BUZZER_VOLUME_STEP + 1] = {
    //  0   10   20   30   40   50   60   70   80   90   100
        0,  50,  63,  76,  88, 103, 134, 165, 200, 260, 1000,
};

static volatile uint8_t  s_global_volume   = BUZZER_VOLUME_MAX;
static volatile uint16_t s_volume_permille = BUZZER_PERMILLE;   // 目前音量對應的比例 (‰)，中斷直接使用

// 一組 PWM 暫存器值 (PWM 高電位 = 靜音)
typedef struct {
    uint16_t cnr;   // 寫入 CNR：一週期計數 - 1
    uint16_t cmr;   // 寫入 CMR：靜音計數 - 1
    uint8_t  ppr;   // 寫入預除：預除 - 1
} Buzzer_PwmRegs;

// 每個音符的校正音色暫存器值，Buzzer_Init 時算好：換音時中斷裡不必做除法 (M0 無硬體除法，每次約 500 週期)
static Buzzer_PwmRegs s_note_regs[NOTE_COUNT + 1];

static void _Buzzer_InitGapTable(void);     // BGM 斷音表 (定義在 BGM 區段)

// 目前 PWM 實際寫入的設定；相同設定不重寫，避免每次重啟波形產生雜音
static Buzzer_PwmRegs s_hw_regs;
static volatile bool  s_hw_pwm_on = false;   // false = PWM 未輸出 (直流發聲或靜音中)

static void _Buzzer_HwOn(void) {
    _Buzzer_PinGpio(0);                                   // 直流發聲
    PWM_SET_CNR(BUZZER_PWM, BUZZER_PWM_CH, 0);            // 停止 PWM 計數 (等同 BSP PWM_Stop)
    s_hw_pwm_on = false;
}

static void _Buzzer_HwOff(void) {
    _Buzzer_PinGpio(1);                                   // 先靜音再停 PWM
    PWM_SET_CNR(BUZZER_PWM, BUZZER_PWM_CH, 0);
    s_hw_pwm_on = false;
}

static bool _Buzzer_IsPowerOfTwo(uint32_t k) {
    return k != 0 && (k & (k - 1)) == 0;
}

// 最靠近共振、且編號不是 2 的次方的諧波編號 (最靠近的剛好是八度諧波時，改取它兩旁較近的那一個)
static uint32_t _Buzzer_NonOctaveHarmonic(uint32_t freq) {
    uint32_t k = (BUZZER_RESONANCE_HZ + freq / 2) / freq;    // 最靠近共振的諧波 (四捨五入)
    if (!_Buzzer_IsPowerOfTwo(k)) return k;
    uint32_t below = (k - 1) * freq, above = (k + 1) * freq;
    return (BUZZER_RESONANCE_HZ - below <= above - BUZZER_RESONANCE_HZ) ? k - 1 : k + 1;
}

// 校正音色：一週期 cnr 個計數中要響幾個
static uint32_t _Buzzer_CalSoundCnt(uint32_t freq, uint32_t cnr) {
    if (freq < Buzzer_NoteFreqHz[BUZZER_CAL_SHAPE_BELOW]) {
        uint32_t k = _Buzzer_NonOctaveHarmonic(freq);
        if (k >= 2) return cnr / k;
    } else if (freq >= Buzzer_NoteFreqHz[BUZZER_CAL_SOFT_FROM] && freq < Buzzer_NoteFreqHz[BUZZER_CAL_SOFT_UNTIL]) {
        return cnr * BUZZER_CAL_SOFT_DUTY / BUZZER_PERCENT;
    }
    return cnr >> 1;
}

// 算出 freq 的暫存器值：calibrated = true 用校正音色，false 用一般 50% 方波
// volume_permille = 音量換算後的比例 (‰)：每週期響的時間再乘上它 (1000 = 不縮短，少做一次除法)
// 直接計算預除與週期，取代 BSP PWM_ConfigOutputChannel 的通用搜尋 (BSP 實測每次約 110us，且在 1ms 中斷內呼叫)
// 常見情況 (預除 2、音量 100) 用位移，只剩 1 次除法
static void _Buzzer_CalcRegs(uint32_t freq, bool calibrated, uint16_t volume_permille, Buzzer_PwmRegs *regs) {
    uint32_t counts   = SystemCoreClock / freq;                              // 一個週期的總計數
    uint32_t prescale = (counts + BUZZER_CNR_MAX - 1) / BUZZER_CNR_MAX;      // 讓週期計數落在 16 位元內 (除以 2 的冪 = 位移)
    if (prescale < BUZZER_PRESCALE_MIN) prescale = BUZZER_PRESCALE_MIN;
    if (prescale > BUZZER_PRESCALE_MAX) prescale = BUZZER_PRESCALE_MAX;
    uint32_t cnr = (prescale == BUZZER_PRESCALE_MIN) ? (counts >> 1) : (counts / prescale);
    if (cnr > BUZZER_CNR_MAX) cnr = BUZZER_CNR_MAX;
    if (cnr < 2) cnr = 2;

    uint32_t sound = calibrated ? _Buzzer_CalSoundCnt(freq, cnr) : (cnr >> 1);
    if (volume_permille < BUZZER_PERMILLE) sound = sound * volume_permille / BUZZER_PERMILLE;
    if (sound == 0) sound = 1;
    if (sound >= cnr) sound = cnr - 1;
    uint32_t high = cnr - sound;                                             // PWM 高電位 = 靜音

    regs->cnr = (uint16_t)(cnr - 1);
    regs->cmr = (uint16_t)(high - 1);
    regs->ppr = (uint8_t)(prescale - 1);
}

// 寫入 PWM 暫存器 (設定未變則不動)
static void _Buzzer_ApplyRegs(const Buzzer_PwmRegs *regs) {
    if (s_hw_pwm_on && regs->cnr == s_hw_regs.cnr && regs->cmr == s_hw_regs.cmr && regs->ppr == s_hw_regs.ppr) {
        return;                                                              // 設定未變：不重啟波形
    }
    // 先停再啟動計數器：預除值會立即生效，但 CNR 平常要等目前週期結束才載入 (低音一週期可達 15ms 以上)，
    // 兩者不同步時會短暫輸出完全錯誤的頻率 (實聽：雙聲部快速切換時聲音怪異)。重啟讓新設定同時生效
    BUZZER_PWM->PCR &= ~PWM_PCR_CH0EN_Msk;
    PWM_SET_PRESCALER(BUZZER_PWM, BUZZER_PWM_CH, regs->ppr);
    PWM_SET_CMR(BUZZER_PWM, BUZZER_PWM_CH, regs->cmr);
    PWM_SET_CNR(BUZZER_PWM, BUZZER_PWM_CH, regs->cnr);
    BUZZER_PWM->PCR |= PWM_PCR_CH0EN_Msk;
    SYS->ALT_MFP |= SYS_ALT_MFP_PB11_PWM4;
    SYS->GPB_MFP |= SYS_GPB_MFP_PB11_PWM4;
    s_hw_regs   = *regs;
    s_hw_pwm_on = true;
}

// 以 freq_hz 輸出校正音色；volume = 這個聲音自己的音量 0~100，與全域音量相乘後再查換算表
// (例：全域 60 x 音框 50 = 音量 30)。先相乘再查表，結果一定落在實測過的範圍內
// 蜂鳴器 Active-Low (PB11 = 0 發聲)，PWM 輸出高電位為靜音，由 _Buzzer_CalcRegs 轉換
// 頻率 0、音量 0 或全域音量 0 時靜音
void Buzzer_HwOutput(uint32_t freq_hz, uint8_t volume) {
    if (freq_hz == 0 || volume == 0 || s_global_volume == 0) {
        _Buzzer_HwOff();
        return;
    }
    uint16_t permille = s_volume_permille;    // 音量 100：直接用全域音量的比例 (不做除法)
    if (volume < BUZZER_VOLUME_MAX) {
        uint32_t combined = (uint32_t)s_global_volume * volume / BUZZER_VOLUME_MAX;
        if (combined == 0) {
            _Buzzer_HwOff();                  // 相乘後不到 1 = 靜音
            return;
        }
        permille = Buzzer_VolumeToPermille((uint8_t)combined);
    }
    Buzzer_PwmRegs regs;
    _Buzzer_CalcRegs(freq_hz, s_cal_tone, permille, &regs);
    _Buzzer_ApplyRegs(&regs);
}

// 播放音符編號 (1 ~ NOTE_COUNT) 的標準音色；REST、超出範圍或全域音量 0 為靜音
// 校正音色開啟時直接用算好的暫存器值 (不做除法；Buzzer_Init 與 Buzzer_SetGlobalVolume 負責更新)
void Buzzer_HwOutputNote(uint8_t note) {
    if (note == REST || note > NOTE_COUNT || s_global_volume == 0) {
        _Buzzer_HwOff();
        return;
    }
    if (s_cal_tone) _Buzzer_ApplyRegs(&s_note_regs[note]);
    else            Buzzer_HwOutput(Buzzer_NoteFreqHz[note], BUZZER_VOLUME_MAX);
}

void Buzzer_SetCalibratedTone(bool enable) {
    s_cal_tone = enable;     // 下一次換音生效
}

// 音量 -> 響的時間比例 (‰)：查每 10 一格的換算表，表與表之間取直線中間值
uint16_t Buzzer_VolumeToPermille(uint8_t volume) {
    if (volume > BUZZER_VOLUME_MAX) volume = BUZZER_VOLUME_MAX;   // 公開函式：超過上限當上限 (查表不出界)
    uint8_t idx  = volume / BUZZER_VOLUME_STEP;
    uint8_t frac = volume % BUZZER_VOLUME_STEP;
    if (frac == 0) return s_volume_permille_table[idx];
    int32_t lo = s_volume_permille_table[idx];
    int32_t hi = s_volume_permille_table[idx + 1];
    return (uint16_t)(lo + (hi - lo) * frac / (int32_t)BUZZER_VOLUME_STEP);
}

// 依目前音量重算每個音符的校正音色 (主程式執行，約 1ms)；每個音符各自關中斷寫入，
// 中斷換音時不會讀到寫一半的設定
static void _Buzzer_BuildNoteRegs(void) {
    for (uint8_t note = 1; note <= NOTE_COUNT; note++) {
        Buzzer_PwmRegs regs;
        _Buzzer_CalcRegs(Buzzer_NoteFreqHz[note], true, s_volume_permille, &regs);
        uint32_t primask = Irq_Lock();
        s_note_regs[note] = regs;
        Irq_Unlock(primask);
    }
}

void Buzzer_SetGlobalVolume(uint8_t volume) {
    if (volume > BUZZER_VOLUME_MAX) volume = BUZZER_VOLUME_MAX;
    if (volume == s_global_volume) return;   // 沒變：不重算音符表 (106 個音符各含除法，共約 1ms；旋鈕每圈都呼叫時不拖慢主迴圈)
    uint32_t primask = Irq_Lock();
    s_global_volume   = volume;
    s_volume_permille = Buzzer_VolumeToPermille(volume);
    Irq_Unlock(primask);
    _Buzzer_BuildNoteRegs();     // 下一次換音生效
}

uint8_t Buzzer_GetGlobalVolume(void) {
    return s_global_volume;
}

/* ============================================================================
 * 1. 直通層 (Direct)
 * ============================================================================
 */
void Buzzer_Init(void) {
    // 1. 設定 PB.11 為 GPIO 輸出，預設高電位 (Active-Low 靜音)
    PB11 = 1;
    GPIO_SetMode(PB, BIT11, GPIO_PMD_OUTPUT);
    _Buzzer_PinGpio(1);

    // 2. 開啟 PWMB (PWM4/5) 模組時脈
    CLK_EnableModuleClock(PWM45_MODULE);
    CLK_SetModuleClock(PWM45_MODULE, CLK_CLKSEL2_PWM45_S_HCLK, 0);

    // 3. 一次性設定 PWM4：除頻 1、邊緣對齊自動重載 (須在寫 CNR 之前設定)、輸出致能、啟動
    //    之後每次換音只寫預除 / CMR / CNR；CNR = 0 時計數器停止
    PWM_SET_DIVIDER(BUZZER_PWM, BUZZER_PWM_CH, PWM_CLK_DIV_1);
    BUZZER_PWM->PCR &= ~PWM_PCR_PWM01TYPE_Msk;
    BUZZER_PWM->PCR |= PWM_PCR_CH0MOD_Msk;
    PWM_SET_CNR(BUZZER_PWM, BUZZER_PWM_CH, 0);
    PWM_EnableOutput(BUZZER_PWM, PWM_CH_0_MASK);
    PWM_Start(BUZZER_PWM, PWM_CH_0_MASK);

    // 4. 預先算好每個音符的校正音色 (需在系統時脈設定之後：Board_Init 先設時脈再呼叫本函式)
    //    依目前全域音量 (開機 100)
    _Buzzer_BuildNoteRegs();
    _Buzzer_InitGapTable();

    Buzzer_Async_Stop();
}

void Buzzer_On(void) {
    // 直通層優先：停止所有背景聲音
    Buzzer_Async_Stop();
    _Buzzer_HwOn();
}

void Buzzer_Off(void) {
    Buzzer_Async_Stop();
    _Buzzer_HwOff();
}

void Buzzer_StartFreq(uint32_t freq_hz, uint8_t volume) {
    // 只在有背景聲音時才停：Async_Stop 會先靜音，每次都呼叫會讓連續相同設定也重啟波形 (雜音)
    if (Buzzer_Async_IsBusy()) Buzzer_Async_Stop();
    Buzzer_HwOutput(freq_hz, volume);
}

// ----------------------------------------------------------------------------
// BGM 音符推進內部函式
// ----------------------------------------------------------------------------
// 斷音 (音尾靜音) 依音高決定：4 個週期，最少 2ms，無條件進位到整數 ms
// 實測 (Bench/App_BuzzerRepeatGap)：同音連打要靜音約 3~4 個週期才聽得出分開 (C4 12ms、C5 8ms、C6 以上 1ms)
// 低音校正音色每週期只響一小段，本來就有大段靜音，太短的空隙聽不出來
#define BUZZER_BGM_GAP_PERIODS    4u
#define BUZZER_BGM_GAP_MIN_MS     2u
#define BUZZER_HALVES_PER_PERIOD  2u

// 每個音符的斷音長度 (ms)，Buzzer_Init 時由半週期表算好：中斷裡不做除法
static uint8_t s_note_gap_ms[NOTE_COUNT + 1];

static void _Buzzer_InitGapTable(void) {
    s_note_gap_ms[REST] = 0;                               // 休止符本來就無聲
    for (uint8_t note = 1; note <= NOTE_COUNT; note++) {
        uint32_t us = (uint32_t)Buzzer_NoteHalfPeriodUs[note] * BUZZER_HALVES_PER_PERIOD * BUZZER_BGM_GAP_PERIODS;
        uint32_t ms = (us + BUZZER_US_PER_MS - 1u) / BUZZER_US_PER_MS;   // 無條件進位
        s_note_gap_ms[note] = (uint8_t)((ms < BUZZER_BGM_GAP_MIN_MS) ? BUZZER_BGM_GAP_MIN_MS : ms);
    }
}

// 音符的音尾空隙 (ms)；REST 或超出範圍 = 0 (Buzzer_Music 共用同一張表)
uint8_t Buzzer_NoteGapMs(uint8_t note) {
    return (note <= NOTE_COUNT) ? s_note_gap_ms[note] : 0u;
}

// 簡單音效或音框音效正在發聲
static bool _Buzzer_SfxSounding(void) {
    return s_sfx_state != SFX_NONE || Buzzer_SFX_IsBusy();
}

// BGM 正在出聲 (有在播且沒暫停)
static bool _Buzzer_BgmSounding(void) {
    return s_bgm_state != BGM_STOPPED && !s_bgm_paused;
}

// 關鍵搶佔判斷：只有在當前沒有音效發聲時，BGM 才能寫入硬體
static bool _Buzzer_BgmOwnsHw(void) {
    return !_Buzzer_SfxSounding();
}

// 從 idx 起找下一個長度非 0 的音符開始播放；超過結尾則重播 (次數未用完) 或停止
static void _Buzzer_BgmPlayFrom(uint16_t idx) {
    for (uint16_t tries = 0; tries < s_bgm_length; tries++, idx++) {
        if (idx >= s_bgm_length) {
            if (s_bgm_loops_left != 0 && --s_bgm_loops_left == 0) break;   // 播完指定次數
            idx = 0;
        }
        uint16_t total_ms = s_bgm_durations[idx];
        if (total_ms == 0) continue;                       // 長度 0 的音符直接跳過

        uint8_t  note = s_bgm_notes[idx];
        uint16_t gap  = (note <= NOTE_COUNT) ? s_note_gap_ms[note] : 0u;
        if (gap >= total_ms) gap = 0;                      // 太短的音符不留斷音 (避免 total - gap 無號數倒數溢位)

        s_bgm_idx      = idx;
        s_bgm_gap_ms   = gap;
        s_bgm_timer_ms = total_ms - gap;
        s_bgm_state    = BGM_PLAYING_NOTE;

        if (_Buzzer_BgmOwnsHw()) {
            Buzzer_HwOutputNote(note);
        }
        return;
    }
    Buzzer_Async_StopBGM();
}

// BGM 時間軸推進 1ms：發聲段結束 -> 斷音段 -> 下一個音符 (被音效搶佔時只走時間、不寫硬體)
static void _Buzzer_BgmTick(void) {
    if (!_Buzzer_BgmSounding()) return;
    if (s_bgm_timer_ms > 0) s_bgm_timer_ms--;
    if (s_bgm_timer_ms != 0) return;

    if (s_bgm_state == BGM_PLAYING_NOTE && s_bgm_gap_ms > 0) {
        s_bgm_state    = BGM_NOTE_GAP;
        s_bgm_timer_ms = s_bgm_gap_ms;
        if (_Buzzer_BgmOwnsHw()) _Buzzer_HwOff();
    } else {
        _Buzzer_BgmPlayFrom(s_bgm_idx + 1);
    }
}

/* ============================================================================
 * 2. 阻塞層 (Sync)
 * ============================================================================
 */
void Buzzer_Sync_Beep(uint32_t duration_ms) {
    if (duration_ms == 0) duration_ms = BUZZER_DEFAULT_BEEP_MS;
    Buzzer_Async_Stop();
    _Buzzer_HwOn();
    CLK_SysTickLongDelay(duration_ms * BUZZER_US_PER_MS);
    _Buzzer_HwOff();
}

void Buzzer_Sync_PlayTone(uint8_t note, uint32_t duration_ms) {
    if (duration_ms == 0) duration_ms = BUZZER_DEFAULT_TONE_MS;
    Buzzer_Async_Stop();
    Buzzer_HwOutputNote(note);                 // REST 或超出範圍 = 靜音等待
    CLK_SysTickLongDelay(duration_ms * BUZZER_US_PER_MS);
    _Buzzer_HwOff();
}

/* ============================================================================
 * 3. 引擎層 (Async)
 * ============================================================================
 */

// --- 簡單音效軌 (高優先級，搶佔 BGM 硬體輸出) ---
// 簡單音效與音框音效同時只有一個：後播的贏 (開始時停掉另一個)

void Buzzer_Async_Beep(uint32_t duration_ms) {
    if (duration_ms == 0) duration_ms = BUZZER_DEFAULT_BEEP_MS;

    uint32_t primask = Irq_Lock();
    Buzzer_SFX_Halt();
    s_sfx_timer_ms = duration_ms;
    s_sfx_state    = SFX_BEEP;
    _Buzzer_HwOn(); // 搶佔硬體
    Irq_Unlock(primask);
}

void Buzzer_Async_Beeps(uint32_t on_ms, uint32_t off_ms, uint8_t count) {
    if (on_ms == 0)  on_ms  = BUZZER_DEFAULT_BEEP_MS;
    if (off_ms == 0) off_ms = BUZZER_DEFAULT_BEEP_MS;

    uint32_t primask = Irq_Lock();
    Buzzer_SFX_Halt();
    s_sfx_rem_count = count;
    s_sfx_on_ms     = on_ms;
    s_sfx_off_ms    = off_ms;
    s_sfx_timer_ms  = on_ms;
    s_sfx_state     = SFX_PATTERN_ON;
    _Buzzer_HwOn();
    Irq_Unlock(primask);
}

void Buzzer_Async_PlayTone(uint8_t note, uint32_t duration_ms) {
    if (duration_ms == 0) duration_ms = BUZZER_DEFAULT_TONE_MS;

    uint32_t primask = Irq_Lock();
    Buzzer_SFX_Halt();
    s_sfx_timer_ms = duration_ms;
    s_sfx_state    = SFX_TONE;
    Buzzer_HwOutputNote(note);
    Irq_Unlock(primask);
}

// --- BGM 音樂軌 (低優先級) ---

void Buzzer_Async_PlayBGM(const uint8_t *notes, const uint16_t *durations_ms, uint16_t len, uint8_t count) {
    if (!notes || !durations_ms || len == 0) {
        Buzzer_Async_StopBGM();
        return;
    }

    uint32_t primask = Irq_Lock();
    s_bgm_state      = BGM_STOPPED;   // 先關門：中斷不會用「新樂譜 + 舊索引」讀出界
    s_bgm_notes      = notes;
    s_bgm_durations  = durations_ms;
    s_bgm_length     = len;
    s_bgm_idx        = 0;
    s_bgm_loops_left = count;
    s_bgm_paused     = false;         // 換歌 = 解除暫停
    _Buzzer_BgmPlayFrom(0);           // 設好第一個音符後才開門 (state = PLAYING)
    Irq_Unlock(primask);
}

// --- 控制與查詢 ---
// 主程式呼叫的停止函式都整段關中斷：多個共用狀態與 PWM / 腳位一起改，1ms 心跳不會插在中間寫硬體
// (Irq_Lock 可巢狀，心跳裡呼叫也沒問題)

void Buzzer_ResumeBGM(void) {
    // 音效結束：若有被暫停的 BGM，立即切回 BGM 音符
    uint32_t primask = Irq_Lock();
    const uint8_t *notes = s_bgm_notes;    // 只讀一次 (volatile)
    if (s_bgm_state == BGM_PLAYING_NOTE && !s_bgm_paused && notes != NULL) {
        Buzzer_HwOutputNote(notes[s_bgm_idx]);
    } else {
        _Buzzer_HwOff();
    }
    Irq_Unlock(primask);
}

// 只停簡單音效 (不動音框音效)
void Buzzer_StopSimpleSFX(void) {
    s_sfx_state     = SFX_NONE;
    s_sfx_timer_ms  = 0;
    s_sfx_rem_count = 0;
}

void Buzzer_Async_StopSFX(void) {
    uint32_t primask = Irq_Lock();
    // 沒有音效在響就不碰硬體：否則會切掉 Buzzer_On / StartFreq 的常響，分時音色的 Buzzer_Music 也要到換音才恢復
    const bool sounding = _Buzzer_SfxSounding();
    Buzzer_StopSimpleSFX();
    Buzzer_SFX_Halt();     // 音框音效 (不會自己接回 BGM)
    if (sounding) Buzzer_ResumeBGM();
    Irq_Unlock(primask);
}

void Buzzer_Async_StopBGM(void) {
    uint32_t primask = Irq_Lock();
    const bool playing = _Buzzer_BgmSounding();   // 沒在響 (沒播或暫停) 就不碰硬體 (理由同 Buzzer_Async_StopSFX)
    s_bgm_state      = BGM_STOPPED;
    s_bgm_paused     = false;
    s_bgm_notes      = NULL;
    s_bgm_durations  = NULL;
    s_bgm_length     = 0;
    s_bgm_idx        = 0;
    s_bgm_timer_ms   = 0;
    s_bgm_loops_left = 0;

    // 有在播、且此時沒有音效在響，立刻靜音硬體
    if (playing && _Buzzer_BgmOwnsHw()) {
        _Buzzer_HwOff();
    }
    Irq_Unlock(primask);
}

void Buzzer_Async_PauseBGM(void) {
    uint32_t primask = Irq_Lock();
    if (_Buzzer_BgmSounding()) {
        s_bgm_paused = true;                           // 先設旗標：之後心跳不推進、音效結束也不接回
        if (_Buzzer_BgmOwnsHw()) _Buzzer_HwOff();      // 音效在響時不打斷它
    }
    Irq_Unlock(primask);
}

void Buzzer_Async_ResumeBGM(void) {
    uint32_t primask = Irq_Lock();
    if (s_bgm_paused) {
        s_bgm_paused = false;
        if (_Buzzer_BgmOwnsHw()) Buzzer_ResumeBGM();   // 從同一個音的剩餘時間接著響 (斷音中則維持靜音)
    }
    Irq_Unlock(primask);
}

bool Buzzer_Async_IsBGMPaused(void) {
    return s_bgm_paused;
}

void Buzzer_Async_Stop(void) {
    uint32_t primask = Irq_Lock();
    Buzzer_StopSimpleSFX();
    Buzzer_SFX_Halt();
    Buzzer_Async_StopBGM();
    Buzzer_Music_Stop();
    _Buzzer_HwOff();
    Irq_Unlock(primask);
}

bool Buzzer_IsHwClaimed(void) {
    // 暫停中的 BGM 不佔蜂鳴器 (靜音，讓 Buzzer_Music 出聲)
    return _Buzzer_SfxSounding() || _Buzzer_BgmSounding();
}

bool Buzzer_Async_IsBusy(void) {
    return Buzzer_IsHwClaimed() || s_bgm_state != BGM_STOPPED || Buzzer_Music_IsBusy();   // 暫停中的 BGM 也算
}

uint16_t Buzzer_Async_GetBGMIndex(void) {
    return s_bgm_idx;
}

/* ============================================================================
 * 4. 背景心跳任務 (Heartbeat Hook) - 遵守 ISR 零重運算規範 (<0.8us)
 * ============================================================================
 */
// 簡單音效 (Beep / Beeps / PlayTone) 推進 1ms；到期自動接回 BGM
static void _Buzzer_SimpleSfxTick(void) {
    if (s_sfx_timer_ms > 0) {
        s_sfx_timer_ms--;
    }
    if (s_sfx_timer_ms != 0) return;

    if (s_sfx_state == SFX_PATTERN_ON) {
        // 剩餘聲數 0 = 無限；否則扣一聲，扣完結束
        if (s_sfx_rem_count == 0 || --s_sfx_rem_count > 0) {
            s_sfx_state    = SFX_PATTERN_OFF;
            s_sfx_timer_ms = s_sfx_off_ms;
            _Buzzer_HwOff();
        } else {
            Buzzer_StopSimpleSFX();         // 結束連響，自動接回 BGM
            Buzzer_ResumeBGM();
        }
    } else if (s_sfx_state == SFX_PATTERN_OFF) {
        s_sfx_state    = SFX_PATTERN_ON;
        s_sfx_timer_ms = s_sfx_on_ms;
        _Buzzer_HwOn();
    } else {
        Buzzer_StopSimpleSFX();             // 單次 BEEP 或 TONE 到期，自動接回 BGM
        Buzzer_ResumeBGM();
    }
}

void Buzzer_Task_1ms(void) {
    bool bgm_frozen = false;

    if (Buzzer_SFX_IsBusy()) {
        // [最高優先級] 音框音效：硬體由音框音效主導，BGM 與 Buzzer_Music 時間軸照走 (節拍不延後)
        Buzzer_SFX_Task_1ms();
    } else if (s_sfx_state != SFX_NONE) {
        // 簡單音效：BGM 時間軸凍結 (結束後從被打斷的音符續播，不漏旋律)
        _Buzzer_SimpleSfxTick();
        bgm_frozen = true;
    }

    // BGM 背景音樂
    if (!bgm_frozen) {
        _Buzzer_BgmTick();
    }

    // 多聲部音樂播放器 (Buzzer_Music)：一律推進 (節拍不延後)，被音效搶佔時自動讓出硬體
    Buzzer_Music_Task_1ms();
}
