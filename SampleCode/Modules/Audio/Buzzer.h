#ifndef BUZZER_H
#define BUZZER_H

/******************************************************************************
 * @file     Buzzer.h
 * @brief    蜂鳴器模組：嗶聲、音符、背景音樂 (BGM)、音框音效 (Buzzer_SFX)、多聲部音樂 (Buzzer_Music)
 *
 * @details  【架構分層】
 *           1. 直通層 (Direct)  ：立即生效、0 延遲；開始發聲後一直響到你關掉，另有音量與音色設定
 *           2. 阻塞層 (Sync)    ：響完才返回 (嗶聲、一個音符；音框音效見 Buzzer_SFX.h)
 *           3. 引擎層 (Async)   ：0 延遲返回，由背景心跳推進：嗶聲、音符、單音樂譜 (BGM)、停止與查詢
 *           4. 多聲部音樂       ：Buzzer_Music.h (主旋律 + 伴奏，可從 SD 卡串流)
 *           5. 背景心跳 (1ms)   ：Board_Task_1ms 每 1ms 推進音效、BGM 與多聲部音樂
 *           函式清單見下方「快速找功能」；音框音效 (滑音、漸弱) 見 Buzzer_SFX.h，音符編號與頻率表見 Buzzer_Notes.h
 *
 * @note     【硬體】PB.11 (PWM4 / PWMB 通道 0) 經 PNP 電晶體驅動蜂鳴器，Active-Low，模組已轉換。
 *           蜂鳴器為主動式 (直流即發聲)；料號標 2400Hz，實測共振為 2960Hz ±10Hz (蜂鳴器上的貼紙須保留，
 *           撕掉後聲音很吵、很難聽，以下校正結果不再適用)
 *
 * @note     【校正音色】所有 PWM 發聲 (音符、StartFreq、音框音效) 自動套用人工試聽校正
 *           (預設開啟，Buzzer_SetCalibratedTone 可關閉)：
 *           C7 以下改成短脈衝消掉會讓音高亂跳的諧波 (以 2700Hz 為共振選要消掉的諧波)；F#7 ~ B7 (共振附近) 降低音量；其他照舊 50%。
 *           實測可用範圍 NOTE_C3 ~ NOTE_FS9 (C3 ~ B3 偏弱，主旋律建議 NOTE_C5 以上)；更低的音無法發出正確音高
 *
 * @note     【全域音量】Buzzer_SetGlobalVolume(0~100)，開機 100，0 = 靜音。做法是縮短每週期響的時間，音高不變。
 *           實測 (筆電麥克風錄音) 響的時間 100% ~ 30% 音量幾乎一樣，要縮到 20% 以下才明顯變小，
 *           所以模組用換算表讓音量每少 10 約小 1.7dB (100 -> 10 共約 15dB)；91~99 聽起來接近 100。
 *           影響所有 PWM 發聲 (BGM、PlayTone、StartFreq、音框音效) 與多聲部播放器 (Buzzer_Music，見其標頭)；
 *           StartFreq 與音框另有自己的 volume，與全域音量相乘 (例：全域 60 x 音框 50 = 音量 30)；
 *           不影響直流發聲 (Beep / Beeps / Buzzer_On：直流沒有週期可縮短，永遠最大聲)
 *
 * @note     【音軌優先順序】音效 (SFX) > 背景音樂 (BGM) > 多聲部播放器 (Buzzer_Music)。音效播完自動接回被打斷的音樂：
 *           - 簡單音效 (Beep / Beeps / PlayTone)：BGM 時間軸暫停，結束後從被打斷的音符接著播 (整首延後)
 *           - 音框音效 (PlaySFX)：BGM 時間軸照走 (節拍不延後)，結束後接回當下該播的音符
 *           - Buzzer_Music 一律照走，被搶佔時只讓出蜂鳴器
 *           - BGM 暫停中 (Buzzer_Async_PauseBGM) 不佔蜂鳴器：Buzzer_Music 可出聲，ResumeBGM 時再讓位
 *
 * @note     【預設值】時間參數傳 0 = BUZZER_DEFAULT_*_MS；次數參數 count 0 = 無限
 *
 * @warning  直通層與阻塞層會先停止所有背景聲音 (Buzzer_StartFreq 只在有背景聲音時才停)。
 *           Buzzer_Task_1ms 由 Board_Task_1ms 在 Timer0 中斷呼叫；其餘函式在主程式呼叫
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

// 音律 (鋼琴 88 鍵 + 延伸高音到 F#9)、音框音效、多聲部音樂
#include "Buzzer_Notes.h"
#include "Buzzer_SFX.h"
#include "Buzzer_Music.h"

/* ============================================================================
 * 快速找功能
 *
 * 開機：
 *   Buzzer_Init      設定腳位與 PWM、靜音 (開機初始化已自動呼叫)
 *   Buzzer_Task_1ms  1ms 心跳，推進背景音效與音樂 (引擎模式自動呼叫，一般不用管)
 *
 * 一直響到你關掉 (0 延遲)：
 *   Buzzer_On / Buzzer_Off  直流常響 / 靜音 (阻塞版 lab 自己 On / Off 產生方波)
 *   Buzzer_StartFreq        用指定頻率和音量一直響 (旋鈕調頻率；固定的警報器滑音改用音框音效的滑音格)
 *
 * 響完才返回 (阻塞版 lab)：
 *   Buzzer_Sync_Beep      嗶一聲
 *   Buzzer_Sync_PlayTone  播一個音符 (Do Re Mi)
 *
 * 背景音效 (主迴圈不停)：
 *   Buzzer_Async_Beep      嗶一聲 (按鍵回饋)
 *   Buzzer_Async_Beeps     嗶幾聲，0 = 一直嗶 (警告、倒數)
 *   Buzzer_Async_PlayTone  播一個音符 (答對、答錯)
 *
 * 背景音樂 (一個音一個音的樂譜)：
 *   Buzzer_Async_PlayBGM      播音符陣列 + 時長陣列，可重複幾次 (小蜜蜂、救護車)
 *   Buzzer_Async_GetBGMIndex  播到第幾個音 (跟著音樂換燈、換畫面)
 *   Buzzer_Async_PauseBGM     暫停 BGM (靜音，停在原處)
 *   Buzzer_Async_ResumeBGM    從暫停的地方繼續
 *   Buzzer_Async_IsBGMPaused  BGM 是不是暫停中 (同一顆鍵切換暫停 / 繼續)
 *
 * 停止與查詢：
 *   Buzzer_Async_Stop     全部停止並靜音 (音效、BGM、多聲部音樂)
 *   Buzzer_Async_StopSFX  只停音效，被打斷的 BGM 立刻接回
 *   Buzzer_Async_StopBGM  只停 BGM，音效照常播完
 *   Buzzer_Async_IsBusy   還有沒有聲音在播 (等播完再做下一件事)
 *
 * 音量與音色：
 *   Buzzer_SetGlobalVolume / Buzzer_GetGlobalVolume  全部聲音的音量 0 ~ 100 (旋鈕調音量)
 *   Buzzer_SetCalibratedTone                         開關校正音色 (關掉 = 原始 50% 方波，對照用)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別 (音符編號 NOTE_xx 見 Buzzer_Notes.h、音框型別見 Buzzer_SFX.h)
 * ============================================================================
 */

