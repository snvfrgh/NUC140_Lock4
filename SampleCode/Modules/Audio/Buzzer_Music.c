#include "Buzzer.h"
#include "Buzzer_Internal.h"
#include "NUC100Series.h"
#include <stddef.h>
#include "Irq.h"
#include "Timer0.h"   // Board_GetTime_ms：時間軸照真實經過的毫秒走

// ============================================================================
// PFM 腳位脈衝混音 (依據 Bench/App_BuzzerMix.c、App_BuzzerMixListen.c 的麥克風量測與試聽)
// 每個聲部以自己的頻率發短脈衝；任何一個聲部在脈衝中就發聲 (OR 混音)
// 雙脈衝 (只有 C5 ~ D7)：同樣寬度的脈衝響兩次，第二次晚 160us 開始，每個聲部在約 3kHz 自己抵消
// (2026-11-22 試聽 + 錄音：大三和弦根音第 5 諧波 2935Hz 與三度音諧波 2960Hz 在蜂鳴器最響的頻段互拍 25~29Hz =
//  規律尖叫；雙脈衝 160~185us 都消得掉，試聽選 160us；見 Bench/App_BuzzerMixListen.c 第 3 輪)
// 2026-11-23 錄音比較 (SGL 交錯對照，2 輪重現)：
//   - 兩次都用完整寬度 (不是各半)：卡農整體音量和單脈衝一樣 (+1dB)，尖叫仍降約 19dB；各半寬時小約 2dB，耳朵聽要音量 90~95 才等於單脈衝 75
//   - D7 以上單脈衝：基頻靠近 3125Hz 抵消點 (雙脈衝時 A7 ~ C8 小 9 ~ 15dB)
//   - 低音：雙脈衝把 3kHz 附近抵消後只剩 6kHz 一帶 (試聽：多一種沙沙聲)；但歌曲裡一半的尖叫來自兩個都在 C5 以下的音
//     (樂譜統計：C5 起剩 50%、G3 起 6.5%、全部 0%)；使用者選定 C5 起 (2026-11-23)，低音保留原音色
// 每次最長 160us (計算，未錄音)：再長兩次會連在一起，就不再抵消 (剛好 160us = 連成一個 320us，仍然抵消)
// 事件計時：TIMER2 連續計數 (12MHz)，比較值設在「下一個要開或關的時間」才中斷，
// 脈衝長度精確到 0.1us (固定取樣會被量化成取樣間隔的倍數，無法做音量)
// 主力音色：脈衝寬度依週期縮放 (F#6 = 80us)，再乘聲部比例 (樂譜 voice_level x Buzzer_Music_SetVoiceLevel)；
// 預設主旋律 100%、其他聲部 (含低音) 50% (2026-11-08 試聽：低音完整寬度會蓋過主旋律，減半剛好把主旋律還回來)
// 音量：強弱表 x 全域音量，查全域音量換算表 (與一般單音同一張) 得到「每週期最多響多久」，
// 比它長的脈衝截短後再乘聲部比例，所以比例 100 的聲部跟一般單音一樣大聲；音量 100 不截短
// ============================================================================
#define MUSIC_US_PER_S         1000000u
#define MUSIC_TIMER_HZ         __HXT                             // TIMER2 時脈：外部 12MHz 石英，不除頻
#define MUSIC_CNT_PER_US       (MUSIC_TIMER_HZ / MUSIC_US_PER_S)
#define MUSIC_CNT_MASK         0xFFFFFFu                         // 24 位元計數器，約 1.4 秒繞一圈
#define MUSIC_CNT_HALF         0x800000u                         // 距離超過半圈 = 時間已經過了
#define MUSIC_CMP_MIN          2u                                // 比較值最小合法值
#define MUSIC_DUE_CNT          (MUSIC_CNT_PER_US / 2u)           // 0.5us 內的事件當作現在處理
#define MUSIC_SPIN_CNT         (4u * MUSIC_CNT_PER_US)           // 4us 內的事件不出中斷直接等 (進出中斷本身就要這麼久)
#define MUSIC_WIDTH_US         80u                               // 參考音的脈衝寬度
#define MUSIC_WIDTH_REF_NOTE   NOTE_FS6                          // 參考音：其他音的寬度按週期比例放大縮小
#define MUSIC_WIDTH_MIN_CNT    MUSIC_CNT_PER_US                  // 脈衝最短 1us
#define MUSIC_DOUBLE_GAP_CNT   (160u * MUSIC_CNT_PER_US)         // 雙脈衝：第二次比第一次晚多久開始 (也是每次的最長寬度)
#define MUSIC_DOUBLE_NOTE_LO   NOTE_C5                           // 雙脈衝的音高範圍 (含頭尾)；範圍外單脈衝
#define MUSIC_DOUBLE_NOTE_HI   NOTE_D7
#define MUSIC_PIN_SOUND        0                                 // 蜂鳴器 Active-Low：PB11 = 0 發聲
#define MUSIC_PIN_SILENT       1
#define MUSIC_PERMILLE         1000u                             // 音量比例單位 ‰
#define MUSIC_VOLUME_MAX       100u
#define MUSIC_VOL_FULL_US      370u                              // 全域音量換算表的 1000‰ = 一般單音 (PWM 校正音色) 每週期響的時間，
                                                                 // C7 以下約 1/2700 秒 (BUZZER_RESONANCE_HZ 的週期)；Buzzer.c 校正音色
#define MUSIC_WIDTH_NO_CAP     UINT32_MAX                        // 音量 100：不截短，保持主力音色
#define MUSIC_TDM_SLICE_MS     5u                                // 分時音色：每個聲部輪流響 5ms
#define MUSIC_NOTE_UNKNOWN     0xFFu                             // 分時音色：硬體目前輸出不明 (下次一定重寫)

// 時間軸：每毫秒累加 BPM x 100 x 48 x 倍率 個單位，滿 MUSIC_TICK_DEN 前進一格 (整數，長時間不漂移)；
// 不到一格的部分另外換成 Q16 給音尾空隙與位置回報用
#define MUSIC_MS_PER_MIN       60000u
#define MUSIC_TICK_DEN         (MUSIC_MS_PER_MIN * BUZZER_MUSIC_BPM_SCALE * BUZZER_MUSIC_SPEED_DEFAULT)
#define MUSIC_TICK_FRAC_BITS   16u
#define MUSIC_TICK_NEVER       UINT32_MAX                        // 聲部已播完
#define MUSIC_US_PER_TICK_X    (MUSIC_MS_PER_MIN * 1000ull * BUZZER_MUSIC_BPM_SCALE / BUZZER_MUSIC_TICKS_PER_BEAT)
                                                                 // 一格的 us = 本值 / (BPM x 100)
#define MUSIC_BEATS_DEFAULT    4u                                // 變速表拍號寫 0 時當 4 拍

// 音尾空隙：單聲部同 BGM (4 個週期，最少 2ms)；多聲部時其他聲部的脈衝會把短空隙蓋掉，
// 試聽 (低音減半、120 BPM 同音連打) 要 21ms 才分得開。空隙最多佔音長的 1/4，短音才不會被吃掉
#define MUSIC_MULTI_GAP_MS     21u                               // 2 聲部以上的最短空隙
#define MUSIC_GAP_MAX_SHIFT    2u                                // 空隙上限 = 音長 >> 2 (1/4)

