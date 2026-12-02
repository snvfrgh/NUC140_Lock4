#include "Buzzer_SFX.h"
#include "Buzzer.h"
#include "Buzzer_Internal.h"
#include "NUC100Series.h"
#include <stddef.h>
#include "Irq.h"

#define SFX_US_PER_MS  1000u
#define SFX_SLIDE_MS   10u     /* 滑音每 10ms 換一次頻率 / 音量 (每次換都會重設 PWM，太密會有雜音) */
#define SFX_MUL_LIMIT  0x8000u /* 內插相乘前把時間縮到這以下：差值 (< 65536) x 時間不超過 int32 */

/******************************************************************************
 * @file     Buzzer_SFX.c
 * @brief    蜂鳴器音框音效實作 (不內建預設音效，音框陣列由應用層提供)
 ******************************************************************************/

/* ============================================================================
 * 1. 狀態機變數
 * ============================================================================ */
/* 影格指標本身也須 volatile：中斷會讀取，-Os 下非 volatile 的指標寫入可能被挪動順序 */
static const Buzzer_SfxFrame * volatile s_curr_frames = NULL;
static volatile uint16_t   s_frame_idx   = 0;
static volatile uint16_t   s_frame_timer = 0;
static volatile bool       s_is_playing  = false;
static volatile uint8_t    s_slide_left  = 0;      /* 滑音：再幾 ms 換下一次 (0 = 這格不滑) */

/* ============================================================================
 * 滑音內插 (背景與阻塞共用同一個公式)
 * ============================================================================ */
/* 第 idx 格是不是滑音：第 0 格沒有上一格，不滑 */
static bool _SFX_Slides(const Buzzer_SfxFrame *frames, uint16_t idx) {
    return idx > 0 && frames[idx].slide;
}

/* from -> to 走了 elapsed / total 的值 (線性)；total > 0 */
static int32_t _SFX_Lerp(int32_t from, int32_t to, uint32_t elapsed, uint32_t total) {
    while (total >= SFX_MUL_LIMIT) {   /* 縮小時間 (比例不變)，相乘才不會溢位 */
        total >>= 1;
        elapsed >>= 1;
    }
    return from + (to - from) * (int32_t)elapsed / (int32_t)total;
}

/* 輸出第 idx 格開始後 elapsed ms 的聲音：滑音從上一格線性變到這一格 (頻率與音量都滑)
 * 頻率 0 的一端 = 同頻率、音量 0：從靜音滑入是淡入，滑到靜音是淡出 */
static void _SFX_Output(const Buzzer_SfxFrame *frames, uint16_t idx, uint16_t elapsed) {
    const Buzzer_SfxFrame *to = &frames[idx];
    if (!_SFX_Slides(frames, idx)) {
        Buzzer_HwOutput(to->freq_hz, to->volume);
        return;
    }
    const Buzzer_SfxFrame *from = &frames[idx - 1];
    int32_t f0 = from->freq_hz ? from->freq_hz : to->freq_hz;
    int32_t f1 = to->freq_hz ? to->freq_hz : f0;
    int32_t v0 = from->freq_hz ? from->volume : 0;
    int32_t v1 = to->freq_hz ? to->volume : 0;
    Buzzer_HwOutput((uint32_t)_SFX_Lerp(f0, f1, elapsed, to->step_ms),
                    (uint8_t)_SFX_Lerp(v0, v1, elapsed, to->step_ms));
}

/* ============================================================================
 * 2. 引擎層 (Async)
 * ============================================================================ */

void Buzzer_Async_PlaySFX(const Buzzer_SfxFrame *frames) {
    if (!frames || frames[0].step_ms == 0) {
        Buzzer_Async_StopSFX();
        return;
    }

    /* 關中斷包住：避免播放中換音效時，1ms 中斷以「舊索引 + 新陣列」讀出界 */
    uint32_t primask = Irq_Lock();
    Buzzer_StopSimpleSFX();  /* 簡單音效與音框音效同時只有一個：後播的贏 */
    s_is_playing  = false;   /* 先關門 */
    s_curr_frames = frames;
    s_frame_idx   = 0;
    s_frame_timer = frames[0].step_ms;
    s_slide_left  = 0;       /* 第 0 格不滑 */
    s_is_playing  = true;    /* 參數就緒後開門 */

    /* 立即輸出第 0 格 (頻率或音量為 0 時自動靜音) */
    _SFX_Output(frames, 0, 0);
    Irq_Unlock(primask);
}

bool Buzzer_SFX_IsBusy(void) {
    return s_is_playing;
}

void Buzzer_SFX_Halt(void) {
    s_is_playing  = false;
    s_curr_frames = NULL;
    s_frame_idx   = 0;
    s_frame_timer = 0;
}

void Buzzer_SFX_Task_1ms(void) {
    if (!s_is_playing || s_curr_frames == NULL) {
        return;
    }

    if (s_frame_timer > 0) {
        s_frame_timer--;
    }

    if (s_frame_timer == 0) {
        s_frame_idx++;
        /* 到達結尾哨兵 (step_ms == 0)：結束並接回 BGM (或靜音) */
        if (s_curr_frames[s_frame_idx].step_ms == 0) {
            Buzzer_SFX_Halt();
            Buzzer_ResumeBGM();
        } else {
            s_frame_timer = s_curr_frames[s_frame_idx].step_ms;
            s_slide_left  = _SFX_Slides(s_curr_frames, s_frame_idx) ? SFX_SLIDE_MS : 0;
            _SFX_Output(s_curr_frames, s_frame_idx, 0);   /* 滑音從上一格的聲音開始 */
        }
    } else if (s_slide_left != 0 && --s_slide_left == 0) {
        /* 滑音：每 SFX_SLIDE_MS 依走了多久重算一次 */
        s_slide_left = SFX_SLIDE_MS;
        _SFX_Output(s_curr_frames, s_frame_idx, (uint16_t)(s_curr_frames[s_frame_idx].step_ms - s_frame_timer));
    }
}

/* ============================================================================
 * 3. 阻塞層 (Sync)
 * ============================================================================ */

void Buzzer_Sync_PlaySFX(const Buzzer_SfxFrame *frames) {
    if (!frames) {
        return;
    }

    /* 阻塞播放擁有最高優先權，停止所有背景聲音 */
    Buzzer_Async_Stop();

    for (uint16_t i = 0; frames[i].step_ms != 0; i++) {
        const uint16_t step = _SFX_Slides(frames, i) ? SFX_SLIDE_MS : frames[i].step_ms;   /* 滑音每 10ms 換一次 */
        for (uint16_t t = 0; t < frames[i].step_ms; t = (uint16_t)(t + step)) {
            _SFX_Output(frames, i, t);
            uint16_t left = (uint16_t)(frames[i].step_ms - t);
            CLK_SysTickLongDelay((uint32_t)((left < step) ? left : step) * SFX_US_PER_MS);
        }
    }
    Buzzer_HwOutput(0, 0);
}
