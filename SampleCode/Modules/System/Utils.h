#ifndef UTILS_H
#define UTILS_H

/******************************************************************************
 * @file     Utils.h
 * @brief    通用工具：亂數、整數數學、整數三角函數、進位轉換、數字輸入欄
 *
 * @details  【架構分層】
 *           只有 1. 直通層 (Direct)：全部是立即回傳的函式，沒有背景任務，也沒有 Sync_ / Async_ 層
 *           分成亂數、整數數學、整數三角函數、進位轉換、數字輸入欄五組；函式清單見下方「快速找功能」
 *           讀 VR1 旋鈕請用 VR1.h
 *
 * @note     【亂數來源】開機時取 VR1 (ADC7) 雜訊與 HIRC 時脈抖動當種子 (Board_Init 已呼叫 Utils_RandomInit)；
 *           執行期取得按下事件時自動混入時間點 (Keypad / INT1 的 GetPressed、GetTap、GetEvent 按下、Sync_WaitPress；
 *           Keypad_Int 與 INT1 中斷在按下當下)；只用 GetReleased 的程式不會混入。
 *           旋鈕轉到底時 VR1 讀值不抖，此時靠 HIRC 抖動讓每次開機種子不同
 *
 * @warning  Utils_RandomInit / Utils_RandomStir / Utils_GetRandomNumber / Utils_GetRandomDigits / Utils_Shuffle 只能在主程式呼叫 (共用熵池，不可重入)；
 *           要亂數請用 Utils_GetRandomNumber，不要直接用 rand() (MicroLIB 的 rand 最低位 0/1 交替，rand() % 2 永遠輪流)；
 *           中斷內只能用 Utils_RandomStirFromISR 與其餘純計算函式 (數學、三角、進位轉換)
 ******************************************************************************/

#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 亂數：
 *   Utils_GetRandomNumber    min ~ max 的亂數，兩端都包含 (擲骰子、隨機題目)
 *   Utils_GetRandomDigits    隨機 N 位數，每一位都在指定範圍 (4 位、每位 1~9 的密碼)
 *   Utils_Shuffle            把陣列順序隨機打亂 (洗牌；抽幾個不重複的數)
 *   Utils_RandomInit         重新取開機種子 (開機已自動做，一般不用管)
 *   Utils_RandomStir         把事件混進亂數 (按鍵已自動混入)
 *   Utils_RandomStirFromISR  中斷裡用的版本
 *
 * 整數數學 (題目常考)：
 *   Utils_IsPrime       是不是質數
 *   Utils_GCD           最大公因數
 *   Utils_GetDigitSum   各位數加起來 (1234 -> 10)
 *   Utils_IsPalindrome  是不是迴文數 (1221)
 *   Utils_CountDigits   幾位數 (1234 -> 4，0 算 1 位)
 *   Utils_GetDigit      第 i 位 (0 = 最高位；負數從右邊數，-1 = 個位)
 *   Utils_ReverseDigits 數字反轉 (1230 -> 321)
 *   Utils_Map           等比例換算 (0 ~ 4095 換成 0 ~ 100)
 *   Utils_Mod           取模不會變負數 (索引往前繞回：0 的前一格 = 最後一格)
 *
 * 三角函數 (不用浮點，繞圓、轉角度)：
 *   Utils_Sin1024 / Utils_Cos1024  sin / cos 放大 1024 倍
 *
 * 進位轉換：
 *   Utils_CharToDigit / Utils_DigitToChar        一個字元 '0' ~ 'F' 和 0 ~ 15 互換
 *   Utils_ExtractDigitsBaseN                     拆出每一位數 (個位在 [0])
 *   Utils_ParseBaseN                             N 進位字串轉數值 ("2A" 16 進位 = 42)
 *   Utils_FormatBaseN                            數值轉 N 進位、固定長度 (七段 4 格)
 *   Utils_ConvertBase                            N 進位字串直接轉 M 進位
 *   Utils_BinToDecVisual / Utils_DecVisualToBin  10 和 1010 (看起來像二進位的十進位) 互換
 *
 * 數字輸入欄 (按鍵一位一位輸入，計算機、密碼、猜數字)：
 *   宣告  static Utils_NumInput num = UTILS_NUM_INPUT(4, UTILS_NUM_FULL_IGNORE);   // 最多 4 位，滿了不收
 *   讀    num.value                 數值 (輸入 0051 → 51)
 *         num.len                   已輸入幾位 (輸入 0051 → 4，所以 0051 和 51 分得開)
 *         Utils_NumInput_GetDigit   第 i 位 (左邊數起，0051 的第 2 位 = 5)
 *         Utils_NumInput_IsEmpty    還沒輸入 (和輸入了 0 分得開)
 *   顯示  Seg7_VRAM_SetNumberLen(num.value, num.len, '_')   七段照輸入的位數顯示，前導 0 保留 ("_051")
 *   改    Utils_NumInput_Push       最右邊接一位
 *         Utils_NumInput_Pop        退格
 *         Utils_NumInput_Clear      清空
 *         Utils_NumInput_Set        直接設成某個數 (+1 / -1 微調)
 *         Utils_NumInput_SetDigit   改第 i 位 (左邊數起，位數不變)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* --- 0.1 三角函數的放大倍數 --- */
