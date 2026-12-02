#ifndef BUZZER_MUSIC_H
#define BUZZER_MUSIC_H

/******************************************************************************
 * @file     Buzzer_Music.h
 * @brief    多聲部音樂播放器：最多 4 個聲部同時發聲 (脈衝混音；另有分時輪流音色)
 *
 * @details  蜂鳴器唯一的樂曲播放器 (舊的 Buzzer_Chiptune 與 Music/ScorePlayer 已移除)。
 *           樂譜格式與轉檔工具的分工見 Tools/musics/PlayerFormat.md。
 *           Buzzer.h 已引入本檔；全部為背景播放 (由 Buzzer_Task_1ms 推進)，需開啟引擎模式。
 *           函式清單見下方「快速找功能」；一首歌的寫法見 Buzzer_Music_Play 的範例。
 *
 * @note     【硬體】脈衝混音音色使用 TIMER2：只在脈衝要開或關的時間中斷，直接開關 PB11 (不用 PWM)，
 *           脈衝長度精確到 0.1us；TIMER2 中斷用最高優先權 IRQ_PRIO_PULSE，可以插隊 Timer0 (1ms 心跳)，
 *           脈衝時間才準 (各中斷的優先權見 System/Irq.h)。
 *           分時音色不用 TIMER2，走一般單音的 PWM。
 *
 * @note     【音尾空隙】每個音尾自動靜音，同音連續才分得開 (從音符長度扣，不影響節奏)：
 *           單聲部 = 4 個週期 (最少 2ms，同 BGM)；2 聲部以上至少 21ms (其他聲部會蓋掉短空隙)；
 *           最多佔音長的 1/4。音符加 BUZZER_MUSIC_LEGATO = 圓滑，不留空隙。
 *
 * @note     【音量】兩種單位，分開設定，最後都變成每個聲部的脈衝寬度：
 *           - 音量 (0~100，查換算表)：強弱表 x 全域音量 (Buzzer_SetGlobalVolume) → 每週期最多響多久 (寬度上限)。
 *             與其他發聲用同一張換算表，每少 10 約小 1.2~2.3dB (2026-11-08 麥克風實測 C4~C7)。
 *             音量 100 不截短 (聲音最豐富)；越小聲脈衝越短，聲音越單薄 (試聽確認可接受)。
 *             C4 等低音的脈衝本來就長，100 → 90 會一次小約 5dB；C7 的脈衝本來就短，70 以上幾乎不變。
 *           - 聲部比例 (0~100%，直接乘寬度)：樂譜的 voice_level x Buzzer_Music_SetVoiceLevel。
 *             決定聲部之間的比例，每個音高的比例都一樣；預設主旋律 100、其他聲部 50。
 *           - 聲部寬度 = min(音高寬度, 寬度上限) x 聲部比例 (最短 1us；比例 0 = 這個聲部靜音，時間軸照走)
 *
 * @note     【位置回報】小節 / 拍 / 樂譜時間 ms / 每拍通知，依變速表換算 (拍號應在小節線上換)；
 *           整體速度倍率 Buzzer_Music_SetSpeed 只改快慢，不改音高，也不影響回報的樂譜時間。
 *
 * @note     【讓位】優先順序 音效 (SFX) > BGM > 本播放器：音效在響或 BGM 在播 (含 BGM 的休止與斷音，不含 BGM 暫停中) 時
 *           本播放器靜音，但時間軸照走
 *           (節拍不延後，節奏遊戲的同步不會亂)，它們結束後立刻接回當下該播的音。
 *           Buzzer_Music_Pause 才會讓時間軸停住。
 *
 * @note     【音色】Buzzer_Music_SetTimbre 全域設定 (不寫在樂譜裡)，下一次 Play 生效。
 *           依據：Bench/App_BuzzerMix.c、App_BuzzerMixListen.c 的試聽與筆電麥克風量測 (2026-11-08)
 *           - BUZZER_MUSIC_TIMBRE_MIX (預設，主力)：脈衝混音。每個聲部照自己的頻率發短脈衝疊在同一支腳上
 *             (F#6 = 80us，依週期縮放，再乘聲部比例)。聽起來最像「同時好幾個音」，
 *             1~4 聲部都適用。原本的備用音色 (中斷 100kHz) 已由事件計時取代 (更準、雜音更少)，不再提供
 *           - BUZZER_MUSIC_TIMBRE_TDM：分時輪流。各聲部輪流用一般單音 (PWM 校正音色) 響 5ms。
 *             每個音比較乾淨，但頻譜被切散，每部比單獨小 15~27dB；4 聲部時低音只剩 -17~-25dB。
 *             只建議 2 聲部 (主旋律 + 低音最平衡)；1 聲部時就是一般單音。
 *             休止、音尾空隙中的聲部不佔時段。聲部比例只認 0 (不佔時段)，其他值不影響 (各聲部原本就輪流、不互相蓋掉)。
 *
 * @note     【CPU 負擔】一般歌曲約 3~6%；脈衝混音音越高越重 (4 聲部 C7~C8 約 31%)。
 *           各音高、聲部數的實測表見 Docs/Hardware/README.md「模組實測紀錄」。
 ******************************************************************************/