// ----------------------------------------------------------------------------
// 脈衝中斷與 1ms 心跳共用 (心跳改寫時關中斷，見 _Music_VoiceSet)
// 時間都是 TIMER2 的 24 位元計數值
// ----------------------------------------------------------------------------
// 各聲部的脈衝排程：中斷 (優先權 0) 讀寫；主程式只在關中斷時寫 (Irq_Lock 是編譯器屏障)，或一次寫一個值 (不會被切一半)，
// 從不讀中斷寫的值，所以不用 volatile (volatile 會讓中斷每次重讀、慢 3 ~ 7%)
static uint32_t          s_period[BUZZER_MUSIC_VOICE_MAX];  // 週期 (計數；0 = 這個聲部不發聲)
static uint32_t          s_width[BUZZER_MUSIC_VOICE_MAX];   // 脈衝寬度 (計數；雙脈衝時每一次的寬度，最長 MUSIC_DOUBLE_GAP_CNT)
static uint32_t          s_on_at[BUZZER_MUSIC_VOICE_MAX];   // 下一個脈衝開始的時間
static uint32_t          s_off_at[BUZZER_MUSIC_VOICE_MAX];  // 目前這一次脈衝結束的時間
static bool              s_on[BUZZER_MUSIC_VOICE_MAX];      // 正在脈衝中
static uint32_t          s_half[BUZZER_MUSIC_VOICE_MAX];    // 雙脈衝第二次的寬度 (脈衝開始時決定)
static uint32_t          s_echo_at[BUZZER_MUSIC_VOICE_MAX]; // 雙脈衝第二次開始的時間
static bool              s_echo[BUZZER_MUSIC_VOICE_MAX];    // 雙脈衝第二次還沒開始
static bool              s_dbl_v[BUZZER_MUSIC_VOICE_MAX];   // 目前的音在雙脈衝範圍內 (換音時決定)
static volatile bool     s_pulse_on = false;               // false = 中斷不碰 PB11 (停止後殘留的中斷也不會寫腳位)
static volatile bool     s_paused   = false;               // 暫停中：時間軸與 TIMER2 都停住，不寫 PB11

static bool s_timer_ready = false;                          // TIMER2 時脈與中斷已設定

// ----------------------------------------------------------------------------
// 播放狀態 (1ms 心跳推進；主程式只在 Play / Stop 時改)
// 樂曲指標也須 volatile：心跳中斷會讀取，-Os 下非 volatile 的指標寫入可能被挪動順序
// ----------------------------------------------------------------------------
static const Buzzer_MusicSong * volatile s_song = NULL;    // NULL = 停止
static uint16_t s_idx[BUZZER_MUSIC_VOICE_MAX];             // 各聲部目前的音符
static uint32_t s_end_tick[BUZZER_MUSIC_VOICE_MAX];        // 各聲部目前音符結束在第幾格
static uint32_t s_gap_q16[BUZZER_MUSIC_VOICE_MAX];         // 各聲部目前音符的音尾空隙 (Q16 格；0 = 不留：圓滑或休止)
static bool     s_in_gap[BUZZER_MUSIC_VOICE_MAX];          // 已進入音尾空隙 (已靜音)
static uint32_t s_tick;                                    // 目前播到第幾格
static uint32_t s_tick_acc;                                // 不到一格的部分 (單位 1 / MUSIC_TICK_DEN 格)
static uint32_t s_tick_step;                               // 每毫秒累加多少 (單位同上)
static uint32_t s_tick_per_ms;                             // 每毫秒前進幾格 (Q16，算音尾空隙用)
static uint32_t s_song_end;                                // 已播完的聲部最晚結束在第幾格 (反覆時從這裡接回曲首)
static uint8_t  s_tempo_idx;                               // 目前用變速表第幾筆

// 位置換算用的狀態：只記「目前這一筆變速」與之前累計的結果，每換一筆變速更新一次 (_Music_ClockEnter)。
// 查小節 / 拍 / 樂譜時間都只看這裡，不必從變速表第 1 筆重算，也不需要整張變速表留在記憶體
typedef struct {
    uint32_t seg_tick;                 // 目前這一筆變速從第幾格開始
    uint16_t seg_bpm_x100;             // 目前這一筆變速的 BPM x 100
    uint64_t seg_us;                   // seg_tick 在樂譜時間的第幾 us (原速)
    uint32_t bar_tick;                 // 目前的拍號從第幾格開始
    uint32_t bar_count;                // bar_tick 之前已經有幾個小節
    uint32_t bar_ticks;                // 目前的拍號一小節幾格
} Music_Clock;
static Music_Clock s_clock;

static uint8_t  s_dyn_idx;                                 // 目前用強弱表第幾筆
static uint8_t  s_dyn_volume;                              // 目前強弱表音量 (0 ~ 100)
static uint8_t  s_global_seen;                             // 上次套用時的全域音量 (改變時重算寬度)
static uint32_t s_width_cap;                               // 主旋律脈衝寬度上限 (計數；0 = 靜音、MUSIC_WIDTH_NO_CAP = 不截短)
static uint32_t s_base_width[BUZZER_MUSIC_VOICE_MAX];      // 各聲部目前音符在音量 100、比例 100 的寬度 (計數；0 = 不發聲)
static volatile uint8_t s_level_rt[BUZZER_MUSIC_VOICE_MAX] = {  // 聲部比例的執行中倍率 % (Buzzer_Music_SetVoiceLevel)
    BUZZER_MUSIC_LEVEL_MAX, BUZZER_MUSIC_LEVEL_MAX, BUZZER_MUSIC_LEVEL_MAX, BUZZER_MUSIC_LEVEL_MAX
};
static volatile bool    s_level_dirty;                     // 執行中倍率改過，心跳要重算聲部比例
static uint8_t  s_level[BUZZER_MUSIC_VOICE_MAX];           // 各聲部實際比例 % = 樂譜 voice_level x 執行中倍率
static uint8_t  s_loops_left;                              // 剩餘播放次數 (0 = 無限)
static volatile uint16_t s_speed = BUZZER_MUSIC_SPEED_DEFAULT;   // 整體速度倍率 % (Buzzer_Music_SetSpeed)
static uint16_t s_speed_seen;                              // 目前時間軸用的倍率 (改變時重算速度)
static uint32_t s_beat_seen;                               // 已回報到第幾拍 (從曲首算，每拍 48 格)
static volatile uint8_t s_beat_pending;                    // 待回報的拍號 (1 ~ 拍號；0 = 沒有新拍)
static volatile Buzzer_MusicTimbre s_timbre = BUZZER_MUSIC_TIMBRE_MIX;   // Buzzer_Music_SetTimbre 設定 (下次 Play 生效)
static Buzzer_MusicTimbre s_play_timbre = BUZZER_MUSIC_TIMBRE_MIX;       // 這首歌用的音色
static uint8_t  s_cur_note[BUZZER_MUSIC_VOICE_MAX];        // 各聲部目前的音 (REST = 休止或已播完)
static uint8_t  s_tdm_voice;                              // 分時音色：目前輪到的聲部
static uint8_t  s_tdm_left_ms;                            // 分時音色：這個聲部還能響幾 ms
static uint8_t  s_tdm_out_note = MUSIC_NOTE_UNKNOWN;      // 分時音色：硬體目前輸出的音
static uint8_t  s_tdm_out_vol;                            // 分時音色：硬體目前輸出的強弱表音量

// ----------------------------------------------------------------------------
// 串流樂曲 (Buzzer_Music_PlayStream)：資料放在呼叫者提供的緩衝區 (2 個區塊輪流用)，
// 主程式一次補一整個區塊 (只改 s_st_wr)，心跳一格一格取用 (只改 s_st_rd)；兩個都是不回繞的累計格數，
// 相減 = 緩衝區裡還有幾格，除以緩衝區格數的餘數 = 在緩衝區的第幾格 (16 位元讀寫不會被中斷切一半)
// 播放中 s_song 指向 s_st_song (只有聲部數、聲部比例、曲首那一筆變速與強弱)，其餘流程與陣列樂曲共用
// ----------------------------------------------------------------------------
#define MUSIC_ST_BLOCK_SLOTS   (BUZZER_MUSIC_STREAM_BLOCK_BYTES / BUZZER_MUSIC_STREAM_SLOT_BYTES)   // 一個區塊幾格
#define MUSIC_ST_BUF_SLOTS     (BUZZER_MUSIC_STREAM_BUF_BYTES / BUZZER_MUSIC_STREAM_SLOT_BYTES)     // 緩衝區幾格
#define MUSIC_ST_WIDE_SLOTS    2u                                // 變速 / 強弱佔 2 格
static uint8_t * volatile s_st_buf = NULL;                 // 緩衝區；NULL = 目前不是串流樂曲
static volatile uint16_t  s_st_rd;                         // 心跳已取用幾格
static volatile uint16_t  s_st_wr;                         // 主程式已補進幾格 (區塊格數的倍數)
static volatile bool      s_st_starved;                    // 資料還沒到：時間軸停住等
static volatile uint16_t  s_st_underruns;                  // 播到一半資料沒跟上的次數
static Buzzer_MusicSong    s_st_song;
static Buzzer_MusicTempo   s_st_tempo;                     // 曲首的速度與拍號
static Buzzer_MusicDynamic s_st_dynamic;                   // 曲首的強弱