#define UTILS_TRIG_ONE  1024    // sin / cos 的放大倍數 (1.0 = 1024)

/* --- 0.2 進位轉換的查無值 --- */
#define UTILS_DIGIT_INVALID  0xFFu   // Utils_CharToDigit：不是 0~9 / A~F / a~f

/* --- 0.3 數字輸入欄：最多幾位、滿了怎麼辦、狀態與宣告巨集 --- */
#define UTILS_NUM_MAX_LEN  9u   // 最多幾位 (int32 放得下 9 位十進位)

/** 已經 max_len 位時再輸入一位 */
typedef enum {
    UTILS_NUM_FULL_IGNORE = 0,   // 不收 (計算機：最多 3 位)
    UTILS_NUM_FULL_SHIFT         // 擠掉最左邊那位 (只看最後 max_len 位：12 再按 3 = 23)
} Utils_NumFull;

typedef struct {
    int32_t value;     // 目前的數值 (還沒輸入 = 0)；只讀，改用 Utils_NumInput_* 函式
    uint8_t len;       // 已輸入幾位 (0 = 還沒輸入；"05" 是 2 位、數值 5)
    uint8_t max_len;   // 最多幾位 (1 ~ UTILS_NUM_MAX_LEN)
    uint8_t full;      // 滿了再輸入怎麼辦 (Utils_NumFull)
} Utils_NumInput;

/* 宣告時初始化：最多 max_len 位 (超出 1 ~ 9 視為 1 / 9)、滿了照 full (Utils_NumFull)，一開始是空的 */
#define UTILS_NUM_INPUT(max_len, full)   { 0, 0, (uint8_t)(max_len), (uint8_t)(full) }

/* ============================================================================
 * 1. 直通層 (Direct：立即回傳)
 * ============================================================================
 */

/* --- 1.1 亂數 (只能在主程式呼叫，FromISR 除外) --- */

/**
 * @brief  以 VR1 (ADC7) 雜訊與 HIRC 時脈抖動初始化亂數種子
 * @return 無
 * @note   約 40ms；Board_Init 已呼叫，應用程式不必自己呼叫；只能在主程式呼叫
 * @note   期間借用 TIMER3 與 SysTick，結束時還原設定 (TIMER3 原本在跑的話計數會清零)；取完種子 ADC 保持開啟
 * @example Utils_RandomInit();   // 想重新取種子時
 */
void Utils_RandomInit(void);

/**
 * @brief  把執行期事件混入亂數熵池並重新播種
 * @param  event_value 事件附帶值 (例如鍵號)，會與 TIMER0、SysTick 當下計數值一併混入
 * @return 無
 * @note   Keypad / INT1 取得按下事件時已自動呼叫 (GetReleased 不會)；只能在主程式呼叫，中斷內請用 Utils_RandomStirFromISR
 * @example Utils_RandomStir(5u);
 */