#include <stdint.h>
#include <stdbool.h>
#include "Buzzer_Notes.h"

/* ============================================================================
 * 快速找功能
 *
 * 播放與停止：
 *   Buzzer_Music_Play        播一首寫在程式裡的歌，可重複幾次 (多聲部：主旋律 + 伴奏 + 低音)
 *   Buzzer_Music_PlayStream  播 SD 卡上的歌 (邊播邊補資料，只播一次)
 *   Buzzer_Music_Stop        停止並靜音
 *   Buzzer_Music_IsBusy      還有沒有歌在播 (暫停中也算)
 *
 * 暫停與跳轉：
 *   Buzzer_Music_Pause / Buzzer_Music_Resume  暫停 / 從原處繼續 (時間軸一起停)
 *   Buzzer_Music_IsPaused                     是不是暫停中
 *   Buzzer_Music_SeekMeasure                  跳到第幾小節 (練習某一段)
 *
 * 播到哪裡 (節奏遊戲對拍子)：
 *   Buzzer_Music_GetPosition_ms     樂譜時間 ms (和譜面上的時間比對)
 *   Buzzer_Music_GetMeasure         第幾小節
 *   Buzzer_Music_GetBeat            小節內第幾拍
 *   Buzzer_Music_Async_GetBeat      進入新的一拍時回報一次 (跟著拍子閃燈)
 *   Buzzer_Music_GetTempo           目前的速度與拍號
 *   Buzzer_Music_GetBeatElapsed_ms  這一拍走了幾 ms (自己推算下一拍)
 *
 * 速度、聲部、音色：
 *   Buzzer_Music_SetSpeed / Buzzer_Music_GetSpeed            整體快慢 10 ~ 400%，音高不變 (練習模式放慢)
 *   Buzzer_Music_SetVoiceLevel / Buzzer_Music_GetVoiceLevel  某個聲部的大小聲，0 = 關掉 (只聽主旋律)
 *   Buzzer_Music_SetTimbre / Buzzer_Music_GetTimbre          音色：脈衝混音 (預設) / 分時輪流
 *
 * SD 卡串流 (PlayStream 之後在主迴圈補資料)：
 *   Buzzer_Music_Stream_GetFreeBlock  有空的區塊就給位置 (讀 512 bytes 進去)
 *   Buzzer_Music_Stream_Commit        寫好了，交給播放器
 *   Buzzer_Music_Stream_GetUnderruns  資料沒跟上過幾次 (讀卡太慢)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* --- 0.1 聲部、時間單位、速度與比例 --- */
