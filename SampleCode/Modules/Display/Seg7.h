#ifndef SEG7_H
#define SEG7_H

/******************************************************************************
 * @file     Seg7.h
 * @brief    七段顯示器 (7-Segment) 驅動模組
 *
 * @details  【架構分層】
 *           1. 直通層 (Direct)  ：0 延遲，直接點亮一格 (一次只能亮一格)
 *           2. 阻塞層 (Sync)    ：掃描 4 格顯示一段時間才返回 (未開引擎的課堂實驗用)
 *           3. 顯存層 (VRAM)    ：0 延遲寫進 4 格顯存，由 1ms 心跳掃描顯示 (需開啟引擎模式)；
 *                                 含字串帶與影格表動畫；心跳 Seg7_Task_1ms 由 Board_Task_1ms 呼叫
 *           4. 引擎層 (Async)   ：背景閃爍
 *           函式清單見下方「快速找功能」
 *
 * @note     開發板 4 顆七段顯示器位置對應 (pos)：
 *           [pos=3 最左]  [pos=2]  [pos=1]  [pos=0 最右]
 *
 * @note     硬體腳位：位選 PC4 (pos0) ~ PC7 (pos3)，Active-High；筆畫 PE0 ~ PE7，Active-Low
 *           筆畫遮罩極性：本模組所有遮罩 (shape_mask / s0~s3 / VRAM / Seg7_GetCharMask) 一律 1 = 亮
 *           (S7_A ~ S7_G、S7_DP、S7_SHAPE_*)，硬體 Active-Low 由模組內部轉換
 *           一次只亮一格：多格畫面要靠掃描，引擎模式用 VRAM (第 3 層)，未開引擎用阻塞層 (第 2 層)
 *
 * @warning  阻塞同步層不可在 ISR 呼叫；Seg7_Clear 可在 ISR 呼叫；Seg7_Task_1ms 僅供 Timer0 心跳呼叫。
 *           其餘 API 的 ISR 安全性未保證，請在主程式呼叫。Board_Task_1ms 已掛載 Seg7_Task_1ms，勿重複呼叫。
 ******************************************************************************/

#include <stdint.h>
#include <stdbool.h>
#include "Seg7_Shapes.h"

/* ============================================================================
 * 快速找功能
 *
 * 初始化與心跳：
 *   Seg7_Init      初始化腳位 (開機初始化已自動呼叫)
 *   Seg7_Task_1ms  掃描 4 格與推進閃爍 (引擎模式下背景自動呼叫)
 *   Seg7_Clear     全滅：清空顯存、停止背景特效
 *
 * 單格直接輸出 (一次只亮一格)：
 *   Seg7_ShowDigit        某一格顯示數字 0~F
 *   Seg7_ShowChar         某一格顯示字元
 *   Seg7_ShowCustomShape  某一格顯示自訂筆畫
 *   Seg7_GetCharMask      查字元的筆畫遮罩 (可再加上小數點)
 *
 * 阻塞顯示 (未開引擎，顯示一段時間才返回)：
 *   Seg7_Sync_ShowNumber     十進位數字
 *   Seg7_Sync_ShowNumberDot  帶小數點的 4 位數 (整數輸入)
 *   Seg7_Sync_ShowFloat      浮點數
 *   Seg7_Sync_ShowHex        16 進位
 *   Seg7_Sync_ShowBinary     二進位 (低 4 位元)
 *   Seg7_Sync_ShowBaseN      N 進位
 *   Seg7_Sync_ShowTime       時間 HH.MM
 *   Seg7_Sync_ShowString     字串 (最多 4 字)
 *   Seg7_Sync_Show4Shapes    4 格自訂圖形
 *   Seg7_Sync_ScrollText     跑馬燈一輪
 *
 * 顯存寫數字與文字 (引擎模式，寫完立即返回)：
 *   Seg7_VRAM_SetNumber       十進位數字
 *   Seg7_VRAM_SetNumberLen    十進位，指定顯示幾位、空格補什麼 (輸入欄的 0051 / 051 / 51 分得開，"__51")
 *   Seg7_VRAM_SetNumberDot    帶小數點的 4 位數 (整數輸入，不用浮點)
 *   Seg7_VRAM_SetFloat        浮點數，四捨五入到指定小數位
 *   Seg7_VRAM_SetHex          16 進位
 *   Seg7_VRAM_SetBinary       二進位 (低 4 位元)
 *   Seg7_VRAM_SetBaseN        N 進位
 *   Seg7_VRAM_SetTime         時間 HH.MM
 *   Seg7_VRAM_SetString       字串 (最多 4 字，可靠左 / 靠右)
 *   Seg7_VRAM_Printf          printf 格式組字串再顯示 ("S-%02d" → "S-03"，不用自己準備陣列)
 *   Seg7_VRAM_SetChar         某一格顯示字元
 *   Seg7_VRAM_SetDigit        某一格顯示數字 0~F
 *   Seg7_VRAM_SetRangeNumber  只寫其中幾格的十進位 (左右兩半各一個數字)
 *   Seg7_VRAM_SetRangeHex     只寫其中幾格的 16 進位
 *
 * 顯存寫筆畫：
 *   Seg7_VRAM_Set       某一格設成指定筆畫
 *   Seg7_VRAM_Set4      一次設定 4 格筆畫
 *   Seg7_VRAM_SetFrame  用 4 格陣列設定
 *   Seg7_VRAM_Append    某一格加上筆畫 (例如加小數點)
 *   Seg7_VRAM_Erase     某一格拿掉筆畫
 *   Seg7_VRAM_Get       讀回某一格的筆畫
 *
 * 顯存變換與讀回：
 *   Seg7_VRAM_Reverse        4 格左右鏡像
 *   Seg7_VRAM_Swap           交換兩格
 *   Seg7_VRAM_Invert         所有筆畫反相
 *   Seg7_VRAM_Shift          4 格整排移一格
 *   Seg7_VRAM_PushChar       推入一個字元，回傳被擠出去的字元 (Queue)
 *   Seg7_VRAM_ShiftVertical  筆畫上下移一排
 *   Seg7_VRAM_GetChar        讀回某一格顯示的字元 (比對答案)
 *
 * 字串帶 (比 4 格長的文字，自己控制捲動)：
 *   Seg7_VRAM_SetTape       放入字串，顯示前 4 個字
 *   Seg7_VRAM_MoveTape      捲動一格
 *   Seg7_VRAM_GetTapePos    目前捲到第幾個字
 *   Seg7_VRAM_IsTapeActive  字串帶是否還在顯示
 *
 * 影格表動畫：
 *   Seg7_VRAM_SetAnim    開始影格表動畫
 *   Seg7_VRAM_MoveFrame  前進 / 後退幾格
 *   Seg7_VRAM_GetFrame   目前第幾格
 *
 * 背景閃爍 (需開引擎模式)：
 *   Seg7_Async_Blink      指定格子閃爍幾次
 *   Seg7_Async_StopBlink  只停閃爍 (動畫、字串帶繼續)
 *   Seg7_Async_Stop       停閃爍並結束動畫、字串帶
 *   Seg7_Async_IsBusy     是否正在閃爍
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 數量與位置
 * ---------------------------------------------------------------------------
 */
