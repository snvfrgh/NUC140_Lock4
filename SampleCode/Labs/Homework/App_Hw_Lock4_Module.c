#include "Modules/Board.h"

/* ============================================================================
 * 指定作業 (2026/11/24 公布，12/10 繳交)：四位電子鎖 —— 模組版
 * 檔案路徑：SampleCode/Labs/Homework/App_Hw_Lock4_Module.c
 *
 * 和 App_Hw_Lock4.c 行為相同；那一版照題目限制直接寫暫存器，這一版改用本專案的模組 (Board.h)，
 * 對照兩支可以看出模組省掉了什麼：時脈、SPI3、七段掃描、鍵盤掃描與防彈跳、字型都由模組處理
 *
 * 鍵盤配置 (3x3，題目圖)：
 *      [1] [2] [3]
 *      [4] [5] [6]
 *      [P] [ ] [L]      P = Key 7 (按住偷看)、L = Key 9 (上鎖 / 解鎖)、Key 8 不用
 *
 * 畫面 (LCD 8x16 字型，一行 16 字，共 4 行)：
 *  - 第一行：Lock / Unlock
 *  - 第二行：Password: 後面以 * 顯示已輸入的位數 (最多顯示 7 個 *，一行只放得下)
 *  - 第四行：Bad password! / Access denied!，下一次按數字或 L 時清除 (按 P、8 不清)
 *
 * 狀態與操作：
 *  - 解鎖 (初始)：只收 1~6，最多 4 位，第 5 位起不收；七段右靠顯示已輸入的數字，前面補 0
 *      按 L：剛好 4 位 → 設為密碼並上鎖；不足 4 位 → 清空輸入，第四行顯示 Bad password!
 *  - 上鎖：可輸入任意長度；七段維持 0000 (依示範影片)
 *      按 L：與密碼相同 → 回到初始解鎖狀態；不同 → 清空輸入，第四行顯示 Access denied!
 *  - 按住 P：上鎖時七段顯示設定的密碼，解鎖時顯示 0000；放開恢復
 *
 * 使用的模組 API：
 *  - Keypad_Async_GetPressed()：按下瞬間的事件 (背景 1ms 取樣、5ms 防彈跳)
 *  - Keypad_Async_IsDown(KEY_PEEK)：P 是否按住
 *  - Seg7_VRAM_SetNumber(n, true)：數字右靠、空位補 0 (密碼只有 1~6，中間不會有 0)
 *  - Utils_NumInput (Utils.h 數字輸入欄)：一位一位收數字，value = 目前的數、len = 幾位，滿了不收
 *  - LCD_Text_PrintLine / PrintfLine：整行重畫，舊字不殘留
 * ============================================================================
 */

#define KEY_DIGIT_MAX   6u          // Key 1 ~ 6 = 數字
#define KEY_PEEK        7u          // P
#define KEY_LOCK        9u          // L

#define LINE_STATE      0u          // 第一行
#define LINE_PASSWORD   1u          // 第二行
#define LINE_MESSAGE    3u          // 第四行

#define PW_LEN          4u
#define STARS           "*******"   // "Password:" 佔 9 字，一行 16 字，後面最多 7 個 *
#define STAR_MAX        (sizeof(STARS) - 1u)

// 輸入框：上鎖、解鎖共用，最多收 9 位 (上鎖時可輸入任意長度，超過 4 位一定不對，len 停在 9 就夠判斷)
// 解鎖時只收 4 位由 On_Digit 擋
static Utils_NumInput s_in = UTILS_NUM_INPUT(UTILS_NUM_MAX_LEN, UTILS_NUM_FULL_IGNORE);
static bool    s_locked = false;
static int32_t s_password = 0;      // 上鎖時設定的密碼 (例：1215)

static void Show_Password(void)
{
    // * 的個數 = 已輸入位數；一行只剩 7 格，超過就停在 7 個
    uint8_t stars = (s_in.len > STAR_MAX) ? (uint8_t)STAR_MAX : s_in.len;

    // %.*s：只印 STARS 的前 stars 個字
    LCD_Text_PrintfLine(LINE_PASSWORD, LCD_ALIGN_LEFT, "Password:%.*s", stars, STARS);
}