#define BUZZER_MUSIC_VOICE_MAX       4u      // 最多幾個聲部
#define BUZZER_MUSIC_TICKS_PER_BEAT  48u     // 每拍 (四分音符) 幾格
#define BUZZER_MUSIC_BPM_SCALE       100u    // 變速表的 BPM 存 BPM x 100 (例：147.5 BPM 寫 14750)
#define BUZZER_MUSIC_LEGATO          0x80u   // 音符編號 | 本旗標 = 圓滑：連到下一個音，不留音尾空隙
#define BUZZER_MUSIC_NOTE_MASK       0x7Fu   // 取出音符編號 (去掉圓滑旗標)
#define BUZZER_MUSIC_SPEED_DEFAULT   100u    // 整體速度倍率 % (開機預設 = 原速)
#define BUZZER_MUSIC_SPEED_MIN       10u     // 倍率下限 (1/10 速)
#define BUZZER_MUSIC_SPEED_MAX       400u    // 倍率上限 (4 倍速)
#define BUZZER_MUSIC_LEVEL_MAX       100u    // 聲部比例上限 % (完整寬度)
#define BUZZER_MUSIC_LEVEL_MELODY    100u    // 預設聲部比例：聲部 1 (主旋律) 完整寬度
#define BUZZER_MUSIC_LEVEL_ACCOMP    50u     // 預設聲部比例：其他聲部 (含低音) 減半 (2026-11-08 試聽：完整寬度的低音會蓋過主旋律)

/* --- 0.2 陣列樂曲 (Buzzer_Music_Play)：聲部列表、變速表、強弱表、音色、一首歌 --- */

/** 聲部列表的一個音 (3 bytes，與 SD 卡 .bin 格式相同) */
typedef struct __attribute__((packed)) {
    uint8_t  note;      /**< REST 或 NOTE_xx，可加 BUZZER_MUSIC_LEGATO */
    uint16_t ticks;     /**< 長度 (格)，>= 1 */
} Buzzer_MusicNote;

/** 變速表的一筆：從 tick 格起改用這個速度與拍號，直到下一筆 */
typedef struct __attribute__((packed)) {
    uint32_t tick;      /**< 從第幾格開始 (第 1 筆必須是 0，之後遞增) */
    uint16_t bpm_x100;  /**< BPM x BUZZER_MUSIC_BPM_SCALE */
    uint8_t  beats;     /**< 每小節幾拍 (以四分音符為一拍) */
} Buzzer_MusicTempo;

/** 強弱表的一筆：從 tick 格起改用這個音量，直到下一筆 */
typedef struct __attribute__((packed)) {
    uint32_t tick;      /**< 從第幾格開始 (第 1 筆必須是 0，之後遞增) */
    uint8_t  volume;    /**< 0 ~ 100，再乘上全域音量 */
} Buzzer_MusicDynamic;

/** 音色 (Buzzer_Music_SetTimbre) */
typedef enum {
    BUZZER_MUSIC_TIMBRE_MIX = 0,   /**< 脈衝混音 (預設，主力)：1~4 聲部 */
    BUZZER_MUSIC_TIMBRE_TDM        /**< 分時輪流 5ms：建議 2 聲部 */
} Buzzer_MusicTimbre;

/** 一首歌 (用 static const 宣告，播放期間必須有效) */
typedef struct {
    const Buzzer_MusicNote    *voices[BUZZER_MUSIC_VOICE_MAX];     /**< 聲部 1 = 主旋律，最後一個 = 低音 */
    uint16_t                   voice_len[BUZZER_MUSIC_VOICE_MAX];  /**< 各聲部音符數 */
    uint8_t                    voice_count;                        /**< 用幾個聲部 (1 ~ 4) */
    uint8_t                    voice_level[BUZZER_MUSIC_VOICE_MAX];/**< 各聲部比例 % (0 ~ 100，乘脈衝寬度)；
                                                                        通常 { BUZZER_MUSIC_LEVEL_MELODY, BUZZER_MUSIC_LEVEL_ACCOMP, ... }。
                                                                        必填：漏寫 = 0 = 該聲部靜音 */
    const Buzzer_MusicTempo   *tempo;                              /**< 變速表 (至少 1 筆) */
    uint8_t                    tempo_len;
    const Buzzer_MusicDynamic *dynamics;                           /**< 強弱表；NULL (0 筆) = 整首音量 100 */
    uint8_t                    dynamics_len;
} Buzzer_MusicSong;