/* 索引：pos0 最右、pos3 最左；索引巨集供單格 API 使用 */
#define SEG7_COUNT              4u
#define SEG7_POS_RIGHTMOST      0u
#define SEG7_POS_LEFTMOST       (SEG7_COUNT - 1u)

/* 以下 SEG7_POS_0..3 是位元遮罩，可用 | 組合供 Blink 使用，與上方索引不同 */
#define SEG7_POS_0      (1u << 0)   // 最右
#define SEG7_POS_1      (1u << 1)
#define SEG7_POS_2      (1u << 2)
#define SEG7_POS_3      (1u << 3)   // 最左
#define SEG7_POS_ALL    (SEG7_POS_0 | SEG7_POS_1 | SEG7_POS_2 | SEG7_POS_3)

/* ---------------------------------------------------------------------------
 * 0.2 預設時間
 * ---------------------------------------------------------------------------
 */
#define SEG7_DEFAULT_SHOW_MS        12u     // Seg7_Sync_Show* 的 duration_ms 傳 0 時：掃描一幀
#define SEG7_DEFAULT_SCROLL_STEP_MS 200u    // Seg7_Sync_ScrollText 每移一格的時間
#define SEG7_DEFAULT_BLINK_MS       200u    // Blink 的 on_ms / off_ms

/* ---------------------------------------------------------------------------
 * 0.3 字串對齊與移動方向
 * ---------------------------------------------------------------------------
 */
/** 字串不滿 4 字時的對齊方向；其他值視同 SEG7_ALIGN_LEFT */
typedef enum {
    SEG7_ALIGN_LEFT  = 0,   // "AB  "
    SEG7_ALIGN_RIGHT = 1    // "  AB"
} Seg7_Align;

/** 整排水平移動方向；其他值在水平移動 API 中視同 SEG7_DIR_LEFT_TO_RIGHT */
typedef enum {
    SEG7_DIR_LEFT_TO_RIGHT = 0,   // 往右移 (pos3 -> pos0)
    SEG7_DIR_RIGHT_TO_LEFT = 1    // 往左移 (pos0 -> pos3)
} Seg7_Dir;

/** 每格筆畫的垂直移動方向 (上排 A、中排 G、下排 D) */
typedef enum {
    SEG7_DIR_UP   = 0,            // 往上移 (下排 -> 中排 -> 上排)
    SEG7_DIR_DOWN = 1             // 往下移 (上排 -> 中排 -> 下排)
} Seg7_VDir;

/* ---------------------------------------------------------------------------
 * 0.4 小數點位置
 * ---------------------------------------------------------------------------
 */
#define SEG7_DOT_NONE           0xFFu   // Seg7_*NumberDot 的 dot_pos：不要小數點

/* ---------------------------------------------------------------------------
 * 0.5 影格表動畫型別與建構巨集
 * ---------------------------------------------------------------------------
 */
typedef struct {
    const uint8_t (*frames)[SEG7_COUNT];  // 每一格 {pos3, pos2, pos1, pos0} 筆畫遮罩 (由左到右，同 Seg7_VRAM_SetFrame)
    uint8_t        count;        // 幾格 (1 ~ 255)
} Seg7_Frames;

/* 編譯時檢查：arr 必須是 uint8_t [N][4] 陣列本身、1 ~ 255 格；格數由 sizeof 自動算，不用自己數
 * (傳指標或每格不是 4 個元素會編譯失敗；錯誤訊息含 seg7_frames_not_array / seg7_frames_not_4_digits / seg7_frames_count_out_of_range) */
#define SEG7_FRAMES(arr)                                                                                    \
    { (arr) + 0 * sizeof(struct {                                                                           \
          int seg7_frames_not_array : __builtin_types_compatible_p(__typeof__(arr), __typeof__(&(arr)[0])) ? -1 : 1; \
          int seg7_frames_not_4_digits : (sizeof((arr)[0][0]) == 1u && sizeof((arr)[0]) == SEG7_COUNT) ? 1 : -1; \
          int seg7_frames_count_out_of_range : (sizeof(arr) / sizeof((arr)[0]) - 1u < 255u) ? 1 : -1; }), \
      (uint8_t)(sizeof(arr) / sizeof((arr)[0])) }

/* ============================================================================
 * 1. 底層直通層 (Direct / Hardware, 0 延遲單格輸出)
 * 只適用未開引擎的手動掃描：引擎模式下 Seg7_Task_1ms 每 1ms 會以 VRAM 蓋掉這些輸出
 * ============================================================================
 */
/* ---------------------------------------------------------------------------
 * 1.1 初始化與清除
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  初始化七段顯示器腳位並清空畫面
 * @return 無
 * @note   不阻塞；初始化時重設引擎狀態，請在啟用引擎前呼叫，不要在 ISR 呼叫
 * @example Seg7_Init();
 */
void Seg7_Init(void);

/**
 * @brief  全部熄滅：清空 4 格顯存、停止背景特效、關閉輸出
 * @return 無
 * @note   0 延遲，任何模式都有效 (引擎模式下不會再亮回來)；可在中斷呼叫，但主程式正在寫顯存、啟動閃爍
 *         或跑阻塞顯示時被插入，畫面可能被寫回 (尚未實測)
 * @example Seg7_Clear();
 */
void Seg7_Clear(void);