// 中斷與心跳的小步驟：強制展開 (不多佔堆疊，中斷不多花呼叫時間)
#define MUSIC_INLINE           static inline __attribute__((always_inline))
#define MUSIC_NO_EVENT         MUSIC_CNT_HALF                    // _Music_PulseAll：沒有發聲中的聲部

// 時間 t 已經到了 (含 0.5us 內即將到)：t 在 now 之後超過半圈視為已過
static inline bool _Music_Due(uint32_t t, uint32_t now) {
    uint32_t d = (t - now) & MUSIC_CNT_MASK;
    return d <= MUSIC_DUE_CNT || d >= MUSIC_CNT_HALF;
}

// 聲部 v 的脈衝開始時間到了：排下一個脈衝，寬度不是 0 就開始響 (雙脈衝的第二次晚 MUSIC_DOUBLE_GAP_CNT)
// 中斷被延後超過一個週期：從現在重新起算，跳過來不及的脈衝 (不追趕，追趕 = 腳位快速開關的刺耳短音)
MUSIC_INLINE void _Music_PulseBegin(uint8_t v, uint32_t now) {
    uint32_t start = s_on_at[v];
    uint32_t late  = (now - start) & MUSIC_CNT_MASK;
    if (late < MUSIC_CNT_HALF && late >= s_period[v]) start = now;
    s_on_at[v] = (start + s_period[v]) & MUSIC_CNT_MASK;
    if (s_width[v] == 0) return;                           // 寬度 0 = 音量 0：時間照走，不發聲
    s_on[v] = true;
    if (!s_dbl_v[v]) {                                     // 單脈衝：範圍外的音
        s_off_at[v] = (start + s_width[v]) & MUSIC_CNT_MASK;
        return;
    }
    uint32_t half = s_width[v];                            // 兩次都是完整寬度，最長到間隔 (連在一起才仍然抵消)
    if (half > MUSIC_DOUBLE_GAP_CNT) half = MUSIC_DOUBLE_GAP_CNT;
    s_half[v]    = half;
    s_off_at[v]  = (start + half) & MUSIC_CNT_MASK;
    s_echo[v]    = true;
    s_echo_at[v] = (start + MUSIC_DOUBLE_GAP_CNT) & MUSIC_CNT_MASK;
}

// 聲部 v 在 now 這一刻：到期的關先關，再開到期的雙脈衝第二次、到期的下一個脈衝；
// 回傳到它下一個事件的計數 (已經遲到 = 0：馬上處理)
MUSIC_INLINE uint32_t _Music_PulseStep(uint8_t v, uint32_t now) {
    if (s_on[v] && _Music_Due(s_off_at[v], now)) s_on[v] = false;
    if (!s_on[v] && s_echo[v] && _Music_Due(s_echo_at[v], now)) {   // 晚到也照第一次的做法：至少響一下
        s_echo[v]   = false;
        s_on[v]     = true;
        s_off_at[v] = (s_echo_at[v] + s_half[v]) & MUSIC_CNT_MASK;
    }
    if (!s_on[v] && _Music_Due(s_on_at[v], now)) _Music_PulseBegin(v, now);
    uint32_t next = s_on[v] ? s_off_at[v] : (s_echo[v] ? s_echo_at[v] : s_on_at[v]);
    uint32_t d = (next - now) & MUSIC_CNT_MASK;
    return (d >= MUSIC_CNT_HALF) ? 0u : d;
}

// 所有發聲中的聲部走到 now；回傳到最近一個事件的計數 (MUSIC_NO_EVENT = 全部靜音)，*sound = 有聲部在脈衝中 (OR 混音)
MUSIC_INLINE uint32_t _Music_PulseAll(uint32_t now, bool *sound) {
    uint32_t wait = MUSIC_NO_EVENT;
    bool     mix  = false;
    for (uint8_t v = 0; v < BUZZER_MUSIC_VOICE_MAX; v++) {
        if (s_period[v] == 0) continue;
        uint32_t d = _Music_PulseStep(v, now);
        if (d < wait) wait = d;
        mix |= s_on[v];
    }
    *sound = mix;
    return wait;
}

// 寫腳位；讓位：音效或 BGM 在用蜂鳴器時不寫，時間軸與各聲部的排程照走
MUSIC_INLINE void _Music_PinWrite(bool sound) {
    if (s_paused || Buzzer_IsHwClaimed()) return;
    PB11 = sound ? MUSIC_PIN_SOUND : MUSIC_PIN_SILENT;
}

// 比較值設在 now + wait；回傳 false = 寫入期間計數器已走過 (錯過比對，呼叫者繼續處理)
MUSIC_INLINE bool _Music_CompareSet(uint32_t now, uint32_t wait) {
    uint32_t at = (now + wait) & MUSIC_CNT_MASK;
    if (at < MUSIC_CMP_MIN) at = MUSIC_CMP_MIN;
    TIMER2->TCMPR = at;
    return !_Music_Due(at, TIMER2->TDR);
}

// 事件中斷：處理所有到期的開 / 關，更新腳位，再把比較值設到下一個事件
// 下一個事件不到 4us 就留在中斷裡直接處理 (出去再進來來不及)
void TMR2_IRQHandler(void) {
    TIMER_ClearIntFlag(TIMER2);
    if (!s_pulse_on || s_paused) return;                   // 暫停中計數器停住：不排程 (等不到時間會卡在下面的迴圈)，繼續時重排
    for (;;) {
        uint32_t now = TIMER2->TDR;
        bool     sound;
        uint32_t wait = _Music_PulseAll(now, &sound);
        _Music_PinWrite(sound);
        if (wait == MUSIC_NO_EVENT) return;                // 全部靜音：不排下一個事件
        if (wait > MUSIC_SPIN_CNT && _Music_CompareSet(now, wait)) return;
    }
}

// 啟動 TIMER2 連續計數 (PB11 切回 GPIO 並靜音)；聲部由 _Music_VoiceSet 個別開始
static void _Music_PulseStart(void) {
    if (!s_timer_ready) {
        CLK_EnableModuleClock(TMR2_MODULE);
        CLK_SetModuleClock(TMR2_MODULE, CLK_CLKSEL1_TMR2_S_HXT, 0);
        NVIC_SetPriority(TMR2_IRQn, IRQ_PRIO_PULSE);       // 最優先 (Irq.h 優先權表)
        NVIC_EnableIRQ(TMR2_IRQn);
        s_timer_ready = true;
    }
    if (!Buzzer_IsHwClaimed()) Buzzer_HwOutputNote(REST);  // 音效或 BGM 在響時不打斷 (它們結束時會把 PB11 交回 GPIO)
    TIMER2->TCSR  = TIMER_TCSR_CRST_Msk;                    // 計數器歸零 (同時停止)
    TIMER2->TCMPR = MUSIC_CNT_MASK;
    TIMER2->TCSR  = TIMER_CONTINUOUS_MODE | TIMER_TCSR_TDR_EN_Msk | TIMER_TCSR_IE_Msk;
    s_pulse_on = true;
    TIMER_Start(TIMER2);
}

// 停止脈衝輸出 (不動 PB11：由呼叫者決定要不要靜音)
static void _Music_PulseStop(void) {
    s_pulse_on = false;
    for (uint8_t v = 0; v < BUZZER_MUSIC_VOICE_MAX; v++) {
        s_period[v] = 0;
        s_on[v]     = false;
        s_echo[v]   = false;
    }
    if (!s_timer_ready) return;
    TIMER_Stop(TIMER2);
    TIMER_ClearIntFlag(TIMER2);
    NVIC_ClearPendingIRQ(TMR2_IRQn);
}

// 聲部 v 改用新的週期與寬度 (period 0 = 靜音)，新的音立刻開始；再觸發脈衝中斷重新排程
static void _Music_VoiceSet(uint8_t v, uint32_t period, uint32_t width) {
    uint32_t primask = Irq_Lock();
    s_period[v] = period;
    s_width[v]  = width;
    s_on[v]     = false;
    s_echo[v]   = false;
    s_on_at[v]  = s_timer_ready ? TIMER2->TDR : 0u;
    Irq_Unlock(primask);
    NVIC_SetPendingIRQ(TMR2_IRQn);
}