/* ----------------------------------------------------------------------------
 * 0.3 串流樂曲：樂譜不必整首放在記憶體，邊播邊補 (SD 卡上的歌用這個；讀檔由 Music/SongFile 負責，本模組不碰 SD)
 *
 * 資料是一條依時間排好的紀錄，每格 4 bytes (little-endian)，第 1 個 byte 是種類：
 *   0 ~ 3                    聲部 1 ~ 4 的下一個音，1 格：{ 種類, Buzzer_MusicNote 3 bytes }
 *   BUZZER_MUSIC_EV_TEMPO    變速 / 換拍號，2 格：{ 種類, Buzzer_MusicTempo 7 bytes }
 *   BUZZER_MUSIC_EV_DYNAMIC  強弱，2 格：{ 種類, Buzzer_MusicDynamic 5 bytes, 0, 0 }
 *   BUZZER_MUSIC_EV_SKIP     填充，1 格 (其餘 3 bytes 不看)
 *   BUZZER_MUSIC_EV_END      曲終，1 格：所有聲部的最後一個音結束時停止
 * 排列規則 (轉檔工具負責)：
 *   - 依「開始的那一格」由小到大；同一格先放變速 / 強弱，再放各聲部的音 (聲部編號小的在前)
 *   - 每個聲部的音一個接一個，中間沒有空檔 (休止也是一個音)，所有聲部補到一樣長
 *   - 曲首 (第 0 格) 的速度與強弱寫在 Buzzer_MusicStream，不放在紀錄裡
 *   - 每 128 格 = 一個區塊 (512 bytes = SD 卡一個扇區)；2 格的紀錄不可跨區塊 (前面補一格 SKIP)
 *
 * 用法：緩衝區 (2 個區塊) 由呼叫者宣告；主迴圈有空區塊就補一塊，心跳一格一格取用
 *   (開始播放見 Buzzer_Music_PlayStream、補資料見 Buzzer_Music_Stream_GetFreeBlock 的範例；
 *    SD 卡上的歌由 Music/SongFile 開檔、讀檔頭、補資料)
 * 與陣列樂曲的差別：只播一次 (不反覆)、不能跳小節 (Buzzer_Music_SeekMeasure 回傳 false)；其餘函式都一樣
 * 資料沒跟上時 (緩衝區取到底卻沒有曲終)：靜音、時間軸停住，補進資料後從原處繼續，並記一次 Buzzer_Music_Stream_GetUnderruns；
 * 資料不合法 (不認得的種類、格數 0、BPM 0、變速紀錄的格位比目前這段早、2 格的紀錄跨區塊) 當成曲終，直接停止
 * ---------------------------------------------------------------------------- */
#define BUZZER_MUSIC_STREAM_SLOT_BYTES   4u      // 一格
#define BUZZER_MUSIC_STREAM_BLOCK_BYTES  512u    // 一個區塊 = 128 格 = SD 卡一個扇區
#define BUZZER_MUSIC_STREAM_BUF_BYTES    (2u * BUZZER_MUSIC_STREAM_BLOCK_BYTES)   // 緩衝區 = 2 個區塊
#define BUZZER_MUSIC_EV_TEMPO            0x10u
#define BUZZER_MUSIC_EV_DYNAMIC          0x11u
#define BUZZER_MUSIC_EV_SKIP             0xFEu
#define BUZZER_MUSIC_EV_END              0xFFu

/** 串流樂曲開頭就要知道的資訊 (SD 卡的歌寫在檔頭) */
typedef struct {
    uint8_t           voice_count;                         /**< 用幾個聲部 (1 ~ 4) */
    uint8_t           voice_level[BUZZER_MUSIC_VOICE_MAX]; /**< 各聲部比例 % (同 Buzzer_MusicSong) */
    uint8_t           volume;                              /**< 曲首的強弱 0 ~ 100 */
    Buzzer_MusicTempo tempo;                               /**< 曲首的速度與拍號 (tick 不看，一律當 0) */
} Buzzer_MusicStream;