/* ---------------------------------------------------------------------------
 * 1.2 單格輸出與字元遮罩
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  直接在單格顯示數字或十六進位字元
 * @param  pos    0 最右 ~ 3 最左；超過 3 時全部關閉
 * @param  digit  0~9 顯示數字、10~15 顯示 A~F；超過 15 時全部關閉
 * @return 無
 * @note   直接輸出、不阻塞；只適合未開引擎時手動掃描，呼叫後不保證 ISR 安全
 * @example Seg7_ShowDigit(0u, 7u);   // 最右格顯示 7
 */
void Seg7_ShowDigit(uint8_t pos, uint8_t digit);

/**
 * @brief  直接在單格顯示 ASCII 字元
 * @param  pos  0 最右 ~ 3 最左；超過 3 時全部關閉
 * @param  c    支援數字、英文字母、'-'、'_'；其他字元顯示空白
 * @return 無
 * @note   直接輸出、不阻塞；只適合未開引擎時手動掃描，呼叫後不保證 ISR 安全
 * @example Seg7_ShowChar(3u, 'A');   // 最左格顯示 A
 */
void Seg7_ShowChar(uint8_t pos, char c);

/**
 * @brief  直接在單格顯示自訂筆畫遮罩
 * @param  pos         0 最右 ~ 3 最左；超過 3 時全部關閉
 * @param  shape_mask  S7_* 筆畫遮罩，1 = 亮
 * @return 無
 * @note   直接輸出、不阻塞；只適合未開引擎時手動掃描，呼叫後不保證 ISR 安全
 * @example Seg7_ShowCustomShape(3u, S7_SHAPE_H);
 */
void Seg7_ShowCustomShape(uint8_t pos, uint8_t shape_mask);

/**
 * @brief  取得字元的筆畫遮罩 (1 = 亮)，可直接傳給 Seg7_ShowCustomShape / Seg7_VRAM_Set*，或 | S7_DP 加小數點
 * @param  c  '0'~'9'、'A'~'Z' / 'a'~'z' (大小寫同形)、'-'、'_'、' '；不支援的字元回傳 S7_NONE (全滅)
 * @return 筆畫遮罩 (S7_A ~ S7_G 組合)
 * @note   0 延遲；不改變顯示或背景特效狀態
 * @example Seg7_VRAM_Set(2, Seg7_GetCharMask('7') | S7_DP);   // pos2 顯示 "7."
 */
uint8_t Seg7_GetCharMask(char c);

/* ============================================================================
 * 2. 阻塞同步層 (Sync / Blocking, 未開引擎的課堂實驗用，鎖死 CPU)
 * 掃描一幀 12ms：duration_ms 以 12ms 為單位無條件捨去，不足一幀時掃一幀；0 = SEG7_DEFAULT_SHOW_MS (一幀)
 * 放在 while(1) 內傳 0 連續呼叫，就是持續顯示；結束時全關
 * 進入時停止背景特效，期間 Seg7_Task_1ms 讓位，VRAM 內容保留
 * pad：true = 前面空位補 0；false = 留空白
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 2.1 數值格式化
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  阻塞顯示十進位數字
 * @param  val          -999 ~ 9999，超過顯示上下限
 * @param  pad          true = 補 0 (負號固定在最左格)；false = 留空白 (負號緊貼數字)
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   阻塞至顯示時間結束；不得在 ISR 呼叫
 * @example Seg7_Sync_ShowNumber(42, false, 0);   // "  42"，掃一幀 (true → "0042")
 */
void Seg7_Sync_ShowNumber(int16_t val, bool pad, uint32_t duration_ms);

/**
 * @brief  阻塞顯示帶小數點的 4 位數 (整數輸入，規則同 Seg7_VRAM_SetNumberDot)
 * @param  val          0 ~ 9999，超過顯示 9999
 * @param  dot_pos      小數點在第幾格：0 最右 ~ 3 最左；SEG7_DOT_NONE = 不要小數點
 * @param  pad          true = 補 0；false = 留空白 (小數點那一格與其右側一定顯示數字)
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   dot_pos 超過 3 時不顯示小數點；阻塞至顯示時間結束，不得在 ISR 呼叫
 * @example Seg7_Sync_ShowNumberDot(123, 2, true, 1000);   // "01.23" 顯示 1 秒
 */
void Seg7_Sync_ShowNumberDot(uint16_t val, uint8_t dot_pos, bool pad, uint32_t duration_ms);

/**
 * @brief  阻塞顯示浮點數 (四捨五入)
 * @param  val          去掉小數點後正數上限 9999、負數上限 999 (負號佔一格)，超過顯示上限
 * @param  decimals     小數位數 0~3 (超過視為 3)
 * @param  pad          true = 補 0；false = 留空白
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   decimals 超過 3 視為 3；NaN 顯示 "----"；阻塞至顯示時間結束，不得在 ISR 呼叫
 * @example Seg7_Sync_ShowFloat(3.14159f, 2, false, 0);   // "3.14"；(70.0f, 3) → "9.999"
 */
void Seg7_Sync_ShowFloat(float val, uint8_t decimals, bool pad, uint32_t duration_ms);

/**
 * @brief  阻塞顯示 16 進位 (超過 4 位只顯示低 4 位)
 * @param  val          0x0000 ~ 0xFFFF
 * @param  pad          true = 補 0；false = 留空白
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   阻塞至顯示時間結束；不得在 ISR 呼叫
 * @example Seg7_Sync_ShowHex(0x1A, true, 0);   // "001A"
 */
void Seg7_Sync_ShowHex(uint16_t val, bool pad, uint32_t duration_ms);

/**
 * @brief  阻塞顯示低 4 位元的二進位
 * @param  val          只取低 4 位元；負數顯示二補數 (例 -1 → 1111)
 * @param  pad          true = 補 0；false = 留空白
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   阻塞至顯示時間結束；不得在 ISR 呼叫
 * @example Seg7_Sync_ShowBinary(5, true, 0);   // "0101" (false → " 101")
 */
void Seg7_Sync_ShowBinary(int16_t val, bool pad, uint32_t duration_ms);

/**
 * @brief  阻塞顯示 N 進位 (超過 4 位只顯示低 4 位，10~15 顯示 A~F)
 * @param  val          數值
 * @param  base         2 ~ 16；不合法時全滅
 * @param  pad          true = 補 0；false = 留空白
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   base 不在 2~16 時顯示全滅；阻塞至顯示時間結束，不得在 ISR 呼叫
 * @example Seg7_Sync_ShowBaseN(10, 8, false, 0);   // "  12"
 */