/* --- 0.1 預設時間：時間參數傳 0 時使用 --- */
#define BUZZER_DEFAULT_BEEP_MS   30u    // Beep / Beeps 的 on_ms、off_ms
#define BUZZER_DEFAULT_TONE_MS   200u   // PlayTone 的 duration_ms

/* ============================================================================
 * 1. 直通層 (Direct：0 延遲，立即生效)
 * ============================================================================
 */

/**
 * @brief  設定 PB.11 與 PWM，停止所有聲音
 * @return 無
 * @note   Board_Init 已呼叫 (在系統時脈設定之後)
 * @example Buzzer_Init();
 */
void Buzzer_Init(void);

/**
 * @brief  停止所有背景聲音 (音效、BGM、多聲部音樂)，蜂鳴器直流常響
 * @return 無
 * @note   用 On / Off 自己產生方波時，半週期可查 Buzzer_NoteHalfPeriodUs
 * @example Buzzer_On();
 */
void Buzzer_On(void);

/**
 * @brief  停止所有背景聲音 (音效、BGM、多聲部音樂) 並靜音
 * @return 無
 * @example Buzzer_Off();
 */
void Buzzer_Off(void);

/**
 * @brief  以指定頻率持續發聲，直到下一次呼叫或 Buzzer_Off (不會自己停)
 * @param  freq_hz 頻率 (Hz)，任意值皆可 (不限音階)；0 = 靜音。音符頻率可查 Buzzer_NoteFreqHz[NOTE_xx]
 * @param  volume  這個聲音的音量 0~100；0 = 靜音、100 = 最大聲 (刻度同 Buzzer_SetGlobalVolume)。
 *                 實際音量 = 全域音量 x volume / 100；音色照 Buzzer_SetCalibratedTone (開機為校正音色)
 * @return 無
 * @note   0 延遲返回，波形由硬體 PWM 持續產生。有背景聲音時先全部停止。
 *         連續以相同設定呼叫不會重啟波形 (不會有雜音)，可放在主迴圈每圈呼叫 (例：旋鈕連續調頻率)
 * @note   要固定長度、播完自己停的音符用 Buzzer_Sync_PlayTone / Buzzer_Async_PlayTone
 * @example
 * @code
uint32_t freq = (uint32_t)VR1_Async_GetMapped(262, 1047, VR1_CURVE_LINEAR);   // 旋鈕調頻率 C4 ~ C6
Buzzer_StartFreq(freq, 100);   // 每圈呼叫：頻率沒變不重啟波形，不會有雜音
 * @endcode
 */
