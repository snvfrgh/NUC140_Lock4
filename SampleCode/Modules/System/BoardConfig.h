#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

/******************************************************************************
 * 全板共用設定 (Board Config)
 * 只放跨模組共用的常數，不引用任何模組標頭：
 * 模組需要這些設定時引用本檔即可，不必反向依賴最上層的 Board.h
 ******************************************************************************/

#include "NUC100Series.h"

/* 系統主時脈：外部 12MHz 晶振 (HXT) → PLL 50MHz (Board_Init 設定) */
#define BOARD_HCLK_HZ                50000000UL

/* 引擎心跳頻率：Board_EnableEngineMode() 以此頻率呼叫 Board_Task_1ms (1000Hz = 每 1ms 一次) */
#define BOARD_ENGINE_TICK_HZ         1000u

/* GPIO 硬體防彈跳時脈 (DBNCECON 為全晶片共用暫存器：Keypad_Int 與 INT1 皆使用此處設定，勿各自改寫)
 * LIRC 10kHz / 32 = 每 3.2ms 取樣一次，中斷約在按下後 3~6ms 觸發
 * 註：硬體防彈跳只作用於 GPIO 中斷觸發，不影響輪詢時直接讀腳位的值 */
#define BOARD_GPIO_DEBOUNCE_SRC      GPIO_DBCLKSRC_LIRC
#define BOARD_GPIO_DEBOUNCE_CLKSEL   GPIO_DBCLKSEL_32

/* 堆疊最小需求 (bytes)：實測最深 1724 bytes，剩約 320 bytes (主迴圈 LCD_Obj_PixelOverlaps 比對旋轉圖片時被 PendSV 合成打斷
 * → 灰階多邊形 / 反轉折線物件，上面再疊 TMR0；取樣器改 static 前是 1980)。其他：主迴圈 LCD_Obj_SetTextf 被合成打斷 1572、
 * App_Test_LCD 1380 (見 Docs/LCD_Obj_Refactor.md 第 7 節)
 * 實際大小由 KEIL/NUC140_Starter.uvproj 組譯選項 --pd "Stack_Size SETA 0x800" 設定 (原廠啟動檔預設只有 1KB)；
 * Board_Init 開機時檢查，不足就停住 (4 顆 LED 全亮 + RGB 紅燈 + LCD 顯示修正步驟)：堆疊正下方就是 LCD 畫面緩衝，溢出會無聲弄壞畫面 */
#define BOARD_STACK_MIN_BYTES        0x800u   // 2048 bytes

#endif /* BOARD_CONFIG_H */