void Seg7_Sync_ShowBaseN(uint16_t val, uint8_t base, bool pad, uint32_t duration_ms);

/**
 * @brief  阻塞顯示時間 HH.MM (小時個位帶小數點作分隔，分鐘固定 2 位)
 * @param  hour, minute 0~99
 * @param  pad          true = 小時十位為 0 時補 0；false = 留空白
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   小時與分鐘超過 99 時以 99 顯示；阻塞至顯示時間結束，不得在 ISR 呼叫
 * @example Seg7_Sync_ShowTime(9, 5, true, 0);   // "09.05" (false → " 9.05")
 */
void Seg7_Sync_ShowTime(uint8_t hour, uint8_t minute, bool pad, uint32_t duration_ms);

/* ---------------------------------------------------------------------------
 * 2.2 字串與自訂圖形
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  阻塞顯示字串 (最多 4 字，超過截斷)
 * @param  str          英數字、'-'、'_'、' '；NULL 不顯示
 * @param  align        不滿 4 字時 SEG7_ALIGN_LEFT 靠左 / SEG7_ALIGN_RIGHT 靠右
 * @param  duration_ms  顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   str 為 NULL 時立即返回；否則阻塞至顯示時間結束，不得在 ISR 呼叫
 * @example Seg7_Sync_ShowString("AB", SEG7_ALIGN_RIGHT, 0);   // "  AB"
 */
void Seg7_Sync_ShowString(const char *str, Seg7_Align align, uint32_t duration_ms);

/**
 * @brief  阻塞顯示 4 格自訂圖形
 * @param  s3, s2, s1, s0  由左到右 4 格的筆畫遮罩 (1 = 亮)
 * @param  duration_ms     顯示時間；0 = SEG7_DEFAULT_SHOW_MS
 * @return 無
 * @note   阻塞至顯示時間結束；不得在 ISR 呼叫
 * @example Seg7_Sync_Show4Shapes(S7_SHAPE_H, S7_SHAPE_I, S7_NONE, S7_DP, 0);   // "HI ."
 */
void Seg7_Sync_Show4Shapes(uint8_t s3, uint8_t s2, uint8_t s1, uint8_t s0, uint32_t duration_ms);

/* ---------------------------------------------------------------------------
 * 2.3 跑馬燈
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  阻塞播放一輪跑馬燈：字從一端進場、完整走過、從另一端退場 (前後各留 4 格空白)
 * @param  str      英數字、'-'、'_'、' '；NULL 不顯示；超過 65520 字截斷
 * @param  dir      SEG7_DIR_RIGHT_TO_LEFT = 字往左走 (一般跑馬燈，從右邊進場)；SEG7_DIR_LEFT_TO_RIGHT = 字往右走 (從左邊進場)
 * @param  step_ms  每移一格的時間；0 = SEG7_DEFAULT_SCROLL_STEP_MS
 * @return 無
 * @note   總時間 = (字數 + 5) x 每格時間；每格時間同樣以 12ms 為單位捨去 (預設 200ms 實際 192ms)；
 *         step_ms 為 0 時每格使用 SEG7_DEFAULT_SCROLL_STEP_MS
 *         阻塞播放完整一輪；str 為 NULL 時立即返回，不得在 ISR 呼叫
 * @example Seg7_Sync_ScrollText("HELLO", SEG7_DIR_RIGHT_TO_LEFT, 0);
 */
void Seg7_Sync_ScrollText(const char *str, Seg7_Dir dir, uint32_t step_ms);

/* ============================================================================
 * 3. 顯存 (VRAM) 畫布操作體系 (純記憶體緩衝區，0 延遲，非阻塞)
 * 除讀取 (Get / GetChar / GetTapePos / GetFrame)、換格 (MoveTape / MoveFrame) 與設定新內容 (SetTape / SetAnim) 外，
 * 其他 Seg7_VRAM_* 寫入都會結束目前的影格表動畫與字串帶；閃爍 (Seg7_Async_Blink) 疊在內容上，寫入不會停止閃爍
 * 會動的畫面 (跑馬燈、轉圈、影格表) 由程式決定什麼時候換：EVERY_MS 裡呼叫 MoveTape / MoveFrame / Set，模組只記位置
 * 本節 API 不阻塞；除 Seg7_Task_1ms 外，未保證 ISR 安全，請在主迴圈呼叫
 * ============================================================================
 */
/* ---------------------------------------------------------------------------
 * 3.1 系統心跳
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  執行七段顯示器的 1ms 掃描與閃爍更新
 * @return 無
 * @note   已整合進 Board_Task_1ms；只有自訂 Timer0 回呼才需呼叫，勿重複掛載
 * @example Seg7_Task_1ms();   // 自訂 1ms Timer0 回呼內呼叫
 */
void Seg7_Task_1ms(void);

/* ---------------------------------------------------------------------------
 * 3.2 基礎顯存圖元操作
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  覆蓋設定指定位置的顯存
 * @param  pos         0 最右 ~ 3 最左；超過 3 時不寫顯存 (仍會結束影格表動畫與字串帶)
 * @param  shape_mask  S7_* 筆畫遮罩，1 = 亮
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_Set(0u, Seg7_GetCharMask('7'));
 */
void Seg7_VRAM_Set(uint8_t pos, uint8_t shape_mask);

/**
 * @brief  一次設定四格顯存
 * @param  s3, s2, s1, s0  由左至右四格的筆畫遮罩，1 = 亮
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_Set4(S7_SHAPE_H, S7_SHAPE_I, S7_NONE, S7_NONE);
 */
void Seg7_VRAM_Set4(uint8_t s3, uint8_t s2, uint8_t s1, uint8_t s0);

/**
 * @brief  以四元素筆畫遮罩陣列設定顯存
 * @param  frame  由左至右的 {pos3, pos2, pos1, pos0}；NULL 時不動作
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example
 * @code
static const uint8_t frame[4] = {S7_SHAPE_H, S7_SHAPE_I, S7_NONE, S7_NONE};
Seg7_VRAM_SetFrame(frame);
 * @endcode
 */