void Utils_RandomStir(uint32_t event_value);

/**
 * @brief  中斷內使用的熵混入：只暫存，主程式下次呼叫 Utils_RandomStir / Utils_GetRandomNumber 時才併入
 * @param  event_value 事件附帶值，會與 TIMER0、SysTick 當下計數值一併混入
 * @return 無
 * @note   Keypad_Int 與 INT1 中斷按下時已自動呼叫；中斷內可呼叫 (不呼叫 srand)
 * @example Utils_RandomStirFromISR(5u);
 */
void Utils_RandomStirFromISR(uint32_t event_value);

/**
 * @brief  取得 [min, max] 範圍內的亂數 (兩端都包含)
 * @param  min 下限
 * @param  max 上限；小於 min 時直接回傳 min；整個 int 範圍都可用
 * @return min ~ max 之間的整數
 * @note   只能在主程式呼叫 (內部用 rand，不可重入)
 * @example Seg7_VRAM_SetNumber((int16_t)Utils_GetRandomNumber(1, 6), false);   // 擲骰子
 */
int Utils_GetRandomNumber(int min, int max);

/**
 * @brief  隨機 len 位數，每一位都在 min_digit ~ max_digit (兩端都包含)
 * @param  len       幾位：1 ~ 9 (超出視為 1 / 9)
 * @param  min_digit 每一位的下限 0 ~ 9
 * @param  max_digit 每一位的上限 0 ~ 9；超過 9 視為 9；比 min_digit 小時兩者對調
 * @return 隨機數；第一位可以抽到 0 (min_digit 為 0 時)，此時實際位數比 len 少，顯示要用 Seg7_VRAM_SetNumberLen
 * @note   和 Utils_GetRandomNumber(1111, 9999) 不同：那個會抽到 1203 這種含 0 的數
 * @note   只能在主程式呼叫 (內部用 rand，不可重入)
 * @example
 * @code
int code = Utils_GetRandomDigits(4, 1, 9);   // 4 位，每位 1~9 (期中考：左兩位 A = code / 100、右兩位 B = code % 100)
int pin  = Utils_GetRandomDigits(4, 1, 6);   // 4 位，每位 1~6 (鍵盤只有 1~6 的密碼鎖)
Seg7_VRAM_SetNumber((int16_t)code, false);
 * @endcode
 */
int Utils_GetRandomDigits(uint8_t len, uint8_t min_digit, uint8_t max_digit);

/**
 * @brief  把陣列順序隨機打亂 (Fisher-Yates 洗牌：每種排列機率相同)
 * @param  arr 要打亂的陣列；NULL 不做事
 * @param  n   陣列長度；0 或 1 不做事
 * @return 無
 * @note   只改順序，內容不增不減 (重複的值照樣保留，翻牌配對可直接放成對的牌)
 * @note   要「1~9 抽 4 個不重複的數」：先放 1~9 再打亂，取前 4 個
 * @note   只能在主程式呼叫 (內部用 rand，不可重入)
 * @example
 * @code
uint8_t digits[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
Utils_Shuffle(digits, 9);
Seg7_VRAM_SetNumber((int16_t)(digits[0] * 1000 + digits[1] * 100 + digits[2] * 10 + digits[3]), false);   // 4 個不重複的數字
 * @endcode
 */
void Utils_Shuffle(uint8_t *arr, uint8_t n);

/* --- 1.2 整數數學 (純計算，中斷內也可呼叫) --- */

/**
 * @brief  判斷是否為質數 (6k ± 1 試除法)
 * @param  n 任意整數；小於等於 1 一律不是質數
 * @return true = 質數
 * @example
 * @code
if (Utils_IsPrime(97)) {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "97 IS PRIME");
} else {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "NOT PRIME");
}
 * @endcode
 */
bool Utils_IsPrime(int n);