static void Show_State(void)
{
    LCD_Text_PrintLine(LINE_STATE, LCD_ALIGN_LEFT, s_locked ? "Lock" : "Unlock");
    Show_Password();                               // 狀態切換時輸入已清空，* 也要一起重畫
}

static void On_Digit(uint8_t d)
{
    if (!s_locked && s_in.len >= PW_LEN) return;   // 解鎖時：密碼只有 4 位，第 5 位起不收

    // 收進輸入欄才重畫；上鎖時滿 9 位 Push 回傳 false，畫面不變
    if (Utils_NumInput_Push(&s_in, d)) Show_Password();
}

// 按 L；回傳 true = 第四行顯示了訊息
static bool On_Lock(void)
{
    bool ok;                                       // 這次按 L 是否成功 (上鎖或解鎖)
    const char *msg;                               // 失敗時第四行要顯示的訊息

    // 1. 依目前狀態判斷成功與否
    if (!s_locked) {                               // 解鎖時：剛好 4 位才能設為密碼
        ok  = (s_in.len == PW_LEN);
        msg = "Bad password!";
        if (ok) s_password = s_in.value;
    } else {                                       // 上鎖時：位數與數值都相同才算正確
        ok  = (s_in.len == PW_LEN && s_in.value == s_password);
        msg = "Access denied!";
    }

    // 2. 不論成功或失敗都清空輸入
    Utils_NumInput_Clear(&s_in);

    // 3. 失敗：狀態不變，只清掉 * 並顯示訊息
    if (!ok) {
        Show_Password();
        LCD_Text_PrintLine(LINE_MESSAGE, LCD_ALIGN_LEFT, msg);
        return true;                               // 由 main 在下一次按數字或 L 時清除訊息
    }

    // 4. 成功：切換上鎖 / 解鎖，重畫第一、二行
    s_locked = !s_locked;
    Show_State();
    return false;
}

// 七段要顯示的數字：按住 P 時上鎖顯示密碼、解鎖顯示 0000；平常解鎖顯示輸入、上鎖顯示 0000
static int16_t Seg_Value(bool peek)
{
    if (s_locked) return peek ? (int16_t)s_password : 0;   // 上鎖：平常 0000，按住 P 偷看密碼
    return peek ? 0 : (int16_t)s_in.value;                 // 解鎖：平常顯示輸入，按住 P 為 0000
}

// 要執行這支程式：在 Keil 勾選本檔 Include in Target Build，並取消 main.c
// int App_Hw_Lock4_Module(void) {
int main(void)
{
    bool    msg_shown = false;                     // true = 第四行目前有錯誤訊息
    int16_t shown = -1;                            // 七段目前顯示的值 (-1 = 還沒畫)

    // 初始化：硬體 → 背景工作 → 初始畫面
    Board_Init();
    Board_EnableEngineMode();                      // 開啟背景 1ms：七段掃描、鍵盤取樣與防彈跳
    Show_State();

    while (1) {                                    // 0 延遲事件輪詢，不放任何延時
        uint8_t key = Keypad_Async_GetPressed();   // 一次按鍵只回報一次「按下」
        int16_t val;

        // 1. 處理按鍵事件
        if (key != KEYPAD_KEY_NONE) {
            // 錯誤訊息留到下一次按數字或 L 才清除 (P、8 不清，同示範影片)
            if (msg_shown && (key <= KEY_DIGIT_MAX || key == KEY_LOCK)) {
                LCD_Text_PrintLine(LINE_MESSAGE, LCD_ALIGN_LEFT, "");
                msg_shown = false;
            }

            if (key <= KEY_DIGIT_MAX) On_Digit(key);           // Key 1 ~ 6：數字
            else if (key == KEY_LOCK) msg_shown = On_Lock();   // Key 9：L (P 在下方查按住)
        }

        // 2. 更新七段：P 看的是「是否按住」，不是按下事件，所以每圈都查
        val = Seg_Value(Keypad_Async_IsDown(KEY_PEEK));
        if (val != shown) {                        // 值有變才寫顯存，避免每圈重複寫入
            Seg7_VRAM_SetNumber(val, true);        // true = 前面補 0
            shown = val;
        }
    }
}