void Seg7_VRAM_SetFrame(const uint8_t frame[SEG7_COUNT]);

/**
 * @brief  將筆畫疊加至指定位置的顯存
 * @param  pos         0 最右 ~ 3 最左；超過 3 時不寫顯存 (仍會結束影格表動畫與字串帶)
 * @param  shape_mask  要增加的 S7_* 筆畫遮罩，1 = 亮
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_Append(0u, S7_DP);   // 最右格加上小數點
 */
void Seg7_VRAM_Append(uint8_t pos, uint8_t shape_mask);

/**
 * @brief  從指定位置的顯存移除筆畫
 * @param  pos         0 最右 ~ 3 最左；超過 3 時不寫顯存 (仍會結束影格表動畫與字串帶)
 * @param  shape_mask  要移除的 S7_* 筆畫遮罩
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_Erase(0u, S7_DP);   // 移除最右格的小數點
 */
void Seg7_VRAM_Erase(uint8_t pos, uint8_t shape_mask);

/**
 * @brief  讀取指定位置目前的顯存遮罩
 * @param  pos  0 最右 ~ 3 最左；超過 3 回傳 S7_NONE
 * @return S7_* 筆畫遮罩，1 = 亮
 * @note   0 延遲；只讀取顯存，不改變動畫或閃爍狀態，未保證 ISR 安全
 * @example if ((Seg7_VRAM_Get(0u) & S7_DP) != 0u) Seg7_VRAM_Erase(0u, S7_DP);
 */
uint8_t Seg7_VRAM_Get(uint8_t pos);

/* ---------------------------------------------------------------------------
 * 3.3 顯存幾何變換與位元置換
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  將四格顯存左右鏡像反轉 (0↔3、1↔2)
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example
 * @code
Seg7_VRAM_SetString("1234", SEG7_ALIGN_LEFT);
Seg7_VRAM_Reverse();
 * @endcode
 */
void Seg7_VRAM_Reverse(void);

/**
 * @brief  交換任意兩格顯存
 * @param  pos_a, pos_b  0 最右 ~ 3 最左；索引相同或超過 3 時不寫顯存 (仍會結束影格表動畫與字串帶)
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_Swap(0u, 3u);   // 交換左右兩端
 */
void Seg7_VRAM_Swap(uint8_t pos_a, uint8_t pos_b);

/**
 * @brief  將四格所有筆畫逐位反相
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example
 * @code
Seg7_VRAM_SetString("HELP", SEG7_ALIGN_LEFT);
Seg7_VRAM_Invert();
 * @endcode
 */
void Seg7_VRAM_Invert(void);

/* ---------------------------------------------------------------------------
 * 3.4 顯存格式化寫入 (數值範圍與阻塞層相同)
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  設定指定位置的 ASCII 字元
 * @param  pos  0 最右 ~ 3 最左；超過 3 時不寫顯存 (仍會結束影格表動畫與字串帶)
 * @param  c    支援數字、英文字母、'-'、'_'；空白或其他字元顯示全滅
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetChar(0u, 'A');
 */
void Seg7_VRAM_SetChar(uint8_t pos, char c);

/**
 * @brief  設定指定位置的數字或十六進位字元
 * @param  pos    0 最右 ~ 3 最左；超過 3 時不寫顯存 (仍會結束影格表動畫與字串帶)
 * @param  digit  0~9 顯示數字、10~15 顯示 A~F；超過 15 時顯示全滅
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetDigit(0u, 10u);   // 最右格顯示 A
 */
void Seg7_VRAM_SetDigit(uint8_t pos, uint8_t digit);

/**
 * @brief  設定最多 4 字元字串 (超過截斷)
 * @param  str    英數字、'-'、'_'、' '；NULL = 呼叫 Seg7_Clear (全部熄滅，閃爍也會停止)
 * @param  align  只影響不滿 4 字的字串：SEG7_ALIGN_LEFT 靠左 ("AB  ")、SEG7_ALIGN_RIGHT 靠右 ("  AB")；剛好 4 字時兩者相同
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetString("PASS", SEG7_ALIGN_LEFT);
 */
void Seg7_VRAM_SetString(const char *str, Seg7_Align align);

/**
 * @brief  用 printf 格式組出字串再顯示 (= 自己 snprintf 到陣列再呼叫 Seg7_VRAM_SetString)
 * @param  align  不滿 4 字時 SEG7_ALIGN_LEFT 靠左 / SEG7_ALIGN_RIGHT 靠右
 * @param  fmt    printf 格式；結果超過 4 字只顯示前 4 字；NULL = 呼叫 Seg7_Clear
 * @return 無
 * @note   字元規則同 Seg7_VRAM_SetString ('.' 顯示空白；要小數點用 Seg7_VRAM_SetNumberDot)
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_Printf(SEG7_ALIGN_LEFT, "S-%02d", speed);   // speed = 3 → "S-03"
 * @example Seg7_VRAM_Printf(SEG7_ALIGN_RIGHT, "%dA%dB", a, b);   // 猜數字 1A2B
 */
void Seg7_VRAM_Printf(Seg7_Align align, const char *fmt, ...);

/**
 * @brief  設定十進位整數
 * @param  val  -999 ~ 9999；超出範圍時顯示上下限
 * @param  pad  true = 空位補 0；false = 留空白
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetNumber(5, true);   // 顯示 "0005"
 */
void Seg7_VRAM_SetNumber(int16_t val, bool pad);

/**
 * @brief  設定十進位整數，指定顯示幾位：最右邊 len 格放數字 (前導 0 照放)，其餘格子補 fill
 *         (Python 的 str(val).zfill(len).rjust(4, fill))
 * @param  val   0 以上 (數字輸入欄的 num.value)
 * @param  len   顯示幾位 (數字輸入欄的 num.len)；0 = 4 格全補 fill；超過 4 只顯示最後 4 位
 * @param  fill  空格補什麼：' ' 全滅、'_' 或 '-' 標出還能輸入的格子；支援字元同 Seg7_VRAM_SetChar
 * @return 無
 * @note   0 延遲；每次重寫 4 格，不看原本的顯存；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetNumberLen(51, 3, ' ');                // 顯示 " 051"
 * @example Seg7_VRAM_SetNumberLen(num.value, num.len, '_');   // 數字輸入欄：還沒輸入 "____"、按 0 5 → "__05"
 */