/**
 * @brief  最大公因數 (輾轉相除法)
 * @param  a, b 任意整數；負數取絕對值計算
 * @return 0 以上的最大公因數；Utils_GCD(0, b) = |b|，Utils_GCD(0, 0) = 0；
 *         唯一例外：結果是 2^31 (INT_MIN 與 0 或 INT_MIN) 時放不進 int，回傳 INT_MIN
 * @example LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "GCD = %d", Utils_GCD(12, 18));   // GCD = 6
 */
int Utils_GCD(int a, int b);

/**
 * @brief  各位數總和 (例如 1234 -> 1+2+3+4 = 10)
 * @param  n 任意整數；負數取絕對值計算 (INT_MIN 也不溢位)
 * @return 各位數總和
 * @example
 * @code
int sum = Utils_GetDigitSum(1234);
LCD_Text_PrintfLine(0, LCD_ALIGN_CENTER, "Digit sum: %d", sum);
 * @endcode
 */
int Utils_GetDigitSum(int n);

/**
 * @brief  判斷是否為迴文數 (例如 1221)
 * @param  n 任意整數；負數一律回傳 false
 * @return true = 迴文數
 * @example LCD_Text_PrintLine(0, LCD_ALIGN_LEFT, Utils_IsPalindrome(1221) ? "PALINDROME" : "NO");
 */
bool Utils_IsPalindrome(int n);

/**
 * @brief  幾位數 (Python 的 len(str(abs(n))))
 * @param  n 任意整數；負數不算負號
 * @return 1 ~ 10；0 算 1 位
 * @example uint8_t len = Utils_CountDigits(1234);   // 4
 */
uint8_t Utils_CountDigits(int n);

/**
 * @brief  第 i 位數字 (Python 的 str(abs(n))[i])
 * @param  n 任意整數；負數不算負號
 * @param  i 0 = 最左邊 (最高位)，1 = 下一位 ...；負數從右邊數：-1 = 個位、-2 = 十位
 * @return 0 ~ 9；i 超出位數回傳 UTILS_DIGIT_INVALID
 * @example
 * @code
uint8_t first = Utils_GetDigit(1234, 0);    // 1 (最高位)
uint8_t ones  = Utils_GetDigit(1234, -1);   // 4 (個位)
uint8_t tens  = Utils_GetDigit(1234, -2);   // 3 (十位)
 * @endcode
 */
uint8_t Utils_GetDigit(int n, int8_t i);

/**
 * @brief  數字反轉 (Python 的 int(str(n)[::-1])，負號保留)
 * @param  n 任意整數；尾端的 0 反轉後消失 (1230 -> 321)
 * @return 反轉後的數；超過 int 範圍時回傳 INT32_MAX / INT32_MIN
 * @example Seg7_VRAM_SetNumber((int16_t)Utils_ReverseDigits(1234), false);   // 七段顯示 4321
 */
int Utils_ReverseDigits(int n);

/**
 * @brief  等比例映射 (類似 Arduino 的 map)
 * @param  x       輸入值；超出輸入範圍時結果也會超出輸出範圍 (不夾限)
 * @param  in_min, in_max   輸入範圍；兩者相等時回傳 out_min
 * @param  out_min, out_max 輸出範圍；out_max 可以小於 out_min (反向)
 * @return 映射後的值：偏移量 (x - in_min) * (out_max - out_min) / (in_max - in_min) 往 0 截斷後再加 out_min
 *         (旋鈕等分成幾段或要曲線請用 VR1_Map)
 * @example LED4_DisplayNumber(Utils_Map((long)VR1_Read(), 0, 4095, 0, 15));   // 旋鈕 0 ~ 4095 換成 0 ~ 15
 */
long Utils_Map(long x, long in_min, long in_max, long out_min, long out_max);

/**
 * @brief  數學取模：負數也回傳 0 ~ max-1 (C 的 % 對負數會得到負值)
 * @param  val 任意整數
 * @param  max 模數 (例如陣列長度)；小於等於 0 時回傳 0
 * @return 0 ~ max-1
 * @example
 * @code
static int idx = 0;
if (Keypad_Async_GetReleased() == 4u) {
    idx = Utils_Mod(idx - 1, 8);   // 往前一格：0 繞到 7
}
Seg7_VRAM_SetNumber((int16_t)idx, false);
 * @endcode
 */