// 播 note 時的脈衝寬度 (計數，音量 100、比例 100)：依週期縮放
static uint32_t _Music_WidthCnt(uint8_t note) {
    uint32_t cnt = MUSIC_WIDTH_US * MUSIC_CNT_PER_US * Buzzer_NoteFreqHz[MUSIC_WIDTH_REF_NOTE] / Buzzer_NoteFreqHz[note];
    if (cnt < MUSIC_WIDTH_MIN_CNT) cnt = MUSIC_WIDTH_MIN_CNT;
    return cnt;
}

// 聲部 v 套用目前音量與聲部比例後的寬度 (計數；0 = 靜音)：超過音量上限就截短，再乘聲部比例
static uint32_t _Music_VolumeWidth(uint8_t v) {
    uint32_t width = s_base_width[v];
    if (width == 0 || s_width_cap == 0 || s_level[v] == 0) return 0;
    if (s_width_cap != MUSIC_WIDTH_NO_CAP && width > s_width_cap) width = s_width_cap;
    width = width * s_level[v] / BUZZER_MUSIC_LEVEL_MAX;
    if (width < MUSIC_WIDTH_MIN_CNT) width = MUSIC_WIDTH_MIN_CNT;
    return width;
}

// 聲部 v 改播 note (REST 或超出範圍 = 這個聲部靜音)
static void _Music_VoiceOut(uint8_t v, uint8_t note) {
    note &= BUZZER_MUSIC_NOTE_MASK;
    if (note == REST || note > NOTE_COUNT) {
        s_base_width[v] = 0;
        s_cur_note[v]   = REST;
        _Music_VoiceSet(v, 0, 0);
        return;
    }
    s_base_width[v] = _Music_WidthCnt(note);
    s_cur_note[v]   = note;
    s_dbl_v[v]      = note >= MUSIC_DOUBLE_NOTE_LO && note <= MUSIC_DOUBLE_NOTE_HI;
    _Music_VoiceSet(v, MUSIC_TIMER_HZ / Buzzer_NoteFreqHz[note], _Music_VolumeWidth(v));
}

// 強弱表 x 全域音量或聲部比例有變就重算寬度上限與各聲部比例，並套到正在響的聲部 (下一個脈衝生效，不打斷相位)
static void _Music_VolumeApply(bool force) {
    uint8_t global = Buzzer_GetGlobalVolume();
    if (!force && global == s_global_seen && !s_level_dirty) return;
    s_level_dirty  = false;                                    // 先清再讀：讀的期間又被改，下一毫秒再算一次
    for (uint8_t v = 0; v < BUZZER_MUSIC_VOICE_MAX; v++) {
        s_level[v] = (uint8_t)((uint32_t)s_song->voice_level[v] * s_level_rt[v] / BUZZER_MUSIC_LEVEL_MAX);
        if (s_level[v] == 0 && s_song->voice_level[v] != 0 && s_level_rt[v] != 0) s_level[v] = 1;   // 兩個都不是 0：最小聲，不是靜音
        if (s_level[v] > BUZZER_MUSIC_LEVEL_MAX) s_level[v] = BUZZER_MUSIC_LEVEL_MAX;   // 樂譜寫超過 100
    }
    s_global_seen  = global;
    s_tdm_out_note = MUSIC_NOTE_UNKNOWN;                      // 分時音色：音量變了要重寫硬體
    uint32_t combined = (uint32_t)global * s_dyn_volume / MUSIC_VOLUME_MAX;
    uint16_t permille = Buzzer_VolumeToPermille((uint8_t)combined);
    if (combined == 0)                    s_width_cap = 0;
    else if (permille >= MUSIC_PERMILLE)  s_width_cap = MUSIC_WIDTH_NO_CAP;
    else s_width_cap = (uint32_t)permille * MUSIC_VOL_FULL_US * MUSIC_CNT_PER_US / MUSIC_PERMILLE;
    for (uint8_t v = 0; v < BUZZER_MUSIC_VOICE_MAX; v++) {
        if (s_period[v] != 0) s_width[v] = _Music_VolumeWidth(v);   // 32 位元寫入不會被中斷切一半
    }
}

// 強弱改成 volume (0 ~ 100，超過取 100) 並重算寬度
static void _Music_DynamicSet(uint8_t volume) {
    s_dyn_volume = (volume > MUSIC_VOLUME_MAX) ? (uint8_t)MUSIC_VOLUME_MAX : volume;
    _Music_VolumeApply(true);
}

// 改用強弱表第 idx 筆 (沒有強弱表 = 音量 100)
static void _Music_DynamicApply(uint8_t idx) {
    s_dyn_idx = idx;
    _Music_DynamicSet((s_song->dynamics != NULL && s_song->dynamics_len != 0) ? s_song->dynamics[idx].volume
                                                                               : (uint8_t)MUSIC_VOLUME_MAX);
}

// 變速表一筆的拍號 (0 當 4 拍)
static uint32_t _Music_Beats(const Buzzer_MusicTempo *t) {
    return (t->beats != 0) ? t->beats : MUSIC_BEATS_DEFAULT;
}

// 位置狀態回到曲首：first = 變速表第 1 筆 (起始格 0)
static void _Music_ClockFirst(Music_Clock *c, const Buzzer_MusicTempo *first) {
    c->seg_tick     = 0;
    c->seg_bpm_x100 = first->bpm_x100;
    c->seg_us       = 0;
    c->bar_tick     = 0;
    c->bar_count    = 0;
    c->bar_ticks    = _Music_Beats(first) * BUZZER_MUSIC_TICKS_PER_BEAT;
}

// 位置狀態換到下一筆變速 next (起始格 >= 目前這一筆)：累加上一筆走過的樂譜時間；拍號有變就從這一格重新數小節
// (拍號應在小節線上換；不在小節線上時，不滿的那段算一小節)
// 內含一次 64 位元除法 (M0 實測約 80us)：只在換速與跳小節時算，查位置時不必從曲首重算
// (2026-11-16 實測：重算時第 22 筆變速查一次要 1.9ms，Rhythm4K 每幀都查)
static void _Music_ClockEnter(Music_Clock *c, const Buzzer_MusicTempo *next) {
    uint32_t bar_ticks = _Music_Beats(next) * BUZZER_MUSIC_TICKS_PER_BEAT;
    c->seg_us      += (uint64_t)(next->tick - c->seg_tick) * MUSIC_US_PER_TICK_X / c->seg_bpm_x100;
    c->seg_tick     = next->tick;
    c->seg_bpm_x100 = next->bpm_x100;
    if (bar_ticks != c->bar_ticks) {                         // 只變速不換拍號：小節照數
        c->bar_count += (next->tick - c->bar_tick + c->bar_ticks - 1u) / c->bar_ticks;
        c->bar_tick   = next->tick;
        c->bar_ticks  = bar_ticks;
    }
}

// 依目前這一筆變速的 BPM 與整體倍率重算時間軸速度 (換速度或改倍率時才做一次除法)
static void _Music_SpeedApply(void) {
    s_speed_seen  = s_speed;
    s_tick_step   = (uint32_t)s_clock.seg_bpm_x100 * BUZZER_MUSIC_TICKS_PER_BEAT * s_speed_seen;
    s_tick_per_ms = (uint32_t)(((uint64_t)s_tick_step << MUSIC_TICK_FRAC_BITS) / MUSIC_TICK_DEN);
}

// 時間軸前進 1ms (整數累加，滿一格才進位)
static void _Music_TickAdvance(void) {
    s_tick_acc += s_tick_step;
    while (s_tick_acc >= MUSIC_TICK_DEN) {
        s_tick_acc -= MUSIC_TICK_DEN;
        s_tick++;
    }
}

// 不到一格的部分 (s_tick_acc) 換成 Q16 格。M0 沒有硬體除法 (64 位元軟體除法)，
// 只在用到時才算 (音尾空隙快到時、查位置)，不放在每毫秒的心跳裡
static uint32_t _Music_AccToQ16(uint32_t acc) {
    return (uint32_t)(((uint64_t)acc << MUSIC_TICK_FRAC_BITS) / MUSIC_TICK_DEN);
}