/**
 * @brief  背景播放一首串流樂曲 (從頭開始，播一次)；資料補進來之前時間軸停在曲首等
 * @param  stream 開頭資訊 (函式內會複製，呼叫後可以丟掉)；NULL、聲部數不在 1 ~ 4、BPM 0 = 停止
 * @param  buf    緩衝區，BUZZER_MUSIC_STREAM_BUF_BYTES bytes，播放期間必須有效；NULL = 停止
 * @return 無
 * @note   先停掉正在播的歌並靜音 (Buzzer_On / StartFreq 的常響也停；音效或 BGM 在響時不動)；整首播完自動停止 (Buzzer_Music_IsBusy 變 false)
 * @example
 * @code
static uint8_t s_buf[BUZZER_MUSIC_STREAM_BUF_BYTES];
static const Buzzer_MusicStream kInfo = {
    .voice_count = 2,
    .voice_level = { BUZZER_MUSIC_LEVEL_MELODY, BUZZER_MUSIC_LEVEL_ACCOMP },
    .volume      = 100,
    .tempo       = { 0, 120u * BUZZER_MUSIC_BPM_SCALE, 4 },   // 120 BPM、4/4 拍
};
Buzzer_Music_PlayStream(&kInfo, s_buf);
Buzzer_Music_Pause();   // 先暫停，主迴圈把兩個區塊補好再 Buzzer_Music_Resume
 * @endcode
 */
void Buzzer_Music_PlayStream(const Buzzer_MusicStream *stream, uint8_t *buf);

/**
 * @brief  取得緩衝區裡空著的區塊，寫滿 BUZZER_MUSIC_STREAM_BLOCK_BYTES 後呼叫 Buzzer_Music_Stream_Commit
 * @return 區塊位置；兩個區塊都還有資料、或目前不是串流樂曲 (含已播完 / 已停止) 回傳 NULL
 * @note   只能在主程式呼叫；暫停中也可以補
 * @example
 * @code
static FIL s_song_file;   // 已用 f_open 開好、讀過檔頭的歌 (Music/SongFile 負責這些)
UINT got = 0;
uint8_t *block = Buzzer_Music_Stream_GetFreeBlock();
if (block != NULL &&
    f_read(&s_song_file, block, BUZZER_MUSIC_STREAM_BLOCK_BYTES, &got) == FR_OK &&
    got == BUZZER_MUSIC_STREAM_BLOCK_BYTES) {
    Buzzer_Music_Stream_Commit();
}
 * @endcode
 */
uint8_t *Buzzer_Music_Stream_GetFreeBlock(void);

/**
 * @brief  剛才 Buzzer_Music_Stream_GetFreeBlock 給的區塊已經寫好，交給播放器
 * @return 無
 * @note   沒有空區塊時不動作 (例如讀檔途中歌已經被停止)
 * @example Buzzer_Music_Stream_Commit();   // 寫法見 Buzzer_Music_Stream_GetFreeBlock
 */
void Buzzer_Music_Stream_Commit(void);

/**
 * @brief  這首串流樂曲播到一半資料沒跟上的次數 (每次 Buzzer_Music_PlayStream 歸 0)
 * @return 0 = 正常。不是 0 代表樂曲曾經停下來等資料，回報的樂譜時間與實際經過的時間已經不同
 * @example
 * @code
if (Buzzer_Music_Stream_GetUnderruns() != 0) {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "SD TOO SLOW");   // 讀卡太慢或卡片被拔走
}
 * @endcode
 */
uint16_t Buzzer_Music_Stream_GetUnderruns(void);