int Utils_Mod(int val, int max);

/* --- 1.3 整數三角函數 (查表，不用浮點；純計算，中斷內也可呼叫) --- */

/**
 * @brief  整數正弦：sin(deg) x UTILS_TRIG_ONE (0~90 度 91 筆表加對稱關係)
 * @param  deg 任意整數度數，可負數或超過 360
 * @return -1024 ~ 1024
 * @example
 * @code
for (int16_t deg = 0; deg < 360; deg += 30) {   // 半徑 20 的圓上每 30 度畫一點
    int16_t x = (int16_t)(LCD_CENTER_X + 20 * Utils_Cos1024(deg) / UTILS_TRIG_ONE);
    int16_t y = (int16_t)(LCD_CENTER_Y + 20 * Utils_Sin1024(deg) / UTILS_TRIG_ONE);
    LCD_Pixel_Draw(x, y);
}
 * @endcode
 */
int16_t Utils_Sin1024(int16_t deg);

/**
 * @brief  整數餘弦：cos(deg) x UTILS_TRIG_ONE (= sin(deg + 90))
 * @param  deg 任意整數度數，可負數或超過 360
 * @return -1024 ~ 1024
 * @example LCD_Line_Draw(LCD_CENTER_X, LCD_CENTER_Y,
 *                       (int16_t)(LCD_CENTER_X + 30 * Utils_Cos1024(45) / UTILS_TRIG_ONE),
 *                       (int16_t)(LCD_CENTER_Y + 30 * Utils_Sin1024(45) / UTILS_TRIG_ONE));   // 45 度的指針
 */
int16_t Utils_Cos1024(int16_t deg);

/* --- 1.4 進位轉換 (純計算，中斷內也可呼叫) --- */

/**
 * @brief  單一十六進位字元轉數值
 * @param  c '0'~'9'、'A'~'F'、'a'~'f'
 * @return 0~15；其他字元回傳 UTILS_DIGIT_INVALID
 * @example
 * @code
uint8_t d = Utils_CharToDigit('A');   // 10
if (d != UTILS_DIGIT_INVALID) {
    Seg7_VRAM_SetNumber((int16_t)d, false);
}
 * @endcode
 */
uint8_t Utils_CharToDigit(char c);

/**
 * @brief  數值轉大寫十六進位字元
 * @param  d 0~15；大於 15 回傳 '?'
 * @return '0'~'9'、'A'~'F'
 * @example Seg7_VRAM_SetChar(SEG7_POS_RIGHTMOST, Utils_DigitToChar(11));   // 最右格顯示 B
 */
char Utils_DigitToChar(uint8_t d);

/**
 * @brief  依指定進位拆出各位數 (out_digits[0] 為最低位)
 * @param  val        要拆解的數值
 * @param  base       2~16；超出範圍不做事
 * @param  out_digits 接收陣列，寫滿 max_len 格 (每格 0 ~ base-1)，高位不足補 0、超出捨去；NULL 時不做事
 * @param  max_len    陣列長度；0 時不做事
 * @return 無
 * @example
 * @code
uint8_t d[4];
Utils_ExtractDigitsBaseN(1234, 10, d, 4);   // d = {4, 3, 2, 1}
LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "ONES = %u", (unsigned int)d[0]);
 * @endcode
 */
void Utils_ExtractDigitsBaseN(uint32_t val, uint8_t base, uint8_t *out_digits, uint8_t max_len);

/**
 * @brief  解析 N 進位字串為數值 (英文字母大小寫都可)
 * @param  str  字串；開頭的空白與 Tab 會跳過，遇到第一個不屬於該進位的字元就停；NULL 回傳 0
 * @param  base 2~16；超出範圍回傳 0
 * @return 解析出的數值 (超過 32 位元時溢位繞回)
 * @example LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "%lu", (unsigned long)Utils_ParseBaseN("2A", 16));   // 42
 */
uint32_t Utils_ParseBaseN(const char *str, uint8_t base);