void Buzzer_StartFreq(uint32_t freq_hz, uint8_t volume);

/**
 * @brief  設定音符是否使用人工校正音色 (開機預設開啟)
 * @param  enable true = 校正音色；false = 一律一般 50% 方波 (對照用；音量照樣套用)
 * @return 無
 * @note   影響所有 PWM 發聲 (BGM、PlayTone、StartFreq、音框音效)；下一次換音生效
 * @example Buzzer_SetCalibratedTone(false);   // 聽未校正的原始聲音
 */
void Buzzer_SetCalibratedTone(bool enable);

/**
 * @brief  設定全域音量 (所有 PWM 發聲與 Buzzer_Music 共用，開機預設 100)
 * @param  volume 0~100；0 = 靜音、100 = 最大聲；超過 100 視為 100。每少 10 約小 1.7dB
 * @return 無
 * @note   下一次換音生效 (正在響的長音不會中途變)；主迴圈每圈呼叫 Buzzer_StartFreq 時會立即套用；
 *         Buzzer_Music 在 1ms 內套用到正在響的音。
 *         音量變了才重算每個音符的暫存器值 (約 1ms)；和目前相同時直接返回，可放在主迴圈每圈呼叫 (旋鈕調音量)。
 *         Beep / Beeps / Buzzer_On 為直流發聲，不受影響
 * @example Buzzer_SetGlobalVolume((uint8_t)VR1_Async_GetMapped(0, 100, VR1_CURVE_LINEAR));   // 旋鈕調音量
 */
void Buzzer_SetGlobalVolume(uint8_t volume);

/**
 * @brief  讀取目前的全域音量
 * @return 0~100
 * @example Seg7_VRAM_SetNumber((int16_t)Buzzer_GetGlobalVolume(), false);
 */
uint8_t Buzzer_GetGlobalVolume(void);

/* ============================================================================
 * 2. 阻塞層 (Sync：等播完才返回)
 * ============================================================================
 */

/**
 * @brief  嗶一聲，等結束才返回
 * @param  duration_ms 長度；0 = BUZZER_DEFAULT_BEEP_MS
 * @return 無
 * @note   開始前停止所有背景聲音，結束後不會恢復；直流發聲，不受全域音量影響
 * @example Buzzer_Sync_Beep(60);
 */
