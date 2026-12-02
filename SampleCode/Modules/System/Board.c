#include "Board.h"   // 已含 BoardConfig.h：BOARD_HCLK_HZ、BOARD_ENGINE_TICK_HZ

// 系統時脈初始化 (取代 BSP SYS_Init)：外部 12MHz 晶振 → PLL 50MHz
// 周邊時脈由各模組自行設定：Timer0 → Timer0_Enable()、SPI3 → LCD_Init()、PWM4 → Buzzer_Init()、ADC → VR1
//
// ※ HIRC (內部 22MHz) 必須保持開啟：ADC / TMR0 / PWM 等周邊時脈來源重置預設為 HIRC，
//   切換時脈來源時「舊、新兩個時脈都必須在運作」才能完成切換。
//   實測 (2026-10-24)：先關 HIRC 再把 ADC 切到 HXT，ADC 停在 BUSY 永遠不完成轉換 (每筆等到逾時)。
void Board_InitClock(void) {
    SYS_UnlockReg();                                       // PWRCON / CLKSEL0 受寫入保護
    CLK_EnableXtalRC(CLK_PWRCON_XTL12M_EN_Msk);            // 1. 開啟外部 12MHz 晶振 (HXT)
    CLK_WaitClockReady(CLK_CLKSTATUS_XTL12M_STB_Msk);      //    等待穩定
    CLK_SetCoreClock(BOARD_HCLK_HZ);                       // 2. PLL 50MHz 作為 HCLK (內部已更新 SystemCoreClock / CyclesPerUs)
    SYS_LockReg();
}

// 啟動檔 STACK 段的頭尾 (armlink 自動產生的段落符號)
extern uint8_t Board_StackBase[]  __asm("STACK$$Base");
extern uint8_t Board_StackLimit[] __asm("STACK$$Limit");

// 堆疊不足時 LCD 上的修正步驟 (LCD_Text_PrintBasic 5x7：每行 21 字、8 行；0x800 與 BOARD_STACK_MIN_BYTES 一致)
static const char *const BOARD_STACK_FIX_TEXT[] = {
    "Stack too small!",
    "Keil -> Project ->",
    "Options for Target",
    "-> Asm page",
    "-> Misc Controls",
    "-> --pd \"Stack_Size",
    "   SETA 0x800\"",
    "-> Rebuild",
};

// 堆疊大小自我檢查：專案設定沒帶到 Stack_Size (例如換電腦重建專案) 就停在這裡，不讓程式帶著太小的堆疊跑
// 在其他模組初始化之前檢查 (只比較連結器給的兩個位址，不用堆疊)：堆疊太小時只初始化顯示錯誤要用的三個模組
static void Board_StackCheck(void) {
    if ((uint32_t)(Board_StackLimit - Board_StackBase) >= BOARD_STACK_MIN_BYTES) return;
    LED4_Init();
    RGB_Init();
    LCD_Init();
    LED4_AllOn();
    RGB_Set(RGB_COLOR_RED);
    for (uint8_t i = 0; i < sizeof(BOARD_STACK_FIX_TEXT) / sizeof(BOARD_STACK_FIX_TEXT[0]); i++) {
        LCD_Text_PrintBasic(i, BOARD_STACK_FIX_TEXT[i]);   // 精簡版：每支程式都會連結這段，不帶進整套文字繪圖
    }
    while (1) { }
}

void Board_Init(void) {
    Board_InitClock();  // 初始化系統時脈 (HXT → PLL 50MHz)
    Board_StackCheck(); // 堆疊不足 BOARD_STACK_MIN_BYTES 就停住 (LED 全亮 + RGB 紅燈 + LCD 顯示修正步驟)；排最前面：後面的初始化才不會在太小的堆疊上跑
    LED4_Init();        // 初始化 4 顆 LED
    Seg7_Init();        // 初始化七段顯示器
    Keypad_Init();      // 初始化矩陣鍵盤
    INT1_Init();        // 初始化 PB.15 獨立按鍵 (硬體防彈跳已開)
    Buzzer_Init();      // 初始化蜂鳴器
    RGB_Init();         // 初始化 RGB LED
    LCD_Init();         // 初始化 128x64 液晶顯示器 (SPI3)
    Utils_RandomInit(); // 亂數種子 (VR1 ADC 雜訊 + HIRC 時脈抖動，約 40ms)
}

void Board_Task_1ms(void) {
    Seg7_Task_1ms();   // 七段多工刷屏 (VRAM)
    Buzzer_Task_1ms(); // 蜂鳴器樂音與提示音倒數
    LED4_Task_1ms();   // LED 點陣動畫時序步進
    RGB_Task_1ms();    // RGB 燈效時序步進
    Keypad_Task_1ms(); // 鍵盤 1ms 取樣、各鍵獨立 5ms 軟體防彈跳與事件佇列
    INT1_Task_1ms();   // PB.15 按鍵 1ms 取樣、5ms 軟體防彈跳與事件佇列
    VR1_Task_1ms();    // VR1 旋鈕 1ms 取樣與濾波
    LCD_Task_1ms();    // LCD 背景刷新數幀 (LCD_Screen_SetFPS > 0 時，到幀觸發 PendSV 送出)
}

void Board_EnableEngineMode(void) {
    Timer0_Enable(BOARD_ENGINE_TICK_HZ, Board_Task_1ms);
}
