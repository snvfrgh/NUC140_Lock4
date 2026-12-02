#ifndef SDCARD_H
#define SDCARD_H

/******************************************************************************
 * @file     SDCard.h
 * @brief    microSD 扇區讀寫模組 (SPI1)
 *
 * @details  SD 的三個模組分工：
 *           - SDDisk.h ：FatFs 入口 (f_mount / f_open / f_read / f_write)，一般程式讀寫檔案用這個
 *           - SDCard.h ：本模組，直接以扇區 (512 bytes) 讀寫卡片；FatFs 底層也是呼叫這裡
 *           - SDBusy.h ：長時間讀寫時在 LCD 播放等待動畫
 *           直接用本模組的時機：定時串流 (先用 SDDisk_GetContiguousLba 找到連續檔的起始扇區，
 *           再逐格 SDCard_ReadSector)，比經過 FatFs 快且時間固定
 *
 *           【架構分層】
 *           1. 初始化 2. 扇區讀寫 3. 卡片狀態與電源；全部是阻塞函式，只能在主程式呼叫
 *           函式清單見下方「快速找功能」
 *
 * @note     硬體：PC8 SS0 / PC9 CLK / PC10 MISO0 / PC11 MOSI0 (SPI1，初始化 300kHz、之後約 8.33MHz)；
 *           PD12 卡片電源 (P-FET，低電位通電)；PD13 插卡偵測 (100K 上拉，有卡時讀到低電位)
 * @note     只支援 SDHC / SDXC (區塊定址，4GB 以上的卡)；SD 2.0 的 SDSC 卡回傳 SDCARD_ERR_UNSUPPORTED，SD 1.x 舊卡回傳 SDCARD_ERR_INTERFACE
 * @note     本模組只有阻塞 API (沒有非阻塞版本，所以名稱不加 Sync_)：
 *           初始化約 350ms，讀一個扇區約 1.3ms，寫入更久；請在開機或換場時讀寫
 *
 * @warning  所有函式只能在主程式呼叫，勿放進中斷或 Timer0 回呼 (SPI 傳輸會交錯)
 * @warning  指標參數 (buf) 不檢查 NULL，傳入 NULL 會寫壞記憶體或當機
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 初始化：
 *   SDCard_Init  開卡片電源並初始化 (用 FatFs 時 f_mount 會自動呼叫)
 *
 * 扇區讀寫 (一般讀寫檔案請用 SDDisk.h 的 FatFs)：
 *   SDCard_ReadSector    讀一個扇區 (串流直讀用這個)
 *   SDCard_WriteSector   寫一個扇區
 *   SDCard_ReadSectors   連續讀好幾個扇區 (比逐個讀快)
 *   SDCard_WriteSectors  連續寫好幾個扇區
 *
 * 卡片狀態與電源：
 *   SDCard_GetSectorCount  卡片總扇區數 (0 = 還沒初始化成功)
 *   SDCard_IsInserted      有沒有插卡 (不用初始化)
 *   SDCard_PowerOff        關卡片電源 (拔卡前呼叫)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* --- 0.1 扇區大小 --- */
#define SDCARD_SECTOR_BYTES   512u   // 一個扇區的位元組數

/* --- 0.2 所有讀寫函式的回傳值 --- */
typedef enum {
    SDCARD_OK = 0,
    SDCARD_ERR_NO_CARD,      // 沒有偵測到卡
    SDCARD_ERR_RESET,        // CMD0 重試後仍無回應
    SDCARD_ERR_INTERFACE,    // CMD8 回應不符，或卡片不是 SD 2.0 以上
    SDCARD_ERR_TIMEOUT,      // 卡片遲遲未完成初始化
    SDCARD_ERR_UNSUPPORTED,  // 不是 SDHC / SDXC
    SDCARD_ERR_CSD,          // 讀不到容量資訊
    SDCARD_ERR_NOT_READY,    // 尚未成功呼叫 SDCard_Init
    SDCARD_ERR_RANGE,        // 扇區編號超出卡片容量
    SDCARD_ERR_READ,         // 讀取命令被拒絕、等不到資料、資料 CRC16 不符，或多扇區讀完停不下來 (CMD12 失敗) (都已自動重讀一次)
    SDCARD_ERR_WRITE         // 寫入被拒絕、逾時或卡片回報錯誤
} SDCard_Status;

/* ============================================================================
 * 1. 初始化 (阻塞，主程式)
 * ============================================================================
 */

/**
 * @brief  開啟卡片電源並初始化 (先斷電 100ms 讓卡片真正重開機，再上電 100ms 後送初始化命令)
 * @return SDCARD_OK；沒插卡 SDCARD_ERR_NO_CARD；其餘錯誤見 SDCard_Status
 *         (所有等待都有上限，拔卡或壞卡不會卡死)
 * @note   約 350ms；Board_Init 不會自動呼叫。用 FatFs 時 f_mount 會自動呼叫，不必自己呼叫
 * @note   已初始化時再呼叫：重新斷電再初始化一次
 * @example if (SDCard_Init() != SDCARD_OK) LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "NO SD");
 */
SDCard_Status SDCard_Init(void);

/* ============================================================================
 * 2. 扇區讀寫 (阻塞，主程式)
 * ============================================================================
 */

