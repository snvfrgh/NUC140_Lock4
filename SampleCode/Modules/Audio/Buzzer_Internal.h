#ifndef BUZZER_INTERNAL_H
#define BUZZER_INTERNAL_H

/******************************************************************************
 * @file     Buzzer_Internal.h
 * @brief    蜂鳴器模組內部共用函式：Buzzer.c / Buzzer_SFX.c / Buzzer_Music.c 之間互相呼叫，應用層勿引入
 *
 * @note     公開 API 見 Buzzer.h (嗶聲、音符、BGM)、Buzzer_SFX.h (音框音效)、Buzzer_Music.h (多聲部音樂)
 ******************************************************************************/

#include <stdint.h>
#include <stdbool.h>

/* --- Buzzer.c 提供 --- */
void Buzzer_HwOutput(uint32_t freq_hz, uint8_t volume); // 直接輸出頻率 (音量 0~100 x 全域音量)，不停止任何音軌
void Buzzer_HwOutputNote(uint8_t note);                 // 直接輸出音符 (校正音色用預先算好的值，不做除法)
void Buzzer_ResumeBGM(void);                            // 音效結束：接回 BGM 當下的音符，或靜音
void Buzzer_StopSimpleSFX(void);                        // 停止簡單音效 (Beep / Beeps / PlayTone)，不碰硬體 (音框音效開始時呼叫)
bool Buzzer_IsHwClaimed(void);                          // 音效或 BGM 正在使用蜂鳴器 (Buzzer_Music 據此讓出)
uint8_t Buzzer_NoteGapMs(uint8_t note);                 // 音尾空隙 ms (4 個週期，最少 2ms)；REST = 0
uint16_t Buzzer_VolumeToPermille(uint8_t volume);       // 音量 0~100 -> 每週期響的時間比例 (‰，查全域音量換算表)

/* --- Buzzer_SFX.c 提供 (Buzzer.c 呼叫) --- */
bool Buzzer_SFX_IsBusy(void);                           // 音框音效播放中
void Buzzer_SFX_Halt(void);                             // 停止音框音效 (不接回 BGM、不碰硬體)
void Buzzer_SFX_Task_1ms(void);                         // 推進一毫秒 (Buzzer_Task_1ms 呼叫)

/* --- Buzzer_Music.c 提供 (Buzzer.c 呼叫) --- */
void Buzzer_Music_Task_1ms(void);                       // 推進一毫秒：時間軸、換音、讓位 (Buzzer_Task_1ms 呼叫)

#endif /* BUZZER_INTERNAL_H */
