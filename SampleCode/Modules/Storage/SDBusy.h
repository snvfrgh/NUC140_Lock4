#ifndef SDBUSY_H
#define SDBUSY_H

/******************************************************************************
 * @file     SDBusy.h
 * @brief    SD 長時間讀寫時的背景動畫 (Timer1 中斷，最低優先權)
 *
 * @details  【架構分層】
 *           1. 等待動畫 (主程式)：Begin / End 立即回傳，中間的動畫在 TIMER1 中斷裡背景播放
 *           2. 測試用計數：確認動畫有在跑、顏色有沒有被打斷
 *           函式清單見下方「快速找功能」；SD 三個模組的分工見 SDCard.h 檔頭
 *
 * @note     【用法】把耗時的 FatFs 操作包起來，主程式照常阻塞：
 *               SDBusy_Begin(SDBUSY_WRITING);
 *               f_write(...);
 *               f_close(...);
 *               SDBusy_End();
 *
 *           【使用限制】
 *           Begin 到 End 之間整個 LCD 歸動畫使用 (內部開一個批次擋住背景刷新與物件 / 掛鉤合成，
 *           用過 LCD 物件或 LCD_Screen_SetFPS 的程式也可以直接用)；這段時間主程式畫的東西不會出現，
 *           也不要改對比度、灰階等螢幕設定。灰階開著時 Begin 會先關掉 (灰點併成黑點)，End 再開回來。
 *           End 會清屏並把對比度、灰階還原成 Begin 之前的樣子，之後由呼叫端重畫背景 (物件會自己重新出現)；
 *           例外：灰階開著時對比度回到灰階預設 LCD_GREY_CONTRAST (灰階期間自己調過的對比度不保留)。
 *           連續多個操作請包在同一組 Begin / End，中途再呼叫 Begin 換文字；
 *           每個操作各包一組，畫面會在 End 清屏時閃白。
 *           Begin / End 只能在主程式呼叫。
 *           動畫約佔 31% CPU，實測讀取慢成約 1.4 倍、寫入 1.3 ~ 1.4 倍，
 *           定時串流 (SDDisk_GetContiguousLba + SDCard_ReadSector) 不要包。
 *           使用 TIMER1；沒有呼叫 Begin 的專案，動畫不會佔 Flash 與 RAM。
 ******************************************************************************/

#include <stdint.h>

/* ============================================================================
 * 快速找功能
 *
 * 等待動畫：
 *   SDBusy_Begin  開始播動畫 (動畫中再呼叫只換上方文字 READING / WRITING)
 *   SDBusy_End    停止動畫、清屏、還原對比度與灰階
 *
 * 測試用：
 *   SDBusy_GetSlotCount     累計畫了幾張子畫面 (有在跑就會一直增加)
 *   SDBusy_GetOverrunCount  畫不完拖到下一張的次數 (0 = 顏色沒被打斷)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開型別
 * ============================================================================
 */

/* --- 0.1 動畫上方顯示的狀態文字 --- */
typedef enum {
    SDBUSY_READING = 0,   // "READING SD"
    SDBUSY_WRITING        // "WRITING SD"
} SDBusy_State;

/* ============================================================================
 * 1. 等待動畫 (只能在主程式呼叫)
 * ============================================================================
 */

/**
 * @brief  開始播放等待動畫；動畫中再呼叫只換上方文字
 * @param  state SDBUSY_READING 或 SDBUSY_WRITING；其他值視為 SDBUSY_READING
 * @return 無
 * @note   第一次呼叫會初始化 TIMER1 與動畫資料；先關灰階、對比度改為動畫專用值，SDBusy_End 時還原
 * @example
 * @code
#include "Modules/Board.h"

static bool WriteWithProgress(FIL *file, const uint8_t *data, UINT size) {
    UINT written = 0u;
    SDBusy_Begin(SDBUSY_WRITING);
    FRESULT result = f_write(file, data, size, &written);
    FRESULT close_result = f_close(file);
    if (result == FR_OK) {
        result = close_result;
    }
    SDBusy_End();
    return result == FR_OK && written == size;
}
 * @endcode
 */
void SDBusy_Begin(SDBusy_State state);

/**
 * @brief  停止動畫、清屏並把對比度與灰階還原成 SDBusy_Begin 之前的樣子；沒有動畫時不做事
 * @return 無
 * @note   之後由呼叫端重畫畫面
 * @example SDBusy_End();  LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "READY");
 */
void SDBusy_End(void);

/* ============================================================================
 * 2. 測試用計數 (開機後累計，不會歸零)
 * ============================================================================
 */

/**
 * @brief  累計畫了幾張子畫面 (測試用)
 * @return 開機以來的子畫面數；動畫在跑時持續增加
 * @example
 * @code
void App_ShowFrameCount(void) {
    uint32_t frames = SDBusy_GetSlotCount();
    LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "FRAMES: %lu", (unsigned long)frames);
}
 * @endcode
 */
uint32_t SDBusy_GetSlotCount(void);

/**
 * @brief  畫不完、拖到下一張子畫面的累計次數 (測試用)；0 才代表顏色沒有被打斷
 * @return 開機以來的累計次數
 * @example
 * @code
void App_ShowOverruns(void) {
    uint32_t overruns = SDBusy_GetOverrunCount();
    if (overruns != 0u) {
        LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "OVERRUN: %lu", (unsigned long)overruns);
    } else {
        LCD_Text_PrintLine(0, LCD_ALIGN_LEFT, "NO OVERRUN");
    }
}
 * @endcode
 */
uint32_t SDBusy_GetOverrunCount(void);

#endif /* SDBUSY_H */