// 第 tick 格在第幾小節、第幾拍 (都從 1 算)；c = 那一格所在的位置狀態
static void _Music_Locate(const Music_Clock *c, uint32_t tick, uint16_t *measure, uint8_t *beat) {
    uint32_t in = tick - c->bar_tick;
    *measure = (uint16_t)(c->bar_count + in / c->bar_ticks + 1u);
    *beat    = (uint8_t)((in % c->bar_ticks) / BUZZER_MUSIC_TICKS_PER_BEAT + 1u);
}

// 每進入新的一拍，記下拍號給 Buzzer_Music_Async_GetBeat (心跳內呼叫)
static void _Music_BeatCheck(void) {
    uint32_t abs_beat = s_tick / BUZZER_MUSIC_TICKS_PER_BEAT;
    if (abs_beat == s_beat_seen) return;
    s_beat_seen = abs_beat;
    uint16_t measure;
    uint8_t  beat;
    _Music_Locate(&s_clock, s_tick, &measure, &beat);
    s_beat_pending = beat;
}

// 聲部 v 靜音並清掉目前的音 (已播完、或下一個音還沒來)；s_end_tick 不動
static void _Music_VoiceIdle(uint8_t v) {
    s_in_gap[v]     = false;
    s_gap_q16[v]    = 0;
    s_base_width[v] = 0;
    s_cur_note[v]   = REST;
    _Music_VoiceSet(v, 0, 0);
}

// 聲部 v 接著播 n 這個音 (從上一個音結束的那一格開始)
static void _Music_VoiceStart(uint8_t v, const Buzzer_MusicNote *n) {
    s_in_gap[v]    = false;
    s_gap_q16[v]   = 0;
    s_end_tick[v] += n->ticks;
    _Music_VoiceOut(v, n->note);

    // 音尾空隙：圓滑音與休止不留；多聲部至少 MUSIC_MULTI_GAP_MS；最多佔音長的 1/4
    uint8_t note = n->note & BUZZER_MUSIC_NOTE_MASK;
    if ((n->note & BUZZER_MUSIC_LEGATO) == 0 && note != REST) {
        uint32_t gap_ms = Buzzer_NoteGapMs(note);
        if (s_song->voice_count > 1u && gap_ms < MUSIC_MULTI_GAP_MS) gap_ms = MUSIC_MULTI_GAP_MS;
        uint32_t gap_q16 = gap_ms * s_tick_per_ms;
        uint32_t max_q16 = ((uint32_t)n->ticks << MUSIC_TICK_FRAC_BITS) >> MUSIC_GAP_MAX_SHIFT;
        s_gap_q16[v] = (gap_q16 < max_q16) ? gap_q16 : max_q16;
    }
}

// 陣列樂曲：聲部 v 換到第 idx 個音 (超過結尾 = 這個聲部播完)
static void _Music_VoiceLoad(uint8_t v, uint16_t idx) {
    s_idx[v] = idx;
    if (idx >= s_song->voice_len[v]) {
        if (s_end_tick[v] > s_song_end) s_song_end = s_end_tick[v];
        s_end_tick[v] = MUSIC_TICK_NEVER;
        _Music_VoiceIdle(v);
        return;
    }
    _Music_VoiceStart(v, &s_song->voices[v][idx]);
}

// 回到曲首：時間軸、速度、各聲部的第一個音 (呼叫者負責關中斷或在心跳內呼叫)
// 串流樂曲的第一個音等資料到了才由心跳載入 (_Music_StreamStep)
static void _Music_Rewind(void) {
    s_tick         = 0;
    s_tick_acc     = 0;
    s_song_end     = 0;
    s_beat_seen    = 0;
    s_beat_pending = 1;                                      // 曲首 = 第 1 拍
    s_tempo_idx    = 0;
    _Music_ClockFirst(&s_clock, &s_song->tempo[0]);
    _Music_SpeedApply();
    _Music_DynamicApply(0);
    for (uint8_t v = 0; v < BUZZER_MUSIC_VOICE_MAX; v++) {
        s_end_tick[v] = 0;
        if (v >= s_song->voice_count) s_end_tick[v] = MUSIC_TICK_NEVER;
        else if (s_st_buf != NULL)    _Music_VoiceIdle(v);
        else                          _Music_VoiceLoad(v, 0);
    }
}

// 樂曲資料合法：變速表第 1 筆在第 0 格、每筆 BPM 不是 0 (0 = 時間軸不動、查位置除以 0)；
// 有音符的聲部指標不是 NULL，且至少一個聲部有音符 (全部是空的又無限重播 = 每毫秒回曲首一次)
static bool _Music_SongValid(const Buzzer_MusicSong *song) {
    bool any = false;
    if (song == NULL || song->voice_count == 0 || song->voice_count > BUZZER_MUSIC_VOICE_MAX ||
        song->tempo == NULL || song->tempo_len == 0 || song->tempo[0].tick != 0 ||
        (song->dynamics == NULL && song->dynamics_len != 0)) {
        return false;
    }
    for (uint8_t i = 0; i < song->tempo_len; i++) {
        if (song->tempo[i].bpm_x100 == 0) return false;
    }
    for (uint8_t v = 0; v < song->voice_count; v++) {
        if (song->voice_len[v] == 0) continue;
        if (song->voices[v] == NULL) return false;
        any = true;
    }
    return any;
}

// 從曲首開始播 song (已確認合法)；stream_buf 不是 NULL = 串流樂曲，資料從這個緩衝區取
static void _Music_Begin(const Buzzer_MusicSong *song, uint8_t count, uint8_t *stream_buf) {
    s_play_timbre = s_timbre;
    if (s_play_timbre == BUZZER_MUSIC_TIMBRE_MIX) {
        _Music_PulseStart();
    } else {
        s_tdm_voice    = (uint8_t)(song->voice_count - 1u);    // 第一個時段從聲部 1 開始
        s_tdm_left_ms  = 0;
        s_tdm_out_note = MUSIC_NOTE_UNKNOWN;
    }

    // 設定期間關中斷：心跳看到 s_song 時，各聲部的第一個音一定已經載入 (串流：一定已經在等資料)
    uint32_t primask = Irq_Lock();
    s_st_buf       = stream_buf;
    s_st_rd        = 0;
    s_st_wr        = 0;
    s_st_starved   = (stream_buf != NULL);
    s_st_underruns = 0;
    s_song         = song;
    s_paused       = false;
    s_loops_left   = count;
    _Music_Rewind();
    Irq_Unlock(primask);
}

// 停歌；mute_always = false 時沒有歌就不碰硬體 (不切掉 Buzzer_On / StartFreq 的常響)，
// Play / PlayStream 傳 true：開播前一律接手蜂鳴器，歌開頭是休止也不會留著別人的聲音
static void _Music_Stop(bool mute_always) {
    const bool playing = (s_song != NULL);
    s_song   = NULL;                                         // 先清這個：之後的心跳都不再碰串流緩衝區
    s_paused = false;
    s_st_buf = NULL;
    _Music_PulseStop();
    if ((playing || mute_always) && !Buzzer_IsHwClaimed()) Buzzer_HwOutputNote(REST);  // 音效或 BGM 在用蜂鳴器時不打斷
}

void Buzzer_Music_Play(const Buzzer_MusicSong *song, uint8_t count) {
    _Music_Stop(true);
    if (!_Music_SongValid(song)) return;
    _Music_Begin(song, count, NULL);
}

void Buzzer_Music_PlayStream(const Buzzer_MusicStream *stream, uint8_t *buf) {
    _Music_Stop(true);
    if (stream == NULL || buf == NULL || stream->voice_count == 0 || stream->voice_count > BUZZER_MUSIC_VOICE_MAX ||
        stream->tempo.bpm_x100 == 0) {
        return;
    }
    s_st_tempo          = stream->tempo;
    s_st_tempo.tick     = 0;
    s_st_dynamic.tick   = 0;
    s_st_dynamic.volume = stream->volume;
    s_st_song.voice_count  = stream->voice_count;
    s_st_song.tempo        = &s_st_tempo;
    s_st_song.tempo_len    = 1;
    s_st_song.dynamics     = &s_st_dynamic;
    s_st_song.dynamics_len = 1;
    for (uint8_t v = 0; v < BUZZER_MUSIC_VOICE_MAX; v++) s_st_song.voice_level[v] = stream->voice_level[v];
    _Music_Begin(&s_st_song, 1, buf);                        // 串流樂曲只播一次
}