/**
 * @brief  背景播放一首歌 (從頭開始)
 * @param  song  歌曲；NULL、聲部數不在 1 ~ 4、或沒有變速表 = 停止
 * @param  count 整首播放次數；0 = 無限 (全部聲部都播完才算一次，接著從頭重播)
 * @return 無
 * @note   先停掉正在播的歌並靜音 (同 Buzzer_Music_PlayStream)；音色照 Buzzer_Music_SetTimbre 的設定；只保存指標，歌與裡面的陣列播放期間必須有效 (static const)
 * @note   合法條件：聲部數 1 ~ 4、變速表至少 1 筆且第 1 筆 tick = 0、每筆 BPM 不是 0、至少一個聲部有音符、
 *         有音符的聲部指標不是 NULL、強弱表 NULL 時 dynamics_len 為 0
 * @example
 * @code
static const Buzzer_MusicNote kMelody[] = {   // 一格 = 1/48 拍：48 = 四分音符、24 = 八分音符
    { NOTE_C5, 48 }, { NOTE_D5, 48 }, { NOTE_E5, 48 }, { REST, 48 },
};
static const Buzzer_MusicNote kBass[] = {
    { NOTE_C4, 96 }, { NOTE_G4, 96 },
};
static const Buzzer_MusicTempo kTempo[] = { { 0, 120u * BUZZER_MUSIC_BPM_SCALE, 4 } };   // 120 BPM、4/4 拍
static const Buzzer_MusicSong kSong = {
    .voices       = { kMelody, kBass },
    .voice_len    = { 4, 2 },
    .voice_count  = 2,
    .voice_level  = { BUZZER_MUSIC_LEVEL_MELODY, BUZZER_MUSIC_LEVEL_ACCOMP },
    .tempo        = kTempo,
    .tempo_len    = 1,
    .dynamics     = NULL,   // 沒有強弱表 = 整首音量 100
    .dynamics_len = 0,
};
Buzzer_Music_Play(&kSong, 0);   // 一直重播
 * @endcode
 */
void Buzzer_Music_Play(const Buzzer_MusicSong *song, uint8_t count);

/**
 * @brief  停止播放並靜音 (音效或 BGM 正在用蜂鳴器時不打斷它們)
 * @return 無
 * @note   沒有歌在播時不動硬體 (不影響 Buzzer_On / Buzzer_StartFreq 的常響)
 * @example Buzzer_Music_Stop();
 */
void Buzzer_Music_Stop(void);

/**
 * @brief  是否有歌在播 (暫停中也算；播完或 Stop 後變 false)
 * @return true = 播放中或暫停中；false = 停止
 * @example
 * @code
if (!Buzzer_Music_IsBusy()) {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "SONG END");
}
 * @endcode
 */
bool Buzzer_Music_IsBusy(void);

/**
 * @brief  暫停：時間軸停住並靜音 (小節、拍、樂譜時間都停在原處)；沒在播或已暫停則不動作
 * @return 無
 * @example Buzzer_Music_Pause();
 */
void Buzzer_Music_Pause(void);

/**
 * @brief  從暫停的位置繼續播放；沒有暫停則不動作
 * @return 無
 * @example Buzzer_Music_Resume();
 */
void Buzzer_Music_Resume(void);

/**
 * @brief  是否暫停中
 * @return true = 暫停中；停止中或播放中 = false
 * @example
 * @code
if (Keypad_Async_GetPressed() == 5u) {   // 按 5 暫停 / 繼續
    if (Buzzer_Music_IsPaused()) Buzzer_Music_Resume();
    else                         Buzzer_Music_Pause();
}
 * @endcode
 */
bool Buzzer_Music_IsPaused(void);

/**
 * @brief  目前在第幾小節 (從 1 算；依變速表的拍號，跨過變速與換拍號；反覆播放時每次從 1 重算)
 * @return 小節編號；停止中 = 0
 * @example Seg7_VRAM_SetNumber((int16_t)Buzzer_Music_GetMeasure(), false);
 */
uint16_t Buzzer_Music_GetMeasure(void);

/**
 * @brief  目前在小節內第幾拍 (從 1 算，以四分音符為一拍)
 * @return 拍號；停止中 = 0
 * @example if (Buzzer_Music_GetBeat() == 1) LED4_AllOn();
 */
