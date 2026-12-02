# NUC140 四位電子鎖 (Lock4)

115(1) 微處理機系統指定作業：在 Nu-LB-NUC140 開發板上完成四位電子鎖。
不使用新唐提供的鍵盤 (Scankey.c)、七段 (Seven_Segment.c)、LCD (LCD.c) 函式，改用我們自己重寫的模組。

## 功能

| 按鍵 | 解鎖 (初始) | 上鎖 |
|---|---|---|
| 1 ~ 6 | 輸入數字，最多 4 位 | 輸入數字 |
| P＝7 (按住) | 七段顯示 0000 | 七段顯示密碼 |
| L＝9 | 剛好 4 位：設為密碼並上鎖；不足 4 位：Bad password! | 密碼相同：解鎖；不同：Access denied! |

- LCD 第一行顯示 Lock / Unlock，第二行以 `*` 顯示已輸入位數，第四行顯示錯誤訊息
- 七段顯示器數字靠右、前面補 0

## 檔案

| 路徑 | 內容 |
|---|---|
| `SampleCode/Labs/Homework/App_Hw_Lock4_Module.c` | 電子鎖主程式 |
| `SampleCode/Modules/Input/Keypad.c`、`InputEvt.c` | 3x3 鍵盤：背景 1ms 掃描、5ms 防彈跳、事件佇列 (取代 Scankey.c) |
| `SampleCode/Modules/Display/Seg7.c` | 七段顯示器：顯存 + 背景 1ms 多工掃描 (取代 Seven_Segment.c) |
| `SampleCode/Modules/Display/LCD.c`、`LCD_Text.c` | LCD：顯存、只送有變動的區域、整行重畫 (取代 LCD.c) |
| `SampleCode/Modules/System/` | Board 初始化、Timer0 1ms 心跳、Utils 數字輸入欄 |
| `Library/` | 新唐 NUC100 系列 CMSIS 與 StdDriver (GPIO、SPI、時脈等底層驅動) |

## 編譯與燒錄

1. 用 Keil uVision 5 開啟 `SampleCode/KEIL/Lock4.uvproj`
2. Build (F7)，應為 0 Error(s), 0 Warning(s)
3. 透過 Nu-Link 燒錄 (Download, F8)