void Buzzer_Music_Stop(void) {
    _Music_Stop(false);
}

// 緩衝區有一整個區塊空著時回傳它的位置
uint8_t *Buzzer_Music_Stream_GetFreeBlock(void) {
    uint8_t *buf = s_st_buf;
    if (buf == NULL) return NULL;
    uint16_t wr = s_st_wr;
    if ((uint16_t)(wr - s_st_rd) > MUSIC_ST_BLOCK_SLOTS) return NULL;
    return buf + (wr % MUSIC_ST_BUF_SLOTS) * BUZZER_MUSIC_STREAM_SLOT_BYTES;
}

void Buzzer_Music_Stream_Commit(void) {
    if (Buzzer_Music_Stream_GetFreeBlock() == NULL) return;  // 沒有空區塊 (或不是串流樂曲)：沒有東西可以交
    s_st_wr = (uint16_t)(s_st_wr + MUSIC_ST_BLOCK_SLOTS);    // 只有主程式會寫 s_st_wr
}

uint16_t Buzzer_Music_Stream_GetUnderruns(void) {
    return s_st_underruns;
}

bool Buzzer_Music_IsBusy(void) {
    return s_song != NULL;
}

// 暫停：TIMER2 計數器停住、脈衝中斷不動作；繼續時各聲部從計數器現在的值重新起算
void Buzzer_Music_Pause(void) {
    if (s_song == NULL || s_paused) return;
    s_paused = true;                                         // 先設旗標：之後的中斷都不寫腳位
    if (s_timer_ready) TIMER_Stop(TIMER2);
    s_tdm_out_note = MUSIC_NOTE_UNKNOWN;
    if (!Buzzer_IsHwClaimed()) Buzzer_HwOutputNote(REST);
}

void Buzzer_Music_Resume(void) {
    if (s_song == NULL || !s_paused) return;
    if (s_play_timbre != BUZZER_MUSIC_TIMBRE_MIX) {          // 分時音色：心跳下一次就重寫硬體
        s_paused = false;
        return;
    }
    // 暫停中跳小節時排的開關時間是計數器停住時讀的 (不可靠)：一律從計數器現在的值重新起算，
    // 否則排程落在「過去」，中斷會一個週期一個週期追趕，追趕期間腳位快速開關 = 刺耳短音
    uint32_t primask = Irq_Lock();
    TIMER_Start(TIMER2);
    uint32_t now = TIMER2->TDR;
    for (uint8_t v = 0; v < BUZZER_MUSIC_VOICE_MAX; v++) {
        s_on[v]    = false;
        s_echo[v]  = false;
        s_on_at[v] = now;
    }
    s_paused = false;
    Irq_Unlock(primask);
    NVIC_SetPendingIRQ(TMR2_IRQn);                           // 立刻依各聲部狀態重寫腳位並排下一個事件
}

void Buzzer_Music_SetTimbre(Buzzer_MusicTimbre timbre) {
    if (timbre != BUZZER_MUSIC_TIMBRE_MIX && timbre != BUZZER_MUSIC_TIMBRE_TDM) return;
    s_timbre = timbre;
}

Buzzer_MusicTimbre Buzzer_Music_GetTimbre(void) {
    return s_timbre;
}

bool Buzzer_Music_IsPaused(void) {
    return s_song != NULL && s_paused;
}

// 同一個時間點的播放位置 (關中斷複製，避免心跳更新到一半)
typedef struct {
    bool        playing;               // false = 停止中
    uint32_t    tick;                  // 第幾格
    uint32_t    acc;                   // 不到一格的部分 (單位 1 / MUSIC_TICK_DEN 格)
    Music_Clock clock;                 // 那一格所在的位置狀態
} Music_Snapshot;

// 取得播放位置；停止中回傳 false
static bool _Music_Snapshot(Music_Snapshot *snap) {
    uint32_t primask = Irq_Lock();
    snap->playing = (s_song != NULL);
    snap->tick    = s_tick;
    snap->acc     = s_tick_acc;
    snap->clock   = s_clock;
    Irq_Unlock(primask);
    return snap->playing;
}

uint16_t Buzzer_Music_GetMeasure(void) {
    Music_Snapshot snap;
    uint16_t measure;
    uint8_t  beat;
    if (!_Music_Snapshot(&snap)) return 0;
    _Music_Locate(&snap.clock, snap.tick, &measure, &beat);
    return measure;
}

uint8_t Buzzer_Music_GetBeat(void) {
    Music_Snapshot snap;
    uint16_t measure;
    uint8_t  beat;
    if (!_Music_Snapshot(&snap)) return 0;
    _Music_Locate(&snap.clock, snap.tick, &measure, &beat);
    return beat;
}

Buzzer_MusicTempo Buzzer_Music_GetTempo(void) {
    Music_Snapshot    snap;
    Buzzer_MusicTempo tempo = { 0, 0, 0 };
    if (!_Music_Snapshot(&snap)) return tempo;
    tempo.tick     = snap.clock.seg_tick;
    tempo.bpm_x100 = snap.clock.seg_bpm_x100;
    tempo.beats    = (uint8_t)(snap.clock.bar_ticks / BUZZER_MUSIC_TICKS_PER_BEAT);
    return tempo;
}

// 這一拍走了幾格 (拍從拍號開始的那一格起數，同 _Music_Locate)，再用目前這一筆的 BPM 換成樂譜時間
uint32_t Buzzer_Music_GetBeatElapsed_ms(void) {
    Music_Snapshot snap;
    if (!_Music_Snapshot(&snap)) return 0;
    uint32_t in_beat = (snap.tick - snap.clock.bar_tick) % BUZZER_MUSIC_TICKS_PER_BEAT;
    uint64_t in_q16  = ((uint64_t)in_beat << MUSIC_TICK_FRAC_BITS) + _Music_AccToQ16(snap.acc);
    uint64_t us      = (in_q16 * MUSIC_US_PER_TICK_X / snap.clock.seg_bpm_x100) >> MUSIC_TICK_FRAC_BITS;
    return (uint32_t)((us + 500u) / 1000u);                  // 四捨五入：不足一格的部分截成 Q16 會差一點點 (60 BPM 走 300ms 算出 299.9999ms)
}

// 樂譜時間：把格數換成原速的時間 (不受整體倍率影響)
// 這一筆變速之前的時間已累加在 seg_us，這裡只換算這一筆之內走了多久
uint32_t Buzzer_Music_GetPosition_ms(void) {
    Music_Snapshot snap;
    if (!_Music_Snapshot(&snap)) return 0;
    uint64_t in_q16 = ((uint64_t)(snap.tick - snap.clock.seg_tick) << MUSIC_TICK_FRAC_BITS) + _Music_AccToQ16(snap.acc);
    uint64_t us = snap.clock.seg_us + ((in_q16 * MUSIC_US_PER_TICK_X / snap.clock.seg_bpm_x100) >> MUSIC_TICK_FRAC_BITS);
    return (uint32_t)(us / 1000u);
}

uint8_t Buzzer_Music_Async_GetBeat(void) {
    uint32_t primask = Irq_Lock();
    uint8_t beat   = (s_song != NULL) ? s_beat_pending : 0u;
    s_beat_pending = 0;
    Irq_Unlock(primask);
    return beat;
}

void Buzzer_Music_SetSpeed(uint16_t percent) {
    if (percent < BUZZER_MUSIC_SPEED_MIN) percent = BUZZER_MUSIC_SPEED_MIN;
    if (percent > BUZZER_MUSIC_SPEED_MAX) percent = BUZZER_MUSIC_SPEED_MAX;
    s_speed = percent;                                       // 心跳在 1ms 內套用
}

uint16_t Buzzer_Music_GetSpeed(void) {
    return s_speed;
}

void Buzzer_Music_SetVoiceLevel(uint8_t voice, uint8_t percent) {
    if (voice == 0 || voice > BUZZER_MUSIC_VOICE_MAX) return;
    if (percent > BUZZER_MUSIC_LEVEL_MAX) percent = BUZZER_MUSIC_LEVEL_MAX;
    s_level_rt[voice - 1u] = percent;
    s_level_dirty = true;                                    // 心跳在 1ms 內套用
}