/**
 * @brief  讀取一個扇區
 * @param  lba 扇區編號 (0 ~ SDCard_GetSectorCount() - 1)；超出回傳 SDCARD_ERR_RANGE
 * @param  buf 接收緩衝區，至少 SDCARD_SECTOR_BYTES (512) bytes；不可為 NULL
 * @return SDCARD_OK；未初始化 SDCARD_ERR_NOT_READY；卡片沒回應或資料錯 SDCARD_ERR_READ
 * @note   約 1.3ms；每個扇區都驗卡片附帶的 CRC16，不符就重讀一次，仍不符才回傳錯誤 (SDCARD_OK 的資料一定是卡片上的內容)
 * @example
 * @code
#include "Modules/Board.h"

static bool ReadStreamSector(uint32_t lba, uint8_t *sector) {
    return SDCard_ReadSector(lba, sector) == SDCARD_OK;
}
 * @endcode
 */
SDCard_Status SDCard_ReadSector(uint32_t lba, uint8_t *buf);

/**
 * @brief  寫入一個扇區，回傳前會等卡片寫完並確認狀態
 * @param  lba 扇區編號 (範圍同 SDCard_ReadSector)；只檢查卡片容量，寫錯位置會破壞檔案系統
 * @param  buf 要寫入的 512 bytes；不可為 NULL
 * @return SDCARD_OK；未初始化 SDCARD_ERR_NOT_READY；超出容量 SDCARD_ERR_RANGE；
 *         被拒絕、逾時 (忙碌輪詢上限 100 萬次，估計 1~2 秒，未實測) 或卡片回報錯誤 SDCARD_ERR_WRITE
 * @note   一般程式請改用 FatFs (f_write)，由它管理檔案配置
 * @example
 * @code
#include "Modules/Board.h"

static bool WriteRawSector(uint32_t lba, const uint8_t *sector) {
    return SDCard_WriteSector(lba, sector) == SDCARD_OK;
}
 * @endcode
 */
SDCard_Status SDCard_WriteSector(uint32_t lba, const uint8_t *buf);

/**
 * @brief  連續讀取多個扇區 (CMD18)，比逐扇區讀快
 * @param  lba   起始扇區編號
 * @param  buf   接收緩衝區，至少 count * 512 bytes；不可為 NULL
 * @param  count 扇區數；0 或 lba + count 超出卡片容量回傳 SDCARD_ERR_RANGE；1 時等同 SDCard_ReadSector
 * @return 同 SDCard_ReadSector
 * @example
 * @code
#include "Modules/Board.h"

static uint8_t sectors[4u * SDCARD_SECTOR_BYTES];
static bool ReadStreamSectors(uint32_t lba) {
    return SDCard_ReadSectors(lba, sectors, 4u) == SDCARD_OK;
}
 * @endcode
 */
SDCard_Status SDCard_ReadSectors(uint32_t lba, uint8_t *buf, uint32_t count);

/**
 * @brief  連續寫入多個扇區 (CMD25)，比逐扇區寫快；限制同 SDCard_WriteSector
 * @param  lba   起始扇區編號
 * @param  buf   要寫入的 count * 512 bytes；不可為 NULL
 * @param  count 扇區數；0 或 lba + count 超出卡片容量回傳 SDCARD_ERR_RANGE；1 時等同 SDCard_WriteSector
 * @return 同 SDCard_WriteSector
 * @example
 * @code
#include "Modules/Board.h"

static bool WriteRawSectors(uint32_t lba, const uint8_t *sectors) {
    return SDCard_WriteSectors(lba, sectors, 4u) == SDCARD_OK;
}
 * @endcode
 */
SDCard_Status SDCard_WriteSectors(uint32_t lba, const uint8_t *buf, uint32_t count);

/* ============================================================================
 * 3. 卡片狀態與電源
 * ============================================================================
 */

/**
 * @brief  取得卡片總扇區數 (容量 = 扇區數 x 512 bytes)
 * @return 扇區數；尚未初始化、初始化失敗或已斷電時回傳 0
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowSectorCount(void) {
    uint32_t sectors = SDCard_GetSectorCount();
    if (sectors == 0u) {
        LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "SD NOT READY");
    } else {
        LCD_Text_PrintfLine(0, LCD_ALIGN_CENTER, "%lu SECTORS", (unsigned long)sectors);
    }
}
 * @endcode
 */
uint32_t SDCard_GetSectorCount(void);

/**
 * @brief  即時讀取插卡偵測腳 PD13 (不需初始化，不碰卡片)
 * @return true = 有插卡
 * @example if (!SDCard_IsInserted()) LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "INSERT SD");
 */
bool SDCard_IsInserted(void);

/**
 * @brief  關閉卡片電源並把 4 條訊號線拉低 (卡片才會真的斷電)，之後要重新 SDCard_Init
 * @return 無
 * @note   拔卡前呼叫可避免寫到一半斷電；FatFs 偵測到拔卡或讀寫失敗時也會自動呼叫 (之後帶路徑的存取如 f_open 會自動重新初始化；開著的 FIL 不會)
 * @example
 * @code
if (INT1_Async_GetPressed()) {   // 按 INT1 = 準備拔卡
    SDCard_PowerOff();
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "REMOVE SD");
}
 * @endcode
 */
void SDCard_PowerOff(void);

#endif /* SDCARD_H */
