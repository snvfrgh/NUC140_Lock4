#ifndef BOARD_H
#define BOARD_H

/******************************************************************************
 * @file     Board.h
 * @brief    開發板統包入口：初始化系統並選擇背景任務模式
 *
 * @details  【心智模型】一般應用程式 include "Modules/Board.h" 後可使用全部模組；
 *           Board API 負責開機、時脈與背景任務，不取代各模組自己的 API。
 *           【一般啟動】先呼叫 Board_Init()；只有載入器等特殊程式才單獨呼叫 Board_InitClock()。
 *           【模式選擇】阻塞模式只呼叫 Board_Init()；需要背景效果時再呼叫
 *           Board_EnableEngineMode()，主迴圈改用非阻塞 API。
 *           【自訂心跳】若自行掛載 Timer0，回呼需呼叫 Board_Task_1ms()；
 *           不可同時使用 Board_EnableEngineMode()。
 *           函式清單見下方「快速找功能」
 *
 * @note     Board_GetTime_ms() 宣告於 Timer0.h，本檔已包含該模組。
 *           全板共用時脈、引擎心跳與硬體防彈跳設定在 BoardConfig.h。
 * @warning  Board_Task_1ms() 在 Timer0 中斷中執行；回呼須簡短，不可呼叫阻塞 API、延時或 LCD 繪圖。
 ******************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include <stddef.h>
#include "NUC100Series.h"
#include "Modules/System/BoardConfig.h"   // 全板共用常數 (系統時脈、引擎心跳、硬體防彈跳時脈)
#include "Modules/Audio/Buzzer.h"            // 已含 Buzzer_Notes / Buzzer_SFX / Buzzer_Music
#include "Modules/Input/Keypad.h"
#include "Modules/Display/LED4.h"
#include "Modules/Display/Seg7.h"
#include "Modules/Display/RGB.h"
#include "Modules/Display/LCD.h"
#include "Modules/System/Utils.h"
#include "Modules/Input/Keypad_Int.h"
#include "Modules/Input/INT1.h"
#include "Modules/Input/VR1.h"
#include "Modules/System/Timer0.h"
#include "Modules/Storage/SDCard.h"
#include "Modules/Storage/SDDisk.h"
#include "Modules/Storage/SDBusy.h"

/* ============================================================================
 * 快速找功能
 *
 * 開機：
 *   Board_Init       開機初始化：時脈、全部外設、亂數種子 (main 最前面呼叫一次)
 *   Board_InitClock  只設時脈，不初始化外設 (載入器等特殊程式)
 *
 * 背景任務：
 *   Board_EnableEngineMode  開引擎模式：每 1ms 自動推進全部模組
 *   Board_Task_1ms          推進全部模組一毫秒 (自己掛 Timer0 回呼時呼叫)
 * ============================================================================
 */

/* ============================================================================
 * 0. 共通參數語彙 (實際範圍與例外仍以各 API 說明為準)
 *
 * idx          邏輯索引；起點與範圍由 API 定義
 * pos          硬體或顯示位置；方向由模組定義
 * on           bool 狀態；通常 true 為啟用 / 亮，false 為停用 / 滅
 * mode         列舉模式；各模組提供可用值
 * dir          列舉方向；各模組提供可用值
 * wrap         是否在邊界繞回；false 時的處理由 API 定義
 * count        重複次數；0 通常代表無限
 * step_ms      每一步的時間間隔
 * on_ms        啟用 / 亮的時間
 * off_ms       停用 / 滅的時間
 * duration_ms  總持續時間
 * period_ms    一個完整週期的時間
 * ============================================================================
 */

/* ============================================================================
 * 1. 系統初始化與時脈
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 1.1 一般開機初始化
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  開機初始化：系統時脈 (外部 12MHz 晶振 → PLL 50MHz)、全部外設、亂數種子
 * @return 無
 * @note   必須在 main 最前面呼叫一次：延時函式與各模組都依賴這裡設好的時脈
 * @note   設好時脈後先檢查堆疊：小於 BOARD_STACK_MIN_BYTES (2KB) 就停住不返回
 *         (LED 全亮、RGB 紅燈、LCD 顯示 Keil 的修正步驟)，通常是換電腦重建專案時沒帶到 Stack_Size 設定
 * @note   依序初始化 LED4 / Seg7 / Keypad / INT1 / Buzzer / RGB / LCD，最後取亂數種子
 *         (Utils_RandomInit，約 40ms，順帶開啟 VR1 的 ADC)；SD 卡在 f_mount 或 SDCard_Init 時才初始化
 * @note   不會啟動引擎模式，需要時再呼叫 Board_EnableEngineMode()
 * @example Board_Init();
 */
void Board_Init(void);

/* ---------------------------------------------------------------------------
 * 1.2 僅設定系統時脈
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  只設定系統時脈 (外部 12MHz 晶振 → PLL 50MHz)，不初始化任何外設
 * @return 無
 * @note   Board_Init 第一步就是它；只給不能用 Board_Init 的程式 (載入器 App_Boot：不能用中斷、只用 SD 與 LED)
 * @example Board_InitClock();
 */
void Board_InitClock(void);

/* ============================================================================
 * 2. 背景任務
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 2.1 自訂 Timer0 心跳
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  一次推進全部模組的 1ms 背景任務
 *         (Seg7 掃描、Buzzer / LED4 / RGB 效果、Keypad / INT1 防彈跳、VR1 濾波、LCD 刷新)
 * @return 無
 * @note   Board_EnableEngineMode() 已自動掛上，一般不必自己呼叫
 * @note   自訂回呼 My_Tick 時，以 Timer0_Enable(BOARD_ENGINE_TICK_HZ, My_Tick) 掛載；
 *         可在回呼裡呼叫本函式保留引擎功能；
 *         勿和 Board_EnableEngineMode 同時使用 (Timer0 只有一個回呼，後呼叫的會取代先掛的：
 *         My_Tick 或 Board_Task_1ms 其中一個不再執行)
 * @example
 * @code
static void My_Tick(void) {
    Board_Task_1ms();
}
 * @endcode
 */
void Board_Task_1ms(void);

/* ---------------------------------------------------------------------------
 * 2.2 自動引擎模式
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  啟動引擎模式：以 BOARD_ENGINE_TICK_HZ (1000Hz) 啟動 Timer0，每 1ms 呼叫 Board_Task_1ms
 * @return 無
 * @note   之後主迴圈禁止忙等延時 (CLK_SysTickDelay)，改用 Async_ API 與 EVERY_MS
 * @note   要暫停全部背景任務時呼叫 Timer0_Disable()
 * @example
 * @code
Board_Init();
Board_EnableEngineMode();
 * @endcode
 */
void Board_EnableEngineMode(void);

#endif /* BOARD_H */