uint8_t Buzzer_Music_GetVoiceLevel(uint8_t voice) {
    if (voice == 0 || voice > BUZZER_MUSIC_VOICE_MAX) return 0;
    return s_level_rt[voice - 1u];
}

// 第 measure 小節 (從 1 算) 的開頭是第幾格；_Music_Locate 的反向，數法同 _Music_ClockEnter (拍號改變時從那一格重新數小節)
static uint32_t _Music_MeasureTick(const Buzzer_MusicSong *song, uint16_t measure) {
    uint32_t target    = (uint32_t)measure - 1u;                 // 前面有幾個完整小節
    uint32_t bar_ticks = _Music_Beats(&song->tempo[0]) * BUZZER_MUSIC_TICKS_PER_BEAT;
    uint32_t from      = 0;
    uint32_t bars      = 0;
    for (uint8_t i = 1; i < song->tempo_len; i++) {
        uint32_t ticks = _Music_Beats(&song->tempo[i]) * BUZZER_MUSIC_TICKS_PER_BEAT;
        if (ticks == bar_ticks) continue;
        uint32_t seg_bars = (song->tempo[i].tick - from + bar_ticks - 1u) / bar_ticks;
        if (target < bars + seg_bars) break;
        bars     += seg_bars;
        from      = song->tempo[i].tick;
        bar_ticks = ticks;
    }
    return from + (target - bars) * bar_ticks;
}

bool Buzzer_Music_SeekMeasure(uint16_t measure) {
    const Buzzer_MusicSong *song = s_song;
    if (song == NULL || measure == 0 || s_st_buf != NULL) return false;   // 串流樂曲只能從頭依序播
    uint32_t tick = _Music_MeasureTick(song, measure);

    // 先在開中斷下找好各聲部在 tick 這一格的音 (歌長時要走很多音符)，再關中斷一次套用
    uint16_t idx[BUZZER_MUSIC_VOICE_MAX];
    uint32_t start[BUZZER_MUSIC_VOICE_MAX];
    bool     inside = false;                                 // 至少一個聲部在 tick 還沒播完
    for (uint8_t v = 0; v < song->voice_count; v++) {
        uint32_t acc = 0;
        uint16_t i   = 0;
        while (i < song->voice_len[v] && acc + song->voices[v][i].ticks <= tick) {
            acc += song->voices[v][i].ticks;
            i++;
        }
        idx[v]   = i;
        start[v] = acc;
        if (i < song->voice_len[v]) inside = true;
    }
    if (!inside) return false;                               // 超過曲尾
    // 位置狀態從曲首一筆一筆走到 tick 所在的那一筆 (每筆一次 64 位元除法：在關中斷之前算好)
    Music_Clock clock;
    uint8_t     tempo_idx = 0;
    _Music_ClockFirst(&clock, &song->tempo[0]);
    while ((uint8_t)(tempo_idx + 1u) < song->tempo_len && song->tempo[tempo_idx + 1u].tick <= tick) {
        tempo_idx++;
        _Music_ClockEnter(&clock, &song->tempo[tempo_idx]);
    }
    uint8_t dyn_idx = 0;
    while ((uint8_t)(dyn_idx + 1u) < song->dynamics_len && song->dynamics[dyn_idx + 1u].tick <= tick) dyn_idx++;
    uint16_t m;
    uint8_t  beat;
    _Music_Locate(&clock, tick, &m, &beat);

    uint32_t primask = Irq_Lock();
    if (s_song != song) {                                    // 期間被停止或換歌
        Irq_Unlock(primask);
        return false;
    }
    s_tick         = tick;
    s_tick_acc     = 0;
    s_song_end     = 0;
    s_beat_seen    = tick / BUZZER_MUSIC_TICKS_PER_BEAT;
    s_beat_pending = beat;                                   // 跳過去的那一拍也回報
    s_tdm_out_note = MUSIC_NOTE_UNKNOWN;
    s_tempo_idx    = tempo_idx;
    s_clock        = clock;
    _Music_SpeedApply();
    _Music_DynamicApply(dyn_idx);
    for (uint8_t v = 0; v < song->voice_count; v++) {
        s_end_tick[v] = start[v];                            // 音從 start 開始，播剩下的部分
        _Music_VoiceLoad(v, idx[v]);
    }
    Irq_Unlock(primask);
    return true;
}

// 聲部 v 剩下的時間不到音尾空隙時靜音。剩餘格數換成 Q16 前先確認夠小，避免溢位
static void _Music_VoiceGapCheck(uint8_t v) {
    uint32_t gap_q16 = s_gap_q16[v];
    if (gap_q16 == 0 || s_in_gap[v]) return;
    uint32_t left    = s_end_tick[v] - s_tick;                       // 整格數，至少 1
    if (left > (gap_q16 >> MUSIC_TICK_FRAC_BITS) + 1u) return;
    uint32_t left_q16 = (left << MUSIC_TICK_FRAC_BITS) - _Music_AccToQ16(s_tick_acc);
    if (left_q16 > gap_q16) return;
    s_in_gap[v] = true;
    _Music_VoiceSet(v, 0, 0);
}

// 聲部 v 現在該響的音 (休止、音尾空隙、已播完、聲部比例 0 = REST)
static uint8_t _Music_SoundingNote(uint8_t v) {
    return (s_in_gap[v] || s_level[v] == 0) ? (uint8_t)REST : s_cur_note[v];
}

// 分時音色：各聲部輪流用一般單音 (PWM 校正音色) 響 MUSIC_TDM_SLICE_MS；沒在響的聲部跳過
// 音效或 BGM 在用蜂鳴器時不寫硬體 (時間軸照走)，拿回時重寫
static void _Music_TdmTick(void) {
    if (Buzzer_IsHwClaimed()) {
        s_tdm_out_note = MUSIC_NOTE_UNKNOWN;
        return;
    }
    uint8_t count = s_song->voice_count;
    if (s_tdm_left_ms == 0 || _Music_SoundingNote(s_tdm_voice) == REST) {
        for (uint8_t k = 1; k <= count; k++) {
            uint8_t v = (uint8_t)((s_tdm_voice + k) % count);
            if (_Music_SoundingNote(v) != REST) {
                s_tdm_voice = v;
                break;
            }
        }
        s_tdm_left_ms = MUSIC_TDM_SLICE_MS;
    }
    s_tdm_left_ms--;

    uint8_t note = _Music_SoundingNote(s_tdm_voice);
    if (note == s_tdm_out_note && s_dyn_volume == s_tdm_out_vol) return;   // 沒變：不重寫 (避免波形重啟的雜音)
    s_tdm_out_note = note;
    s_tdm_out_vol  = s_dyn_volume;
    if (note == REST)                          Buzzer_HwOutputNote(REST);
    else if (s_dyn_volume >= MUSIC_VOLUME_MAX) Buzzer_HwOutputNote(note);   // 預先算好的暫存器值 (含全域音量)
    else                                       Buzzer_HwOutput(Buzzer_NoteFreqHz[note], s_dyn_volume);
}

// 陣列樂曲這一毫秒的進度：套用變速表與強弱表、到期的聲部換下一個音、音尾空隙；回傳 false = 全部聲部都播完
static bool _Music_ArrayStep(void) {
    // 變速表 / 強弱表：一毫秒可能跨過好幾筆 (漸快漸慢每格一筆、高倍速)，位置狀態每筆都要走過，速度只套用最新那一筆
    uint8_t dyn_idx = s_dyn_idx;
    bool    retimed = (s_speed != s_speed_seen);
    while ((uint8_t)(s_tempo_idx + 1u) < s_song->tempo_len && s_tick >= s_song->tempo[s_tempo_idx + 1u].tick) {
        s_tempo_idx++;
        _Music_ClockEnter(&s_clock, &s_song->tempo[s_tempo_idx]);
        retimed = true;
    }
    if (retimed) _Music_SpeedApply();
    _Music_BeatCheck();
    while ((uint8_t)(dyn_idx + 1u) < s_song->dynamics_len && s_tick >= s_song->dynamics[dyn_idx + 1u].tick) dyn_idx++;
    if (dyn_idx != s_dyn_idx) _Music_DynamicApply(dyn_idx);
    else                      _Music_VolumeApply(false);

    bool playing = false;
    for (uint8_t v = 0; v < s_song->voice_count; v++) {
        while (s_tick >= s_end_tick[v]) _Music_VoiceLoad(v, (uint16_t)(s_idx[v] + 1u));
        if (s_end_tick[v] == MUSIC_TICK_NEVER) continue;
        playing = true;
        _Music_VoiceGapCheck(v);
    }
    return playing;
}