void Seg7_VRAM_SetNumberLen(uint32_t val, uint8_t len, char fill);

/**
 * @brief  顯示帶小數點的 4 位數 (整數輸入，不用浮點數)
 * @param  val      0 ~ 9999，超過顯示 9999
 * @param  dot_pos  小數點在第幾格：0 最右 ~ 3 最左；SEG7_DOT_NONE = 不要小數點
 * @param  pad      true = 前面空位補 0；false = 留空白 (小數點後與小數點那一格一定顯示數字)
 * @return 無
 * @note   dot_pos 超過 3 時不顯示小數點；0 延遲；會結束影格表動畫與字串帶，但不停止閃爍
 * @example Seg7_VRAM_SetNumberDot(123, 2, true);               // "01.23"  (false → " 1.23")
 * @example Seg7_VRAM_SetNumberDot(1234, SEG7_DOT_NONE, false); // "1234"
 */
void Seg7_VRAM_SetNumberDot(uint16_t val, uint8_t dot_pos, bool pad);
/**
 * @brief  設定浮點數並四捨五入至指定小數位
 * @param  val       去掉小數點後正數上限 9999、負數上限 999 (例：decimals 2 時 99.99 / -9.99)；超出時顯示上限
 * @param  decimals  小數位數 0~3；超過 3 視為 3
 * @param  pad       true = 空位補 0；false = 留空白
 * @return 無
 * @note   0 延遲；NaN 顯示 "----"；會結束影格表動畫與字串帶，不會停止閃爍
 * @note   負數四捨五入成 0 仍顯示負號 (例：(-0.004f, 2) 顯示 "-0.00")
 * @example Seg7_VRAM_SetFloat(3.14159f, 2u, false);   // 顯示 "3.14"
 */
void Seg7_VRAM_SetFloat(float val, uint8_t decimals, bool pad);

/**
 * @brief  設定 16 進位數值
 * @param  val  0x0000 ~ 0xFFFF；超過四位時只顯示低四位
 * @param  pad  true = 空位補 0；false = 留空白
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetHex(0x1Au, true);   // 顯示 "001A"
 */
void Seg7_VRAM_SetHex(uint16_t val, bool pad);

/**
 * @brief  設定低四位元的二進位數值
 * @param  val  只取低四位；負數以二補數表示
 * @param  pad  true = 空位補 0；false = 留空白
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetBinary(5, true);   // 顯示 "0101"
 */
void Seg7_VRAM_SetBinary(int16_t val, bool pad);

/**
 * @brief  設定 N 進位數值
 * @param  val   要顯示的數值；超過四位時只顯示低四位
 * @param  base  2~16；不合法時顯示全滅
 * @param  pad   true = 空位補 0；false = 留空白
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetBaseN(10u, 8u, false);   // 顯示 "  12"
 */
void Seg7_VRAM_SetBaseN(uint16_t val, uint8_t base, bool pad);

/**
 * @brief  設定 HH.MM 時間，分鐘固定兩位
 * @param  hour    0~99；超過時以 99 顯示
 * @param  minute  0~99；超過時以 99 顯示
 * @param  pad     true = 小時十位補 0；false = 留空白
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetTime(9u, 5u, true);   // 顯示 "09.05"
 */
void Seg7_VRAM_SetTime(uint8_t hour, uint8_t minute, bool pad);

/**
 * @brief  區間十進位：只寫入 start_pos ~ end_pos 這幾格，其他格不動 (例如左右兩半各顯示一個數字)
 * @param  start_pos, end_pos  區間兩端 (0 最右 ~ 3 最左，順序不拘；超過 3 視為 3)
 * @param  val                 數值；放不下時顯示上限：n 格的範圍是 (10^n - 1) ~ -(10^(n-1) - 1)，例如 2 格是 99 ~ -9；1 格的負數只顯示 "-"
 * @param  pad                 true = 前面空位補 0 (負號固定在區間最左格)；false = 留空白
 * @return 無
 * @note   0 延遲；只覆寫指定區間，會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetRangeNumber(3, 2, 7, true);   // 左半 "07"，右半不動
 */
void Seg7_VRAM_SetRangeNumber(uint8_t start_pos, uint8_t end_pos, int16_t val, bool pad);

/**
 * @brief  區間 16 進位：只寫入 start_pos ~ end_pos 這幾格，其他格不動
 * @param  start_pos, end_pos  區間兩端 (同 Seg7_VRAM_SetRangeNumber)
 * @param  val                 數值；放不下時只顯示低位 (與 Seg7_VRAM_SetHex 相同)，例如 2 格放 0x1A5 → "A5"
 * @param  pad                 true = 前面空位補 0；false = 留空白
 * @return 無
 * @note   0 延遲；只覆寫指定區間，會結束影格表動畫與字串帶，不會停止閃爍
 * @example Seg7_VRAM_SetRangeHex(1, 0, 0x0F, true);   // 右半 "0F"
 */
void Seg7_VRAM_SetRangeHex(uint8_t start_pos, uint8_t end_pos, uint16_t val, bool pad);

/* ---------------------------------------------------------------------------
 * 3.5 顯存平移與字元讀回
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  4 格整排移一格
 * @param  dir   SEG7_DIR_RIGHT_TO_LEFT = 往左移；SEG7_DIR_LEFT_TO_RIGHT = 往右移
 * @param  wrap  true = 移出的那格補到另一端 (轉圈)；false = 空出的那格熄滅
 * @return 無
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍；EVERY_MS 需先啟動引擎模式
 * @example
 * @code
Seg7_VRAM_SetString("ABCD", SEG7_ALIGN_LEFT);
EVERY_MS(spin, 200u) {
    Seg7_VRAM_Shift(SEG7_DIR_RIGHT_TO_LEFT, true);
}
 * @endcode
 */
void Seg7_VRAM_Shift(Seg7_Dir dir, bool wrap);