void Buzzer_Sync_Beep(uint32_t duration_ms);

/**
 * @brief  播一個音符，等結束才返回
 * @param  note        音符 NOTE_A0 ~ NOTE_FS9 (實測可用 NOTE_C3 起，C3 ~ B3 偏弱)；REST 或超出範圍 = 靜音等待
 * @param  duration_ms 長度；0 = BUZZER_DEFAULT_TONE_MS
 * @return 無
 * @note   開始前停止所有背景聲音，結束後不會恢復
 * @example Buzzer_Sync_PlayTone(NOTE_C5, 300);
 */
void Buzzer_Sync_PlayTone(uint8_t note, uint32_t duration_ms);

/* ============================================================================
 * 3. 引擎層 (Async：0 延遲返回，由 Buzzer_Task_1ms 在背景推進；需開啟引擎模式)
 * ============================================================================
 */

/**
 * @brief  背景嗶一聲 (搶佔 BGM，結束後 BGM 接著播)
 * @param  duration_ms 長度；0 = BUZZER_DEFAULT_BEEP_MS
 * @return 無
 * @note   會停掉正在播的音效 (後播的贏)；BGM 時間軸暫停，嗶完從被打斷的音符接著播
 * @example Buzzer_Async_Beep(30);
 */
void Buzzer_Async_Beep(uint32_t duration_ms);

/**
 * @brief  背景連續嗶數聲：響 on_ms -> 停 off_ms 為一聲，最後一聲響完就結束 (搶佔 BGM，結束後 BGM 接著播)
 * @param  on_ms, off_ms 響、停時間；0 = BUZZER_DEFAULT_BEEP_MS
 * @param  count 聲數；0 = 無限 (用 Buzzer_Async_StopSFX 停止)
 * @return 無
 * @note   同 Buzzer_Async_Beep；總長 = count x on_ms + (count - 1) x off_ms
 * @example Buzzer_Async_Beeps(40, 30, 2);   // 嗶嗶兩聲
 */
void Buzzer_Async_Beeps(uint32_t on_ms, uint32_t off_ms, uint8_t count);

/**
 * @brief  背景播一個音符 (搶佔 BGM，結束後 BGM 接著播)
 * @param  note        音符 NOTE_A0 ~ NOTE_FS9 (實測可用 NOTE_C3 起，C3 ~ B3 偏弱)；REST 或超出範圍 = 靜音這段時間
 * @param  duration_ms 長度；0 = BUZZER_DEFAULT_TONE_MS
 * @return 無
 * @note   同 Buzzer_Async_Beep
 * @example Buzzer_Async_PlayTone(NOTE_G5, 100);
 */
void Buzzer_Async_PlayTone(uint8_t note, uint32_t duration_ms);

/**
 * @brief  背景播放樂譜 (BGM)
 * @param  notes        音符陣列 (NOTE_xx / REST)
 * @param  durations_ms 每個音符的時長；尾端留斷音 4 個週期 (最少 2ms，例 C4 16ms、C5 8ms、C6 4ms、C7 以上 2ms)，
 *                      讓同音連打聽得出分開 (時長不超過斷音者不留)；時長 0 的音符跳過
 * @param  len          音符數；notes / durations_ms 為 NULL 或 len 為 0 = 停止 BGM
 * @param  count        整首播放次數；0 = 無限
 * @return 無
 * @note   只保存指標不複製：兩個陣列播放期間必須有效 (用 static const)
 * @note   重新呼叫 = 換一首從頭播 (也解除暫停)；播完指定次數自動停止 (Buzzer_Async_GetBGMIndex 回到 0)
 * @example
 * @code
static const uint8_t  kNotes[] = { NOTE_G5, NOTE_E5, NOTE_E5, NOTE_F5, NOTE_D5, NOTE_D5 };
static const uint16_t kDur[]   = { 250, 250, 500, 250, 250, 500 };
Buzzer_Async_PlayBGM(kNotes, kDur, (uint16_t)(sizeof(kNotes) / sizeof(kNotes[0])), 0);   // 一直重播
 * @endcode
 */