// 串流的一筆紀錄處理結果：用掉幾格 (1 或 MUSIC_ST_WIDE_SLOTS)，或下面兩個
#define MUSIC_ST_WAIT          0                                 // 還沒到時間：這一毫秒取到這裡為止
#define MUSIC_ST_STOP          (-1)                              // 曲終，或資料不合法 (當成曲終，不會把不認得的內容拿來發聲)

// 聲部 v 的下一個音：等它目前的音結束
MUSIC_INLINE int8_t _Music_StreamNote(uint8_t v, const Buzzer_MusicNote *n) {
    if (n->ticks == 0) return MUSIC_ST_STOP;
    if (s_tick < s_end_tick[v]) return MUSIC_ST_WAIT;
    _Music_VoiceStart(v, n);
    return 1;
}

// 曲終：等所有聲部的最後一個音結束
MUSIC_INLINE int8_t _Music_StreamEnd(uint8_t voices) {
    for (uint8_t v = 0; v < voices; v++) {
        if (s_tick < s_end_tick[v]) return MUSIC_ST_WAIT;
    }
    return MUSIC_ST_STOP;
}

// 變速 / 換拍號：BPM 0 或倒退 = 不合法；後面的音要用新速度算音尾空隙
MUSIC_INLINE int8_t _Music_StreamTempo(const Buzzer_MusicTempo *t) {
    if (t->bpm_x100 == 0 || t->tick < s_clock.seg_tick) return MUSIC_ST_STOP;
    if (s_tick < t->tick) return MUSIC_ST_WAIT;
    _Music_ClockEnter(&s_clock, t);
    _Music_SpeedApply();
    return MUSIC_ST_WIDE_SLOTS;
}

// 強弱
MUSIC_INLINE int8_t _Music_StreamDynamic(const Buzzer_MusicDynamic *d) {
    if (s_tick < d->tick) return MUSIC_ST_WAIT;
    _Music_DynamicSet(d->volume);
    return MUSIC_ST_WIDE_SLOTS;
}

// 緩衝區第 slot 格的一筆紀錄 (ev 指向它)
MUSIC_INLINE int8_t _Music_StreamRecord(const uint8_t *ev, uint16_t slot, uint8_t voices) {
    uint8_t     kind = ev[0];
    const void *data = ev + 1;
    switch (kind) {
    case BUZZER_MUSIC_EV_END:     return _Music_StreamEnd(voices);
    case BUZZER_MUSIC_EV_SKIP:    return 1;
    case BUZZER_MUSIC_EV_TEMPO:
    case BUZZER_MUSIC_EV_DYNAMIC: break;                   // 2 格：下面檢查
    default:                      return (kind < voices) ? _Music_StreamNote(kind, data) : MUSIC_ST_STOP;
    }
    if (slot % MUSIC_ST_BLOCK_SLOTS == MUSIC_ST_BLOCK_SLOTS - 1u) return MUSIC_ST_STOP;   // 2 格的資料不可跨區塊 (下一個區塊可能還沒補)
    return (kind == BUZZER_MUSIC_EV_TEMPO) ? _Music_StreamTempo(data) : _Music_StreamDynamic(data);
}

// 取到底了卻沒有曲終：資料沒跟上，全部聲部靜音，時間軸從下一毫秒起停住等
MUSIC_INLINE void _Music_StreamStarve(uint8_t voices) {
    s_st_starved = true;
    s_st_underruns++;
    for (uint8_t v = 0; v < voices; v++) _Music_VoiceIdle(v);
}

// 這一毫秒的資料取完之後：比較早播完的聲部 (下一筆還輪不到它) 先靜音，其他聲部檢查音尾空隙
MUSIC_INLINE void _Music_StreamVoices(uint8_t voices) {
    for (uint8_t v = 0; v < voices; v++) {
        if (s_tick < s_end_tick[v])      _Music_VoiceGapCheck(v);
        else if (s_cur_note[v] != REST) _Music_VoiceIdle(v);
    }
}

// 串流樂曲這一毫秒的進度：資料已依時間排好 (同一格先變速 / 強弱、再各聲部的音)，從頭一筆一筆取到「還沒到時間」為止；
// 回傳 false = 曲終，或資料不合法
static bool _Music_StreamStep(void) {
    const uint8_t *buf    = s_st_buf;
    uint8_t        voices = s_song->voice_count;
    if (s_speed != s_speed_seen) _Music_SpeedApply();

    for (;;) {
        uint16_t rd = s_st_rd;
        if (rd == s_st_wr) {
            _Music_StreamStarve(voices);
            return true;
        }
        uint16_t slot = rd % MUSIC_ST_BUF_SLOTS;
        int8_t   used = _Music_StreamRecord(buf + slot * BUZZER_MUSIC_STREAM_SLOT_BYTES, slot, voices);
        if (used == MUSIC_ST_STOP) return false;
        if (used == MUSIC_ST_WAIT) break;
        s_st_rd = (uint16_t)(rd + (uint16_t)used);           // 只有心跳會寫 s_st_rd
    }
    _Music_BeatCheck();
    _Music_VolumeApply(false);
    _Music_StreamVoices(voices);
    return true;
}

// 心跳被擋住時一次最多補幾毫秒 (再多就當作暫停過，不一口氣跳過一大段)
#define MUSIC_CATCHUP_MAX_MS   8u
static uint32_t s_task_ms     = 0;                          // 上一次推進時的系統毫秒
static bool     s_task_synced = false;                      // false = 下一次只走 1ms 並重新對時 (開始、暫停、等資料之後)

static void _Music_Step1ms(void);

// 1ms 心跳：照系統時基真實經過的毫秒推進 (Timer0 被擋住漏掉的拍，時基補回來時這裡跟著補，音樂不會比畫面慢)
void Buzzer_Music_Task_1ms(void) {
    uint32_t now = Board_GetTime_ms(), steps;

    if (s_song == NULL || s_paused) { s_task_synced = false; return; }
    if (s_st_starved) {                                      // 串流樂曲在等資料：時間軸不走 (不然會跳過還沒拿到的音)
        if (s_st_rd == s_st_wr) { s_task_synced = false; return; }
        s_st_starved = false;
    }
    steps = (s_task_synced && now != s_task_ms) ? now - s_task_ms : 1u;   // 時基沒在走 (沒開 Timer0、測試手動推進)：照舊每次 1ms
    s_task_ms     = now;
    s_task_synced = true;
    if (steps > MUSIC_CATCHUP_MAX_MS) steps = MUSIC_CATCHUP_MAX_MS;

    if (s_play_timbre == BUZZER_MUSIC_TIMBRE_MIX) NVIC_SetPendingIRQ(TMR2_IRQn);   // 保險：比較值萬一錯過比對，最多 1ms 就接回排程
    while (steps-- > 0u && s_song != NULL && !s_paused && !s_st_starved) _Music_Step1ms();
}

// 推進 1ms：時間軸前進、套用變速、到期的聲部換下一個音、音尾空隙；整首播完依次數重播或停止
static void _Music_Step1ms(void) {
    _Music_TickAdvance();

    bool playing = (s_st_buf != NULL) ? _Music_StreamStep() : _Music_ArrayStep();
    if (playing) {
        if (s_play_timbre == BUZZER_MUSIC_TIMBRE_TDM) _Music_TdmTick();
        return;
    }

    // 剩餘次數 0 = 無限；否則扣一次，扣完停止 (串流樂曲固定 1 次)。重播時保留超過曲尾的部分，反覆多次也不累積延遲
    if (s_loops_left != 0 && --s_loops_left == 0) {
        Buzzer_Music_Stop();
        return;
    }
    uint32_t over_tick = s_tick - s_song_end;
    uint32_t over_acc  = s_tick_acc;
    _Music_Rewind();
    s_tick      = over_tick;
    s_tick_acc  = over_acc;
}