uint8_t Buzzer_Music_GetBeat(void);

/**
 * @brief  目前位置的速度與拍號 (跟著變速表變；暫停中停在暫停那一刻)
 * @return .tick = 這一筆變速從第幾格開始、.bpm_x100 = BPM x BUZZER_MUSIC_BPM_SCALE、.beats = 每小節幾拍；
 *         停止中三個都是 0
 * @note   和 Buzzer_Music_GetBeatElapsed_ms 搭配，可以在音樂停住時 (暫停、倒數) 自己推算拍子
 * @example
 * @code
Buzzer_MusicTempo t = Buzzer_Music_GetTempo();
if (t.bpm_x100 != 0) {   // 0 = 停止中
    uint32_t beat_ms = 60000u * BUZZER_MUSIC_BPM_SCALE / t.bpm_x100;   // 一拍幾 ms
    LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "%u/4  %lums", (unsigned int)t.beats, (unsigned long)beat_ms);
}
 * @endcode
 */
Buzzer_MusicTempo Buzzer_Music_GetTempo(void);

/**
 * @brief  目前這一拍已經走了幾 ms (樂譜時間，原速，不受 Buzzer_Music_SetSpeed 倍率影響)
 * @return 0 ~ 一拍的長度 (四捨五入到 ms)；停止中 = 0
 * @note   拍子中途變速時以目前這一筆的 BPM 換算；含 64 位元除法 (同 Buzzer_Music_GetPosition_ms，約 0.2ms)
 * @example
 * @code
Buzzer_MusicTempo t = Buzzer_Music_GetTempo();
if (t.bpm_x100 != 0) {
    uint32_t beat_ms    = 60000u * BUZZER_MUSIC_BPM_SCALE / t.bpm_x100;
    uint32_t elapsed_ms = Buzzer_Music_GetBeatElapsed_ms();             // 四捨五入，可能比 beat_ms 多 1
    uint32_t to_next_ms = (elapsed_ms < beat_ms) ? beat_ms - elapsed_ms : 0u;   // 下一拍還有多久
    if (to_next_ms < 50u) RGB_Set(RGB_COLOR_GREEN);                    // 拍子快到時亮綠燈
    else                  RGB_Clear();
}
 * @endcode
 */
uint32_t Buzzer_Music_GetBeatElapsed_ms(void);

/**
 * @brief  播放位置：樂譜時間 (ms)，從曲首算
 * @return 這個位置在「原速」下是第幾 ms (依變速表換算，不受 Buzzer_Music_SetSpeed 倍率影響，
 *         可直接和譜面上的 ms 比對)；停止中 = 0
 * @note   每次約 0.2ms (M0 沒有硬體除法，內含 3 次 64 位元除法)，與變速表有幾筆無關；
 *         遊戲每幀查一次即可，不要放在每個音符的迴圈裡
 * @example LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "%lums", (unsigned long)Buzzer_Music_GetPosition_ms());
 */
uint32_t Buzzer_Music_GetPosition_ms(void);

/**
 * @brief  每進入新的一拍回報一次 (讀取後清除；曲首與每次重播的第 1 拍也會回報)
 * @return 新的一拍的拍號 (1 ~ 每小節拍數)；沒有新拍或停止中 = 0
 * @example
 * @code
uint8_t beat = Buzzer_Music_Async_GetBeat();
if (beat == 1u) {
    LED4_AllOn();    // 小節第一拍全亮
} else if (beat != 0u) {
    LED4_Clear();    // 其他拍熄滅
}
 * @endcode
 */
uint8_t Buzzer_Music_Async_GetBeat(void);

/**
 * @brief  設定整體速度倍率 (所有歌共用，開機 100；音高不變，播放中 1ms 內生效)
 * @param  percent 10 ~ 400 (%)；例：80 = 慢 20%。超出範圍取最近的邊界
 * @return 無
 * @note   音尾空隙仍用實際 ms，放慢時同音一樣分得開
 * @example Buzzer_Music_SetSpeed(80);
 */