/**
 * @brief  把數值格式化為固定長度的 N 進位字元陣列 (右對齊，不寫結尾 '\0')
 * @param  val      要格式化的數值
 * @param  base     2~16；超出範圍不做事
 * @param  out_buf  寫滿 max_len 字元；要當字串用須宣告 max_len + 1 並自行補 '\0'；NULL 時不做事
 * @param  max_len  輸出長度 (例如七段為 4)；0 時不做事；位數超過時只保留低位
 * @param  pad_zero true = 前面補 '0'；false = 補空白
 * @return 無
 * @example
 * @code
char b[5] = {0};                       // 4 字元 + '\0'
Utils_FormatBaseN(10, 2, b, 4, true);   // b = "1010"
Seg7_VRAM_SetString(b, SEG7_ALIGN_RIGHT);
 * @endcode
 */
void Utils_FormatBaseN(uint32_t val, uint8_t base, char *out_buf, uint8_t max_len, bool pad_zero);

/**
 * @brief  N 進位字串轉 M 進位字元陣列 (= Utils_ParseBaseN 再 Utils_FormatBaseN)
 * @param  in_str   輸入字串，規則同 Utils_ParseBaseN (NULL 或 in_base 不合法時當作 0)
 * @param  in_base  輸入進位 2~16
 * @param  out_buf  輸出，規則同 Utils_FormatBaseN (不寫結尾 '\0')
 * @param  out_base 輸出進位 2~16
 * @param  max_len  輸出長度
 * @param  pad_zero 輸出是否補零
 * @return 無
 * @example
 * @code
char b[5] = {0};
Utils_ConvertBase("1010", 2, b, 10, 4, false);   // b = "  10"
LCD_Text_PrintLine(0, LCD_ALIGN_LEFT, b);
 * @endcode
 */
void Utils_ConvertBase(const char *in_str, uint8_t in_base, char *out_buf, uint8_t out_base, uint8_t max_len, bool pad_zero);

/**
 * @brief  二進位數值轉成「看起來像二進位」的十進位整數 (例如 10 = 0b1010 -> 1010)
 * @param  bin_val 只看低 4 位元 (配合七段 4 格)，高位元忽略
 * @return 0 ~ 1111
 * @example Seg7_VRAM_SetNumber((int16_t)Utils_BinToDecVisual(10), false);   // 七段顯示 1010
 */
uint16_t Utils_BinToDecVisual(uint8_t bin_val);

/**
 * @brief  Utils_BinToDecVisual 的反向：把 0/1 組成的十進位整數解回二進位數值 (例如 1010 -> 10)
 * @param  dec_visual 只看最低 4 個十進位位數；該位數等於 1 才算 1，其他數字視為 0
 * @return 0 ~ 15
 * @example LED4_DisplayNumber(Utils_DecVisualToBin(1010));   // 10 = 二進位 1010
 */
uint8_t Utils_DecVisualToBin(uint16_t dec_visual);

/* --- 1.5 數字輸入欄 (按鍵一位一位輸入數字；純計算，不碰硬體)
 * 分得出「還沒輸入」和「輸入了 0」(len)；退格、清空、滿了怎麼辦都在這裡。in 傳 NULL 時一律不動作 --- */

/**
 * @brief  在最右邊接一位數字
 * @param  in    數字輸入欄 (UTILS_NUM_INPUT 宣告)
 * @param  digit 0 ~ 9；其他值不動作
 * @return true = 收下了；false = in 是 NULL、digit 不合法，或已滿且是 UTILS_NUM_FULL_IGNORE
 * @example
 * @code
static Utils_NumInput num = UTILS_NUM_INPUT(3, UTILS_NUM_FULL_IGNORE);   // 最多 3 位
uint8_t key = Keypad_Async_GetReleased();
if (key >= 1u && key <= 9u && Utils_NumInput_Push(&num, key)) {
    Seg7_VRAM_SetNumberLen(num.value, num.len, '_');   // 照輸入的位數顯示：按 0 5 → "__05"
}
 * @endcode
 */
bool Utils_NumInput_Push(Utils_NumInput *in, uint8_t digit);

