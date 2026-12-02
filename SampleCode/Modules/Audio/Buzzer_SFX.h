#ifndef BUZZER_SFX_H
#define BUZZER_SFX_H

/******************************************************************************
 * @file     Buzzer_SFX.h
 * @brief    蜂鳴器音框音效：以「頻率 + 音量 + 時間」一格一格組成音效 (滑音、琶音、漸弱)
 *
 * @details  【架構分層】(Buzzer.h 已引入本檔)
 *           2. 阻塞層 (Sync)  ：播完才返回
 *           3. 引擎層 (Async) ：0 延遲返回，由 Buzzer_Task_1ms 在背景一格一格推進
 *           停止與查詢共用 Buzzer.h 的 Buzzer_Async_StopSFX / Buzzer_Async_IsBusy。
 *           不內建預設音效：音框陣列由應用層定義 (見 Buzzer_Async_PlaySFX 的 @example)
 *           函式清單見下方「快速找功能」
 *
 * @note     音框音效播放時 BGM 時間軸照走 (節拍不延後)，結束後接回當下該播的音符
 * @note     蜂鳴器為主動式 (料號標 2400Hz，實測共振 2960Hz)：每格音色照 Buzzer_SetCalibratedTone (預設校正音色)，
 *           實測可用約 131 ~ 11840Hz (NOTE_C3 ~ NOTE_FS9，C3 ~ B3 偏弱)
 * @note     每格音量與全域音量 (Buzzer_SetGlobalVolume) 相乘：全域 60、這格 50 -> 實際音量 30。
 *           音量每少 10 約小 1.7dB，100 -> 10 共約 15dB (換算表見 Buzzer.h【全域音量】)
 ******************************************************************************/

#include <stdint.h>
#include <stdbool.h>
#include "Buzzer_Notes.h"

/* ============================================================================
 * 快速找功能
 *
 * 播音框音效 (頻率 + 音量 + 時間一格一格排，做滑音、琶音、漸弱)：
 *   Buzzer_Async_PlaySFX  背景播，主迴圈不停 (跳躍音、得分音、警報器)
 *   Buzzer_Sync_PlaySFX   播完才返回 (阻塞版 lab)
 *   BUZZER_SFX_SLIDE      音框第 4 個值：這格從上一格的頻率 / 音量平滑變過來 (警報器、淡入淡出)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* --- 0.1 一格音框：陣列最後一格放 {0, 0, 0} 當結尾 ---
 * 第 4 個值 slide 可省略 (= 直接跳到這格的聲音)；寫 BUZZER_SFX_SLIDE = 滑音：
 *   這格的 step_ms 內，頻率與音量從「上一格」線性變成「這一格」(每 10ms 換一次)，例：
 *   { 500, 100, 1 }, { 990, 100, 150, BUZZER_SFX_SLIDE }   // 150ms 內 500Hz 平滑升到 990Hz
 *   - 第 0 格沒有上一格：寫了也不滑 (所以滑音前要先放一格起點，1ms 就夠)
 *   - 頻率 0 (靜音) 的一端當成「同頻率、音量 0」：從靜音滑入 = 淡入，滑到靜音 = 淡出
 *   - 頻率照 Hz 平均變化 (500 -> 990Hz 走一半是 745Hz) */
typedef struct {
    uint16_t freq_hz;  /**< 頻率 (Hz)，0 = 靜音 */
    uint8_t  volume;   /**< 這格的音量 0~100，0 = 靜音、100 = 最大聲 (刻度同 Buzzer_SetGlobalVolume) */
    uint16_t step_ms;  /**< 這格的時間；0 = 音效結束 (結尾哨兵) */
    bool     slide;    /**< BUZZER_SFX_SLIDE = 從上一格平滑變過來；省略 / false = 直接跳到這格 */
} Buzzer_SfxFrame;

#define BUZZER_SFX_SLIDE  true   /* 音框第 4 個值：這格是滑音 */

/**
 * @brief  背景播放音框音效 (搶佔 BGM，結束後 BGM 接回)
 * @param  frames 音框陣列，最後一格為 {0, 0, 0}；播放期間必須有效 (用 static const)；
 *                NULL 或第一格就是結尾 = 停止音效 (同 Buzzer_Async_StopSFX)
 * @return 無
 * @note   會停掉正在播的嗶聲 / 音符 (後播的贏)；BGM 時間軸照走，播完接回當下該播的音符
 * @note   滑音格每 10ms 重算一次頻率與音量 (在背景心跳裡做除法，每次約數 us)
 * @example
 * @code
static const Buzzer_SfxFrame kJump[] = {   // 跳躍音：262Hz 起點，45ms 滑到 650Hz，停 25ms
    { 262, 100, 1 }, { 650, 100, 45, BUZZER_SFX_SLIDE }, { 650, 100, 25 },
    {   0,   0, 0 }
};
static const Buzzer_SfxFrame kDing[] = {   // 叮：1568Hz 最大聲，200ms 淡出到靜音
    { 1568, 100, 1 }, { 0, 0, 200, BUZZER_SFX_SLIDE },
    {    0,   0, 0 }
};
static const Buzzer_SfxFrame kSiren[] = {  // 警報器一次來回：500 -> 990 -> 500Hz，各 150ms
    { 500, 100, 1 }, { 990, 100, 150, BUZZER_SFX_SLIDE }, { 500, 100, 150, BUZZER_SFX_SLIDE },
    {   0,   0, 0 }
};
if (Keypad_Async_GetPressed() == 5u) {
    Buzzer_Async_PlaySFX(kJump);
} else if (INT1_Async_GetPressed()) {
    Buzzer_Async_PlaySFX(kDing);
} else if (!Buzzer_Async_IsBusy()) {
    Buzzer_Async_PlaySFX(kSiren);           // 播完再播：一直響的警報器
}
 * @endcode
 */
void Buzzer_Async_PlaySFX(const Buzzer_SfxFrame *frames);

/**
 * @brief  播放音框音效，等播完才返回
 * @param  frames 音框陣列，最後一格為 {0, 0, 0}；NULL 不動作 (背景聲音照舊)
 * @return 無
 * @note   開始前停止所有背景聲音 (第一格就是結尾時也會停)，結束後靜音、不會恢復；滑音與背景版相同
 * @example
 * @code
static const Buzzer_SfxFrame kSiren[] = {   // 警報器：600Hz 起點，滑到 900Hz 再滑回 600Hz，各 200ms
    { 600, 100, 1 }, { 900, 100, 200, BUZZER_SFX_SLIDE }, { 600, 100, 200, BUZZER_SFX_SLIDE },
    {   0,   0, 0 }
};
Buzzer_Sync_PlaySFX(kSiren);
 * @endcode
 */
void Buzzer_Sync_PlaySFX(const Buzzer_SfxFrame *frames);

/* 給 Buzzer.c 用的內部函式 (查播放中、停止、1ms 推進) 在 Buzzer_Internal.h */

#endif /* BUZZER_SFX_H */