void Buzzer_Async_PlayBGM(const uint8_t *notes, const uint16_t *durations_ms, uint16_t len, uint8_t count);

/**
 * @brief  停止所有聲音 (音效、BGM、Buzzer_Music) 並靜音
 * @return 無
 * @example Buzzer_Async_Stop();
 */
void Buzzer_Async_Stop(void);

/**
 * @brief  停止音效 (Beep / Beeps / PlayTone / PlaySFX)；被打斷的 BGM 立即接回
 * @return 無
 * @note   有音效在響才動硬體 (停掉後沒有 BGM 就靜音)；沒有音效時呼叫不影響 Buzzer_On / StartFreq 與 Buzzer_Music
 * @example Buzzer_Async_StopSFX();
 */
void Buzzer_Async_StopSFX(void);

/**
 * @brief  停止 BGM (音效照常播完)
 * @return 無
 * @note   有在播 BGM、且沒有音效在響時才靜音；沒在播時呼叫不動硬體
 * @example Buzzer_Async_StopBGM();
 */
void Buzzer_Async_StopBGM(void);

/**
 * @brief  暫停 BGM：時間軸停在原處並靜音
 * @return 無
 * @note   沒在播或已暫停時不動作；音效照常播完，結束後不接回 BGM (維持靜音)
 * @note   暫停中不佔蜂鳴器 (Buzzer_Music 可出聲)；Buzzer_Async_IsBusy 仍為 true、GetBGMIndex 停在暫停的音
 * @note   PlayBGM 換歌、StopBGM、Buzzer_Async_Stop 都會解除暫停；0 延遲
 * @example Buzzer_Async_PauseBGM();
 */
void Buzzer_Async_PauseBGM(void);

/**
 * @brief  從暫停的地方繼續 BGM：同一個音符接著播完剩下的時間
 * @return 無
 * @note   沒有暫停時不動作；音效正在響時先不出聲，音效結束後自動接回；0 延遲
 * @example Buzzer_Async_ResumeBGM();
 */
void Buzzer_Async_ResumeBGM(void);

/**
 * @brief  BGM 是不是暫停中
 * @return true = 暫停中；沒播、播放中、已停止都是 false
 * @note   0 延遲
 * @example
 * @code
if (Buzzer_Async_IsBGMPaused()) Buzzer_Async_ResumeBGM();   // 同一顆鍵：暫停 <-> 繼續
else                            Buzzer_Async_PauseBGM();
 * @endcode
 */
bool Buzzer_Async_IsBGMPaused(void);

/**
 * @brief  查背景聲音是否進行中：音效、BGM 或 Buzzer_Music (BGM、Buzzer_Music 暫停中也算)
 * @return true = 進行中
 * @note   Buzzer_On / Buzzer_StartFreq 的常響不算 (不是背景任務)
 * @example if (!Buzzer_Async_IsBusy()) Buzzer_Async_Beep(30);
 */
bool Buzzer_Async_IsBusy(void);

/**
 * @brief  目前 BGM 播到第幾個音符 (從 0 起算)
 * @return 音符索引；沒有 BGM (沒播、已停止、播完) 時為 0
 * @note   簡單音效打斷 BGM 期間停在被打斷的那一個音
 * @example LED4_DisplayNumber((int32_t)(Buzzer_Async_GetBGMIndex() % 16u));   // 第幾個音用 4 顆燈顯示
 */
uint16_t Buzzer_Async_GetBGMIndex(void);

/* ============================================================================
 * 4. 背景心跳 (1ms)
 * ============================================================================
 */

/**
 * @brief  推進音效、BGM、Buzzer_Music 一毫秒
 * @return 無
 * @note   Board_Task_1ms 已呼叫；自訂 Timer0 回呼才需要自己呼叫，勿重複
 * @example Buzzer_Task_1ms();
 */
void Buzzer_Task_1ms(void);

/* 模組內部共用的函式 (音效、BGM、多聲部之間交接蜂鳴器) 在 Buzzer_Internal.h，應用層勿引入 */

#endif /* BUZZER_H */