void Buzzer_Music_SetSpeed(uint16_t percent);

/**
 * @brief  目前的整體速度倍率 (%)
 * @return 10 ~ 400；開機 BUZZER_MUSIC_SPEED_DEFAULT (100)
 * @example Buzzer_Music_SetSpeed((uint16_t)(Buzzer_Music_GetSpeed() + 10u));   // 加快 10%
 */
uint16_t Buzzer_Music_GetSpeed(void);

/**
 * @brief  設定聲部比例的執行中倍率 (所有歌共用，開機全部 100；播放中 1ms 內生效，不打斷相位)
 * @param  voice   聲部 1 ~ BUZZER_MUSIC_VOICE_MAX (1 = 主旋律)；其他值不動作
 * @param  percent 0 ~ 100 (%)，超過取 100；0 = 這個聲部靜音 (時間軸照走)
 * @return 無
 * @note   實際比例 = 樂譜的 voice_level x 本值 / 100 (見【音量】)；分時音色只認 0
 * @example Buzzer_Music_SetVoiceLevel(4, 0);   // 4 聲部的歌：關掉低音
 */
void Buzzer_Music_SetVoiceLevel(uint8_t voice, uint8_t percent);

/**
 * @brief  目前的執行中倍率 (不含樂譜的 voice_level)
 * @param  voice 聲部 1 ~ BUZZER_MUSIC_VOICE_MAX
 * @return 0 ~ 100 (%)；voice 超出範圍 = 0
 * @example Buzzer_Music_SetVoiceLevel(4, (Buzzer_Music_GetVoiceLevel(4) == 0u) ? 100u : 0u);   // 低音開 / 關切換
 */
uint8_t Buzzer_Music_GetVoiceLevel(uint8_t voice);

/**
 * @brief  跳到第 measure 小節的開頭 (依變速表的拍號換算)；各聲部從那一格正在響的音接著播
 * @param  measure 小節編號 (從 1 算，同 Buzzer_Music_GetMeasure)
 * @return true = 已跳過去；停止中、0、超過曲尾、或正在播串流樂曲 = false (不動作)
 * @note   暫停中跳過去仍維持暫停；速度、強弱照那個位置的設定；Async_GetBeat 會回報新位置的拍
 * @example
 * @code
if (!Buzzer_Music_SeekMeasure(12)) {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "NO BAR 12");   // 停止中、超過曲尾或串流樂曲
}
 * @endcode
 */
bool Buzzer_Music_SeekMeasure(uint16_t measure);

/**
 * @brief  設定音色 (所有歌共用，開機 BUZZER_MUSIC_TIMBRE_MIX；下一次 Play 生效，正在播的歌不變)
 * @param  timbre BUZZER_MUSIC_TIMBRE_MIX 或 BUZZER_MUSIC_TIMBRE_TDM；其他值不動作
 * @return 無
 * @example Buzzer_Music_SetTimbre(BUZZER_MUSIC_TIMBRE_TDM);   // 下一首改用分時輪流 (2 聲部的歌)
 */
void Buzzer_Music_SetTimbre(Buzzer_MusicTimbre timbre);

/**
 * @brief  目前設定的音色 (下一次 Play 會用的；正在播的歌可能還是舊的)
 * @return BUZZER_MUSIC_TIMBRE_MIX 或 BUZZER_MUSIC_TIMBRE_TDM
 * @example
 * @code
bool mix = (Buzzer_Music_GetTimbre() == BUZZER_MUSIC_TIMBRE_MIX);
Buzzer_Music_SetTimbre(mix ? BUZZER_MUSIC_TIMBRE_TDM : BUZZER_MUSIC_TIMBRE_MIX);   // 切換音色
 * @endcode
 */
Buzzer_MusicTimbre Buzzer_Music_GetTimbre(void);

/* 1ms 推進 (Buzzer_Task_1ms 呼叫) 在 Buzzer_Internal.h */

#endif /* BUZZER_MUSIC_H */