/**
 * @brief  4 格整排移一格，新字元從另一端推入，並回傳被擠出去的字元
 * @param  dir  SEG7_DIR_RIGHT_TO_LEFT = 往左移、新字從最右進；SEG7_DIR_LEFT_TO_RIGHT = 往右移、新字從最左進
 * @param  c    推入的字元 (規則同 Seg7_GetCharMask)
 * @return 被擠出去那格的字元 (規則同 Seg7_VRAM_GetChar；原本空白回傳 ' ')
 * @note   0 延遲；會結束影格表動畫與字串帶，不會停止閃爍
 * @example
 * @code
char pushed_out = Seg7_VRAM_PushChar(SEG7_DIR_RIGHT_TO_LEFT, '7');
if (pushed_out != ' ') {
    Seg7_VRAM_SetChar(SEG7_POS_LEFTMOST, '-');   // 左端被擠出字元時標記溢位
}
 * @endcode
 */
char Seg7_VRAM_PushChar(Seg7_Dir dir, char c);

/**
 * @brief  4 格的筆畫一起上下移一排 (每格各自移，格與格之間不交換)
 * @param  dir   SEG7_DIR_UP：D→G→A、E→F、C→B；SEG7_DIR_DOWN：A→G→D、F→E、B→C；其他值不做事
 * @param  wrap  true = 移出的那排補到另一端 (UP 時 A→D、F→E、B→C)；false = 空出的那排熄滅
 * @return 無
 * @note   小數點不動；直線一格只有上下兩段，所以移一次就從上半到下半
 *         0 延遲；會結束影格表動畫與字串帶；EVERY_MS 需先啟動引擎模式
 * @example
 * @code
Seg7_VRAM_SetString("----", SEG7_ALIGN_LEFT);
EVERY_MS(wave, 200u) {
    Seg7_VRAM_ShiftVertical(SEG7_DIR_UP, true);
}
 * @endcode
 */
void Seg7_VRAM_ShiftVertical(Seg7_VDir dir, bool wrap);

/**
 * @brief  讀回某一格目前顯示的字元 (把顯存當資料用：Queue、Stack、比對答案)
 * @param  pos  0 最右 ~ 3 最左；超過 3 回傳 ' '
 * @return 熄滅回傳 ' '；小數點不影響判斷；同形字元以數字優先 (例如 '0' 與 'O'、'5' 與 'S' 都回傳數字)，
 *         字母回傳大寫；不是字元的自訂圖形回傳 '?'。'O' 是小寫 o 形，和 '0' 不同；
 *         其他同形字回傳表中較前者：'Z' → '2'、'K' / 'X' → 'H'、'N' → 'M'、'W' → 'U'
 * @note   0 延遲；不改變顯存狀態，未保證 ISR 安全
 * @example if (Seg7_VRAM_GetChar(3u) == '7') Seg7_VRAM_SetString("PASS", SEG7_ALIGN_LEFT);
 */
char Seg7_VRAM_GetChar(uint8_t pos);

/* ---------------------------------------------------------------------------
 * 3.6 字串帶
 * ---------------------------------------------------------------------------
 */

/**
 * @brief  放入字串帶，顯示最前面 4 個字
 * @param  str   英數字、'-'、'_'、' '；只記指標，使用期間須保持有效 (字串常數或 static 陣列)；NULL 或空字串 = 全滅；超過 65520 字截斷
 * @param  wrap  true = 頭尾相接繞圈 (學號輪播)；false = 走到頭 / 尾就停 (看長數字、選單)
 * @return 無
 * @note   只記錄 str 指標，呼叫期間字串必須持續有效；其他 Seg7_VRAM_* 寫入、Seg7_Clear、Seg7_Async_Stop 會結束字串帶
 *         0 延遲；背景移動需先啟動引擎模式，並在主迴圈反覆執行 EVERY_MS
 * @example
 * @code
int main(void) {
    Board_Init();
    Board_EnableEngineMode();
    Seg7_VRAM_SetTape("    HELLO FCU", false);
    while (1) {
        EVERY_MS(marquee, 200u) {
            if (!Seg7_VRAM_MoveTape(SEG7_DIR_RIGHT_TO_LEFT)) {
                Seg7_VRAM_SetTape("    HELLO FCU", false);
            }
        }
    }
}
 * @endcode
 */
void Seg7_VRAM_SetTape(const char *str, bool wrap);

/**
 * @brief  字串帶移一格
 * @param  dir  SEG7_DIR_RIGHT_TO_LEFT = 字往左走 (看後面的字)；SEG7_DIR_LEFT_TO_RIGHT = 字往右走 (看前面的字)
 * @return true = 有移動；false = 已到頭 / 尾 (wrap = false) 或字串帶已結束
 * @note   0 延遲；不阻塞；false 代表沒有改動畫面，未保證 ISR 安全
 * @example
 * @code
Seg7_VRAM_SetTape("HELLO NUC140", false);
if (!Seg7_VRAM_MoveTape(SEG7_DIR_RIGHT_TO_LEFT)) {
    Seg7_VRAM_SetTape("HELLO NUC140", false);   // 到尾端時重新從頭開始
}
 * @endcode
 */
bool Seg7_VRAM_MoveTape(Seg7_Dir dir);

/**
 * @brief  目前最左格是字串的第幾個字 (0 起算)
 * @return 最近一次設定或移動後的起始索引；不表示字串帶是否仍啟用
 * @note   0 延遲；SetTape 後從 0 開始 (SetTape(NULL 或 "") 不重設)，停止字串帶不會清除此索引；未保證 ISR 安全
 * @example
 * @code
static const char kTape[] = "HELLO FCU";
Seg7_Dir dir = SEG7_DIR_RIGHT_TO_LEFT;
Seg7_VRAM_SetTape(kTape, false);
EVERY_MS(bounce, 200u) {
    const uint16_t pos = Seg7_VRAM_GetTapePos();
    if (pos == 0u) dir = SEG7_DIR_RIGHT_TO_LEFT;
    else if (pos == sizeof(kTape) - 1u - SEG7_COUNT) dir = SEG7_DIR_LEFT_TO_RIGHT;
    if (Seg7_VRAM_IsTapeActive() && !Seg7_VRAM_MoveTape(dir)) {
        dir = (dir == SEG7_DIR_RIGHT_TO_LEFT) ? SEG7_DIR_LEFT_TO_RIGHT : SEG7_DIR_RIGHT_TO_LEFT;
    }
}
 * @endcode
 */
uint16_t Seg7_VRAM_GetTapePos(void);