/**
 * @brief  退格：拿掉最右邊那位
 * @param  in 數字輸入欄
 * @return true = 拿掉了；false = 本來就是空的 (或 in 是 NULL)
 * @example
 * @code
static Utils_NumInput num = UTILS_NUM_INPUT(4, UTILS_NUM_FULL_SHIFT);
if (Keypad_Async_GetReleased() == 7u && Utils_NumInput_Pop(&num)) {   // 按 7 退格
    Seg7_VRAM_SetNumberLen(num.value, num.len, ' ');   // 退到空的 = 全滅
}
 * @endcode
 */
bool Utils_NumInput_Pop(Utils_NumInput *in);

/**
 * @brief  清空 (回到還沒輸入)，最多幾位與滿了的規則不變
 * @param  in 數字輸入欄
 * @return 無
 * @example
 * @code
static Utils_NumInput num = UTILS_NUM_INPUT(4, UTILS_NUM_FULL_IGNORE);
if (INT1_Async_GetPressed()) {   // 按 INT1 清空
    Utils_NumInput_Clear(&num);
    Seg7_Clear();
}
 * @endcode
 */
void Utils_NumInput_Clear(Utils_NumInput *in);

/**
 * @brief  直接設成某個數 (預設值、+1 / -1 微調後寫回)；位數照數值算 (0 算 1 位)
 * @param  in    數字輸入欄
 * @param  value 0 以上；超過 max_len 位只留最後 max_len 位；負數 = 清空
 * @return 無
 * @example
 * @code
static Utils_NumInput num = UTILS_NUM_INPUT(2, UTILS_NUM_FULL_SHIFT);
if (Keypad_Async_GetReleased() == 3u) {
    Utils_NumInput_Set(&num, num.value + 1);   // 按 3 加一 (99 + 1 只留最後 2 位 = 0)
}
 * @endcode
 */
void Utils_NumInput_Set(Utils_NumInput *in, int32_t value);

/**
 * @brief  是否還沒輸入
 * @param  in 數字輸入欄
 * @return true = 還沒輸入 (或 in 是 NULL)；輸入了 0 是 false
 * @example
 * @code
static Utils_NumInput num = UTILS_NUM_INPUT(4, UTILS_NUM_FULL_IGNORE);
if (Keypad_Async_GetReleased() == 9u && !Utils_NumInput_IsEmpty(&num)) {   // 按 9 確認，還沒輸入不算
    answer = num.value;
}
 * @endcode
 */
bool Utils_NumInput_IsEmpty(const Utils_NumInput *in);

/**
 * @brief  讀第 i 位 (左邊數起，第 0 位是最先輸入的那位)
 * @param  in 數字輸入欄
 * @param  i  0 ~ num.len - 1
 * @return 0 ~ 9；i 超出已輸入的位數 (或 in 是 NULL) 回傳 UTILS_DIGIT_INVALID
 * @example
 * @code
// 輸入 0051：GetDigit 第 0 ~ 3 位 = 0, 0, 5, 1
for (uint8_t i = 0; i < num.len; i++) {
    if (Utils_NumInput_GetDigit(&num, i) == answer[i]) hit++;   // 猜數字：位置和數字都對
}
 * @endcode
 */
uint8_t Utils_NumInput_GetDigit(const Utils_NumInput *in, uint8_t i);

/**
 * @brief  改第 i 位 (左邊數起)，位數不變
 * @param  in    數字輸入欄
 * @param  i     0 ~ num.len - 1
 * @param  digit 0 ~ 9
 * @return true = 改了；false = in 是 NULL、i 超出已輸入的位數，或 digit 不合法
 * @example
 * @code
// 0051 的第 0 位改成 3 → 3051 (len 仍是 4)
Utils_NumInput_SetDigit(&num, 0, 3);
Seg7_VRAM_SetNumberLen(num.value, num.len, ' ');
 * @endcode
 */
bool Utils_NumInput_SetDigit(Utils_NumInput *in, uint8_t i, uint8_t digit);

#endif /* UTILS_H */
