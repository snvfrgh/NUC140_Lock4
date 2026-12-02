#ifndef SDDISK_H
#define SDDISK_H

/******************************************************************************
 * @file     SDDisk.h
 * @brief    FatFs 入口：引入 ff.h (f_mount / f_open / f_read / f_write ...)，並提供串流用的連續檔查詢
 *
 * @details  【架構分層】
 *           1. 檔案讀寫 (阻塞，主程式)：FatFs 原本的 f_* 函式，本檔引入 ff.h 後直接使用 (FAT32，檔名 8.3 格式)
 *           2. 串流查詢 (阻塞，主程式)：確認檔案連續存放，之後改用扇區直讀 (影片、長音樂)
 *           函式清單見下方「快速找功能」；SD 三個模組的分工見 SDCard.h 檔頭
 *
 * @note     f_mount 第一次存取時會自動初始化卡片 (呼叫 SDCard_Init)，不用先自己呼叫
 * @note     【拔插卡 / 換卡】f_mount 只要在開機時呼叫一次，之後不必重新掛載：
 *           - 沒插卡時存取：失敗 (f_open 回傳 FR_NOT_READY) 並自動斷電；插回後下一次存取自動重新初始化
 *           - 兩次存取之間拔卡再插回 (或換另一張卡)：第一個讀到卡片的操作回傳 FR_DISK_ERR，
 *             並立刻斷電；之後帶路徑的操作 (f_open / f_stat / f_opendir …) 才會自動重新初始化並重新掛載 (約 350ms)
 *           - 失敗當下，之前開著的 FIL / DIR 就全部失效：f_read / f_write / f_close 等一律回 FR_INVALID_OBJECT，
 *             重試也一樣，要重新 f_open (讀寫失敗時的重試 = 關掉重開檔案)
 *           - SDDisk_GetContiguousLba 取得的扇區位置只對原本那張卡有效，換卡後要重新取得
 * @note     FatFs 只有阻塞 API；長時間讀寫可用 SDBusy_Begin / SDBusy_End 包起來播等待動畫
 *
 * @warning  所有函式只能在主程式呼叫，勿放進中斷或 Timer0 回呼
 ******************************************************************************/

#include "Modules/Storage/FatFs/ff.h"
#include <stdint.h>

/* ============================================================================
 * 快速找功能
 *
 * 讀寫檔案 (FatFs，詳細見 ff.h)：
 *   f_mount / f_open / f_read / f_write / f_close  掛載卡片、開檔、讀、寫、關檔
 *
 * 串流直讀 (動畫、音樂要準時)：
 *   SDDisk_GetContiguousLba  確認檔案連續存放並取得起始扇區，之後直接讀扇區 (比 f_read 快又穩)
 *   SDDISK_ERR_FRAGMENTED    上面回傳這個 = 檔案不連續，不能直讀
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 錯誤碼
 * ---------------------------------------------------------------------------
 */
#define SDDISK_ERR_FRAGMENTED  FR_NOT_ENOUGH_CORE   // SDDisk_GetContiguousLba：檔案不是連續存放

/* ============================================================================
 * 1. 串流查詢 (阻塞，主程式)
 * ============================================================================
 */

/**
 * @brief  確認檔案連續存放並取得起始扇區，之後可用 SDCard_ReadSector(lba + n, buf) 直接讀第 n 個扇區
 * @param  fp  已用 f_open 開啟的檔案；不可為 NULL
 * @param  lba [out] 起始扇區，只有回傳 FR_OK 時才會寫入；不可為 NULL
 * @return FR_OK；檔案分成好幾段 SDDISK_ERR_FRAGMENTED；空檔案 FR_DENIED；其餘為 FatFs 錯誤
 * @note   每次呼叫都會走完整條叢集鏈 (大檔案要數十 ms)，請在開檔後呼叫一次並記住結果
 * @note   直接讀扇區時不會更新檔案的讀取位置，也不檢查是否超過檔案大小 (請自己用 f_size 換算)
 * @note   阻塞 (會讀 FAT 表)；不改變檔案的讀取位置；只能在主程式呼叫
 * @example
 * @code
#include "Modules/Board.h"

void App_ReadVideoHeader(void) {
    FIL file;
    uint32_t lba;
    static FATFS filesystem;
    static uint8_t sector[SDCARD_SECTOR_BYTES];
    FRESULT result = f_mount(&filesystem, "", 1u);
    if (result == FR_OK) {
        result = f_open(&file, "VIDEO.BIN", FA_READ);
    }
    if (result == FR_OK) {
        result = SDDisk_GetContiguousLba(&file, &lba);
        if (result == FR_OK && SDCard_ReadSector(lba, sector) != SDCARD_OK) {
            result = FR_DISK_ERR;
        }
        FRESULT close_result = f_close(&file);
        if (result == FR_OK) {
            result = close_result;
        }
    }
    if (result == FR_OK) {
        LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "HEADER: %02X", (unsigned int)sector[0]);
    } else {
        LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "READ ERROR");
    }
}
 * @endcode
 */
FRESULT SDDisk_GetContiguousLba(FIL *fp, uint32_t *lba);

#endif /* SDDISK_H */