/**
 * @brief  查詢字串帶是否仍是目前顯存內容來源
 * @return true = 字串帶仍有效；false = 尚未設定、設定空字串，或已被其他寫入 / Stop 結束
 * @note   到達非循環字串帶的邊界仍回傳 true，方便反向移動；不代表目前每次 MoveTape 都一定能移動
 *         0 延遲；不改變顯存狀態，未保證 ISR 安全
 * @example
 * @code
if (Seg7_VRAM_IsTapeActive() &&
    !Seg7_VRAM_MoveTape(SEG7_DIR_RIGHT_TO_LEFT)) {
    Seg7_VRAM_SetTape("HELLO", true);
}
 * @endcode
 */
bool Seg7_VRAM_IsTapeActive(void);

/* ---------------------------------------------------------------------------
 * 3.7 影格表動畫
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  開始影格表動畫：立刻顯示第 0 格 (閃爍不受影響)
 * @param  anim  建議以 SEG7_FRAMES 建構；影格表與 frames 陣列須在動畫期間保持有效
 *               (建議 static const)；NULL、frames 為 NULL 或 count 為 0 時不動作
 * @return 無
 * @note   之後換格用 Seg7_VRAM_MoveFrame，什麼時候換由程式決定；其他 Seg7_VRAM_* 寫入、Seg7_Clear、Seg7_Async_Stop 都會結束動畫
 *         非阻塞；EVERY_MS 需先啟動引擎模式，未保證 ISR 安全
 * @example
 * @code
static const uint8_t kBar[][4] = {
    {S7_SHAPE_BAR_MID, S7_NONE, S7_NONE, S7_NONE},
    {S7_NONE, S7_SHAPE_BAR_MID, S7_NONE, S7_NONE}
};
static const Seg7_Frames kBarAnim = SEG7_FRAMES(kBar);

int main(void) {
    Board_Init();
    Board_EnableEngineMode();
    Seg7_VRAM_SetAnim(&kBarAnim);
    while (1) {
        EVERY_MS(bar, 100u) {
            Seg7_VRAM_MoveFrame(1);
        }
    }
}
 * @endcode
 */
void Seg7_VRAM_SetAnim(const Seg7_Frames *anim);

/**
 * @brief  影格表動畫前進 / 後退幾格並顯示，超出頭尾繞回
 * @param  delta  1 = 下一格、-1 = 上一格、2 = 跳兩格
 * @return 無
 * @note   沒有動畫 (沒 SetAnim，或已被其他寫入結束) 時不動作；需先 SetAnim，並在引擎模式已啟動的主迴圈反覆呼叫
 *         0 延遲；EVERY_MS 需先啟動引擎模式，未保證 ISR 安全
 * @example
 * @code
EVERY_MS(bar, 100u) {
    Seg7_VRAM_MoveFrame(1);
}
 * @endcode
 */
void Seg7_VRAM_MoveFrame(int16_t delta);

/**
 * @brief  影格表動畫目前第幾格
 * @return 0 ~ count - 1；沒有動畫回傳 -1
 * @note   0 延遲；只讀取動畫索引，不推進影格；未保證 ISR 安全
 * @example
 * @code
static int16_t previous_frame = -1;
int16_t frame = Seg7_VRAM_GetFrame();
if (frame == 0 && previous_frame != 0) {
    Buzzer_Async_Beep(20u);
}
previous_frame = frame;
 * @endcode
 */
int16_t Seg7_VRAM_GetFrame(void);

/* 轉圈 (筆畫繞外圈) 不另外包函式，用 Seg7_Shapes.h 的 S7_CIRCLE_PATH：
 *   static uint8_t i = 0;
 *   EVERY_MS(spin, 100) { Seg7_VRAM_Set(0, S7_CIRCLE_PATH[i]); i = (i + 1) % S7_CIRCLE_PATH_LEN; }   // 最右格轉圈 */

/* ============================================================================
 * 4. 背景閃爍 (Async：0 延遲返回，由 Seg7_Task_1ms 推進；需開啟引擎模式)
 * 閃爍疊在內容上 (只決定亮滅、不改顯存)，可與影格表動畫、字串帶同時進行
 * 次數參數 count：0 = 無限
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 4.1 背景閃爍
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  背景閃爍：指定格子亮 on_ms → 滅 off_ms 為一次，閃完恢復常亮
 * @param  pos_mask  要閃的格子 (SEG7_POS_*，可 | 組合)；0 不做事
 * @param  on_ms, off_ms  亮、滅時間；0 = SEG7_DEFAULT_BLINK_MS
 * @param  count     次數；0 = 無限
 * @return 無
 * @note   疊在內容上：閃爍期間照常寫入顯存 (例如每秒更新數字)，閃爍不中斷；只停閃爍用 Seg7_Async_StopBlink
 *         0 延遲；pos_mask 僅使用 SEG7_POS_ALL 範圍內位元，需啟動引擎模式，未保證 ISR 安全
 * @example
 * @code
Seg7_VRAM_SetTime(12u, 30u, true);
Seg7_Async_Blink(SEG7_POS_1 | SEG7_POS_0, 0u, 0u, 0u);   // 只閃分鐘
 * @endcode
 */
void Seg7_Async_Blink(uint8_t pos_mask, uint32_t on_ms, uint32_t off_ms, uint8_t count);

/* ---------------------------------------------------------------------------
 * 4.2 停止與狀態查詢
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  只停閃爍並恢復常亮，影格表動畫與字串帶繼續
 * @return 無
 * @note   0 延遲；不改變顯存、影格表動畫或字串帶
 * @example Seg7_Async_StopBlink();
 */
void Seg7_Async_StopBlink(void);

/**
 * @brief  停止閃爍並結束影格表動畫、字串帶，畫面定格在目前顯存內容
 * @return 無
 * @note   要停止並清空用 Seg7_Clear
 *         0 延遲；不會清除顯存
 * @example Seg7_Async_Stop();
 */
void Seg7_Async_Stop(void);

/**
 * @brief  查是否正在背景閃爍
 * @return true = 正在閃爍；false = 沒有閃爍 (影格表動畫與字串帶不計入)
 * @note   0 延遲；只查閃爍狀態，不代表影格表動畫或字串帶已停止
 * @example if (Seg7_Async_IsBusy()) Seg7_Async_StopBlink();
 */
bool Seg7_Async_IsBusy(void);

#endif /* SEG7_H */
