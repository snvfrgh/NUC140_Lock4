#ifndef LCD_H
#define LCD_H

/******************************************************************************
 * @file     LCD.h
 * @brief    128x64 繪圖型液晶顯示器 (LCD) 驅動模組
 *
 * @details  【架構分層】三種畫法可以混用：
 *           1. 立即畫 (阻塞，主程式)：圖形、圖片、文字畫在背景層，一直留著，直到被蓋掉或清屏
 *           2. 物件 (建立後由背景刷新每幀重畫)：建立一次，之後移動、換圖、旋轉、捲動，疊在背景上
 *           3. 每幀掛鉤 (背景刷新每幀呼叫，PendSV)：畫的東西只留這一幀 (節奏遊戲的音符)
 *           怎麼畫 (墨色、底色、錨點、翻面、倍率、旋轉、字型) 由畫筆決定，設定一次一直有效
 *           送到螢幕的方式：沒開背景刷新 = 每次繪圖結束立刻送出 (灰階開著時改由子畫面節拍送)；開了 = 1ms 心跳數幀、PendSV 每幀送一次
 *           函式清單見下方「快速找功能」
 *
 *           章節：0. 公開常數與型別　1. 螢幕　2. 畫筆　3. 圖形　4. 圖片　5. 文字　6. 物件與清單
 *
 * @note     送到螢幕的時機看 LCD_Screen_SetFPS：0 (預設) = 每次繪圖結束立刻送出 (全屏約 1.5ms)；
 *           > 0 = 模組在背景每幀送一次 (建立第一個物件時自動開 LCD_FPS_AUTO)
 *
 * @note     怎麼讀這份標頭：每個函式上方的 @param 寫了可以填什麼 (可用的巨集全部列出)、
 *           填錯 (超出範圍 / NULL) 會怎樣，@return 寫回傳值的意思，@example 是可直接複製的例子；
 *           緊接在同一個說明下方、中間不空行的幾個函式共用那個說明 (例：Draw / Fill)
 *
 * @note     硬體規格 (實機驗證)：
 *           - 控制器：UC1601 系列指令 (0xEB 偏壓比、0x81 + 8-bit PM 對比度、0xA0 | LC3 掃描率 76 / 95 Hz)
 *           - 介面  ：SPI3 (PD8=SS0, PD9=CLK, PD11=MOSI0；9-bit, 12.5MHz)，由 LCD_Init() 配置
 *           - 背光  ：PD.14 輸出 0 = 超亮；1 = 暗 (硬體基本亮度，無法完全熄滅)
 *           - PB.9  ：實測對板載背光無作用，本模組不使用
 *           - 顯存  ：模組私有 128x8 Bytes (背景層)，可由 LCD_Screen_GetFrameBuffer() 唯讀取得
 *                     (index = x + page * 128，bit0 為該 Page 最上列)
 *           - Page  ：垂直每 8 像素為一組，全螢幕共 8 頁 (page 0 ~ 7)，第 y 列在 page = y / 8
 *
 * @note     座標系：x = 0 (最左) ~ 127 (最右)，y = 0 (最上) ~ 63 (最下)；座標可為負數或超出螢幕，自動裁切
 *
 * @warning  繪圖函式只能在主程式呼叫，勿放進中斷或 Timer0 回呼 (每幀掛鉤除外，見 LCD_Screen_SetDrawHook)；
 *           LCD_Screen_Set* 也只能在主程式呼叫 (在中斷裡送指令會插進背景刷新正在送的畫面)
 ******************************************************************************/

#include "NUC100Series.h"
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * 快速找功能
 *
 * 開始與刷新：
 *   LCD_Init                                       開機呼叫一次：清屏、背光最亮、螢幕與畫筆設定回預設
 *   LCD_Screen_Clear                               清掉立即畫的內容 (物件不受影響)
 *   LCD_Screen_SetFPS / LCD_Screen_GetFPS          背景自動刷新：每秒送幾次畫面 (建立物件時自動開)
 *   LCD_Screen_BeginUpdate / LCD_Screen_EndUpdate  一次改很多東西，改完才一起出現 (不會看到畫一半)
 *   LCD_Screen_IsUpdating                          是不是還在 BeginUpdate / EndUpdate 之間
 *   LCD_Task_1ms                                   1ms 心跳 (引擎模式自動呼叫，一般不用管)
 *
 * 螢幕硬體：
 *   LCD_Screen_SetBacklight / LCD_Screen_GetBacklight    背光 亮 / 暗 (無法全關)
 *   LCD_Screen_SetPower / LCD_Screen_GetPower            畫面顯示 開 / 關 (背光不變)
 *   LCD_Screen_SetContrast / LCD_Screen_GetContrast      對比度 (筆畫深淺)
 *   LCD_Screen_SetScanRate / LCD_Screen_GetScanRate      掃描率 76 / 95 Hz
 *   LCD_Screen_SetInvert / LCD_Screen_GetInvert          整個畫面黑白互換
 *   LCD_Screen_SetAllOn / LCD_Screen_GetAllOn            全部點亮 (檢查壞點)
 *   LCD_Screen_SetScrollLine / LCD_Screen_GetScrollLine  整個畫面上下捲動 (硬體做，只能垂直；物件整體位移用鏡頭 LCD_Camera_MoveTo)
 *
 * 灰階與整張畫面：
 *   LCD_Screen_SetGrey / LCD_Screen_GetGrey              開灰階，之後可以用 3 種灰色畫
 *   LCD_Screen_SetGreyPeriod / LCD_Screen_GetGreyPeriod  微調灰階節拍 (顏色閃爍時調)
 *   LCD_Screen_GetFrameBuffer                            讀整張畫面的顯存
 *   LCD_Screen_Present                                   自己準備好整張畫面，一次換上去
 *   LCD_Screen_SetDrawHook                               每幀呼叫你的函式，畫的東西只留一幀 (大量移動的點、音符)
 *
 * 畫筆 (之後畫的東西都照這個設定)：
 *   LCD_Pen_SetInk / LCD_Pen_GetInk          墨色：黑、白 (擦掉)、反白、灰
 *   LCD_Pen_SetPaper / LCD_Pen_GetPaper      底色：字和圖片的空白處塗什麼 (透明 = 不塗)
 *   LCD_Pen_SetAnchor / LCD_Pen_GetAnchor    (x, y) 指方框的哪一點 (置中、靠右下…)
 *   LCD_Pen_SetFlip / LCD_Pen_GetFlip        左右 / 上下翻面 (角色轉身)
 *   LCD_Pen_SetScale / LCD_Pen_GetScale      放大幾倍
 *   LCD_Pen_SetRotate / LCD_Pen_GetRotate    旋轉幾度
 *   LCD_Pen_SetPattern / LCD_Pen_GetPattern  只畫一半 / 四分之一的點 (陰影、半透明)
 *   LCD_Pen_SetFont / LCD_Pen_GetFont        字型 8x16 / 5x7 / 3x5
 *   LCD_Pen_Reset                            畫筆全部回預設
 *   LCD_AnchorToTopLeft                      錨點座標換算成左上角 (自己畫框時用)
 *
 * 點、線與形狀 (立即畫，畫了一直留著)：
 *   LCD_Pixel_Draw                           畫一個點
 *   LCD_Pixel_Get                            讀一個點是黑還是白
 *   LCD_Line_Draw                            兩點連一條線
 *   LCD_Line_DrawAngle                       從一點往某個角度畫一段長度 (時鐘指針)
 *   LCD_Rect_Draw / LCD_Rect_Fill            矩形 空心 / 實心
 *   LCD_RoundRect_Draw / LCD_RoundRect_Fill  圓角矩形 (按鈕)
 *   LCD_Circle_Draw / LCD_Circle_Fill        圓
 *   LCD_Ellipse_Draw / LCD_Ellipse_Fill      橢圓
 *   LCD_Arc_Draw / LCD_Arc_Fill              圓弧 / 扇形 (小精靈、圓餅圖)
 *   LCD_Spiral_Draw                          螺旋線
 *   LCD_Rose_Draw                            玫瑰線 (花瓣)
 *   LCD_Triangle_Draw / LCD_Triangle_Fill    三角形
 *   LCD_Polygon_Draw / LCD_Polygon_Fill      任意多邊形 (給頂點陣列)
 *   LCD_Polyline_Draw                        折線，不封口 (曲線圖、波形)
 *   LCD_NGon_Draw / LCD_NGon_Fill            正 N 邊形
 *   LCD_Star_Draw / LCD_Star_Fill            星形
 *   LCD_Heart_Draw / LCD_Heart_Fill          愛心
 *   LCD_Image_Draw                           畫一張圖 (可翻面、放大、旋轉)
 *
 * 文字 (立即畫)：
 *   LCD_Text_PrintLine / LCD_Text_PrintfLine  印在第幾行，靠左 / 置中 / 靠右，整行重畫不留殘影
 *   LCD_Text_PrintXY / LCD_Text_PrintfXY      印在任意 (x, y)
 *   LCD_Text_PrintAt / LCD_Text_PrintfAt      印在任意 (x, y)，這一次指定錨點 (置中一行字，不用改畫筆再改回來)
 *   LCD_Text_PrintLR / LCD_Text_PrintfLR      一行分左右兩段 (左邊名稱、右邊數值)
 *   LCD_Text_PrintBasic                       最簡單的印一行 (5x7、不看畫筆)
 *   LCD_Text_PrintLineMarquee                 字太長時那一行用跑馬燈印 (位置由 MarqueePos 算)
 *   LCD_Text_MarqueePos                       跑馬燈現在該從第幾個字開始
 *   LCD_Text_MarqueeCopy                      取出跑馬燈的一段，自己決定畫在哪
 *   LCD_Text_GetLineCount                     目前字型一個畫面有幾行
 *   LCD_Text_GetLineChars                     目前字型一行幾個字
 *   LCD_Text_GetSize                          量一串字的寬高 (不畫，回傳 .w / .h)
 *
 * 物件建立與刪除 (建立一次，之後移動、換圖，背景自動重畫)：
 *   LCD_Obj_NewImage                                 圖片物件 (角色、圖示)
 *   LCD_Obj_NewAnim                                  動畫物件 (一組圖輪流換)
 *   LCD_Obj_NewText                                  文字物件 (分數、標籤)
 *   LCD_Obj_NewRect / LCD_Obj_NewRectFill            矩形物件 (擋板、牆)
 *   LCD_Obj_NewRoundRect / LCD_Obj_NewRoundRectFill  圓角矩形物件
 *   LCD_Obj_NewCircle / LCD_Obj_NewCircleFill        圓物件 (球)
 *   LCD_Obj_NewEllipse / LCD_Obj_NewEllipseFill      橢圓物件
 *   LCD_Obj_NewArc / LCD_Obj_NewArcFill              圓弧 / 扇形物件 (小精靈)
 *   LCD_Obj_NewLine                                  線物件
 *   LCD_Obj_NewTriangle / LCD_Obj_NewTriangleFill    三角形物件 (飛船)
 *   LCD_Obj_NewPolygon / LCD_Obj_NewPolygonFill      多邊形物件
 *   LCD_Obj_NewPolyline                              折線物件
 *   LCD_Obj_NewNGon / LCD_Obj_NewNGonFill            正 N 邊形物件 (寶石)
 *   LCD_Obj_NewStar / LCD_Obj_NewStarFill            星形物件 (金幣)
 *   LCD_Obj_NewHeart / LCD_Obj_NewHeartFill          愛心物件 (生命)
 *   LCD_Obj_NewSpiral                                螺旋物件
 *   LCD_Obj_NewRose                                  玫瑰線物件
 *   LCD_Obj_Copy                                     複製一個物件 (子彈、敵人)
 *   LCD_Obj_Delete                                   刪掉物件 (連子物件)
 *
 * 物件換圖、換字與外觀：
 *   LCD_Obj_SetImage                                        換一張圖
 *   LCD_Obj_SetAnim                                         換一組動畫 (走路換成跳躍)
 *   LCD_Obj_SetFrame / LCD_Obj_MoveFrame                    動畫跳到第幾張 / 往後或往前換幾張 (到頭繞回；要停住見 6.1 前「碰到邊界」)
 *   LCD_Obj_GetFrame                                        動畫現在第幾張
 *   LCD_Obj_SetText / LCD_Obj_SetTextf                      改文字 (更新分數)
 *   LCD_Obj_SetPoints                                       改多邊形 / 折線的頂點
 *   LCD_Obj_SetInk / LCD_Obj_SetPaper                       物件自己的墨色 / 底色 (被打中反白)
 *   LCD_Obj_SetFlip / LCD_Obj_SetScale / LCD_Obj_SetRotate  物件翻面 / 放大 / 旋轉
 *   LCD_Obj_SetFont / LCD_Obj_SetPattern                    物件的字型 / 網點 (半透明的鬼)
 *   LCD_Obj_SetAnchor                                       物件的錨點 (位置不變，圖片 / 文字 / 矩形重新擺在位置周圍)
 *
 * 物件移動、顯示與圖層：
 *   LCD_Obj_MoveTo / LCD_Obj_MoveBy  移到 (x, y) / 從現在位置移動 (dx, dy)
 *   LCD_Obj_SetWrapArea              走出範圍一邊就從對邊回來 (走出右邊從左邊進來)
 *   LCD_Obj_KeepInside               關在範圍裡：碰邊推回，回傳碰到哪一邊 (球反彈)
 *   LCD_Obj_Show / LCD_Obj_Hide      顯示 / 暫時藏起 (閃爍、無敵時間)
 *   LCD_Obj_SetParent                掛到另一個物件底下，跟著一起動 (角色頭上的名字)
 *   LCD_Obj_SetLayer                 誰蓋在誰上面
 *
 * 鏡頭 (整個世界一起位移，橫向捲軸、畫面跟著角色、畫面晃動，見 6.12)：
 *   LCD_Camera_MoveTo / LCD_Camera_MoveBy  鏡頭移到 / 移動 (物件在畫面上反方向移動，物件自己的位置不變)
 *   LCD_Camera_GetPosition                 鏡頭現在在哪 (畫面左上角是世界的哪一點)
 *   LCD_Camera_SetBounds                   地圖範圍：鏡頭到地圖邊就停住
 *   LCD_Obj_SetFixed / LCD_Obj_IsFixed     固定在畫面上，不跟鏡頭 (分數、血條)
 *   畫面看到的範圍：LCD_VIEW 填在 (x, y, w, h) 的位置 (子彈飛出畫面：LCD_Obj_IsOutside(bullet, LCD_VIEW))
 *
 * 碰撞與範圍判斷：
 *   LCD_Obj_Overlaps                      兩個物件有沒有撞到 (看碰撞箱，快)
 *   LCD_Obj_PixelOverlaps                 兩個物件畫出來的點有沒有重疊 (精準)
 *   LCD_Obj_IsInside / LCD_Obj_IsOutside  整個在範圍裡 / 整個在範圍外 (子彈飛出螢幕就刪)
 *   LCD_Obj_SetHitbox                     碰撞範圍設得比圖小 (只算身體)
 *   LCD_Obj_GetHitbox                     碰撞範圍現在在螢幕哪裡
 *   LCD_Obj_GetHitboxConfig               讀回 SetHitbox 設的值
 *   LCD_Obj_GetRect                       物件在螢幕上佔的矩形 (左上角 + 寬高)
 *
 * 進度條與外框：
 *   LCD_Obj_SetFill / LCD_Obj_GetFill          只顯示一部分 (血條、進度條、冷卻圈)
 *   LCD_Obj_SetFillMode / LCD_Obj_GetFillMode  從哪邊長 (往右、往上、從中心、順時針…)
 *   LCD_Obj_SetBorder / LCD_Obj_GetBorder      加圓角外框 (對話框、按鈕)
 *
 * 方框與捲動 (物件只露出一塊，內容在裡面捲)：
 *   LCD_Obj_SetSize          只露出一塊方框大小 (長圖、捲動背景的視窗)
 *   LCD_Obj_Scroll           捲動方框裡的內容，回傳碰到哪一邊
 *   LCD_Obj_ScrollTo         捲到內容的指定位置
 *   LCD_Obj_SetEdge          捲到內容邊緣時：停住 / 不限 / 首尾相接 (無限背景)
 *   LCD_Obj_SetContentAlign  內容比方框小時貼哪裡 (小圖放在方框正中)
 *   LCD_Obj_GetScroll        現在捲到哪
 *   LCD_Obj_GetView          讀回方框設定
 *
 * 物件狀態查詢：
 *   LCD_Obj_GetPosition   物件現在在哪 (LCD_Obj_GetPosition(man).x > 100)
 *   LCD_Obj_IsVisible     有沒有顯示 (Show / Hide)
 *   LCD_Obj_GetParent     父物件是誰
 *   LCD_Obj_GetLayer      在第幾層
 *   LCD_Obj_GetType       是哪種物件
 *   LCD_Obj_GetStyle      讀回物件的畫筆設定
 *   LCD_Obj_GetImage      現在顯示哪張圖
 *   LCD_Obj_GetAnimation  用的是哪一組動畫圖片
 *   LCD_Obj_GetText       現在的文字
 *   LCD_Obj_GetShape      形狀的建立參數 (半徑、寬高、多邊形頂點…)
 *
 * 清單 (會自己捲動的文字框，紀錄、選單、圈數表)：
 *   LCD_Obj_NewList                 建立清單
 *   LCD_List_SetOrder               最新的放哪：往下排 / 固定在最下面 (11.2 圈數) / 在最上面
 *   LCD_List_Push / LCD_List_Pushf  加一筆最新的；\t 分欄 ("Lap%d\t%02d.%02d" 左右兩段)
 *   LCD_List_PushImage              加一行圖片
 *   LCD_List_Insert                 插在第幾行前面
 *   LCD_List_SetLine                改第幾行的字
 *   LCD_List_SetLineInk             改第幾行的顏色 (標出最快的一圈)
 *   LCD_List_Remove                 刪第幾行
 *   LCD_List_Pop / LCD_List_PopTop  刪最後一行 (堆疊) / 刪最上面一行 (佇列)
 *   LCD_List_Clear                  全部清空
 *   LCD_List_GetCount               現在幾行
 *   LCD_List_GetText                讀第幾行的字
 *   LCD_List_GetLine                讀第幾行的完整資料 (字、圖、畫筆)
 *
 * 清單捲動與選取 (選單)：
 *   LCD_List_SetSelect / LCD_List_MoveSelect  選中第幾行 / 上下移 (到頭繞回；要停住見 6.11「選擇到頭停住」)
 *   LCD_List_GetSelect                        選中第幾行
 *   LCD_List_ScrollLines                      一次捲幾行 (到頭停住，要繞回見 6.11「捲動到頭繞回」；翻頁傳 ±4)
 *   LCD_List_EnsureLineVisible                捲到剛好看得到某一行
 *   LCD_List_GetFirstVisible                  最上面看到的是第幾行
 *   LCD_List_SetFollow / LCD_List_GetFollow   加新行時自動捲到最新的那一端 (紀錄開著、選單關掉)
 * ============================================================================
 */

/* ============================================================================
 * 0. 公開常數與型別
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 0.1 螢幕尺寸與文字限制
 * ---------------------------------------------------------------------------
 */
/* --- 螢幕尺寸 --- */
#define LCD_WIDTH            128  // 水平像素 (0 ~ 127)
#define LCD_HEIGHT           64   // 垂直像素 (0 ~ 63)
#define LCD_CENTER_X         (LCD_WIDTH / 2)   // 螢幕中心 x (64)，搭配 LCD_ANCHOR_MC 置中
#define LCD_CENTER_Y         (LCD_HEIGHT / 2)  // 螢幕中心 y (32)
#define LCD_FRAMEBUFFER_SIZE (LCD_WIDTH * LCD_HEIGHT / 8)  // 顯存位元組數 (1024)
#define LCD_SCREEN           0, 0, LCD_WIDTH, LCD_HEIGHT   // 整個螢幕：填在 (x, y, w, h) 參數的位置
                                                          // 例：LCD_Obj_KeepInside(ball, LCD_SCREEN);
                                                          // 用了鏡頭時這是世界的 (0, 0) 那一塊，畫面看到的是 LCD_VIEW
#define LCD_VIEW             LCD_Camera_GetPosition().x, LCD_Camera_GetPosition().y, LCD_WIDTH, LCD_HEIGHT
                                                          // 鏡頭現在看到的那一塊 (世界座標，見 6.12)；鏡頭沒動時 = LCD_SCREEN
                                                          // 例：if (LCD_Obj_IsOutside(bullet, LCD_VIEW)) LCD_Obj_Delete(bullet);

/* --- 文字長度上限：超過的部分截斷 --- */
#define LCD_PRINTF_MAX_CHARS 31   // Printf 系列格式化結果最多幾字 (LCD_Text_PrintfLine / PrintfXY / PrintfLR)
#define LCD_MARQUEE_HOLD_MS  2000 // 跑馬燈：每一輪開頭停在第一個字多久 (2026-11-21 由 1200 放慢)
#define LCD_MARQUEE_STEP_MS  500  // 跑馬燈：每隔多久往左捲一個字 (2026-11-21 由 300 放慢：液晶反應慢，太快看不清楚)
#define LCD_MARQUEE_GAP      3    // 跑馬燈：字串結尾和下一輪開頭之間空幾格
#define LCD_TEXT_MAX_CHARS   255  // LCD_Text_PrintXY 一次最多畫幾字 (超出螢幕的部分本來就裁切)

/* ---------------------------------------------------------------------------
 * 0.2 對比度與掃描率
 * ---------------------------------------------------------------------------
 */
/* --- 對比度 (PM, 8-bit)：LCD_Screen_SetContrast 的參數 --- */
#define LCD_CONTRAST_MIN     0x00 // 下限 (幾乎看不到)
#define LCD_CONTRAST_MAX     0xFF // 上限 (整片偏黑)
#define LCD_CONTRAST_DEFAULT 0xA0 // 官方 BSP init_LCD() 預設值 (160)

/* --- 掃描率 (控制器自己掃描玻璃的速度，不是程式畫幾張)：LCD_Screen_SetScanRate 的參數 --- */
typedef enum {
    LCD_SCAN_RATE_76 = 0,   // 76 Hz，控制器開機預設 (實測一次掃描約 13.07ms；假彩色程式的週期都對準它)
    LCD_SCAN_RATE_95 = 1    // 95 Hz (一次掃描約 10.5ms)
} LCD_ScanRate;

/* ---------------------------------------------------------------------------
 * 0.3 錨點、對齊與幾何型別
 * ---------------------------------------------------------------------------
 */
/* --- 錨點：LCD_Pen_SetAnchor 的參數，指定 (x, y) 是方框上的哪一點 (同 TFT_eSPI datum、LVGL align 的 9 點)
 *         左      中      右
 *     上  TL ---- TC ---- TR
 *     中  ML      MC      MR
 *     下  BL ---- BC ---- BR
 *     左 / 上 = 方框的第一個像素；右 / 下 = 方框外緣那條線；中 = 外緣的一半 (奇數寬高時中心偏左上，7 / 2 = 3)
 *     所以貼齊螢幕：左上 (0, 0, TL)、正中 (LCD_CENTER_X, LCD_CENTER_Y, MC)、右下 (LCD_WIDTH, LCD_HEIGHT, BR)
 *     無效的 anchor (> 8)：LCD_Pen_SetAnchor / LCD_Obj_SetAnchor / LCD_AnchorToTopLeft 都不動作 --- */
typedef enum {
    LCD_ANCHOR_TL = 0,       // 左上 (Top-Left)：(x, y) = 方框左上角
    LCD_ANCHOR_TC,           // 中上：(x, y) = 上緣中點
    LCD_ANCHOR_TR,           // 右上：(x, y) = 右上角 (x 是右外緣，貼齊螢幕右邊填 LCD_WIDTH)
    LCD_ANCHOR_ML,           // 左中：(x, y) = 左緣中點
    LCD_ANCHOR_MC,           // 正中心：(x, y) = 方框中心 (球心、置中標題)
    LCD_ANCHOR_MR,           // 右中：(x, y) = 右緣中點
    LCD_ANCHOR_BL,           // 左下：(x, y) = 左下角 (y 是下外緣，貼齊螢幕下邊填 LCD_HEIGHT)
    LCD_ANCHOR_BC,           // 中下：(x, y) = 下緣中點
    LCD_ANCHOR_BR            // 右下：(x, y) = 右下角
} LCD_Anchor;

/* --- 行文字對齊：LCD_Text_PrintLine / LCD_Text_PrintfLine 的 align 參數 (其他值不動作) --- */
typedef enum {
    LCD_ALIGN_LEFT = 0,      // 靠左：第一個字從 x = 0 開始
    LCD_ALIGN_CENTER,        // 置中：以像素計算，剩餘空間為奇數時偏左 1 像素
    LCD_ALIGN_RIGHT          // 靠右：最後一個字貼齊右邊 (8x16 筆畫離邊 1 像素，見 5. 文字的字串方框說明)
} LCD_Align;

/* --- 矩形 (x, y 為左上角；w, h 為寬高)：LCD_Obj_GetRect / GetHitbox 的回傳值 --- */
typedef struct {
    int16_t x, y, w, h;
} LCD_Rect;

/* --- 點：LCD_Polygon_Draw / Fill 的頂點陣列；LCD_Obj_GetPosition / GetScroll 的回傳值 ---
 * 例：static const LCD_Point ARROW[] = { {64, 8}, {84, 28}, {44, 28} }; */
typedef struct {
    int16_t x, y;
} LCD_Point;

/* --- 寬高：LCD_Text_GetSize 的回傳值 --- */
typedef struct {
    int16_t w, h;
} LCD_Size;

/* ---------------------------------------------------------------------------
 * 0.4 圖像變換
 * ---------------------------------------------------------------------------
 */
/* --- 圖片翻面：LCD_Pen_SetFlip / LCD_Obj_SetFlip 的參數 --- */
#define LCD_FLIP_NONE        0x00 // 不翻轉
#define LCD_FLIP_H           0x01 // 左右翻轉 (角色轉身)
#define LCD_FLIP_V           0x02 // 上下翻轉
#define LCD_FLIP_HV          (LCD_FLIP_H | LCD_FLIP_V) // 左右 + 上下 (等同旋轉 180 度)

/* ---------------------------------------------------------------------------
 * 0.5 背景刷新、灰階與每幀掛鉤 (見 1.4、1.5、1.7)
 * ---------------------------------------------------------------------------
 */
#define LCD_FPS_MAX          60   // LCD_Screen_SetFPS 上限 (一幀至少 16ms)
#define LCD_FPS_AUTO         30   // 背景刷新沒開時，建立第一個物件自動開的幀率
                                  // (每次建立物件時幀率是 0 就自動開，含自己 SetFPS(0) 之後；物件刪光、也沒有掛鉤時關回 0，
                                  //  自己呼叫過 LCD_Screen_SetFPS 就不會自動關)

#define LCD_GREY_SUBFRAMES       4        // 一輪幾張子畫面 (灰階 k = 其中 k 張黑)
#define LCD_GREY_PERIOD_DEFAULT  130650u  // 子畫面週期 (0.1us 單位) = 13065.0us，約等於 LCD 掃描週期
#define LCD_GREY_PERIOD_MIN      50000u   // 5ms
#define LCD_GREY_PERIOD_MAX      300000u  // 30ms
#define LCD_GREY_CONTRAST        176      // 開灰階時套用的對比度 (167 ~ 215 才有色，176 最容易分出三階)

typedef void (*LCD_DrawHook)(void);   // 每幀掛鉤：無參數、無回傳

/* ---------------------------------------------------------------------------
 * 0.6 墨色與網點 (見 2.1、2.4、6.5)
 * ---------------------------------------------------------------------------
 */
/* --- 墨色 / 底色 --- */
typedef enum {
    LCD_INK_WHITE  = 0,      // 畫白點 = 擦掉
    LCD_INK_BLACK  = 1,      // 畫黑點 (預設)
    LCD_INK_INVERT = 2,      // 黑白互換：同一處畫兩次就還原 (選單反白、閃爍游標)；灰階 k 變 4 - k
    LCD_PAPER_NONE = 3,      // 只給底色用 (透明：字或圖片的空白處不動)；當墨色時無效
    LCD_INK_GREY1  = 4,      // 灰階 (要先 LCD_Screen_SetGrey(true)，沒開時當黑色)：最淡，對比度 176 時看起來淡黃 / 淡綠
    LCD_INK_GREY2  = 5,      // 中間，對比度 176 時看起來橄欖 / 綠
    LCD_INK_GREY3  = 6       // 最深 (比黑淡)，對比度 176 時看起來藍
} LCD_Ink;

/* --- 網點：只寫網點上的點 (淡出、陰影、半透明)；網點對齊螢幕座標，圖形移動時網點不跟著動 --- */
typedef enum {
    LCD_PATTERN_SOLID   = 0,   // 全部的點 (預設)
    LCD_PATTERN_HALF    = 1,   // 棋盤格：(x + y) 為偶數的點 (1/2)
    LCD_PATTERN_QUARTER = 2    // x、y 都是偶數的點 (1/4)
} LCD_Pattern;

/* ---------------------------------------------------------------------------
 * 0.7 圖形參數上限 (見 3.4 ~ 3.6)
 * ---------------------------------------------------------------------------
 */
#define LCD_ROSE_R_MAX    (2 * LCD_WIDTH)          // 玫瑰線最大花瓣長度 (256，已遠大於螢幕)
#define LCD_ROSE_K_MAX    9                        // m、n 上限 (n 越大曲線越長)
#define LCD_POLYGON_MAX   12    // 多邊形最多幾個頂點 (每個頂點畫的時候約佔 26 bytes 堆疊)
#define LCD_NGON_MIN      3                        // 正多邊形最少邊數 (最多 LCD_POLYGON_MAX)
#define LCD_STAR_MIN      2                        // 星形最少幾個尖角
#define LCD_STAR_MAX      (LCD_POLYGON_MAX / 2)    // 最多幾個尖角 (6)
#define LCD_HEART_R_MAX   (2 * LCD_WIDTH)          // 心形最大半寬 (256，已遠大於螢幕)

/* ---------------------------------------------------------------------------
 * 0.8 圖片與內建圖示 (見 4、6.2)
 * ---------------------------------------------------------------------------
 */
/* --- 圖片：把轉檔輸出的陣列和它的寬高綁在一起，之後只傳 &名稱
 * 陣列格式同 BSP bmp2asm / Tools/Bmp2C：data[col + page * w]，bit0 為該 Page 最上列，共 w * ceil(h / 8) bytes
 * 用法：
 *     static const uint8_t ball_data[7] = { 0x1C, 0x3E, 0x7F, 0x7F, 0x7F, 0x3E, 0x1C };   // 轉檔輸出，不改
 *     static const LCD_Image BALL = LCD_IMAGE(7, 7, ball_data);                           // 多寫這一行
 *     static const LCD_Image LOGO = LCD_IMAGE(LCD_WIDTH, LCD_HEIGHT, BMP_Logo);           // 全螢幕圖也一樣
 * 執行時才決定寬高的圖 (例如測試) 可直接寫 LCD_Image img = { w, h, data }; 但沒有大小檢查 --- */
typedef struct {
    int16_t w, h;                // 寬、高 (像素)
    const uint8_t *data;         // 點陣資料
} LCD_Image;

#define LCD_IMAGE_BYTES(w, h)   ((w) * (((h) + 7) / 8))   // w x h 圖片需要的位元組數
/* 編譯時檢查：arr 的大小必須剛好是 LCD_IMAGE_BYTES(w, h)，寫錯直接編譯失敗 (錯誤訊息含 lcd_image_size_mismatch)
 * 同一個 Page 內的高度無法分辨 (7x7 與 7x8 都是 7 bytes)，寬寫錯與跨 Page 的高度寫錯都抓得到
 * w、h 必須是常數，arr 必須是陣列本身 (不可傳指標，指標量不到大小) */
#define LCD_IMAGE(w, h, arr)                                                                     \
    { (w), (h), (arr) + 0 * sizeof(struct {                                                      \
        int lcd_image_size_mismatch : (sizeof(arr) == LCD_IMAGE_BYTES(w, h)) ? 1 : -1; }) }

#include "LCD_Icons.h"   // 內建 32x32 圖示 (LCD_ICON_* 為 LCD_Image，用到上方型別所以放這裡)

/* ---------------------------------------------------------------------------
 * 0.9 字型 (見 5.1)
 * ---------------------------------------------------------------------------
 */
/* --- 字型：一整排字形圖片的描述 (字形格式同 LCD_Image：每字 LCD_IMAGE_BYTES(w, h) bytes，依字元碼排)
 * 內建：LCD_FONT_8X16 (預設，每行 16 字、4 行)、LCD_FONT_5X7 (每行 21 字、8 行)、
 *       LCD_FONT_3X5 (每行 32 字、10 行；小寫畫成大寫)；只含 ASCII 可見字元 (5x7 另有 0x7F 一個符號)
 * 加新字型 = 新增一個標頭檔，模組不用改：
 *     static const uint8_t big_digits[10 * LCD_IMAGE_BYTES(12, 24)] = { 轉檔輸出 };   // '0' ~ '9'
 *     static const LCD_Font BIG_DIGITS = LCD_FONT('0', '9', 12, 24, 14, 24, big_digits);
 *     LCD_Pen_SetFont(&BIG_DIGITS);
 * 字串方框 (錨點、置中、底色範圍)：寬 = (字數 - 1) x 步距 + 字寬、高 = 字高，都再乘倍率
 *     8x16：字寬 = 步距 = 8 → 寬 = 字數 x 8、高 16
 *     5x7 ：字寬 5、步距 6 → 寬 = 字數 x 6 - 1、高 7 (最後的字距欄與行底空白列不算，靠右 / 靠下時筆畫貼邊)
 *     3x5 ：字寬 3、步距 4 → 寬 = 字數 x 4 - 1、高 5 (行高 6) --- */
typedef struct {
    uint8_t first, last;         // 涵蓋的字元碼；表外字元 (含中文) 畫成空白 (只塗底色)：字串照 byte 算，UTF-8 中文一字 3 byte = 3 格空白
    uint8_t w, h;                // 字形寬高 (像素)
    uint8_t advance;             // 每字步距 (字寬 + 字距)
    uint8_t line_h;              // 行高 (行文字一行幾像素；>= h)
    const uint8_t *data;         // 字形資料
} LCD_Font;

/* 編譯時檢查：arr 的大小必須剛好是 (last - first + 1) 個字形，寫錯直接編譯失敗 (錯誤訊息含 lcd_font_size_mismatch) */
#define LCD_FONT(first, last, w, h, advance, line_h, arr)                                       \
    { (first), (last), (w), (h), (advance), (line_h), (arr) + 0 * sizeof(struct {                 \
        int lcd_font_size_mismatch : (sizeof(arr) == ((last) - (first) + 1) * LCD_IMAGE_BYTES(w, h)) ? 1 : -1; }) }

extern const LCD_Font LCD_FONT_8X16;   // 8x16 (預設)
extern const LCD_Font LCD_FONT_5X7;    // 5x7 精簡字
extern const LCD_Font LCD_FONT_3X5;    // 3x5 小字 (每行 32 字、10 行；小寫畫成大寫；適合一個畫面塞很多數字 / 標籤)

/* ---------------------------------------------------------------------------
 * 0.10 物件 (見 6)
 * ---------------------------------------------------------------------------
 */
/* --- 數量與 handle --- */
#define LCD_OBJ_MAX          32   // 物件表格數 (每格 64 bytes，全部 2KB RAM；沒用物件的程式不佔)

typedef struct LCD_Obj LCD_Obj;   // 物件 handle (內容不公開，只用 LCD_Obj_* 操作)

/* --- 物件設定讀回：LCD_Obj_GetType / GetStyle / GetShape 的輸出 (見 6.1) --- */
typedef enum {
    LCD_OBJ_KIND_INVALID = 0,
    LCD_OBJ_KIND_IMAGE,
    LCD_OBJ_KIND_RECT,
    LCD_OBJ_KIND_CIRCLE,
    LCD_OBJ_KIND_ELLIPSE,
    LCD_OBJ_KIND_TRIANGLE,
    LCD_OBJ_KIND_TEXT,
    LCD_OBJ_KIND_LIST,
    LCD_OBJ_KIND_ROUNDRECT,
    LCD_OBJ_KIND_LINE,
    LCD_OBJ_KIND_ARC,
    LCD_OBJ_KIND_SPIRAL,
    LCD_OBJ_KIND_NGON,
    LCD_OBJ_KIND_STAR,
    LCD_OBJ_KIND_HEART,
    LCD_OBJ_KIND_POLYGON,
    LCD_OBJ_KIND_POLYLINE,
    LCD_OBJ_KIND_ROSE
} LCD_ObjKind;

typedef struct {
    LCD_Ink ink, paper;
    LCD_Anchor anchor;
    uint8_t flip, scale;
    int16_t rotate;
    const LCD_Font *font;
    LCD_Pattern pattern;
} LCD_ObjStyle;

typedef struct {
    LCD_ObjKind kind;
    bool filled;
    union {
        struct { int16_t w, h; } rect;
        struct { int16_t r; } circle;
        struct { int16_t rx, ry; } ellipse;
        struct { int16_t dx1, dy1, dx2, dy2; } triangle;
        struct { int16_t w, h, r; } roundrect;
        struct { int16_t dx, dy; } line;
        struct { int16_t r, start, end; } arc;
        struct { int16_t spacing, turns; } spiral;
        struct { int16_t r, m, n; } rose;
        struct { int16_t r, sides; } ngon;
        struct { int16_t r, r_inner, points; } star;
        struct { int16_t r; } heart;
        struct { const LCD_Point *pts; uint8_t n; } poly;   // 多邊形 / 折線：頂點陣列 (你給的那一份，不複製) 與點數
    } params;
} LCD_ObjShape;

/* --- 動畫圖片組：一組圖片做成一個圖片物件，換第幾張由程式決定，配 EVERY_MS 定時換 (見 6.2) --- */
typedef struct LCD_Frames LCD_Frames;
struct LCD_Frames {
    const LCD_Image *frames;     // 每一張 (LCD_Image 陣列)
    uint8_t          count;      // 幾張 (1 ~ 255)
};

/* 編譯時檢查：arr 必須是 LCD_Image 陣列本身、1 ~ 255 張；張數由 sizeof 自動算，不用自己數
 * (傳指標會算出 0 張，編譯失敗；錯誤訊息含 lcd_frames_not_image_array / lcd_frames_count_out_of_range) */
#define LCD_FRAMES(arr)                                                                              \
    { (arr) + 0 * sizeof(struct {                                                                    \
          int lcd_frames_not_image_array : (sizeof((arr)[0]) == sizeof(LCD_Image)) ? 1 : -1;         \
          int lcd_frames_count_out_of_range : (sizeof(arr) / sizeof((arr)[0]) - 1u < 255u) ? 1 : -1; }),  \
      (uint8_t)(sizeof(arr) / sizeof((arr)[0])) }

/* --- 文字池：文字物件的 RAM 字串放這裡 (見 6.4) --- */
#define LCD_TEXT_POOL_SLOTS  16   // 文字池格數：同時存在幾個「RAM 字串」文字物件 (不夠時改這裡)
#define LCD_TEXT_POOL_CHARS  24   // 文字池每格最多幾字 (5x7 一整行 21 字)

/* --- 碰撞箱讀回：LCD_Obj_GetHitboxConfig 的輸出 (見 6.6) --- */
typedef struct {
    bool custom;
    int8_t dx, dy;
    uint8_t w, h;
} LCD_HitboxConfig;

/* --- 顯示比例與外框 (見 6.7) --- */
typedef enum {
    LCD_FILL_RIGHT = 0,   // 從左邊往右長 (寬的物件預設)
    LCD_FILL_LEFT,        // 從右邊往左長
    LCD_FILL_UP,          // 從下面往上長 (高的物件預設)
    LCD_FILL_DOWN,        // 從上面往下長
    LCD_FILL_RADIAL,      // 從矩形中心往外長成圓 (滿格 = 圓蓋到四個角)
    LCD_FILL_CW,          // 從 12 點鐘順時針掃 (像時鐘指針；360 度 x 比例，度數無條件捨去)
    LCD_FILL_CCW,         // 從 12 點鐘逆時針掃
    LCD_FILL_PATH         // 沿著畫的路徑長 (從起點畫到總長 x 比例：見 LCD_Obj_SetFillMode)；圓、橢圓、圓角矩形、心形、實心圖形從路徑起點掃；圖片、文字、清單與有方框的非路徑物件同 LCD_FILL_CW
} LCD_FillMode;

#define LCD_FILL_AUTO       ((LCD_FillMode)0xFFu) // 查詢時表示依物件寬高自動決定方向
#define LCD_FILL_RATIO_MAX  0xFFFFu               // LCD_Obj_GetFill 的滿格比例
#define LCD_BORDER_NONE      (-1)   // 沒有外框 (LCD_Obj_SetBorder / GetBorder 用)

/* --- 方框與捲動 (見 6.8) --- */
typedef enum {
    LCD_EDGE_CLAMP = 0,   // 捲到內容邊緣就停 (預設)：方框裡永遠是內容 (內容比方框小時照 LCD_Obj_SetContentAlign 擺，其餘空白)
    LCD_EDGE_FREE,        // 不限制：內容可以整個捲出方框
    LCD_EDGE_WRAP         // 循環：內容首尾相接，捲出去的從另一邊回來；方框比內容大時內容重複貼滿 (會看到好幾份)
                          // 物件本身要走出螢幕再從對邊進來用 LCD_Obj_SetWrapArea，不是這個
} LCD_EdgeMode;

typedef struct {
    bool enabled;
    int16_t w, h;              // 0 = 跟內容大小相同
    LCD_EdgeMode edge;
    LCD_Anchor align;          // 內容比方框小時貼齊哪裡 (LCD_Obj_SetContentAlign)
} LCD_ObjView;

/* --- 碰到哪一邊：LCD_Obj_Scroll / LCD_Obj_KeepInside / LCD_List_ScrollLines 的回傳值 (見 6.8、6.9、6.11) --- */
/* 可能同時碰到兩邊，用 & 檢查：sides & LCD_SIDE_LEFT 為真 = 碰到左邊；sides == (LCD_SIDE_LEFT | LCD_SIDE_TOP) = 剛好卡在左上角 */
#define LCD_SIDE_NONE        0x00 // 沒碰到
#define LCD_SIDE_LEFT        0x01 // 左邊
#define LCD_SIDE_RIGHT       0x02 // 右邊
#define LCD_SIDE_TOP         0x04 // 上邊
#define LCD_SIDE_BOTTOM      0x08 // 下邊

/* ---------------------------------------------------------------------------
 * 0.11 清單 (見 6.11)
 * ---------------------------------------------------------------------------
 */
#define LCD_LIST_CHARS       21   // RAM 字串每行最多幾字 (5x7 字型一行 21 字)

typedef struct {
    const char *str;                 // Flash 字串 (NULL = 用 buf)
    const LCD_Image *img;            // 圖片行 (NULL = 文字行)
    const LCD_Font *font;            // 字型 (NULL = 預設 8x16)
    char buf[LCD_LIST_CHARS + 1];    // RAM 字串的複本
    uint8_t ink, paper, scale, align;
} LCD_ListLine;                      // 一行 (內容由模組管理，程式只負責宣告陣列)

/* --- 清單排法：LCD_List_SetOrder 的參數 --- */
typedef enum {
    LCD_LIST_DOWN = 0,           // 從最上面往下排，新的接在下面 (預設；選單、一般紀錄)
    LCD_LIST_NEWEST_BOTTOM,      // 最新的固定在最下面，舊的往上推；行數不滿時從下面往上長 (圈數表、聊天)
    LCD_LIST_NEWEST_TOP          // 最新的在最上面，舊的往下推
} LCD_ListOrder;

/* 行陣列有幾格：傳陣列本身 (static LCD_ListLine s_log[20];)，不要傳指標；給 LCD_Obj_NewList 的 count 用 */
#define LCD_LIST_COUNT(arr)  ((uint8_t)(sizeof(arr) / sizeof((arr)[0])))

/* ============================================================================
 * 1. 螢幕 (LCD_Screen_*；全部只能在主程式呼叫，例外寫在各函式 @note)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 1.1 初始化與清屏
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  初始化：超亮背光、RC 復位、控制器初始化、清屏；畫筆、對比度、掃描率、硬體顯示模式全部回預設
 * @return 無
 * @note   Board_Init 已呼叫，一般不必自己呼叫；需在系統時脈設定後呼叫；阻塞約 50ms (等 RC 復位)
 * @note   背景刷新關回 0、灰階關掉、沒配對的 BeginUpdate 歸零；物件、每幀掛鉤與灰階週期不清除，
 *         但清屏後物件要等下一次繪圖或物件變動才會重新出現 (背景刷新也是 0，掛鉤停止呼叫)
 * @example LCD_Init();
 */
void LCD_Init(void);

/**
 * @brief  背景層清白 (立即畫的內容全部清掉；物件不受影響，要拿掉物件用 LCD_Obj_Delete / Hide)
 * @return 無
 * @note   沒有背景刷新時會立刻送出 (螢幕真的先變白)；接著要畫圖請把 Clear + 繪圖包在
 *         LCD_Screen_BeginUpdate / EndUpdate 之間，才不會閃白
 * @note   在每幀掛鉤裡呼叫時清的是這一幀 (背景不動)；灰階開著時灰的點一起清掉
 * @example LCD_Screen_Clear();
 */
void LCD_Screen_Clear(void);

/* ---------------------------------------------------------------------------
 * 1.2 背光、顯示開關、對比度與掃描率
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  背光 亮 / 暗：立刻切換，畫面內容不變
 * @param  on  true = 超亮 (PD.14 = 0)；false = 暗 (PD.14 = 1，硬體基本亮度，無法全滅)
 * @return 無
 * @note   只寫 PD.14，不送 LCD 指令；LCD_Init 後為超亮
 * @example LCD_Screen_SetBacklight(false);
 */
void LCD_Screen_SetBacklight(bool on);

/**
 * @brief  查詢背光 (讀 PD.14 輸出暫存器，Set 後立刻反映)
 * @return true = 超亮；false = 暗
 * @example LCD_Screen_SetBacklight(!LCD_Screen_GetBacklight());   // 切換
 */
bool LCD_Screen_GetBacklight(void);

/**
 * @brief  顯示內容開關 (送 0xAF / 0xAE)，不影響背光
 * @param  on  true = 顯示；false = 畫面全白但顯存保留，再設 true 原畫面回來
 * @return 無
 * @note   只送 1 個指令；關著時繪圖照常更新顯存
 * @example LCD_Screen_SetPower(false);
 */
void LCD_Screen_SetPower(bool on);

/**
 * @brief  查詢顯示開關
 * @return 最後一次 LCD_Screen_SetPower 的值；LCD_Init 後為 true
 * @note   回傳模組記住的值，不讀控制器
 * @example LCD_Screen_SetPower(!LCD_Screen_GetPower());   // 切換
 */
bool LCD_Screen_GetPower(void);

/**
 * @brief  對比度：立刻送給控制器，數字越大筆畫越深 (整個畫面一起變，已畫的內容不用重畫)
 * @param  contrast  LCD_CONTRAST_MIN (0) ~ LCD_CONTRAST_MAX (255)，越大筆畫越深；預設 LCD_CONTRAST_DEFAULT (160)
 * @return 無
 * @note   太大整片背景會變灰黑，太小字會看不見；LCD_Init 還原預設
 * @note   灰階開著時改的值，關灰階時會被開灰階前的對比度蓋回 (見 LCD_Screen_SetGrey)
 * @example LCD_Screen_SetContrast(LCD_CONTRAST_DEFAULT);
 */
void LCD_Screen_SetContrast(uint8_t contrast);

/**
 * @brief  查詢對比度
 * @return 最後一次 LCD_Screen_SetContrast 的值；LCD_Init 後為 LCD_CONTRAST_DEFAULT；開灰階當下設成 LCD_GREY_CONTRAST
 * @note   回傳模組記住的值，不讀控制器
 * @example
 * @code
uint8_t contrast = LCD_Screen_GetContrast();
if (contrast <= LCD_CONTRAST_MAX - 8u) {
    LCD_Screen_SetContrast((uint8_t)(contrast + 8u));   // 加深一點
}
 * @endcode
 */
uint8_t LCD_Screen_GetContrast(void);

/**
 * @brief  掃描率：控制器把顯存掃到玻璃上的速度 (送 Set Frame Rate 指令)
 * @param  rate  LCD_SCAN_RATE_76 (預設) / LCD_SCAN_RATE_95；其他值不動作
 * @return 無
 * @note   和 LCD_Screen_SetFPS (模組每秒重畫幾次) 無關：重畫得比掃描率快，多出的畫面不會全部出現
 * @note   改成 95 Hz 後，對準 76 Hz 的假彩色程式顏色會亂；LCD_Init 還原 76 Hz
 * @example LCD_Screen_SetScanRate(LCD_SCAN_RATE_95);
 */
void LCD_Screen_SetScanRate(LCD_ScanRate rate);

/**
 * @brief  查詢掃描率
 * @return 最後一次有效的 LCD_Screen_SetScanRate 值；LCD_Init 後為 LCD_SCAN_RATE_76
 * @note   回傳模組記住的值，不讀控制器
 * @example
 * @code
if (LCD_Screen_GetScanRate() == LCD_SCAN_RATE_95) {
    LCD_Screen_SetScanRate(LCD_SCAN_RATE_76);   // 灰階前改回 76 Hz
}
 * @endcode
 */
LCD_ScanRate LCD_Screen_GetScanRate(void);

/* ---------------------------------------------------------------------------
 * 1.3 硬體顯示模式 (只送 1 個指令、不重送畫面；顯存不變，開啟時螢幕與 LCD_Screen_GetFrameBuffer() 不一致)
 *     LCD_Init 會把三者都還原；不受 LCD_Screen_BeginUpdate 影響，呼叫當下立刻生效
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  硬體反白：整個畫面黑白互換 (0xA7 開 / 0xA6 關)
 * @param  on  true = 反白 (之後畫的內容也反白)；false = 還原
 * @return 無
 * @note   和墨色 LCD_INK_INVERT 的差別：INVERT 墨色改顯存；這個只改顯示方式，關掉就回來 (整屏閃爍提醒很方便)
 * @example LCD_Screen_SetInvert(true);
 */
void LCD_Screen_SetInvert(bool on);

/**
 * @brief  查詢硬體反白
 * @return 最後一次 LCD_Screen_SetInvert 的值；LCD_Init 後為 false
 * @note   回傳模組記住的值，不讀控制器
 * @example LCD_Screen_SetInvert(!LCD_Screen_GetInvert());   // 切換
 */
bool LCD_Screen_GetInvert(void);

/**
 * @brief  硬體全點亮：檢查壞點用 (0xA5 開 / 0xA4 關)
 * @param  on  true = 全黑；false = 原畫面回來
 * @return 無
 * @note   只送 1 個指令；開著時繪圖照常更新顯存
 * @example LCD_Screen_SetAllOn(true);
 */
void LCD_Screen_SetAllOn(bool on);

/**
 * @brief  查詢硬體全點亮
 * @return 最後一次 LCD_Screen_SetAllOn 的值；LCD_Init 後為 false
 * @note   回傳模組記住的值，不讀控制器
 * @example LCD_Screen_SetAllOn(!LCD_Screen_GetAllOn());   // 切換
 */
bool LCD_Screen_GetAllOn(void);

/**
 * @brief  硬體垂直捲動：從顯示記憶體第 line 列開始顯示
 * @param  line  0 ~ 63；0 = 不捲動，變大 = 畫面往上捲並循環 (第 line 列跑到最上面)；超過 63 只取低 6 位元
 * @return 無
 * @note   只能垂直；要水平或雙向捲動請用圖片物件 + LCD_Obj_SetEdge(obj, LCD_EDGE_WRAP) + LCD_Obj_Scroll；
 *         物件整體位移 (分數留在原地) 用鏡頭 LCD_Camera_MoveTo (6.12)
 * @example LCD_Screen_SetScrollLine(LCD_Screen_GetScrollLine() + 1);   // 往上捲 1 列
 */
void LCD_Screen_SetScrollLine(uint8_t line);

/**
 * @brief  查詢硬體捲動列
 * @return 0 ~ 63 (已取低 6 位元，例 Set 70 讀回 6)；LCD_Init 後為 0
 * @note   回傳模組記住的值，不讀控制器
 * @example LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "LINE %u", (unsigned int)LCD_Screen_GetScrollLine());
 */
uint8_t LCD_Screen_GetScrollLine(void);

/* ---------------------------------------------------------------------------
 * 1.4 背景刷新與批次
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  背景自動刷新：每秒把畫面變動送到螢幕幾次
 * @param  fps  0 = 關閉 (預設；每次繪圖結束立刻送出)
 *              1 ~ LCD_FPS_MAX = 繪圖只改顯存，模組在背景每幀送一次 (超過上限視為上限)
 * @return 無
 * @note   需要引擎模式 (Board_EnableEngineMode)：由 1ms 心跳數幀，在最低優先權中斷 (PendSV) 送出，
 *         音樂與引擎都能打斷它；主程式正在畫一個圖形時，那一幀等這個圖形畫完立刻送，不會送出畫到一半的圖形
 * @note   沒開引擎模式、Timer0 停了或改接別的回呼 (超過 3ms 沒有引擎心跳)：自動退回每次繪圖立刻送出 (畫面不會卡住)
 * @note   設成 0 時還沒送出的變動立刻送出；呼叫過本函式後，物件刪光也不會自動關回 0 (見 LCD_FPS_AUTO)
 * @warning 背景刷新開著時不要同時用 SDBusy / 自己寫的 FRC 程式：它們要配合 LCD 掃描時序自己送畫面，
 *          背景刷新會讓它們的子畫面延後送出 (要灰階請用 LCD_Screen_SetGrey，模組自己配合)
 * @note   畫面沒有變動的幀不送 SPI，不耗 CPU；但有每幀掛鉤時每幀都整屏合成送出，灰階開著時子畫面照節拍一直送
 * @example LCD_Screen_SetFPS(30);
 */
void LCD_Screen_SetFPS(uint8_t fps);

/**
 * @brief  查詢背景刷新幀率
 * @return 0 = 關閉；其他 = 每秒幀數 (已套用上限)
 * @note   回傳設定值；心跳停了 (自動退回立刻送出) 時仍回傳原設定
 * @example
 * @code
if (LCD_Screen_GetFPS() == 0u) {
    LCD_Screen_SetFPS(30u);
}
 * @endcode
 */
uint8_t LCD_Screen_GetFPS(void);

/**
 * @brief  開始一批變動：EndUpdate 之前畫面先不送出 (螢幕維持上一幀)，改完一起出現，不會送出改到一半的畫面
 * @return 無
 * @note   不會忙等：背景刷新只是跳過，EndUpdate 時剛才跳過的那一幀立刻送出；沒有背景刷新時，改動都留到 EndUpdate 才一次送出
 * @note   灰階開著、又沒有物件與掛鉤時，批次期間子畫面也停送：灰點變成固定條紋，EndUpdate 後恢復
 * @note   可以巢狀 (Begin 兩次就要 End 兩次)；多餘的 EndUpdate 會被忽略
 * @warning 一定要配對：BeginUpdate 之後忘了 EndUpdate，畫面會一直停在 BeginUpdate 之前的樣子
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowHero(LCD_Obj *hero, LCD_Obj *score, int16_t x, int16_t y, int points) {
    LCD_Screen_BeginUpdate();
    LCD_Obj_MoveTo(hero, x, y);
    LCD_Obj_SetTextf(score, "%d", points);
    LCD_Screen_EndUpdate();      // 角色和分數一起變
}
 * @endcode
 */
void LCD_Screen_BeginUpdate(void);

/**
 * @brief  結束一批變動 (與 LCD_Screen_BeginUpdate 配對)
 * @return 無
 * @note   最外層的 End 才送出：沒有背景刷新時在這裡阻塞送出變動 (全屏約 1.5ms)；有背景刷新時觸發 PendSV 補送
 * @note   沒有配對的 Begin 時不動作；灰階開著但引擎心跳停了，會在這裡自動關灰階 (同 SetGrey(false))
 * @example
 * @code
LCD_Screen_BeginUpdate();
LCD_Screen_Clear();
LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "READY");
LCD_Screen_EndUpdate();   // 清屏和文字一起出現，不閃白
 * @endcode
 */
void LCD_Screen_EndUpdate(void);

/**
 * @brief  是否在 BeginUpdate / EndUpdate 之間
 * @return true = 還有沒結束的 BeginUpdate；false = 沒有
 * @note   LCD_Init 會把沒配對的 Begin 歸零
 * @example
 * @code
if (LCD_Screen_IsUpdating()) {
    LCD_Screen_EndUpdate();   // 收尾：補上漏掉的 EndUpdate
}
 * @endcode
 */
bool LCD_Screen_IsUpdating(void);

/* ---------------------------------------------------------------------------
 * 1.5 灰階 (FRC)：單色 STN 快速切換 4 張黑白子畫面，黑的時間比例不同就出現不同深淺 (實際帶色，見 Docs/Hardware)
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  開 / 關灰階：開著時可以用 LCD_INK_GREY1 / GREY2 / GREY3 畫 (圖形、文字、圖片、物件都可以)
 * @param  on  true = 開；false = 關
 * @return true = 已照要求開 / 關 (本來就是這個狀態也回傳 true)；false = 沒有引擎心跳，開不了
 *         (Timer0 沒在跑，或 Timer0 回呼裡沒有呼叫 LCD_Task_1ms：子畫面要靠心跳送)；關一定成功
 * @note   開：對比度改成 LCD_GREY_CONTRAST (關掉時還原成開之前的值)；模組每約 13ms 送一張子畫面，約佔 CPU 15%；多用 4KB RAM
 * @note   開的時候沒偵測到心跳 (剛開引擎模式，或 Timer0 改接了別的回呼) 會先等 2ms 再判斷
 * @note   關：灰的點變成黑點，整個畫面重送；沒開時灰階墨色本來就當黑色畫
 * @note   開著時引擎心跳停了 (Timer0 停止或改接別的回呼)：下一次繪圖自動關灰階 (同 SetGrey(false))，畫面不會凍結
 * @note   深淺 / 顏色依對比度、溫度、板子而變；畫面會看到 LCD 由上往下的掃描線，週期沒對準時顏色會慢慢流動
 *         (用 LCD_Screen_SetGreyPeriod 微調)；LCD_Pixel_Get / LCD_Screen_GetFrameBuffer 只看黑點，灰的點算白
 * @example
 * @code
Board_EnableEngineMode();
if (LCD_Screen_SetGrey(true)) {
    LCD_Pen_SetInk(LCD_INK_GREY2);
    LCD_Circle_Fill(64, 32, 20);
}
 * @endcode
 */
bool LCD_Screen_SetGrey(bool on);

/**
 * @brief  查詢灰階是否開著
 * @return true = 開著；false = 關著 (包含心跳停了被自動關掉)
 * @example if (LCD_Screen_GetGrey()) LCD_Pen_SetInk(LCD_INK_GREY1);
 */
bool LCD_Screen_GetGrey(void);

/**
 * @brief  微調子畫面週期 (對準 LCD 掃描，顏色才穩定；LCD 週期會隨時間飄，每次開機可能不同)
 * @param  period  0.1us 單位，LCD_GREY_PERIOD_MIN ~ MAX (超出不動作)；預設 LCD_GREY_PERIOD_DEFAULT
 * @return 無
 * @note   灰階關著時也可以設，下次開灰階照新週期；LCD_Init 不還原
 * @example LCD_Screen_SetGreyPeriod(LCD_Screen_GetGreyPeriod() + 1);   // 加 0.1us
 */
void LCD_Screen_SetGreyPeriod(uint32_t period);

/**
 * @brief  查詢子畫面週期
 * @return 0.1us 單位，LCD_GREY_PERIOD_MIN ~ MAX；沒設過為 LCD_GREY_PERIOD_DEFAULT
 * @example LCD_Text_PrintfLine(0, LCD_ALIGN_LEFT, "P=%lu", (unsigned long)LCD_Screen_GetGreyPeriod());
 */
uint32_t LCD_Screen_GetGreyPeriod(void);

/* ---------------------------------------------------------------------------
 * 1.6 整張畫面 (讀顯存、自己送畫面)
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  唯讀顯存 (LCD_FRAMEBUFFER_SIZE bytes，index = x + page * 128，bit0 為該 Page 最上列)
 * @return 顯存 (背景層) 位址，永遠有效；不含物件與掛鉤畫的東西 (那些每幀才疊上去)
 * @note   不可直接當成圖片畫回顯存 (會邊讀邊蓋)，先複製到自己的陣列；灰的點算白
 * @example
 * @code
#include "Modules/Board.h"
#include <string.h>

static uint8_t snapshot[LCD_FRAMEBUFFER_SIZE];

void App_SaveScreen(void) {
    memcpy(snapshot, LCD_Screen_GetFrameBuffer(), LCD_FRAMEBUFFER_SIZE);
}
 * @endcode
 */
const uint8_t *LCD_Screen_GetFrameBuffer(void);

/**
 * @brief  整張畫面直接換掉並立刻送出 (約 1.5ms)：給「自己準備整張畫面、自己決定什麼時候送」的程式用 (例：Storage/SDBusy 的等待動畫)
 * @param  frame  LCD_FRAMEBUFFER_SIZE (1024) bytes，格式同顯存 (index = x + page * 128，bit0 為該 Page 最上列)；NULL 不動作
 * @return 無
 * @note   不看畫筆、批次、背景刷新與物件 / 掛鉤：顯存整個換成 frame 後直接送出。
 *         要獨佔螢幕一段時間時，先 LCD_Screen_BeginUpdate() (背景刷新與合成就不會插進來蓋掉)，
 *         這段時間用本函式送畫面，結束時 LCD_Screen_Clear() 或重畫，再 LCD_Screen_EndUpdate()
 * @note   可在 IRQ_PRIO_BACKGROUND 的中斷裡呼叫 (與背景刷新同一級，不會互相插隊)，前提是主程式已 BeginUpdate
 *         (沒開背景刷新時主程式繪圖完會自己送 SPI，中斷插進來會打亂傳輸)；不可在更高優先權的中斷裡呼叫。
 *         灰階 (LCD_Screen_SetGrey) 開著時不要用：這裡只送黑白平面
 * @note   frame 會被複製進顯存，呼叫後就可以改或釋放
 * @example
 * @code
#include "Modules/Board.h"

static uint8_t frame[LCD_FRAMEBUFFER_SIZE];

void App_ShowStripes(void) {
    uint16_t i;
    for (i = 0; i < LCD_FRAMEBUFFER_SIZE; i++) {
        frame[i] = (i & 1u) ? 0xFFu : 0x00u;   // 直條紋
    }
    LCD_Screen_Present(frame);
}
 * @endcode
 */
void LCD_Screen_Present(const uint8_t *frame);

/* ---------------------------------------------------------------------------
 * 1.7 每幀掛鉤與 1ms 心跳
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  每幀掛鉤：背景刷新每一幀呼叫一次 hook，hook 裡畫的東西只留這一幀 (下一幀自動不見)
 *         主程式的立即畫是背景，一直留著；每幀 = 背景 + hook 畫的東西 (疊在上面)
 * @param  hook  每幀要呼叫的函式；NULL = 取消 (整個畫面重送一次，回到背景 + 物件)
 * @return 無
 * @note   需要 LCD_Screen_SetFPS(> 0) + 引擎模式；沒有背景刷新時 hook 不會被呼叫 (設掛鉤不會自動開背景刷新)，
 *         而且之後每次立即畫都改成整頁合成後全屏送出 (約 1.5ms)，不再只送變動的範圍
 * @note   hook 在最低優先權中斷 (PendSV) 執行，主程式畫到一半時不會插進來；
 *         hook 的畫筆每幀從預設開始 (LCD_Pen_Reset 的狀態)，在 hook 裡改畫筆不影響主程式
 * @warning hook 裡只能用立即畫 (LCD_Text_* / LCD_Line_Draw 等)，不能延遲 (CLK_SysTickDelay 等)；
 *          位置請用 Buzzer_Music 時間等「隨時可讀」的值算，不要等主程式更新
 * @note   有 hook 時每幀整個螢幕都送一次 (約 1.5ms)，另外多用 1KB RAM (背景備份)
 * @example
 * @code
#include "Modules/Board.h"

static void Game_Draw(void) {
    LCD_Rect_Fill(60, 30, 8, 4);
}

void App_Init(void) {
    Board_EnableEngineMode();
    LCD_Screen_SetFPS(30u);
    LCD_Screen_SetDrawHook(Game_Draw);
}
 * @endcode
 */
void LCD_Screen_SetDrawHook(LCD_DrawHook hook);

/**
 * @brief  1ms 心跳：數背景刷新的幀、灰階子畫面的節拍，到時間觸發 PendSV 送出
 * @return 無
 * @note   Board_Task_1ms 已呼叫 (引擎模式自動掛上)，一般不必自己呼叫；勿和 Board_Task_1ms 同時呼叫 (每 1ms 會推進兩次)
 * @note   在 Timer0 中斷裡執行，每 1ms 呼叫一次；只設旗標，畫面在 PendSV 送
 * @example
 * @code
#include "Modules/Board.h"

static void My_Tick(void) {
    LCD_Task_1ms();   // 自訂心跳只需要 LCD 背景刷新時
}

void App_Init(void) {
    Timer0_Enable(BOARD_ENGINE_TICK_HZ, My_Tick);
    LCD_Screen_SetFPS(30u);
}
 * @endcode
 */
void LCD_Task_1ms(void);

/* ============================================================================
 * 2. 畫筆 (LCD_Pen_*；只改模組記住的設定，不畫、不送 SPI；只能在主程式或每幀掛鉤裡呼叫)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 2.1 墨色與底色
 * ---------------------------------------------------------------------------
 */
/* --- 畫筆：之後畫的圖形都照它 (設定一次一直有效，LCD_Pen_Reset 回到預設) --- */
/**
 * @brief  設定墨色：之後畫的點、線、形狀、文字、圖片都用這個顏色 (已經畫好的不變；物件建立時抄一份)
 * @param  ink  LCD_INK_BLACK (預設) / LCD_INK_WHITE / LCD_INK_INVERT / LCD_INK_GREY1 ~ GREY3；LCD_PAPER_NONE 或其他值不動作
 * @return 無
 * @note   一直有效，直到再設或 LCD_Pen_Reset；在每幀掛鉤裡改只影響這一幀
 * @example
 * @code
LCD_Pen_SetInk(LCD_INK_INVERT);
LCD_Rect_Fill(0, 16, LCD_WIDTH, 16);   // 第 1 行 (8x16) 反白
LCD_Pen_SetInk(LCD_INK_BLACK);
 * @endcode
 */
void LCD_Pen_SetInk(LCD_Ink ink);

/**
 * @brief  查詢墨色
 * @return LCD_INK_WHITE / BLACK / INVERT / GREY1 ~ GREY3 (不會是 LCD_PAPER_NONE)
 * @example
 * @code
LCD_Ink old = LCD_Pen_GetInk();
LCD_Pen_SetInk(LCD_INK_WHITE);
LCD_Rect_Fill(0, 0, 16, 16);   // 擦掉一塊
LCD_Pen_SetInk(old);
 * @endcode
 */
LCD_Ink LCD_Pen_GetInk(void);

/**
 * @brief  設定底色：圖片與文字位元 0 的點 (字的空白處) 怎麼畫
 * @param  paper  LCD_INK_WHITE (預設，不透明：整個方框蓋掉) / LCD_PAPER_NONE (透明：只畫圖案本身) /
 *                LCD_INK_BLACK / LCD_INK_INVERT / LCD_INK_GREY1 ~ GREY3；其他值不動作
 * @return 無
 * @note   只影響圖片與文字 (圖形沒有底色)
 * @example
 * @code
LCD_Pen_SetPaper(LCD_PAPER_NONE);
LCD_Image_Draw(0, 24, &LCD_ICON_LOCK);   // 圖示疊在背景上，背景從空白處透出來
 * @endcode
 */
void LCD_Pen_SetPaper(LCD_Ink paper);

/**
 * @brief  查詢底色
 * @return LCD_INK_WHITE / BLACK / INVERT / GREY1 ~ GREY3 或 LCD_PAPER_NONE
 * @example
 * @code
if (LCD_Pen_GetPaper() != LCD_PAPER_NONE) {
    LCD_Pen_SetPaper(LCD_PAPER_NONE);
}
 * @endcode
 */
LCD_Ink LCD_Pen_GetPaper(void);

/* ---------------------------------------------------------------------------
 * 2.2 錨點
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  設定錨點：方框類 (矩形、圓角矩形、圖片、LCD_Text_PrintXY / PrintfXY、清單的一行) 的 (x, y) 代表方框上的哪一點
 * @param  anchor  LCD_ANCHOR_TL (預設) ~ LCD_ANCHOR_BR (見 0.3 錨點圖)；無效 (> 8) 不動作
 * @return 無
 * @note   錨點也是旋轉軸、放大的支點 (LCD_Pen_SetRotate / LCD_Pen_SetScale)
 * @example
 * @code
LCD_Pen_SetAnchor(LCD_ANCHOR_MC);
LCD_Rect_Fill(LCD_CENTER_X, LCD_CENTER_Y, 20, 10);   // 置中的方塊
 * @endcode
 */
void LCD_Pen_SetAnchor(LCD_Anchor anchor);

/**
 * @brief  查詢錨點
 * @return LCD_ANCHOR_TL ~ LCD_ANCHOR_BR
 * @example
 * @code
int16_t x = LCD_CENTER_X, y = LCD_CENTER_Y;
LCD_AnchorToTopLeft(&x, &y, 40, 16, LCD_Pen_GetAnchor());   // 依目前錨點算出左上角
LCD_Rect_Draw(x, y, 40, 16);
 * @endcode
 */
LCD_Anchor LCD_Pen_GetAnchor(void);

/**
 * @brief  把「錨點在 (x, y)、大小 w x h」換算成左上角，結果寫回 x、y；只換算、不畫 (自訂繪圖用，例：在文字後面畫底框)
 * @param  x  變數位址，進去是錨點 x，出來是左上角 x；NULL 時不動作
 * @param  y  變數位址，進去是錨點 y，出來是左上角 y；NULL 時不動作
 * @param  w  方框寬 (奇數時中心偏左，7 / 2 = 3)
 * @param  h  方框高
 * @param  anchor  LCD_ANCHOR_TL ~ LCD_ANCHOR_BR；無效 (> 8) 時不動作 (x、y 保持原值)
 * @return 無
 * @note   不看畫筆 (錨點用參數傳入，不考慮倍率、旋轉)；純計算，任何地方都可呼叫
 * @example
 * @code
int16_t x = LCD_CENTER_X, y = LCD_CENTER_Y;
LCD_AnchorToTopLeft(&x, &y, 20, 10, LCD_ANCHOR_MC);   // x = 54, y = 27
LCD_Rect_Draw(x, y, 20, 10);
 * @endcode
 */
void LCD_AnchorToTopLeft(int16_t *x, int16_t *y, int16_t w, int16_t h, LCD_Anchor anchor);

/* ---------------------------------------------------------------------------
 * 2.3 翻面、倍率與旋轉
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  設定翻面 (方框大小、錨點位置都不變，只是圖案翻面)
 * @param  flip  LCD_FLIP_NONE (預設) / LCD_FLIP_H 左右 / LCD_FLIP_V 上下 / LCD_FLIP_HV 左右 + 上下；其他值不動作
 * @return 無
 * @note   和旋轉一起用時先翻再轉 (同圖片)。影響：
 *         圖片、LCD_Text_PrintXY / PrintfXY (整串字當一張圖翻)；
 *         三角形、多邊形、折線、線、LCD_Line_DrawAngle：以第一點 (起點) 為軸鏡射；
 *         有角度的圖形 (圓弧、螺旋、玫瑰線、正多邊形、星形)：角度跟著鏡射 (左右：θ → 180 - θ；上下：θ → -θ)，圓弧方向反過來；
 *         心形：上下翻 = 轉 180 度，左右翻看不出來；圓、橢圓、矩形、圓角矩形對稱，翻了看不出來；
 *         整行文字 (PrintLine / PrintLR / PrintBasic、清單) 不翻
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawLock(int16_t x, int16_t y, bool facing_left) {
    LCD_Pen_SetFlip(facing_left ? LCD_FLIP_H : LCD_FLIP_NONE);
    LCD_Image_Draw(x, y, &LCD_ICON_LOCK);
    LCD_Pen_SetFlip(LCD_FLIP_NONE);
}
 * @endcode
 */
void LCD_Pen_SetFlip(uint8_t flip);

/**
 * @brief  查詢翻面
 * @return LCD_FLIP_NONE / LCD_FLIP_H / LCD_FLIP_V / LCD_FLIP_HV
 * @example LCD_Pen_SetFlip(LCD_Pen_GetFlip() ^ LCD_FLIP_H);   // 左右轉身
 */
uint8_t LCD_Pen_GetFlip(void);

/**
 * @brief  設定放大倍率：每個原圖像素畫成 scale x scale 方塊，錨點那一點不動 (放大的支點)
 * @param  scale  1 (預設) ~ 255；0 不動作；只能放大不能縮小
 * @return 無
 * @note   影響圖片、文字 (文字的行數、每行字數跟著變) 與所有圖形 (半徑、寬高、間距、頂點到第一點的距離都乘上倍率；
 *         支點同旋轉軸，線寬仍是 1 點；放大後超出 int16 或該圖形的上限時不畫)；畫完記得 LCD_Pen_Reset，免得後面的圖形也被放大
 * @example
 * @code
LCD_Pen_SetAnchor(LCD_ANCHOR_MC);
LCD_Pen_SetScale(2);
LCD_Image_Draw(LCD_CENTER_X, LCD_CENTER_Y, &LCD_ICON_LOCK);   // 以中心放大 2 倍
LCD_Pen_Reset();
 * @endcode
 */
void LCD_Pen_SetScale(uint8_t scale);

/**
 * @brief  查詢放大倍率
 * @return 1 ~ 255
 * @example
 * @code
if (LCD_Pen_GetScale() < 4u) {
    LCD_Pen_SetScale((uint8_t)(LCD_Pen_GetScale() + 1u));
}
 * @endcode
 */
uint8_t LCD_Pen_GetScale(void);

/**
 * @brief  設定旋轉角度：順時針轉 (圖片、文字、矩形繞錨點：LCD_ANCHOR_MC 繞中心、LCD_ANCHOR_TL 繞左上角像門)
 * @param  deg  順時針角度，可負數或超過 360 (內部換算到 0 ~ 359)；0 (預設) = 不轉
 * @return 無
 * @note   旋轉軸：圖片、LCD_Text_PrintXY / PrintfXY、文字物件、矩形、圓角矩形 = 錨點；
 *         三角形、多邊形、折線、線 = 第一點 (起點)；LCD_Line_DrawAngle = 起點 (角度一起加)；
 *         橢圓、圓弧、螺旋、玫瑰線、正多邊形、星形、心形 = 圓心 / 中心 (各函式說明)；
 *         圓轉了一樣；整行文字 (PrintLine / PrintLR / PrintBasic、清單) 不轉
 * @note   矩形、圓角矩形：90° 倍數和同尺寸圖片轉過去同一格 (逐點精準)；其他角度沿外框取點連線，實心是填滿外框
 * @note   圖片：可和翻面 (先翻再轉)、放大同時用；90° 倍數逐點精準，其餘角度以整數正弦表計算 (會有鋸齒)；
 *         細線條的圖轉成斜的會斷點 (逐點反推取樣)，要轉的線條請用上面那些圖形畫
 * @note   底色不是 LCD_PAPER_NONE 時，轉過去的整個方框都會蓋上底色；要疊在背景上請設透明
 * @note   不會擦舊圖：換角度前先用舊角度畫一次 (墨色 LCD_INK_WHITE 或 INVERT)，或整個重畫
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawDial(int16_t angle) {
    LCD_Pen_SetAnchor(LCD_ANCHOR_MC);
    LCD_Pen_SetRotate(angle);
    LCD_Image_Draw(LCD_CENTER_X, LCD_CENTER_Y, &LCD_ICON_THERMOMETER);
    LCD_Pen_Reset();
}
 * @endcode
 */
void LCD_Pen_SetRotate(int16_t deg);

/**
 * @brief  查詢旋轉角度
 * @return 0 ~ 359 (已換算，例 Set -90 讀回 270)
 * @example LCD_Pen_SetRotate(LCD_Pen_GetRotate() + 15);   // 再轉 15 度
 */
int16_t LCD_Pen_GetRotate(void);

/* ---------------------------------------------------------------------------
 * 2.4 網點與還原
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  設定網點：之後畫的圖形、文字、圖片 (含底色) 只改網點上的點，其他點保留原本內容
 * @param  pattern  LCD_PATTERN_SOLID (預設) / LCD_PATTERN_HALF / LCD_PATTERN_QUARTER；其他值不動作
 * @return 無
 * @note   和物件的顯示比例 (LCD_Obj_SetFill 的 RADIAL / CW / CCW) 可同時用：兩者都要符合的點才寫
 * @example
 * @code
LCD_Pen_SetPattern(LCD_PATTERN_HALF);   // 中央提示框淡出：SOLID -> HALF -> QUARTER -> 不畫
LCD_Rect_Fill(24, 20, 80, 24);
LCD_Pen_SetPattern(LCD_PATTERN_SOLID);
 * @endcode
 */
void LCD_Pen_SetPattern(LCD_Pattern pattern);

/**
 * @brief  查詢網點
 * @return LCD_PATTERN_SOLID / HALF / QUARTER
 * @example
 * @code
if (LCD_Pen_GetPattern() != LCD_PATTERN_SOLID) {
    LCD_Pen_SetPattern(LCD_PATTERN_SOLID);
}
 * @endcode
 */
LCD_Pattern LCD_Pen_GetPattern(void);

/**
 * @brief  畫筆回到預設：黑墨、白底、左上錨點、不翻面、1 倍、不旋轉、8x16 字型、網點 SOLID (LCD_Init 也會做)
 * @return 無
 * @note   只改主程式的畫筆；物件各自的畫筆不受影響
 * @example LCD_Pen_Reset();
 */
void LCD_Pen_Reset(void);

/* ============================================================================
 * 3. 圖形 (立即畫，阻塞，主程式或每幀掛鉤裡呼叫)
 * ============================================================================
 */
/* --- 圖形：位置與尺寸是參數，墨色、網點與錨點跟著畫筆；超出螢幕的部分自動裁切
 *     算出來的頂點 (中心 + 半徑、螺旋最外圈、多邊形物件平移後的點) 超出 int16 (-32768 ~ 32767) 時整個不畫
 *     每次呼叫是一批：沒有背景刷新時畫完立刻送出變動的區域 (全屏約 1.5ms)，有背景刷新時等下一幀
 *     Draw = 空心 (外框 1 像素)、Fill = 實心；同一組共用下方說明 --- */

/* ---------------------------------------------------------------------------
 * 3.1 點與線
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  用畫筆墨色在背景層 (x, y) 畫一個點 (一直留著，直到被蓋掉或清屏；在每幀掛鉤裡畫只留這一幀)
 * @param  x, y  座標；螢幕外不畫
 * @return 無
 * @note   只看墨色與網點；不受錨點、倍率、翻面、旋轉影響
 * @example LCD_Pixel_Draw(10, 20);
 */
void LCD_Pixel_Draw(int16_t x, int16_t y);

/**
 * @brief  讀背景層一個點是不是黑的 (立即畫的內容；物件與掛鉤每幀才疊上去，讀不到)
 * @param  x, y  座標
 * @return true = 黑；false = 白、灰階的點 (灰的點算白)，或在螢幕外
 * @note   在每幀掛鉤裡呼叫時讀的是這一幀 (背景 + 這一幀已畫的東西)
 * @example
 * @code
#include "Modules/Board.h"

int16_t App_Bounce(int16_t x, int16_t y, int16_t dx) {
    if (LCD_Pixel_Get((int16_t)(x + dx), y)) {
        dx = (int16_t)-dx;   // 前面是牆 (背景畫的) 就反彈
    }
    return dx;
}
 * @endcode
 */
bool LCD_Pixel_Get(int16_t x, int16_t y);

/**
 * @brief  用畫筆墨色在背景層畫 (x0, y0) 到 (x1, y1) 的直線 (含兩端點；在每幀掛鉤裡畫只留這一幀)
 * @param  x0, y0  起點
 * @param  x1, y1  終點
 * @return 無
 * @note   水平 / 垂直線自動走快速路徑；用中心或端點定義，不受錨點影響
 * @note   不分方向：(a → b) 與 (b → a) 逐點相同，INVERT 墨色反著畫一次也能擦掉 (畫筆沒翻面、沒旋轉、倍率 1 時；
 *         有變換時繞起點轉，反著畫是另一條線)
 * @note   跟著畫筆翻面、旋轉 (繞起點 (x0, y0))
 * @example LCD_Line_Draw(0, 0, LCD_WIDTH - 1, LCD_HEIGHT - 1);   // 對角線
 */
void LCD_Line_Draw(int16_t x0, int16_t y0, int16_t x1, int16_t y1);

/**
 * @brief  從 (x, y) 往 deg 方向畫一條 len 長的線 (含兩端點)
 * @param  x, y  起點 (不受錨點影響)
 * @param  deg  0 = 右、90 = 下、180 = 左、270 = 上 (順時針，同 LCD_Pen_SetRotate)；任何整數都可以
 * @param  len  長度 (終點四捨五入到最近的點；跟著倍率放大)；0 = 只畫起點；負數不畫
 * @return 無
 * @note   跟著畫筆旋轉 (角度一起加)、翻面 (左右：180 - deg；上下：-deg)，繞起點
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawSecondHand(uint8_t sec) {
    LCD_Line_DrawAngle(LCD_CENTER_X, LCD_CENTER_Y, (int16_t)(270 + sec * 6), 22);   // 時鐘秒針
}
 * @endcode
 */
void LCD_Line_DrawAngle(int16_t x, int16_t y, int16_t deg, int16_t len);

/* ---------------------------------------------------------------------------
 * 3.2 矩形與圓角矩形
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  矩形：LCD_Rect_Draw 空心 (外框 1 像素)；LCD_Rect_Fill 實心
 * @param  x, y  方框上錨點那一點的座標 (預設左上角)
 * @param  w, h  寬高；<= 0 不動作
 * @return 無
 * @note   跟著畫筆旋轉 (繞錨點，同圖片；見 LCD_Pen_SetRotate)；翻面看不出來 (左右上下對稱)
 * @example
 * @code
LCD_Rect_Draw(0, 0, LCD_WIDTH, LCD_HEIGHT);   // 螢幕外框
LCD_Rect_Fill(10, 10, 20, 5);
LCD_Pen_SetAnchor(LCD_ANCHOR_MC);
LCD_Pen_SetRotate(30);
LCD_Rect_Draw(64, 32, 30, 12);                 // 斜的方框
LCD_Pen_Reset();
 * @endcode
 */
void LCD_Rect_Draw(int16_t x, int16_t y, int16_t w, int16_t h);
void LCD_Rect_Fill(int16_t x, int16_t y, int16_t w, int16_t h); // 同 Draw，畫實心  例：LCD_Rect_Fill(0, 0, 20, 10);

/**
 * @brief  圓角矩形：LCD_RoundRect_Draw 空心；LCD_RoundRect_Fill 實心 (x, y 照畫筆錨點)
 * @param  x, y, w, h  同 LCD_Rect_Draw
 * @param  r  圓角半徑 (角的形狀同 LCD_Circle_Draw)；0 = 直角 (同 LCD_Rect_Draw)；超過短邊一半自動縮小 (膠囊形)；負數不畫
 * @return 無
 * @note   跟著畫筆旋轉 (同 LCD_Rect_Draw)
 * @example
 * @code
LCD_RoundRect_Draw(10, 10, 60, 20, 4);   // 按鈕外框
LCD_RoundRect_Fill(12, 12, 56, 16, 3);   // 按下去的按鈕
 * @endcode
 */
void LCD_RoundRect_Draw(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r);
void LCD_RoundRect_Fill(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r); // 同 Draw，畫實心  例：LCD_RoundRect_Fill(10, 10, 40, 20, 4);

/* ---------------------------------------------------------------------------
 * 3.3 圓、橢圓與圓弧
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  圓：LCD_Circle_Draw 空心；LCD_Circle_Fill 實心
 * @param  x, y  圓心 (用中心定義，不受錨點影響)
 * @param  r     半徑；直徑 = 2r + 1；0 = 一個點，< 0 不畫
 * @return 無
 * @note   每個像素只畫一次：INVERT 墨色畫兩次會完全還原
 * @example
 * @code
LCD_Circle_Draw(LCD_CENTER_X, LCD_CENTER_Y, 20);
LCD_Circle_Fill(30, 30, 5);
 * @endcode
 */
void LCD_Circle_Draw(int16_t x, int16_t y, int16_t r);
void LCD_Circle_Fill(int16_t x, int16_t y, int16_t r);          // 同 Draw，畫實心  例：LCD_Circle_Fill(64, 32, 10);

/**
 * @brief  橢圓：LCD_Ellipse_Draw 空心；LCD_Ellipse_Fill 實心
 * @param  x, y    圓心 (不受錨點影響)
 * @param  rx, ry  水平 / 垂直半徑 (寬 = 2rx + 1、高 = 2ry + 1)；rx = ry 時與 LCD_Circle_Draw 逐點相同；
 *                 其中一個為 0 = 一條線，< 0 不畫
 * @return 無
 * @note   跟著畫筆旋轉 (繞圓心順時針)：90° 倍數逐點精準 (90 / 270 = rx、ry 對調)；其他角度沿外框取點連線 (不會斷)
 * @example
 * @code
LCD_Ellipse_Draw(LCD_CENTER_X, LCD_CENTER_Y, 40, 16);
LCD_Ellipse_Fill(64, 40, 20, 6);
LCD_Pen_SetRotate(60);
LCD_Ellipse_Draw(64, 32, 10, 30);   // 順時針轉 60 度的橢圓
LCD_Pen_Reset();
 * @endcode
 */
void LCD_Ellipse_Draw(int16_t x, int16_t y, int16_t rx, int16_t ry);
void LCD_Ellipse_Fill(int16_t x, int16_t y, int16_t rx, int16_t ry); // 同 Draw，畫實心  例：LCD_Ellipse_Fill(64, 32, 20, 10);

/**
 * @brief  LCD_Arc_Draw 圓弧：圓 (同 LCD_Circle_Draw 的點) 從 start 度順時針到 end 度的那一段；
 *         LCD_Arc_Fill 扇形 (圓餅的一塊)：同一段實心，含圓心
 * @param  x, y, r     同 LCD_Circle_Draw
 * @param  start, end  角度：0 = 右、90 = 下、180 = 左、270 = 上 (順時針，同 LCD_Line_DrawAngle)；任何整數都可以
 *                     end < start 繞過 0 度 (300 → 60 = 右上到右下 120 度)；end - start >= 360 = 整個圓；
 *                     start = end 不畫
 * @return 無
 * @note   跟著畫筆旋轉 (兩個角度一起加)、翻面 (角度鏡射，圓弧方向反過來)；每個像素只畫一次
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawProgress(uint8_t percent) {
    LCD_Arc_Draw(LCD_CENTER_X, 40, 20, 180, 360);                          // 上半圓 (拱門)
    LCD_Arc_Fill(64, 32, 20, 270, (int16_t)(270 + percent * 360 / 100));   // 圓餅進度：從 12 點鐘順時針長
    LCD_Arc_Fill(20, 32, 10, 30, 330);                                     // 張嘴的小精靈
}
 * @endcode
 */
void LCD_Arc_Draw(int16_t x, int16_t y, int16_t r, int16_t start, int16_t end);
void LCD_Arc_Fill(int16_t x, int16_t y, int16_t r, int16_t start, int16_t end); // 同 Draw，畫扇形  例：LCD_Arc_Fill(64, 32, 20, 0, 90);

/* ---------------------------------------------------------------------------
 * 3.4 曲線 (螺旋、玫瑰線)
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  螺旋 (阿基米德螺旋：每轉一圈往外 spacing 像素)
 * @param  x, y     圓心 = 起點 (不受錨點影響)
 * @param  spacing  相鄰兩圈的距離 (像素) 1 ~ LCD_WIDTH (乘上倍率後)；其他值不畫
 * @param  turns    圈數；0 不畫。終點在 (x + spacing x turns, y)
 * @return 無
 * @note   從圓心往右 (0 度) 順時針往外繞；跟著畫筆旋轉 (起點方向一起轉)、翻面 (左右翻或上下翻變逆時針，兩個都翻 = 轉 180 度)；畫法同 LCD_Polyline_Draw
 * @note   每步約 3 像素一段線：滿螢幕 7 圈約 210 段、約 15 ms，適合畫一次，不適合每幀重畫
 * @example LCD_Spiral_Draw(LCD_CENTER_X, LCD_CENTER_Y, 4, 7);   // 滿螢幕的螺旋
 */
void LCD_Spiral_Draw(int16_t x, int16_t y, int16_t spacing, uint8_t turns);

/**
 * @brief  玫瑰線 r = cos(m / n x θ) (花瓣曲線)
 * @param  x, y  圓心 (不受錨點影響)
 * @param  r     花瓣長度 (像素) 0 ~ LCD_ROSE_R_MAX；0 = 一點；其他值不畫
 * @param  m, n  k = m / n，各 1 ~ LCD_ROSE_K_MAX，自動約分 (2, 2 = 1, 1)；其他值不畫
 *               n = 1：m 奇數 m 瓣、m 偶數 2m 瓣；n > 1：花瓣互相交疊 (如 3, 2)
 * @return 無
 * @note   從 0 度方向 (右) 的花瓣尖開始；跟著畫筆旋轉、翻面；畫法同 LCD_Polyline_Draw
 * @note   每步約 2 像素一段線：n 越大曲線越長 (最多繞 9 圈；(7, 9) 繞 4.5 圈)，越花時間
 * @example
 * @code
LCD_Rose_Draw(LCD_CENTER_X, LCD_CENTER_Y, 30, 3, 1);   // 三瓣玫瑰
LCD_Rose_Draw(LCD_CENTER_X, LCD_CENTER_Y, 30, 2, 1);   // 四瓣
 * @endcode
 */
void LCD_Rose_Draw(int16_t x, int16_t y, int16_t r, uint8_t m, uint8_t n);

/* ---------------------------------------------------------------------------
 * 3.5 三角形、多邊形與折線
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  三角形：LCD_Triangle_Draw 空心；LCD_Triangle_Fill 實心 (包含 Draw 的外框)
 * @param  x0, y0  第一個頂點 (旋轉、翻面的軸)
 * @param  x1, y1  第二個頂點
 * @param  x2, y2  第三個頂點 (順序不限，可在螢幕外)
 * @return 無
 * @note   每條邊和 LCD_Line_Draw 畫同一條邊逐點相同；頂點只畫一次，INVERT 墨色畫兩次完全還原
 * @note   跟著畫筆翻面、旋轉 (繞第一點 (x0, y0))
 * @example
 * @code
LCD_Triangle_Draw(64, 10, 40, 50, 88, 50);
LCD_Triangle_Fill(0, 63, 20, 40, 40, 63);   // 左下角的山
 * @endcode
 */
void LCD_Triangle_Draw(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2);
void LCD_Triangle_Fill(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2); // 同 Draw，畫實心  例：LCD_Triangle_Fill(10, 50, 30, 10, 50, 50);

/**
 * @brief  多邊形 (最後一點自動連回第一點)：LCD_Polygon_Draw 空心；LCD_Polygon_Fill 實心 (包含 Draw 的外框)
 * @param  pts  頂點陣列 (陣列順序就是連線順序；可在螢幕外)；不受錨點影響；NULL 不動作
 * @param  n    頂點數 1 ~ LCD_POLYGON_MAX (1 = 一點、2 = 一條線)；其他值不動作
 * @return 無
 * @note   每條邊和 LCD_Line_Draw 畫同一條邊逐點相同；重疊的點只畫一次，INVERT 墨色畫兩次完全還原
 * @note   Fill：凹的也可以；邊互相交叉時用「非零環繞」規則 (同 Canvas / SVG 預設)：一筆畫的五角星中間也會填滿
 * @note   跟著畫筆翻面、旋轉 (繞第一點 pts[0])；陣列本身不會被改，畫完就可以改或釋放
 * @example
 * @code
static const LCD_Point ARROW[] = { {64, 8}, {84, 28}, {72, 28}, {72, 56}, {56, 56}, {56, 28}, {44, 28} };
LCD_Polygon_Draw(ARROW, 7);   // 向上的箭頭
LCD_Polygon_Fill(ARROW, 7);
 * @endcode
 */
void LCD_Polygon_Draw(const LCD_Point *pts, uint8_t n);
void LCD_Polygon_Fill(const LCD_Point *pts, uint8_t n);         // 同 Draw，畫實心  例：LCD_Polygon_Fill(pts, 5);

/**
 * @brief  折線：依序連起來，不連回第一點 (畫曲線圖、波形)
 * @param  pts  點陣列 (可在螢幕外)；不受錨點影響
 * @param  n    點數 1 ~ 255 (1 = 一點、2 = 一條線)；0 或 NULL 不動作
 * @return 無
 * @note   每 LCD_POLYGON_MAX 點內重疊的點只畫一次；INVERT 墨色時，相隔超過 LCD_POLYGON_MAX 點的線段
 *         除了接點以外又重疊的地方會抵消 (同分開畫多條 LCD_Line_Draw)
 * @note   跟著畫筆翻面、旋轉 (繞第一點 pts[0])；陣列本身不會被改
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawWave(const uint16_t adc[LCD_WIDTH]) {
    static LCD_Point wave[LCD_WIDTH];
    int16_t i;
    for (i = 0; i < LCD_WIDTH; i++) {
        wave[i].x = i;
        wave[i].y = (int16_t)(63 - adc[i] / 64u);   // 12-bit ADC 換成 0 ~ 63
    }
    LCD_Polyline_Draw(wave, LCD_WIDTH);   // 128 個 ADC 樣本畫成波形
}
 * @endcode
 */
void LCD_Polyline_Draw(const LCD_Point *pts, uint8_t n);

/* ---------------------------------------------------------------------------
 * 3.6 正多邊形、星形與心形
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  正多邊形：LCD_NGon_Draw 空心；LCD_NGon_Fill 實心 (包含 Draw 的外框)
 * @param  x, y   中心 (不受錨點影響)
 * @param  r      中心到頂點的距離；0 = 一點，< 0 不畫
 * @param  sides  邊數 LCD_NGON_MIN ~ LCD_POLYGON_MAX (3 ~ 12)；其他值不動作
 * @return 無
 * @note   底邊水平：三角形尖朝上、四邊形是正的、六邊形上下是平的；跟著畫筆旋轉 (LCD_Pen_SetRotate，繞中心)、翻面
 * @example
 * @code
LCD_NGon_Draw(LCD_CENTER_X, LCD_CENTER_Y, 20, 6);   // 六邊形
LCD_Pen_SetRotate(45);
LCD_NGon_Fill(64, 32, 10, 4);                        // 菱形
LCD_Pen_Reset();
 * @endcode
 */
void LCD_NGon_Draw(int16_t x, int16_t y, int16_t r, uint8_t sides);
void LCD_NGon_Fill(int16_t x, int16_t y, int16_t r, uint8_t sides); // 同 Draw，畫實心  例：LCD_NGon_Fill(64, 32, 15, 6);

/**
 * @brief  星形：尖角 (外半徑 r) 與凹角 (內半徑 r_inner) 交替，第一個尖角朝正上方；
 *         LCD_Star_Draw 空心；LCD_Star_Fill 實心 (包含 Draw 的外框)
 * @param  x, y     中心 (不受錨點影響)
 * @param  r        中心到尖角；< 0 不畫
 * @param  r_inner  中心到凹角 (r_inner > r 也可以，凹凸對調)；< 0 不畫
 * @param  points   尖角數 LCD_STAR_MIN ~ LCD_STAR_MAX (2 ~ 6)；其他值不動作
 * @return 無
 * @note   r_inner = r x cos(m x 180 / n) / cos((m - 1) x 180 / n) 時，每條邊和隔 m 個尖角的連線重合 (標準正星形)：
 *         五角星 (m = 2) r_inner ≈ 0.382 r、六角星 (兩個三角形疊成) ≈ 0.577 r、四角星 (m = 2) = 0 (十字)；
 *         其他比例自由給 (例：四角閃光 r_inner ≈ 0.3 r)。跟著畫筆旋轉 (繞中心)、翻面
 * @example
 * @code
LCD_Star_Fill(LCD_CENTER_X, LCD_CENTER_Y, 26, 10, 5);   // 五角星 (10 ≈ 26 x 0.382)
LCD_Star_Draw(64, 32, 20, 12, 6);                        // 六角星 (12 ≈ 20 x 0.577)
 * @endcode
 */
void LCD_Star_Draw(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points);
void LCD_Star_Fill(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points); // 同 Draw，畫實心  例：LCD_Star_Fill(64, 32, 15, 6, 5);

/**
 * @brief  心形 (兩個圓 + 下方 V 字)：LCD_Heart_Draw 空心 (外框 1 像素)；LCD_Heart_Fill 實心 (包含 Draw 的外框)
 * @param  x, y  外框正中 (不受錨點影響)
 * @param  r     半寬：寬 = 2r + 1、高約 1.75r；r >= 4 才看得出心形 (更小是一團)；0 = 一點；
 *               < 0 或 > LCD_HEART_R_MAX 不畫
 * @return 無
 * @note   跟著畫筆旋轉 (繞中心)；上下翻面 = 轉 180 度 (左右對稱，左右翻看不出來)
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawHp(uint8_t hp) {
    uint8_t i;
    for (i = 0; i < hp; i++) {
        LCD_Heart_Fill((int16_t)(6 + i * 12), 6, 5);   // 血量
    }
    LCD_Heart_Draw(LCD_CENTER_X, LCD_CENTER_Y, 20);
}
 * @endcode
 */
void LCD_Heart_Draw(int16_t x, int16_t y, int16_t r);
void LCD_Heart_Fill(int16_t x, int16_t y, int16_t r);           // 同 Draw，畫實心  例：LCD_Heart_Fill(64, 32, 10);

/* ============================================================================
 * 4. 圖片 (立即畫，阻塞，主程式或每幀掛鉤裡呼叫)
 * ============================================================================
 */
/**
 * @brief  畫圖片：位元 1 用畫筆墨色、位元 0 用畫筆底色 (預設白 = 不透明方框；LCD_PAPER_NONE = 透明)；
 *         翻面、放大、旋轉也跟畫筆 (LCD_Pen_SetFlip / LCD_Pen_SetScale / LCD_Pen_SetRotate)
 * @param  x, y  圖片方框 (放大後) 上錨點那一點的座標 (錨點跟畫筆，預設左上角)；y 不必對齊 8
 * @param  img   &圖片名稱；NULL、data 為 NULL 或寬高 <= 0 不畫
 * @return 無
 * @note   整個 byte 一起搬 (一次 8 列)：全螢幕圖約 0.08ms；32x32 圖示 y 對齊 8 且預設畫筆約 0.03ms，
 *         其他墨色 / 位置 / 翻面約 0.2ms，放大 2 倍約 1.3ms；放大到蓋滿全螢幕約 1.4ms；
 *         旋轉是逐點反推，比較慢：32x32 轉 30 度約 4.3ms、再放大 2 倍約 11ms
 * @note   畫的當下就讀完 img，之後可以改陣列 (要畫在物件上、一直跟著動，請用 LCD_Obj_NewImage)
 * @example LCD_Image_Draw(0, 24, &LCD_ICON_LOCK);   // 內建圖示
 */
void LCD_Image_Draw(int16_t x, int16_t y, const LCD_Image *img);

/* ============================================================================
 * 5. 文字 (立即畫，阻塞，主程式或每幀掛鉤裡呼叫)
 * ============================================================================
 */

/* ---------------------------------------------------------------------------
 * 5.1 字型
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  設定字型 (之後的文字都用它)
 * @param  font  &LCD_FONT_8X16 (預設) / &LCD_FONT_5X7 / &LCD_FONT_3X5 / &自訂字型；
 *               NULL 或欄位不合理 (data 為 NULL、寬高 0、first > last、步距 < 字寬、行高 < 字高) 不動作
 * @return 無
 * @note   只記指標：自訂字型的 LCD_Font 與字形陣列要一直有效 (宣告成 static const)；LCD_Pen_Reset 回到 8x16
 * @example LCD_Pen_SetFont(&LCD_FONT_5X7);
 */
void LCD_Pen_SetFont(const LCD_Font *font);

/**
 * @brief  查詢字型
 * @return 目前字型的位址，不會是 NULL (預設為 &LCD_FONT_8X16)
 * @example
 * @code
const LCD_Font *old = LCD_Pen_GetFont();
LCD_Pen_SetFont(&LCD_FONT_3X5);
LCD_Text_PrintXY(0, 58, "V1.0");
LCD_Pen_SetFont(old);
 * @endcode
 */
const LCD_Font *LCD_Pen_GetFont(void);

/* ---------------------------------------------------------------------------
 * 5.2 文字量測
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  目前字型與倍率下有幾行 (行高 = 字型行高 x 倍率)
 * @return 8x16 為 4 (2 倍 2)、5x7 為 8 (2 倍 4)；一行比螢幕高時 0
 * @example
 * @code
for (uint8_t line = 0; line < LCD_Text_GetLineCount(); line++) {
    LCD_Text_PrintfLine(line, LCD_ALIGN_LEFT, "LINE %d", (int)line);
}
 * @endcode
 */
uint8_t LCD_Text_GetLineCount(void);

/**
 * @brief  目前字型與倍率下每行幾個字
 * @return 8x16 為 16 (2 倍 8)、5x7 為 21 (2 倍 10)；一個字比螢幕寬時 0
 * @example LCD_Text_PrintLine(0, LCD_ALIGN_LEFT, (LCD_Text_GetLineChars() >= 21u) ? "PLAYER ONE  READY" : "P1 READY");
 */
uint8_t LCD_Text_GetLineChars(void);

/**
 * @brief  量字串方框的寬高 (不畫)，自訂排版用 (例：在文字後面先畫底框)
 * @param  str  要量的字串 (最多 LCD_TEXT_MAX_CHARS 字)；NULL 或 "" 得 (0, 0)
 * @return 寬高 (.w, .h，像素，含倍率)
 * @note   純計算，照目前字型與倍率；不考慮旋轉
 * @example
 * @code
LCD_Size s = LCD_Text_GetSize("PAUSE");         // 8x16：s.w = 40、s.h = 16
LCD_Rect_Draw(0, 0, (int16_t)(s.w + 4), (int16_t)(s.h + 4));
LCD_Text_PrintXY(2, 2, "PAUSE");                // 字外面加一圈框
 * @endcode
 */
LCD_Size LCD_Text_GetSize(const char *str);

/* ---------------------------------------------------------------------------
 * 5.3 任意位置文字
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  在 (x, y) 畫一串字 (不換行)：字型、墨色、底色、倍率、錨點、翻面、旋轉都照畫筆
 *         底色只塗字串方框 (見 0.9 字型說明)，底色 LCD_PAPER_NONE = 透明 (只畫筆畫)
 *         LCD_Text_PrintXY 直接印 str；LCD_Text_PrintfXY 先用 printf 格式化 fmt 再印
 * @param  x, y  錨點座標 (預設左上角)
 * @param  str   字串 (最多 LCD_TEXT_MAX_CHARS 字，超出螢幕的部分裁切)；NULL 或 "" 不動作
 * @param  fmt, ...  printf 格式，結果最多 LCD_PRINTF_MAX_CHARS 字元；fmt 為 NULL 不動作
 * @return 無
 * @note   "Score:123" (9 字，不含送出)：8x16 y 對齊 8 的倍數 0.16ms、其他 y 0.41ms；5x7 0.23ms；放大 2 倍 1.1ms
 * @note   旋轉 (LCD_Pen_SetRotate)：整串字繞錨點 (x, y) 順時針轉，同 LCD_Image_Draw 轉圖片 (90° 倍數逐點精準，其他角度會有鋸齒)；
 *         底色不是 LCD_PAPER_NONE 時轉過去的字串方框都塗底色；轉了比較慢 (逐點反推)，LCD_Text_GetSize 仍是沒轉的寬高
 * @note   翻面 (LCD_Pen_SetFlip)：整串字當一張圖翻 (左右翻 = 鏡像字)，方框位置不變；和旋轉一起用時先翻再轉
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawHud(int hp) {
    LCD_Text_PrintfXY(0, 0, "HP %3d", hp);
    LCD_Pen_SetAnchor(LCD_ANCHOR_MC);
    LCD_Text_PrintXY(LCD_CENTER_X, LCD_CENTER_Y, "PAUSE");
    LCD_Pen_SetRotate(270);
    LCD_Text_PrintXY(8, 32, "85%");   // 直立的字 (由下往上讀)
    LCD_Pen_Reset();
}
 * @endcode
 */
void LCD_Text_PrintXY(int16_t x, int16_t y, const char *str);
void LCD_Text_PrintfXY(int16_t x, int16_t y, const char *fmt, ...); // 同 PrintXY，先 printf 格式化  例：LCD_Text_PrintfXY(0, 0, "HP %d", hp);

/**
 * @brief  同 LCD_Text_PrintXY，但這一次用 anchor 當錨點；畫筆的錨點不變 (不用設回 TL)
 *         其他設定 (字型、墨色、底色、倍率、翻面、旋轉) 照畫筆；旋轉 / 翻面的軸是這個錨點
 * @param  x, y    錨點座標
 * @param  anchor  LCD_ANCHOR_TL ~ LCD_ANCHOR_BR；無效 (> 8) 不動作
 * @param  str     同 LCD_Text_PrintXY；NULL 或 "" 不動作
 * @param  fmt, ...  printf 格式，結果最多 LCD_PRINTF_MAX_CHARS 字元；fmt 為 NULL 不動作
 * @return 無
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowGameOver(int score) {
    LCD_Text_PrintAt(LCD_CENTER_X, 27, LCD_ANCHOR_MC, "GAME OVER");          // 一行置中，不動畫筆錨點
    LCD_Text_PrintfAt(LCD_WIDTH, 0, LCD_ANCHOR_TR, "%d", score);              // 右上角靠右
    LCD_Text_PrintXY(0, 0, "HI");                                            // 之後照樣是左上角
}
 * @endcode
 */
void LCD_Text_PrintAt(int16_t x, int16_t y, LCD_Anchor anchor, const char *str);
void LCD_Text_PrintfAt(int16_t x, int16_t y, LCD_Anchor anchor, const char *fmt, ...); // 同 PrintAt，先 printf 格式化

/* ---------------------------------------------------------------------------
 * 5.4 整行文字與跑馬燈
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  印一整行文字：整行重畫 (底色塗滿整行、清掉殘影)，其他行不動；字型、墨色、底色、倍率照畫筆 (錨點、翻面、旋轉不影響)
 *         底色 LCD_PAPER_NONE 時不清行，只畫筆畫；黑底白字 = LCD_Pen_SetInk(LCD_INK_WHITE) + LCD_Pen_SetPaper(LCD_INK_BLACK)
 *         LCD_Text_PrintLine 直接印 str；LCD_Text_PrintfLine 先用 printf 格式化 fmt 再印
 * @param  line   第幾行，0 ~ LCD_Text_GetLineCount() - 1 (8x16 為 0 ~ 3、5x7 為 0 ~ 7)；超出不動作
 * @param  align  LCD_ALIGN_LEFT 靠左 / LCD_ALIGN_CENTER 置中 / LCD_ALIGN_RIGHT 靠右；其他值不動作
 * @param  str    字串，超過每行字數截斷；NULL 不動作，"" = 清成空行
 * @param  fmt, ...  printf 格式，結果最多 LCD_PRINTF_MAX_CHARS 字元；fmt 為 NULL 不動作
 * @return 無
 * @note   "Score:123" (不含送出)：8x16 0.22ms、黑底白字 0.39ms、5x7 0.24ms、放大 2 倍 1.1ms
 * @example
 * @code
#include "Modules/Board.h"

void App_DrawTitle(int score) {
    LCD_Text_PrintLine(0, LCD_ALIGN_CENTER, "Ultimate Guess");
    LCD_Text_PrintfLine(1, LCD_ALIGN_LEFT, "Score:%3d", score);
}
 * @endcode
 */
void LCD_Text_PrintLine(uint8_t line, LCD_Align align, const char *str);
void LCD_Text_PrintfLine(uint8_t line, LCD_Align align, const char *fmt, ...); // 同 PrintLine，先 printf 格式化  例：LCD_Text_PrintfLine(1, LCD_ALIGN_LEFT, "T=%d", t);

/* --- 跑馬燈：一行放不下的字串 (例：長曲名) 往左捲動；放得下的照常顯示、不捲 ---
 * 主迴圈每圈呼叫 LCD_Text_MarqueePos 算位置，位置變了才重畫 (每 LCD_MARQUEE_STEP_MS 一次)，不必自己數時間
 *   uint16_t pos = LCD_Text_MarqueePos(title, LCD_Text_GetLineChars(), Board_GetTime_ms() - shown_ms);
 *   if (pos != last_pos) { last_pos = pos; LCD_Text_PrintLineMarquee(0, LCD_ALIGN_LEFT, title, pos); } */

/**
 * @brief  跑馬燈現在該從第幾個字開始顯示：開頭停 LCD_MARQUEE_HOLD_MS，之後每 LCD_MARQUEE_STEP_MS 捲一字，
 *         捲完 (結尾後空 LCD_MARQUEE_GAP 格接回開頭) 再停，一直循環 (第二輪起開頭多停一步：HOLD + STEP)
 * @param  str         字串；NULL 或不超過 cols 字回傳 0 (不捲)
 * @param  cols        顯示幾格 (整行用 LCD_Text_GetLineChars())
 * @param  elapsed_ms  開始顯示這個字串到現在幾 ms (換字串時把起點重設，才會從頭開始；
 *                     「位置變了才重畫」的寫法換字串時也要強制重畫一次，位置可能剛好一樣)
 * @return 起始位置 0 ~ strlen(str) + LCD_MARQUEE_GAP - 1，交給 LCD_Text_PrintLineMarquee / LCD_Text_MarqueeCopy
 * @note   純計算，不畫；任何地方都可呼叫
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowTitle(const char *title, uint32_t shown_ms) {
    static uint16_t last_pos = 0xFFFFu;
    uint16_t pos = LCD_Text_MarqueePos(title, LCD_Text_GetLineChars(), Board_GetTime_ms() - shown_ms);
    if (pos != last_pos) {
        last_pos = pos;
        LCD_Text_PrintLineMarquee(0, LCD_ALIGN_LEFT, title, pos);
    }
}
 * @endcode
 */
uint16_t LCD_Text_MarqueePos(const char *str, uint8_t cols, uint32_t elapsed_ms);

/**
 * @brief  同 LCD_Text_PrintLine，但字串超過每行字數時改成靠左顯示從第 pos 個字開始的一段 (跑馬燈)
 * @param  line, align  同 LCD_Text_PrintLine；align 只在放得下 (不捲) 時有用
 * @param  str          字串；NULL 不動作
 * @param  pos          LCD_Text_MarqueePos 的結果 (放得下時不管 pos)
 * @return 無
 * @note   每行最多 LCD_PRINTF_MAX_CHARS (31) 字：3x5 一行 32 字，捲動時最右一格空白
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowSong(const char *title, uint16_t pos) {
    LCD_Text_PrintLineMarquee(0, LCD_ALIGN_LEFT, title, pos);
}
 * @endcode
 */
void LCD_Text_PrintLineMarquee(uint8_t line, LCD_Align align, const char *str, uint16_t pos);

/**
 * @brief  取出跑馬燈的一段 (cols 字 + 結尾 0) 放進 buf，自己決定畫在哪 (例：清單裡選到的那一列、LCD_Text_PrintXY)
 * @param  buf   [out] 至少 cols + 1 bytes；NULL 不動作
 * @param  cols  幾格；str 不超過 cols 字時照抄 str (不補空白)
 * @param  str   字串；NULL 當成 ""
 * @param  pos   LCD_Text_MarqueePos 的結果
 * @return 無
 * @note   只寫 buf，不畫
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowRow(const char *title, uint16_t pos) {
    char row[21];
    LCD_Text_MarqueeCopy(row, 20, title, pos);
    LCD_Text_PrintXY(6, 16, row);
}
 * @endcode
 */
void LCD_Text_MarqueeCopy(char *buf, uint8_t cols, const char *str, uint16_t pos);

/* ---------------------------------------------------------------------------
 * 5.5 左右兩欄與精簡印字
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  儀表板：一行分左右兩段，左段靠左、右段靠右，整行重畫 (畫筆設定同 LCD_Text_PrintLine)
 * @param  line         同 LCD_Text_PrintLine；超出不動作
 * @param  left, right  左段、右段；NULL 當成 ""，兩個都 NULL 不動作；右段 "" = 整行靠左
 * @return 無
 * @note   左右加起來達到每行字數 (中間至少要空一格) 時改成緊湊格式 "左:右" 靠左，再超過截斷
 *         (緊湊格式最多 LCD_PRINTF_MAX_CHARS (31) 字；3x5 一行 32 字，最後一格不用)
 * @example LCD_Text_PrintLR(2, "Temp", "25");   // "Temp          25"
 */
void LCD_Text_PrintLR(uint8_t line, const char *left, const char *right);

/**
 * @brief  同 LCD_Text_PrintLR，先用 printf 格式化，再用第一個 '\t' 切成左右兩段
 * @param  line      同 LCD_Text_PrintLine；超出不動作
 * @param  fmt, ...  printf 格式 (結果最多 LCD_PRINTF_MAX_CHARS 字元)，兩邊都可以放 %d 等變數；
 *                   只認第一個 '\t' (之後的 '\t' 顯示為空白)；沒有 '\t' 或 '\t' 後面是空的 = 整行靠左；fmt 為 NULL 不動作
 * @return 無
 * @note   '\t' 是在格式化之後才找，%s 帶進來的字串若含 '\t' 也會被當成分隔
 * @note   "CH%d\t%3d%%" (含格式化，不含送出)：8x16 0.49ms、黑底白字 0.59ms、5x7 0.48ms
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowVolume(int ch, int vol) {
    LCD_Text_PrintfLR(1, "CH%d\t%3d%%", ch, vol);   // "CH1          80%"
}
 * @endcode
 */
void LCD_Text_PrintfLR(uint8_t line, const char *fmt, ...);

/**
 * @brief  最精簡的印一行：固定 5x7 黑字白底、靠左，整行重畫；不看畫筆 (字型、墨色、倍率都不影響；網點例外：畫筆設了網點只寫一部分的點)
 *         用途：錯誤畫面等「不想為了印幾行字連結整套文字繪圖」的地方 (只多 5x7 字型表 + 本函式)
 * @param  line  第幾行，0 ~ 7 (每行 8 像素高、21 字)；超出不動作
 * @param  str   字串，超過 21 字截斷 (第 22 字只畫出左邊 2 欄)；NULL 不動作，"" = 清成空行；字型表以外的字元印成空白
 * @return 無
 * @note   和其他文字一樣是一批：沒有背景刷新時畫完立刻送出
 * @example LCD_Text_PrintBasic(0, "Stack too small!");
 */
void LCD_Text_PrintBasic(uint8_t line, const char *str);

/* ============================================================================
 * 6. 物件 (LCD_Obj_*) 與清單 (LCD_List_*) (建立後由背景刷新每幀重畫；只能在主程式呼叫)
 * ============================================================================
 */
/* --- 物件：建立一次，模組每幀自己重畫 (疊在背景與掛鉤上面)，直到 LCD_Obj_Delete ---
 * 建立時抄一份當下的畫筆 (墨色、錨點、翻面、倍率、旋轉…)，之後改畫筆不影響已建立的物件
 * 背景刷新沒開時，建立物件會自動開 LCD_FPS_AUTO (30fps；每次建立都檢查，自己 SetFPS(0) 後再建立也會開)；
 * 最後一個物件刪掉、也沒有掛鉤時，自動開的會關回去
 * (之後的立即畫又是畫完就送；之後自己呼叫過 LCD_Screen_SetFPS (任何值) 就不自動關)；
 * 沒有引擎模式時，每次改物件或立即畫都同步重畫整個螢幕 (約 2ms 起，物件越多越久)，一樣「建了就看得到」
 * 物件函式在掛鉤裡呼叫一律忽略 (New 回傳 NULL)；handle 為 NULL、已刪除或不是物件表裡的位址時，其他物件函式不動作
 * (已刪除的 handle 只在那一格還沒被新物件用掉時才無效：刪除後就把 handle 設成 NULL)
 * 以下 @param obj 都是物件 handle (LCD_Obj_New* 的回傳值)，上面這些無效情況不再逐一重寫 */

/* --- 物件的三層：每個物件 / 清單函式的 @brief 開頭標出它作用在哪一層 (設定標它改的層，查詢標它讀的層) ---
 *   [位置] 物件在螢幕上的一個點 (x, y)：建立時給、MoveTo / MoveBy 改、GetPosition 讀
 *   [方框] 物件在螢幕上佔的矩形：照錨點把位置換成左上角 (LCD_Obj_GetRect)；
 *          沒設 LCD_Obj_SetSize 時 = 內容的外接矩形，設了就只顯示方框裡的部分
 *   [內容] 方框裡畫的東西：圖、字、形狀、清單的行，畫法 (畫筆) 與捲動
 *   另外三個標籤：[物件] 整個物件 (建立、刪除、顯示、圖層、父子、複製)；[碰撞] 碰撞箱 (預設 = 方框) 與範圍判斷；
 *                 [鏡頭] 畫面看世界的哪一塊 (6.12；位置是世界座標，畫的時候才減掉鏡頭位置)
 *
 * --- 碰到邊界 (到頭) 怎麼辦：停住還是繞回；內容在方框裡 ([內容]) 和位置在範圍裡 ([位置]) 是兩件事 ---
 *   停在邊上：     內容 LCD_Obj_SetEdge(LCD_EDGE_CLAMP，預設)        位置 LCD_Obj_KeepInside
 *   不限制：       內容 LCD_Obj_SetEdge(LCD_EDGE_FREE)               位置 預設就是 (可以走出螢幕)
 *   從對邊接回來： 內容 LCD_Obj_SetEdge(LCD_EDGE_WRAP) 在方框裡轉圈   位置 LCD_Obj_SetWrapArea 物件走出去再從對邊進來
 *   比方框小時：   內容 LCD_Obj_SetContentAlign 貼齊方框的哪裡       位置 (只是一個點，沒有這個問題)
 *   一張一張、一行一行走的函式各有預設，另一種自己寫一行：
 *     LCD_Obj_SetFrame / MoveFrame  預設到頭繞回 (最後一張的下一張是第 0 張)   要停住：LCD_Obj_GetFrame 的例子 (播到第 3 張停住)
 *     LCD_List_MoveSelect           預設到頭繞回                                要停住：6.11「選擇到頭停住」
 *     LCD_List_ScrollLines          預設到頭停住                                要繞回：6.11「捲動到頭繞回」
 *     LCD_Camera_MoveTo / MoveBy    預設不限 (可以移到任何地方)                  要到地圖邊停住：LCD_Camera_SetBounds (6.12)
 *     清單的 LCD_Obj_SetEdge 只管像素捲動：設 LCD_EDGE_WRAP 只會讓行重複貼滿，不是一行一行繞回 */
/* ---------------------------------------------------------------------------
 * 6.1 物件狀態查詢：直接回傳結果，一組值 (座標、設定) 回傳 struct
 *     物件無效 (NULL、已刪除)、類型不對或在每幀掛鉤裡呼叫時，回傳各函式 @return 寫的查無值 (0、NULL、false…)
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [物件] 查詢物件類型
 * @param  obj  物件
 * @return LCD_OBJ_KIND_*；無效回傳 LCD_OBJ_KIND_INVALID
 * @example
 * @code
#include "Modules/Board.h"

bool App_IsText(const LCD_Obj *obj) {
    return LCD_Obj_GetType(obj) == LCD_OBJ_KIND_TEXT;
}
 * @endcode
 */
LCD_ObjKind LCD_Obj_GetType(const LCD_Obj *obj);

/**
 * @brief  [位置] 查詢物件位置：錨點那一點的座標 (MoveTo 的 x, y；有循環範圍時是繞回後的)，不是方框左上角
 * @param  obj  物件
 * @return 位置 (.x, .y)；無效回傳 (0, 0)
 * @note   要外框 (含錨點、旋轉) 請用 LCD_Obj_GetRect
 * @note   是物件自己的座標：用了鏡頭時是世界座標，畫面上的位置要再減 LCD_Camera_GetPosition() (見 6.12)
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowPos(const LCD_Obj *hero) {
    LCD_Point p = LCD_Obj_GetPosition(hero);
    LCD_Text_PrintfLine(3, LCD_ALIGN_LEFT, "X%d Y%d", (int)p.x, (int)p.y);
}
 * @endcode
 */
LCD_Point LCD_Obj_GetPosition(const LCD_Obj *obj);

/**
 * @brief  [物件] 物件自己是不是顯示中 (LCD_Obj_Show / Hide 設的)
 * @param  obj  物件
 * @return true = 顯示中；Hide 過或無效回傳 false
 * @note   父物件藏起來時子物件也看不到，這裡仍回傳子物件自己的狀態
 * @example
 * @code
#include "Modules/Board.h"

void App_Blink(LCD_Obj *cursor) {
    if (LCD_Obj_IsVisible(cursor)) LCD_Obj_Hide(cursor);
    else                           LCD_Obj_Show(cursor);
}
 * @endcode
 */
bool LCD_Obj_IsVisible(const LCD_Obj *obj);

/**
 * @brief  [物件] 查詢父物件 (LCD_Obj_SetParent 設的)
 * @param  obj  物件
 * @return 父物件；沒有父物件或無效回傳 NULL
 * @example
 * @code
#include "Modules/Board.h"

bool App_HasParent(const LCD_Obj *obj) {
    return LCD_Obj_GetParent(obj) != NULL;
}
 * @endcode
 */
LCD_Obj *LCD_Obj_GetParent(const LCD_Obj *obj);

/**
 * @brief  [物件] 查詢物件圖層 (LCD_Obj_SetLayer 設的)
 * @param  obj  物件
 * @return 圖層；無效回傳 0
 * @example
 * @code
#include "Modules/Board.h"

void App_BringUp(LCD_Obj *obj) {
    int8_t layer = LCD_Obj_GetLayer(obj);
    if (layer < INT8_MAX) {
        LCD_Obj_SetLayer(obj, (int8_t)(layer + 1));
    }
}
 * @endcode
 */
int8_t LCD_Obj_GetLayer(const LCD_Obj *obj);

/**
 * @brief  [內容] 一次查詢物件自己的畫筆設定
 * @param  obj  物件
 * @return 墨色、底色、錨點、翻面、倍率、旋轉、字型、網點 (font 為 NULL = 預設 8x16)；無效回傳全部 0
 * @note   要改用 LCD_Obj_SetInk 等
 * @example
 * @code
#include "Modules/Board.h"

void App_ToggleInvert(LCD_Obj *obj) {
    LCD_Obj_SetInk(obj, (LCD_Obj_GetStyle(obj).ink == LCD_INK_INVERT) ? LCD_INK_BLACK : LCD_INK_INVERT);
}
 * @endcode
 */
LCD_ObjStyle LCD_Obj_GetStyle(const LCD_Obj *obj);

/**
 * @brief  [內容] 查詢圖片物件目前的圖片
 * @param  obj  圖片 / 動畫物件
 * @return 目前圖片 (一般圖片或動畫目前那一張；建立時傳入的指標)；其他類型或無效回傳 NULL
 * @example
 * @code
#include "Modules/Board.h"

bool App_IsLocked(const LCD_Obj *icon) {
    return LCD_Obj_GetImage(icon) == &LCD_ICON_LOCK;
}
 * @endcode
 */
const LCD_Image *LCD_Obj_GetImage(const LCD_Obj *obj);

/**
 * @brief  [內容] 查詢動畫物件用的那一組圖片 (第幾張用 LCD_Obj_GetFrame)
 * @param  obj  動畫物件
 * @return 那一組 (建立時傳入的指標)；一般圖片、其他類型或無效回傳 NULL
 * @example
 * @code
#include "Modules/Board.h"

bool App_AtLastFrame(const LCD_Obj *obj) {
    const LCD_Frames *anim = LCD_Obj_GetAnimation(obj);
    return anim != NULL && LCD_Obj_GetFrame(obj) + 1 == anim->count;
}
 * @endcode
 */
const LCD_Frames *LCD_Obj_GetAnimation(const LCD_Obj *obj);

/**
 * @brief  [內容] 查詢文字物件內容
 * @param  obj  文字物件
 * @return 字串 (Flash 字串是原指標，RAM 字串指向文字池裡的複本)；其他類型或無效回傳 NULL
 * @note   改字或刪除物件後不可再使用
 * @example
 * @code
#include "Modules/Board.h"
#include <string.h>

bool App_SaysReady(const LCD_Obj *label) {
    const char *text = LCD_Obj_GetText(label);
    return text != NULL && strcmp(text, "READY") == 0;
}
 * @endcode
 */
const char *LCD_Obj_GetText(const LCD_Obj *obj);

/**
 * @brief  [內容] 查詢圖形的建立參數 (半徑、寬高、頂點陣列…)
 * @param  obj  物件
 * @return kind、是否實心、params 裡對應類型的參數 (其他欄位為 0)；多邊形 / 折線在 params.poly (頂點陣列與點數)；
 *         圖片、文字、清單的 params 全部 0；無效回傳 kind = LCD_OBJ_KIND_INVALID
 * @note   三角形與線的座標是相對物件位置的位移；其他尺寸為原始物件單位 (未乘倍率)
 * @example
 * @code
#include "Modules/Board.h"

int16_t App_CircleRadius(const LCD_Obj *ball) {
    LCD_ObjShape shape = LCD_Obj_GetShape(ball);
    return (shape.kind == LCD_OBJ_KIND_CIRCLE) ? shape.params.circle.r : -1;
}
 * @endcode
 */
LCD_ObjShape LCD_Obj_GetShape(const LCD_Obj *obj);

/* ---------------------------------------------------------------------------
 * 6.2 圖片物件與動畫
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [物件] 建立圖片物件：在 (x, y) 顯示 img，畫法抄建立當下的畫筆，之後背景每幀自動重畫
 * @param  x, y  位置 (照畫筆錨點)
 * @param  img   圖片；物件只記住指標，圖片要一直存在 (static / 全域，不能是區域變數)；NULL 或 data 為 NULL 回傳 NULL
 * @return 物件 handle；物件表滿 (LCD_OBJ_MAX 個) 或在每幀掛鉤裡呼叫回傳 NULL
 * @note   抄一份當下的畫筆；背景刷新沒開時自動開 LCD_FPS_AUTO
 * @example
 * @code
LCD_Obj *lock = LCD_Obj_NewImage(10, 20, &LCD_ICON_LOCK);
if (lock != NULL) {
    LCD_Obj_MoveBy(lock, 4, 0);
}
 * @endcode
 */
LCD_Obj *LCD_Obj_NewImage(int16_t x, int16_t y, const LCD_Image *img);

/**
 * @brief  [物件] 建立動畫物件：從第 0 張開始 (就是一個圖片物件，所有圖片物件的函式都能用)
 * @param  x, y  位置 (照畫筆錨點，同 LCD_Obj_NewImage)
 * @param  anim  一組動畫；物件只記住指標，要一直存在 (static const / 全域)；Bmp2C「匯出全部圖層為動畫」直接產生
 * @return 物件 handle；anim 為 NULL、0 張、有一張沒資料，或物件表滿 回傳 NULL
 * @note   換張用 LCD_Obj_SetFrame / LCD_Obj_MoveFrame，什麼時候換由程式決定 (EVERY_MS)；
 *         換張時錨點那一點不動；碰撞箱有設 LCD_Obj_SetHitbox 才不變，沒設時跟著每張圖的大小變
 * @example
 * @code
#include "Modules/Board.h"

static const uint8_t walk_a[8] = { 0x18, 0x3C, 0x7E, 0xFF, 0xFF, 0x7E, 0x3C, 0x18 };
static const uint8_t walk_b[8] = { 0x00, 0x18, 0x3C, 0x7E, 0x7E, 0x3C, 0x18, 0x00 };
static const LCD_Image kWalkImgs[2] = { LCD_IMAGE(8, 8, walk_a), LCD_IMAGE(8, 8, walk_b) };
static const LCD_Frames kWalk = LCD_FRAMES(kWalkImgs);

void App_Run(void) {
    LCD_Obj *hero = LCD_Obj_NewAnim(LCD_CENTER_X, LCD_CENTER_Y, &kWalk);
    while (hero != NULL) {
        EVERY_MS(walk, 200) {
            LCD_Obj_MoveFrame(hero, 1);   // 定時換下一張
        }
    }
}
 * @endcode
 */
LCD_Obj *LCD_Obj_NewAnim(int16_t x, int16_t y, const LCD_Frames *anim);

/**
 * @brief  [內容] 換一組動畫 (例如走路換成跳躍)：從第 0 張開始；一般圖片物件也可以，變成動畫物件
 * @param  obj   圖片 / 動畫物件；其他類型不動作
 * @param  anim  新的一組動畫 (要一直存在)；NULL / 0 張 / 有一張沒資料 不動作
 * @return 無
 * @note   錨點那一點不動；碰撞箱有設 LCD_Obj_SetHitbox 才不變，沒設時跟著新圖的大小變
 * @example
 * @code
#include "Modules/Board.h"

void App_Jump(LCD_Obj *hero, const LCD_Frames *jump) {
    LCD_Obj_SetAnim(hero, jump);
}
 * @endcode
 */
void LCD_Obj_SetAnim(LCD_Obj *obj, const LCD_Frames *anim);

/**
 * @brief  [內容] 動畫換張：LCD_Obj_SetFrame 跳到第 index 張；LCD_Obj_MoveFrame 往後 / 往前 delta 張
 *         超出範圍都自動繞回 (index = -1 是最後一張、count 是第 0 張；最後一張的下一張是第 0 張，同 LCD_List_MoveSelect)；
 *         要播到最後一張停住見 LCD_Obj_GetFrame 的例子
 * @param  obj    動畫物件；不是動畫物件不動作
 * @param  index  第幾張 (可負數、可超過張數，繞回)
 * @param  delta  往後幾張 (負數往前)
 * @return 無
 * @note   只改顯示哪一張，下一幀重畫；錨點那一點不動
 * @example
 * @code
#include "Modules/Board.h"

void App_Step(LCD_Obj *cat, bool restart) {
    if (restart) {
        LCD_Obj_SetFrame(cat, 0);    // 回到第一張
    } else {
        LCD_Obj_MoveFrame(cat, 1);   // 下一張
    }
}
 * @endcode
 */
void LCD_Obj_SetFrame(LCD_Obj *obj, int16_t index);
void LCD_Obj_MoveFrame(LCD_Obj *obj, int16_t delta);            // 往後 / 往前換幾張 (循環)  例：LCD_Obj_MoveFrame(man, 1);

/**
 * @brief  [內容] 動畫物件目前是第幾張
 * @param  obj  動畫物件
 * @return 0 ~ count - 1；不是動畫物件 (一般圖片、其他類型、無效) 回傳 -1
 * @example
 * @code
#include "Modules/Board.h"

void App_StopAtEnd(LCD_Obj *cat) {
    if (LCD_Obj_GetFrame(cat) != 3) {
        LCD_Obj_MoveFrame(cat, 1);   // 播到第 3 張停住
    }
}
 * @endcode
 */
int16_t LCD_Obj_GetFrame(const LCD_Obj *obj);

/* ---------------------------------------------------------------------------
 * 6.3 圖形物件
 *     參數與畫法跟立即畫 LCD_Rect_Draw / LCD_Rect_Fill ... 完全相同 (空心用 New、實心用 NewXxxFill)，
 *     只差建好之後會一直留在畫面上；回傳 handle，物件表滿或在每幀掛鉤裡呼叫回傳 NULL
 *     尺寸不合法 (例：寬 <= 0、半徑 < 0) 時照樣建立 (佔一格)，只是畫不出來
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [物件] 建立矩形物件：LCD_Obj_NewRect 空心、LCD_Obj_NewRectFill 實心 (同 LCD_Rect_Draw / LCD_Rect_Fill)
 * @param  x, y  位置 (照畫筆錨點)
 * @param  w, h  寬高
 * @return 物件 handle；表滿回傳 NULL
 * @note   抄一份當下的畫筆；跟著物件畫筆旋轉 (繞錨點)
 * @example
 * @code
LCD_Obj *paddle = LCD_Obj_NewRectFill(60, 58, 16, 3);
if (paddle != NULL) {
    LCD_Obj_MoveBy(paddle, -4, 0);   // 往左移
}
 * @endcode
 */
LCD_Obj *LCD_Obj_NewRect(int16_t x, int16_t y, int16_t w, int16_t h);
LCD_Obj *LCD_Obj_NewRectFill(int16_t x, int16_t y, int16_t w, int16_t h); // 同 NewRect，實心  例：LCD_Obj_NewRectFill(0, 0, 20, 10);

/**
 * @brief  [物件] 建立圓物件：LCD_Obj_NewCircle 空心、LCD_Obj_NewCircleFill 實心 (同 LCD_Circle_Draw / LCD_Circle_Fill)
 * @param  x, y  圓心
 * @param  r     半徑
 * @return 物件 handle；表滿回傳 NULL
 * @note   物件位置 = 圓心 (不受錨點影響)
 * @example
 * @code
LCD_Obj *ball = LCD_Obj_NewCircleFill(64, 32, 3);
if (ball != NULL) {
    LCD_Obj_MoveBy(ball, 1, 1);
}
 * @endcode
 */
LCD_Obj *LCD_Obj_NewCircle(int16_t x, int16_t y, int16_t r);
LCD_Obj *LCD_Obj_NewCircleFill(int16_t x, int16_t y, int16_t r); // 同 NewCircle，實心  例：LCD_Obj_NewCircleFill(64, 32, 6);

/**
 * @brief  [物件] 建立橢圓物件：LCD_Obj_NewEllipse 空心、LCD_Obj_NewEllipseFill 實心 (同 LCD_Ellipse_Draw / LCD_Ellipse_Fill)
 * @param  x, y    中心
 * @param  rx, ry  水平 / 垂直半徑
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉 (LCD_Obj_SetRotate，繞中心)
 * @example
 * @code
LCD_Obj *eye = LCD_Obj_NewEllipse(40, 20, 10, 5);
LCD_Obj_SetRotate(eye, 30);   // eye 為 NULL 時不動作
 * @endcode
 */
LCD_Obj *LCD_Obj_NewEllipse(int16_t x, int16_t y, int16_t rx, int16_t ry);
LCD_Obj *LCD_Obj_NewEllipseFill(int16_t x, int16_t y, int16_t rx, int16_t ry); // 同 NewEllipse，實心  例：LCD_Obj_NewEllipseFill(64, 32, 12, 6);

/**
 * @brief  [物件] 建立三角形物件：LCD_Obj_NewTriangle 空心、LCD_Obj_NewTriangleFill 實心 (同 LCD_Triangle_Draw / LCD_Triangle_Fill)
 * @param  x0, y0  第一個頂點 (物件位置)
 * @param  x1, y1  第二個頂點
 * @param  x2, y2  第三個頂點
 * @return 物件 handle；表滿回傳 NULL
 * @note   物件位置 = 第一點 (x0, y0)：LCD_Obj_MoveTo 移動第一點，另外兩點跟著平移
 * @example
 * @code
LCD_Obj *ship = LCD_Obj_NewTriangleFill(64, 50, 58, 62, 70, 62);
LCD_Obj_MoveTo(ship, 32, 50);
 * @endcode
 */
LCD_Obj *LCD_Obj_NewTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2);
LCD_Obj *LCD_Obj_NewTriangleFill(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2); // 同 NewTriangle，實心  例：LCD_Obj_NewTriangleFill(10, 50, 30, 10, 50, 50);

/**
 * @brief  [物件] 建立圓角矩形物件：LCD_Obj_NewRoundRect 空心、LCD_Obj_NewRoundRectFill 實心 (同 LCD_RoundRect_Draw / Fill)
 * @param  x, y  位置 (照畫筆錨點)
 * @param  w, h  寬高
 * @param  r     圓角半徑
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉 (繞錨點)
 * @example
 * @code
LCD_Obj *btn = LCD_Obj_NewRoundRect(34, 40, 60, 16, 4);   // 按鈕
LCD_Obj_SetInk(btn, LCD_INK_INVERT);
 * @endcode
 */
LCD_Obj *LCD_Obj_NewRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r);
LCD_Obj *LCD_Obj_NewRoundRectFill(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r); // 同 NewRoundRect，實心  例：LCD_Obj_NewRoundRectFill(10, 10, 40, 20, 4);

/**
 * @brief  [物件] 建立線物件 (同 LCD_Line_Draw)
 * @param  x0, y0  起點 (物件位置)
 * @param  x1, y1  終點
 * @return 物件 handle；表滿回傳 NULL
 * @note   物件位置 = 起點 (x0, y0)：LCD_Obj_MoveTo 移動起點，終點跟著平移
 * @example
 * @code
LCD_Obj *laser = LCD_Obj_NewLine(64, 50, 64, 0);
LCD_Obj_MoveBy(laser, 8, 0);
 * @endcode
 */
LCD_Obj *LCD_Obj_NewLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1);

/**
 * @brief  [物件] 建立圓弧物件：LCD_Obj_NewArc 圓弧、LCD_Obj_NewArcFill 扇形 (同 LCD_Arc_Draw / LCD_Arc_Fill)
 * @param  x, y        圓心
 * @param  r           半徑
 * @param  start, end  角度 (同 LCD_Arc_Draw)
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉 (LCD_Obj_SetRotate)：兩個角度一起加
 * @example
 * @code
LCD_Obj *pac = LCD_Obj_NewArcFill(20, 32, 8, 30, 330);   // 張嘴的小精靈
LCD_Obj_SetRotate(pac, 180);                              // 轉向左
 * @endcode
 */
LCD_Obj *LCD_Obj_NewArc(int16_t x, int16_t y, int16_t r, int16_t start, int16_t end);
LCD_Obj *LCD_Obj_NewArcFill(int16_t x, int16_t y, int16_t r, int16_t start, int16_t end); // 同 NewArc，扇形  例：LCD_Obj_NewArcFill(64, 32, 20, 0, 90);

/**
 * @brief  [物件] 建立螺旋物件 (同 LCD_Spiral_Draw)
 * @param  x, y     圓心
 * @param  spacing  相鄰兩圈的距離 (同 LCD_Spiral_Draw)
 * @param  turns    圈數
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉；大螺旋每幀重畫很花時間 (滿螢幕 7 圈約 15 ms)，物件數多時用小的
 * @example
 * @code
LCD_Obj *vortex = LCD_Obj_NewSpiral(64, 32, 3, 4);
LCD_Obj_SetRotate(vortex, 45);   // 設定螺旋角度
 * @endcode
 */
LCD_Obj *LCD_Obj_NewSpiral(int16_t x, int16_t y, int16_t spacing, uint8_t turns);

/**
 * @brief  [物件] 建立玫瑰線物件 (同 LCD_Rose_Draw)
 * @param  x, y  圓心
 * @param  r     花瓣長度
 * @param  m, n  k = m / n (同 LCD_Rose_Draw)
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉 (繞圓心)
 * @example
 * @code
LCD_Obj *flower = LCD_Obj_NewRose(64, 32, 20, 5, 1);
LCD_Obj_SetRotate(flower, 30);   // 設定玫瑰線角度
 * @endcode
 */
LCD_Obj *LCD_Obj_NewRose(int16_t x, int16_t y, int16_t r, uint8_t m, uint8_t n);

/**
 * @brief  [物件] 建立正多邊形物件：LCD_Obj_NewNGon 空心、LCD_Obj_NewNGonFill 實心 (同 LCD_NGon_Draw / LCD_NGon_Fill)
 * @param  x, y   中心
 * @param  r      中心到頂點的距離
 * @param  sides  邊數
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉 (繞中心)
 * @example
 * @code
LCD_Obj *gem = LCD_Obj_NewNGonFill(64, 32, 6, 6);
LCD_Obj_SetRotate(gem, 30);
 * @endcode
 */
LCD_Obj *LCD_Obj_NewNGon(int16_t x, int16_t y, int16_t r, uint8_t sides);
LCD_Obj *LCD_Obj_NewNGonFill(int16_t x, int16_t y, int16_t r, uint8_t sides); // 同 NewNGon，實心  例：LCD_Obj_NewNGonFill(64, 32, 15, 6);

/**
 * @brief  [物件] 建立星形物件：LCD_Obj_NewStar 空心、LCD_Obj_NewStarFill 實心 (同 LCD_Star_Draw / LCD_Star_Fill)
 * @param  x, y     中心
 * @param  r        中心到尖角
 * @param  r_inner  中心到凹角
 * @param  points   尖角數
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉 (繞中心)
 * @example
 * @code
LCD_Obj *coin = LCD_Obj_NewStarFill(100, 20, 6, 2, 5);
LCD_Obj_MoveBy(coin, 0, 1);   // 往下掉
 * @endcode
 */
LCD_Obj *LCD_Obj_NewStar(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points);
LCD_Obj *LCD_Obj_NewStarFill(int16_t x, int16_t y, int16_t r, int16_t r_inner, uint8_t points); // 同 NewStar，實心  例：LCD_Obj_NewStarFill(64, 32, 15, 6, 5);

/**
 * @brief  [物件] 建立心形物件：LCD_Obj_NewHeart 空心、LCD_Obj_NewHeartFill 實心 (同 LCD_Heart_Draw / LCD_Heart_Fill)
 * @param  x, y  外框正中
 * @param  r     半寬
 * @return 物件 handle；表滿回傳 NULL
 * @note   跟著物件畫筆旋轉 (繞中心)
 * @example
 * @code
LCD_Obj *life = LCD_Obj_NewHeartFill(6, 6, 5);
LCD_Obj_Hide(life);   // 扣血時藏起來
 * @endcode
 */
LCD_Obj *LCD_Obj_NewHeart(int16_t x, int16_t y, int16_t r);
LCD_Obj *LCD_Obj_NewHeartFill(int16_t x, int16_t y, int16_t r); // 同 NewHeart，實心  例：LCD_Obj_NewHeartFill(64, 32, 10);

/**
 * @brief  [物件] 建立多邊形物件：LCD_Obj_NewPolygon 空心、LCD_Obj_NewPolygonFill 實心 (同 LCD_Polygon_Draw / LCD_Polygon_Fill)
 * @param  pts  頂點陣列；物件只記住指標，陣列要一直存在 (static / 全域，同圖片)；
 *              改了陣列內容要呼叫 LCD_Obj_SetPoints 通知物件，畫面才會更新
 * @param  n    頂點數 1 ~ LCD_POLYGON_MAX；NULL 或其他值回傳 NULL
 * @return 物件 handle；參數不合法或表滿回傳 NULL
 * @note   物件位置 = 建立時的第一點：LCD_Obj_MoveTo 把整個形狀平移到第一點在 (x, y)
 * @example
 * @code
static const LCD_Point SHIP[] = { {64, 40}, {70, 52}, {64, 49}, {58, 52} };
LCD_Obj *ship = LCD_Obj_NewPolygonFill(SHIP, 4);
LCD_Obj_MoveTo(ship, 20, 40);
 * @endcode
 */
LCD_Obj *LCD_Obj_NewPolygon(const LCD_Point *pts, uint8_t n);
LCD_Obj *LCD_Obj_NewPolygonFill(const LCD_Point *pts, uint8_t n); // 同 NewPolygon，實心  例：LCD_Obj_NewPolygonFill(pts, 5);

/**
 * @brief  [物件] 建立折線物件 (同 LCD_Polyline_Draw)
 * @param  pts  點陣列；物件只記住指標，陣列要一直存在 (同 LCD_Obj_NewPolygon)
 * @param  n    點數 1 ~ 255；0 或 pts 為 NULL 回傳 NULL
 * @return 物件 handle；參數不合法或表滿回傳 NULL
 * @note   物件位置 = 建立時的第一點；改陣列內容後呼叫 LCD_Obj_SetPoints
 * @example
 * @code
#include "Modules/Board.h"

static LCD_Point wave[LCD_WIDTH];

LCD_Obj *App_NewScope(void) {
    int16_t i;
    for (i = 0; i < LCD_WIDTH; i++) {
        wave[i].x = i;
        wave[i].y = LCD_CENTER_Y;
    }
    return LCD_Obj_NewPolyline(wave, LCD_WIDTH);   // 改內容見 LCD_Obj_SetPoints
}
 * @endcode
 */
LCD_Obj *LCD_Obj_NewPolyline(const LCD_Point *pts, uint8_t n);

/**
 * @brief  [內容] 多邊形 / 折線物件：換頂點陣列或點數，或通知「陣列內容改過了」(畫面在這之後才更新)
 * @param  obj  多邊形 / 折線物件；其他類型不動作
 * @param  pts  頂點陣列 (要一直存在)；NULL 不動作
 * @param  n    點數：多邊形 1 ~ LCD_POLYGON_MAX、折線 1 ~ 255；其他值不動作
 * @return 無
 * @note   MoveTo 移過的距離保留：位置 = 新的第一點 + 移過的距離；子物件不跟著動 (這不是移動)
 * @note   改陣列的那段包在 LCD_Screen_BeginUpdate / EndUpdate 裡，背景刷新才不會畫到改一半的點
 * @example
 * @code
#include "Modules/Board.h"

void App_UpdateScope(LCD_Obj *scope, LCD_Point wave[LCD_WIDTH]) {
    int16_t i;
    LCD_Screen_BeginUpdate();
    for (i = 0; i < LCD_WIDTH; i++) {
        wave[i].y = (int16_t)VR1_Map(VR1_ReadRaw(), LCD_HEIGHT - 1, 0, VR1_CURVE_LINEAR);
    }
    LCD_Obj_SetPoints(scope, wave, LCD_WIDTH);
    LCD_Screen_EndUpdate();
}
 * @endcode
 */
void LCD_Obj_SetPoints(LCD_Obj *obj, const LCD_Point *pts, uint8_t n);

/* ---------------------------------------------------------------------------
 * 6.4 文字物件
 * ---------------------------------------------------------------------------
 */
/* --- 文字物件：字串存在哪裡，決定要不要佔「文字池」 ---
 *   Flash 字串：直接記住指標，不佔文字池、不限長度
 *     - 字面字串              LCD_Obj_NewText(0, 0, "Score:")
 *     - static const 陣列     static const char kTitle[] = "MENU";
 *     - 全域 const 陣列       const char kHint[] = "Press 5";   (寫在函式外面)
 *   RAM 字串：複製一份進文字池 (每格最多 LCD_TEXT_POOL_CHARS 字，超過截斷)
 *     - 區域陣列 (含函式裡「非 static」的 const 陣列)   char buf[16]; sprintf(buf, ...);
 *     - LCD_Obj_SetTextf 格式化的結果
 *   同一個物件反覆 SetText / SetTextf 都寫回它自己那一格，不會越用越多；Delete 或改成 Flash 字串時格子放回
 *   文字池滿了：NewText 回傳 NULL (不建立)、SetText / SetTextf 不動作 (畫面維持舊字)
 *     → 先檢查：固定文字改字面字串、同一個物件用 SetTextf 更新 (不要在迴圈裡一直 NewText)、
 *       不用的物件 Delete、不會變也不會動的字改用 LCD_Text_PrintLine (畫進背景，不佔物件也不佔文字池)
 *     → 真的不夠才調大 0.10 的 LCD_TEXT_POOL_SLOTS (每多一格多 LCD_TEXT_POOL_CHARS + 2 bytes RAM) */
/**
 * @brief  [物件] 建立文字物件 (畫法同 LCD_Text_PrintXY：字型、墨色、底色、倍率、錨點照建立時的畫筆)
 * @param  x, y  位置 (照畫筆錨點)
 * @param  str   字串；Flash 字串只記指標，RAM 字串複製進文字池 (見上方說明)；NULL 回傳 NULL
 * @return 物件 handle；物件表滿，或 RAM 字串而文字池滿 (LCD_TEXT_POOL_SLOTS 格) 回傳 NULL
 * @note   跟著物件畫筆旋轉 (LCD_Obj_SetRotate，繞錨點，同 LCD_Text_PrintXY)；外接矩形是轉過去的範圍
 * @example
 * @code
LCD_Obj *title = LCD_Obj_NewText(0, 0, "Score:");   // 字面字串：不佔文字池
LCD_Obj_SetFont(title, &LCD_FONT_5X7);
 * @endcode
 */
LCD_Obj *LCD_Obj_NewText(int16_t x, int16_t y, const char *str);

/**
 * @brief  [內容] 改文字物件的字串：LCD_Obj_SetText 直接用 str (規則同 LCD_Obj_NewText)；
 *         LCD_Obj_SetTextf 先用 printf 格式化 (結果一定是 RAM 字串，佔物件自己的那一格文字池)
 * @param  obj       文字物件；不是文字物件不動作
 * @param  str       字串；NULL 不動作
 * @param  fmt, ...  printf 格式，結果最多 LCD_TEXT_POOL_CHARS 字 (超過截斷)；fmt 為 NULL 不動作
 * @return 無
 * @note   RAM 字串而文字池滿：不動作，畫面維持舊字 (見上方說明)；下一幀重畫
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowState(LCD_Obj *state, LCD_Obj *score, bool playing, int points) {
    LCD_Obj_SetText(state, playing ? "PLAY" : "PAUSE");
    LCD_Obj_SetTextf(score, "%5d", points);   // 同一個物件一直更新，只佔一格
}
 * @endcode
 */
void LCD_Obj_SetText(LCD_Obj *obj, const char *str);
void LCD_Obj_SetTextf(LCD_Obj *obj, const char *fmt, ...);      // 同 SetText，先 printf 格式化  例：LCD_Obj_SetTextf(score, "%d", n);

/* ---------------------------------------------------------------------------
 * 6.5 物件外觀、換圖與複製
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [內容] 改物件自己的畫筆 (建立後再改)：各函式對應同名的 LCD_Pen_Set*，檢查規則相同 (不合法的值不動作)；
 *         只改這個物件，不影響畫筆與其他物件 (錨點見下面的 LCD_Obj_SetAnchor)
 * @param  obj      物件
 * @param  ink      同 LCD_Pen_SetInk
 * @param  paper    同 LCD_Pen_SetPaper
 * @param  flip     同 LCD_Pen_SetFlip
 * @param  scale    同 LCD_Pen_SetScale
 * @param  deg      同 LCD_Pen_SetRotate
 * @param  font     同 LCD_Pen_SetFont (只記指標，要一直存在)
 * @param  pattern  同 LCD_Pen_SetPattern
 * @return 無
 * @note   下一幀照新畫筆重畫；在每幀掛鉤裡呼叫不動作
 * @example
 * @code
#include "Modules/Board.h"

void App_HitFlash(LCD_Obj *hero, LCD_Obj *score, bool hit) {
    LCD_Obj_SetInk(hero, hit ? LCD_INK_INVERT : LCD_INK_BLACK);
    LCD_Obj_SetFlip(hero, LCD_FLIP_H);
    LCD_Obj_SetFont(score, &LCD_FONT_5X7);
    LCD_Obj_SetPattern(hero, hit ? LCD_PATTERN_HALF : LCD_PATTERN_SOLID);
}
 * @endcode
 */
void LCD_Obj_SetInk(LCD_Obj *obj, LCD_Ink ink);              // 同 LCD_Pen_SetInk       例：LCD_Obj_SetInk(hit, LCD_INK_INVERT);
void LCD_Obj_SetPaper(LCD_Obj *obj, LCD_Ink paper);          // 同 LCD_Pen_SetPaper     例：LCD_Obj_SetPaper(icon, LCD_PAPER_NONE);
void LCD_Obj_SetFlip(LCD_Obj *obj, uint8_t flip);            // 同 LCD_Pen_SetFlip      例：LCD_Obj_SetFlip(hero, LCD_FLIP_H);
void LCD_Obj_SetScale(LCD_Obj *obj, uint8_t scale);          // 同 LCD_Pen_SetScale     例：LCD_Obj_SetScale(boss, 2);
void LCD_Obj_SetRotate(LCD_Obj *obj, int16_t deg);           // 同 LCD_Pen_SetRotate    例：LCD_Obj_SetRotate(arrow, angle);
void LCD_Obj_SetFont(LCD_Obj *obj, const LCD_Font *font);    // 同 LCD_Pen_SetFont      例：LCD_Obj_SetFont(score, &LCD_FONT_5X7);
void LCD_Obj_SetPattern(LCD_Obj *obj, LCD_Pattern pattern);  // 同 LCD_Pen_SetPattern   例：LCD_Obj_SetPattern(ghost, LCD_PATTERN_HALF);

/**
 * @brief  [方框] 改物件的錨點：位置 (x, y) 不變，方框照新錨點重新擺在位置周圍
 * @param  obj     物件
 * @param  anchor  同 LCD_Pen_SetAnchor：LCD_ANCHOR_TL ~ LCD_ANCHOR_BR；無效 (> 8) 不動作
 * @return 無
 * @note   只影響圖片、文字、矩形、圓角矩形、清單與設了 LCD_Obj_SetSize 的方框 (其他圖形以中心或頂點定位，畫面不動)；
 *         物件畫面上會跳到新的地方 (例：TL 改成 MC，原本的左上角變成中心)；之後 MoveTo 的座標都照新錨點；
 *         只改這個物件，不影響畫筆與其他物件；在每幀掛鉤裡呼叫不動作
 * @example
 * @code
#include "Modules/Board.h"

void App_CenterTitle(LCD_Obj *title) {
    LCD_Obj_SetAnchor(title, LCD_ANCHOR_TC);
    LCD_Obj_MoveTo(title, LCD_CENTER_X, 0);   // 上緣中點放在螢幕上方正中間
}
 * @endcode
 */
void LCD_Obj_SetAnchor(LCD_Obj *obj, LCD_Anchor anchor);

/**
 * @brief  [內容] 換圖片物件的圖：位置 (錨點) 不變，大小跟著新圖，下一幀換上
 * @param  obj  圖片 / 動畫物件；其他類型不動作
 * @param  img  新圖片；同 LCD_Obj_NewImage，要一直存在 (static / 全域)；NULL 或 data 為 NULL 不動作
 * @return 無
 * @note   動畫物件換成一張圖後變回一般圖片 (LCD_Obj_GetFrame 回傳 -1)；一組圖輪流換用 LCD_Obj_NewAnim
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowLock(LCD_Obj *icon, bool locked) {
    LCD_Obj_SetImage(icon, locked ? &LCD_ICON_LOCK : &LCD_ICON_CALENDAR);
}
 * @endcode
 */
void LCD_Obj_SetImage(LCD_Obj *obj, const LCD_Image *img);

/**
 * @brief  [物件] 複製物件：整個物件照抄 (類型、位置、畫筆、圖層、顯示狀態、父物件、方框與捲動、碰撞箱、顯示比例、外框、循環範圍)，
 *         位置和原物件相同 (通常接著 MoveTo / SetRotate)；父物件被刪時複本也一起刪，原物件的子物件不複製
 * @param  src  要複製的物件；清單不能複製
 * @return 新物件；物件表滿、src 無效、src 是清單 (行陣列不能共用)，或 RAM 字串文字物件而文字池滿 回傳 NULL
 * @note   圖片、頂點陣列等指標資料共用 (不複製內容)；RAM 字串文字物件另佔一格文字池
 * @example
 * @code
#include "Modules/Board.h"

void App_Twin(const LCD_Obj *a) {
    LCD_Obj *b = LCD_Obj_Copy(a);
    LCD_Obj_SetRotate(b, 60);   // b 為 NULL 時不動作
}
 * @endcode
 */
LCD_Obj *LCD_Obj_Copy(const LCD_Obj *src);

/* ---------------------------------------------------------------------------
 * 6.6 外接矩形與碰撞
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [方框] 物件在畫面上的外接矩形 (左上角 + 寬高，已換算錨點與放大)
 * @param  obj  物件
 * @return 外接矩形；物件無效時全部為 0
 * @note   跟著物件畫筆的錨點、翻面、旋轉：圖片、文字、矩形旋轉時是轉過去後的外接矩形 (四捨五入，可能差 1 點)；
 *         其他圖形 (圓、橢圓、三角形、多邊形、線…) 包住畫出來的所有點；有方框時是方框
 * @example
 * @code
LCD_Obj *hero = LCD_Obj_NewRect(10, 10, 8, 8);
if (hero != NULL) {
    LCD_Rect rect = LCD_Obj_GetRect(hero);
    LCD_Rect_Draw(rect.x, rect.y, rect.w, rect.h);
}
 * @endcode
 */
LCD_Rect LCD_Obj_GetRect(const LCD_Obj *obj);

/**
 * @brief  [碰撞] 兩個物件的碰撞箱是否重疊 (碰撞判定；碰撞箱預設 = 外接矩形，見 LCD_Obj_SetHitbox)
 * @param  a, b  兩個物件
 * @return 重疊 true；邊緣剛好相鄰不算；任一個無效、隱藏中 (自己或任一層父物件 LCD_Obj_Hide)、沒有碰撞箱，或 a == b 回傳 false
 * @note   只比矩形，很快；要精準到點用 LCD_Obj_PixelOverlaps
 * @example
 * @code
#include "Modules/Board.h"

int16_t App_Bounce(const LCD_Obj *ball, const LCD_Obj *paddle, int16_t dy) {
    if (LCD_Obj_Overlaps(ball, paddle)) {
        dy = (int16_t)-dy;
    }
    return dy;
}
 * @endcode
 */
bool LCD_Obj_Overlaps(const LCD_Obj *a, const LCD_Obj *b);

/**
 * @brief  [碰撞] 兩個物件畫出來的點是否有重疊 (精準，逐點比對；不看碰撞箱)：圖片、文字、所有圖形都可以
 * @param  a, b  兩個物件
 * @return true = 至少一個點兩個物件都會畫 (圖片 = 原圖位元 1、文字 = 字的筆畫、圖形 = 線或塗滿的點；
 *         放大、翻面、旋轉照畫出來的樣子算，不看墨色 / 底色 / 顯示比例 / 外框；螢幕外也算)；
 *         任一個無效、隱藏中 (含父物件隱藏)，或 a == b 回傳 false；有方框 / 捲動的物件只比碰撞箱 (同 LCD_Obj_Overlaps)
 * @note   比 LCD_Obj_Overlaps 慢 (兩個物件重疊的那一塊各畫一次，64 欄 x 8 列一段；旋轉、文字更慢)：
 *         先用 LCD_Obj_Overlaps 篩，有碰到再用這個確認；空心圖形中間不算碰撞；速度大於物體厚度時一幀就會穿過對方
 * @example
 * @code
#include "Modules/Board.h"

uint8_t App_CheckSpike(const LCD_Obj *hero, const LCD_Obj *spike, uint8_t hp) {
    if (hp > 0u && LCD_Obj_Overlaps(hero, spike) && LCD_Obj_PixelOverlaps(hero, spike)) {
        hp--;
    }
    return hp;
}
 * @endcode
 */
bool LCD_Obj_PixelOverlaps(const LCD_Obj *a, const LCD_Obj *b);

/**
 * @brief  [碰撞] 自訂碰撞箱 (預設 = LCD_Obj_GetRect 的外接矩形)：讓判定比圖小一點，或只算身體不算武器
 * @param  obj     物件
 * @param  dx, dy  碰撞箱左上角相對物件位置 (錨點那一點) 的位移，用原圖的像素 (-128 ~ 127)
 * @param  w, h    碰撞箱寬高，用原圖的像素 (0 ~ 255)；<= 0 = 沒有碰撞箱 (LCD_Obj_Overlaps 永遠 false)
 * @return 無
 * @note   跟著 LCD_Obj_SetScale 放大 (所有類型)：放大 2 倍，位移和寬高都變 2 倍，不用重設
 * @note   不跟著旋轉、翻面 (一直是正方框)；換圖 (LCD_Obj_SetImage) 不會改碰撞箱；超出範圍整個忽略
 * @example
 * @code
LCD_Obj *lock = LCD_Obj_NewImage(64, 32, &LCD_ICON_LOCK);   // 32x32
LCD_Obj_SetAnchor(lock, LCD_ANCHOR_MC);
LCD_Obj_SetHitbox(lock, -8, -8, 16, 16);                     // 判定縮小成中間 16x16
 * @endcode
 */
void LCD_Obj_SetHitbox(LCD_Obj *obj, int16_t dx, int16_t dy, int16_t w, int16_t h);

/**
 * @brief  [碰撞] 碰撞箱現在在螢幕上哪一塊 (已乘上放大倍率；沒設過碰撞箱 = LCD_Obj_GetRect)
 * @param  obj  物件
 * @return 碰撞箱；物件無效時全部為 0
 * @example
 * @code
#include "Modules/Board.h"

void App_DebugHitbox(const LCD_Obj *ball) {
    LCD_Rect hb = LCD_Obj_GetHitbox(ball);
    LCD_Rect_Draw(hb.x, hb.y, hb.w, hb.h);   // 除錯時畫出來看碰撞箱對不對
}
 * @endcode
 */
LCD_Rect LCD_Obj_GetHitbox(const LCD_Obj *obj);

/**
 * @brief  [碰撞] 查詢自訂碰撞箱的原始設定 (LCD_Obj_SetHitbox 的參數，未乘倍率)
 * @param  obj  物件
 * @return 設定；沒設定或無效時 custom = false，其餘欄位為 0
 * @note   要螢幕上的位置用 LCD_Obj_GetHitbox
 * @example
 * @code
#include "Modules/Board.h"

bool App_HasCustomHitbox(const LCD_Obj *obj) {
    return LCD_Obj_GetHitboxConfig(obj).custom;
}
 * @endcode
 */
LCD_HitboxConfig LCD_Obj_GetHitboxConfig(const LCD_Obj *obj);

/* ---------------------------------------------------------------------------
 * 6.7 顯示比例 (進度條、血條、計時條、冷卻圈) 與外框
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [方框] 只顯示物件的 value / max (其他部分不畫，底下的東西看得到)
 * @param  obj    物件
 * @param  value  目前值；超出 0 ~ max 自動夾住
 * @param  max    滿格的值 (> 0，否則不動作)；value = max 整個顯示 (建立時)、0 整個不見 (RADIAL 且寬高都是奇數時留中心一點)
 * @return 無
 * @note   照 LCD_Obj_GetRect 的矩形切，格數無條件捨去；方向見 LCD_Obj_SetFillMode；不影響碰撞箱
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowVolume(uint8_t volume) {
    static LCD_Obj *bar = NULL;
    if (bar == NULL) {
        (void)LCD_Obj_NewRect(14, 40, 100, 10);         // 外框
        bar = LCD_Obj_NewRectFill(16, 42, 96, 6);       // 裡面的條 (外框內縮 2)
    }
    LCD_Obj_SetFill(bar, volume, 100);                  // 音量 0 ~ 100
}
 * @endcode
 */
void LCD_Obj_SetFill(LCD_Obj *obj, int32_t value, int32_t max);

/**
 * @brief  [方框] 查詢目前顯示比例
 * @param  obj  物件
 * @return 正規化比例 0 ~ LCD_FILL_RATIO_MAX (原始 value / max 不保留；建立時為滿格)；無效回傳 0
 * @example
 * @code
#include "Modules/Board.h"

bool App_BarEmpty(const LCD_Obj *bar) {
    return LCD_Obj_GetFill(bar) == 0u;
}
 * @endcode
 */
uint16_t LCD_Obj_GetFill(const LCD_Obj *obj);

/**
 * @brief  [方框] 顯示比例往哪個方向長
 * @param  obj   物件
 * @param  mode  LCD_FILL_RIGHT / LEFT / UP / DOWN / RADIAL / CW / CCW / PATH；其他值不動作
 * @return 無
 * @note   沒設時：寬 >= 高 往右長，高的往上長
 * @note   RADIAL / CW / CCW 以物件矩形中心為圓心、只顯示圓 / 扇形裡的點；矩形超過約 4000 像素時不切 (整個顯示)
 * @note   PATH 照畫的順序長，長度以像素計；每幀多走一次路徑量總長：
 *         螺旋從圓心往外、玫瑰線從右邊花瓣尖、折線 / 線 / 空心三角形 / 空心多邊形從第一點、空心矩形從左上角順時針、
 *         空心正多邊形 / 星形從第一個頂點；圓弧 (空心、實心) 從自己的起點沿圓弧掃
 * @note   PATH 的其他圖形 (圓、橢圓、圓角矩形、心形，與所有實心圖形) 從同一個起點、沿外框走的方向掃扇形 (角度 = 360 x 比例；
 *         只有圓的角度剛好等於路徑長比例)：矩形 / 圓角矩形繞方框中心從原本的左上角順時針；三角形 / 多邊形繞外接矩形中心
 *         從第一點，方向照頂點排列；圓、橢圓、心形從正上方、正多邊形 / 星形從第一個頂點，繞圖形中心 (跟著畫筆翻面、旋轉，鏡射時逆時針；圓例外：一律從正上方順時針)；
 *         圖片、文字、清單與有方框的扇形類物件同 CW；照路徑長畫的形狀 (線、折線、螺旋、空心多邊形…) 有方框時仍照路徑長
 * @note   PATH 用 INVERT 墨色時，頂點超過 LCD_POLYGON_MAX 的封閉圖形 (12 邊形、6 角星) 快滿時接縫附近可能有點抵消 (同 LCD_Polyline_Draw)
 * @example
 * @code
#include "Modules/Board.h"

void App_Setup(LCD_Obj *hp_bar, uint16_t cooldown_left, uint16_t cooldown_total) {
    LCD_Obj *cd = LCD_Obj_NewCircleFill(100, 20, 8);
    LCD_Obj *swirl = LCD_Obj_NewSpiral(64, 32, 4, 7);
    LCD_Obj_SetFillMode(hp_bar, LCD_FILL_LEFT);              // 右邊對齊的血條，扣血時從左邊縮
    LCD_Obj_SetFillMode(cd, LCD_FILL_CW);
    LCD_Obj_SetFill(cd, cooldown_left, cooldown_total);      // 技能冷卻圈
    LCD_Obj_SetFillMode(swirl, LCD_FILL_PATH);
    LCD_Obj_SetFill(swirl, VR1_Async_Get(), VR1_ADC_MAX);    // 旋鈕轉多少，螺旋從圓心畫多長
}
 * @endcode
 */
void LCD_Obj_SetFillMode(LCD_Obj *obj, LCD_FillMode mode);

/**
 * @brief  [方框] 查詢顯示比例方向
 * @param  obj  物件
 * @return LCD_FILL_*；沒設過或無效回傳 LCD_FILL_AUTO (依物件寬高自動決定)
 * @example
 * @code
#include "Modules/Board.h"

bool App_IsClock(const LCD_Obj *obj) {
    return LCD_Obj_GetFillMode(obj) == LCD_FILL_CW;
}
 * @endcode
 */
LCD_FillMode LCD_Obj_GetFillMode(const LCD_Obj *obj);

/**
 * @brief  [方框] 物件加圓角外框：外框畫在物件矩形 (LCD_Obj_GetRect) 外面 2 格 (中間空 1 格)，裡面先用物件底色塗滿
 * @param  obj     物件
 * @param  radius  圓角半徑 (0 = 直角)；LCD_BORDER_NONE = 拿掉外框；< LCD_BORDER_NONE 不動作
 * @return 無
 * @note   外框墨色 = 物件墨色，底色 LCD_PAPER_NONE 時不塗 (看得到下面)；不算在 GetRect / 碰撞箱裡；不受 SetFill 影響
 * @example
 * @code
LCD_Obj *panel = LCD_Obj_NewText(LCD_CENTER_X, LCD_CENTER_Y, "PAUSED");
LCD_Obj_SetAnchor(panel, LCD_ANCHOR_MC);
LCD_Obj_SetBorder(panel, 3);   // 對話框
 * @endcode
 */
void LCD_Obj_SetBorder(LCD_Obj *obj, int8_t radius);

/**
 * @brief  [方框] 查詢外框半徑
 * @param  obj  物件
 * @return 圓角半徑；沒有外框或無效回傳 LCD_BORDER_NONE
 * @example
 * @code
#include "Modules/Board.h"

void App_ToggleBorder(LCD_Obj *obj) {
    LCD_Obj_SetBorder(obj, (LCD_Obj_GetBorder(obj) == LCD_BORDER_NONE) ? 3 : LCD_BORDER_NONE);
}
 * @endcode
 */
int8_t LCD_Obj_GetBorder(const LCD_Obj *obj);

/* ---------------------------------------------------------------------------
 * 6.8 方框與捲動：物件只顯示方框裡的部分，內容可以在方框裡捲動 (長圖捲動、跑馬燈、循環背景)
 *     方框 = (x, y) 照物件錨點放的 w x h；沒設時跟內容一樣大
 *     有方框後 LCD_Obj_GetRect / 碰撞箱 / IsInside 都看方框；LCD_Obj_PixelOverlaps 只比碰撞箱
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [方框] 設定方框大小：物件只顯示 w x h 這一塊，超出的內容看不到 (用 LCD_Obj_Scroll 捲動)
 * @param  obj   物件
 * @param  w, h  方框寬高 (螢幕像素)；<= 0 = 跟內容一樣大
 * @return 無
 * @note   設了就啟用方框；捲動位置照目前的邊緣模式重新整理
 * @example
 * @code
LCD_Obj *calendar = LCD_Obj_NewImage(0, 16, &LCD_ICON_CALENDAR);   // 32x32
LCD_Obj_SetSize(calendar, 32, 16);                                   // 只看上半
 * @endcode
 */
void LCD_Obj_SetSize(LCD_Obj *obj, int16_t w, int16_t h);

/**
 * @brief  [內容] 捲動內容 (dx, dy)：正數 = 看內容更右邊 / 更下面 (內容往左 / 往上移)；同 SetSize 會啟用方框
 * @param  obj     物件
 * @param  dx, dy  捲動量 (像素)
 * @return 捲完停在內容的哪一邊 (LCD_SIDE_LEFT / RIGHT / TOP / BOTTOM 的組合；剛好貼齊也算，同 LCD_Obj_KeepInside)：
 *         只有 LCD_EDGE_CLAMP (預設) 有邊，WRAP / FREE 與物件無效回傳 LCD_SIDE_NONE；
 *         內容和方框一樣寬時左右兩邊都算碰到 (一樣高時上下都算)；兩個方向都檢查 (不只自己捲動的方向)
 * @note   超出內容邊緣時照 LCD_Obj_SetEdge 處理 (預設停在邊緣)；定時捲動用 EVERY_MS
 * @example
 * @code
#include "Modules/Board.h"

void App_Pan(LCD_Obj *news, LCD_Obj *map) {
    static int16_t dx = 1;
    EVERY_MS(scroll, 30) {                                       // 跑馬燈：每 30ms 往左 1 點 (邊緣 WRAP)
        LCD_Obj_Scroll(news, 1, 0);
    }
    EVERY_MS(pan, 20) {                                          // 來回：碰到左右邊就反向 (邊緣 CLAMP)
        if (LCD_Obj_Scroll(map, dx, 0) & (LCD_SIDE_LEFT | LCD_SIDE_RIGHT)) dx = (int16_t)-dx;
    }
}
 * @endcode
 */
uint8_t LCD_Obj_Scroll(LCD_Obj *obj, int16_t dx, int16_t dy);

/**
 * @brief  [內容] 捲到指定位置：方框左上角看到內容的 (x, y) 那一點；同 SetSize 會啟用方框
 * @param  obj   物件
 * @param  x, y  內容座標；超出時照邊緣模式處理
 * @return 無
 * @note   同 LCD_Obj_Scroll，只是給絕對位置
 * @example
 * @code
#include "Modules/Board.h"

void App_ResetMap(LCD_Obj *map) {
    LCD_Obj_ScrollTo(map, 0, 0);   // 回到最左上
}
 * @endcode
 */
void LCD_Obj_ScrollTo(LCD_Obj *obj, int16_t x, int16_t y);

/**
 * @brief  [內容] 方框裡的內容捲到邊緣時怎麼辦 (只管方框裡的內容，物件在螢幕上的位置不動)；呼叫就會啟用方框 (設成預設值也是)
 * @param  obj   物件
 * @param  edge  LCD_EDGE_CLAMP (預設) / LCD_EDGE_FREE / LCD_EDGE_WRAP；其他值不動作
 * @return 無
 * @note   改了之後目前的捲動位置照新模式重新整理。WRAP：內容在方框裡轉圈 (跑馬燈、循環背景)；
 *         方框跟內容一樣大時 (沒設 LCD_Obj_SetSize) 只在自己的範圍裡轉，方框比內容大時內容重複貼滿 (會看到好幾份)。
 *         要讓物件本身走出螢幕再從對邊進來，用 LCD_Obj_SetWrapArea
 * @example
 * @code
#include "Modules/Board.h"

void App_Marquee(LCD_Obj *strip) {          // strip：比方框寬的長圖或文字物件，設過 LCD_Obj_SetSize
    LCD_Obj_SetEdge(strip, LCD_EDGE_WRAP);  // 設一次就好；重複設也一樣
    EVERY_MS(scroll, 30) {
        LCD_Obj_Scroll(strip, 1, 0);        // 每 30ms 往左 1 點，捲出去的從右邊回來
    }
}
 * @endcode
 */
void LCD_Obj_SetEdge(LCD_Obj *obj, LCD_EdgeMode edge);

/**
 * @brief  [內容] 內容比方框小時，內容貼齊方框的哪裡 (九宮格，同錨點)；呼叫就會啟用方框
 * @param  obj    物件 (設了 LCD_Obj_SetSize 的圖片 / 文字 / 圖形；清單的最新一行固定在最下面用 LCD_List_SetOrder)
 * @param  align  LCD_ANCHOR_TL (預設，貼左上) ~ LCD_ANCHOR_BR；左中右管橫向、上中下管直向；無效 (> 8) 不動作
 * @return 無
 * @note   只在邊緣模式 LCD_EDGE_CLAMP (預設) 而且這一軸內容比方框小時有作用：內容固定在對齊位置、不能捲；
 *         內容比方框大時照常捲動，兩軸分開看；
 *         LCD_Obj_GetScroll 這時讀到負數 (內容往右 / 往下推了幾點)
 * @example
 * @code
#include "Modules/Board.h"

LCD_Obj *App_NewBadge(void) {
    LCD_Obj *icon = LCD_Obj_NewImage(0, 0, &LCD_ICON_LOCK);
    LCD_Obj_SetSize(icon, 32, 32);
    LCD_Obj_SetContentAlign(icon, LCD_ANCHOR_MC);   // 圖比方框小時放正中間 (LCD_ICON_LOCK 剛好 32x32，所以看不出差別)
    return icon;
}
 * @endcode
 */
void LCD_Obj_SetContentAlign(LCD_Obj *obj, LCD_Anchor align);

/**
 * @brief  [方框] 查詢方框啟用狀態、設定尺寸、邊緣模式與內容對齊 (捲動位置由 LCD_Obj_GetScroll 查詢)
 * @param  obj  物件
 * @return enabled、w / h (0 = 跟內容一樣大)、edge、align；無效回傳全部 0 (enabled = false)
 * @example
 * @code
#include "Modules/Board.h"

bool App_IsWrapping(const LCD_Obj *obj) {
    LCD_ObjView view = LCD_Obj_GetView(obj);
    return view.enabled && view.edge == LCD_EDGE_WRAP;
}
 * @endcode
 */
LCD_ObjView LCD_Obj_GetView(const LCD_Obj *obj);

/**
 * @brief  [內容] 讀目前的捲動位置 (已照邊緣模式整理過：WRAP 是 0 ~ 內容大小 - 1；CLAMP 內容比方框小時是對齊位置，可能是負數)
 * @param  obj  物件
 * @return 捲動位置 (.x, .y)；無效或沒啟用方框回傳 (0, 0)
 * @example
 * @code
#include "Modules/Board.h"

bool App_ReachedEnd(const LCD_Obj *map) {
    return LCD_Obj_GetScroll(map).x >= 128;
}
 * @endcode
 */
LCD_Point LCD_Obj_GetScroll(const LCD_Obj *obj);

/* ---------------------------------------------------------------------------
 * 6.9 範圍判斷 (把 LCD_SCREEN 填在 x, y, w, h 的位置 = 整個螢幕)
 *     範圍和物件位置同一種座標：用了鏡頭時是世界座標，「畫面上看到的範圍」填 LCD_VIEW (見 6.12)
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [位置] 把物件關在範圍 (x, y, w, h) 裡：碰撞箱碰到或超出邊緣時推回到剛好貼齊 (會移動物件)
 * @param  obj   物件
 * @param  x, y  範圍左上角
 * @param  w, h  範圍寬高
 * @return 碰到的邊 LCD_SIDE_LEFT / RIGHT / TOP / BOTTOM 的組合，沒碰到 LCD_SIDE_NONE；
 *         剛好貼齊也算碰到；碰撞箱比範圍大時：左緣已在範圍左邊外面才貼左，否則先貼右 (再呼叫一次才貼左；上下同理)；隱藏中也有效；
 *         物件無效、沒有碰撞箱，或 w / h <= 0 回傳 LCD_SIDE_NONE
 * @note   推回用 LCD_Obj_MoveBy，子物件跟著動
 * @example
 * @code
#include "Modules/Board.h"

int16_t App_Wall(LCD_Obj *ball, int16_t dx) {
    uint8_t sides = LCD_Obj_KeepInside(ball, LCD_SCREEN);
    if (sides & (LCD_SIDE_LEFT | LCD_SIDE_RIGHT)) {
        dx = (int16_t)-dx;   // 反彈，上下同理
    }
    return dx;
}
 * @endcode
 */
uint8_t LCD_Obj_KeepInside(LCD_Obj *obj, int16_t x, int16_t y, int16_t w, int16_t h);

/**
 * @brief  [碰撞] LCD_Obj_IsInside：物件是否整個在範圍 (x, y, w, h) 裡面 (貼齊邊緣也算在裡面)；
 *         LCD_Obj_IsOutside：是否整個在範圍外面 (看不到了；剛好相鄰也算在外)
 * @param  obj   物件 (用 LCD_Obj_GetRect 的外接矩形判斷，隱藏中照樣判斷)
 * @param  x, y  範圍左上角
 * @param  w, h  範圍寬高
 * @return IsInside：在裡面 true；物件無效、外接矩形寬高 0，或 w / h <= 0 回傳 false
 *         IsOutside：在外 true；物件無效或 w / h <= 0 也回傳 true
 * @note   只判斷，不移動物件
 * @example
 * @code
#include "Modules/Board.h"

LCD_Obj *App_Step(LCD_Obj *ball, LCD_Obj *bullet, int *score) {
    if (LCD_Obj_IsInside(ball, 40, 20, 48, 24)) {
        (*score)++;                            // 球整顆進了框
    }
    if (LCD_Obj_IsOutside(bullet, LCD_SCREEN)) {
        LCD_Obj_Delete(bullet);                // 子彈飛出畫面
        bullet = NULL;
    }
    return bullet;
}
 * @endcode
 */
bool LCD_Obj_IsInside(const LCD_Obj *obj, int16_t x, int16_t y, int16_t w, int16_t h);
bool LCD_Obj_IsOutside(const LCD_Obj *obj, int16_t x, int16_t y, int16_t w, int16_t h); // 整個在範圍外面 (剛好相鄰也算在外)  例：if (LCD_Obj_IsOutside(bullet, LCD_SCREEN)) LCD_Obj_Delete(bullet);

/* ---------------------------------------------------------------------------
 * 6.10 移動、顯示、刪除與階層
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [物件] 刪除物件 (下一幀就不見；handle 之後不能再用)；子物件 (LCD_Obj_SetParent) 一起刪掉
 * @param  obj  物件
 * @return 無
 * @note   文字物件的文字池格子放回；最後一個物件刪掉、也沒有掛鉤時，自動開的背景刷新關回去
 * @example
 * @code
#include "Modules/Board.h"

static LCD_Obj *cat = NULL;

void App_RemoveCat(void) {
    LCD_Obj_Delete(cat);
    cat = NULL;
}
 * @endcode
 */
void LCD_Obj_Delete(LCD_Obj *obj);

/**
 * @brief  [位置] 移動物件：LCD_Obj_MoveTo 移到 (x, y) (照建立時的錨點)；LCD_Obj_MoveBy 移動 (dx, dy)
 * @param  obj     物件
 * @param  x, y    新位置
 * @param  dx, dy  移動量
 * @return 無
 * @note   子物件跟著平移一樣多；有循環範圍 (LCD_Obj_SetWrapArea) 時位置先繞回範圍裡，子物件移的是繞回後的實際位移；下一幀重畫
 * @example
 * @code
#include "Modules/Board.h"

void App_Move(LCD_Obj *cat, LCD_Obj *ball, int16_t x) {
    LCD_Obj_MoveTo(cat, x, 20);
    LCD_Obj_MoveBy(ball, 1, -2);
}
 * @endcode
 */
void LCD_Obj_MoveTo(LCD_Obj *obj, int16_t x, int16_t y);
void LCD_Obj_MoveBy(LCD_Obj *obj, int16_t dx, int16_t dy);      // 移動 (dx, dy)  例：LCD_Obj_MoveBy(ball, 1, -2);

/**
 * @brief  [位置] 循環範圍：物件走出範圍 (x, y, w, h) 的部分從對邊接回來 (走出右邊從左邊進來)
 * @param  obj   物件
 * @param  x, y  範圍左上角 (要在螢幕裡)；整個螢幕填 LCD_SCREEN
 * @param  w, h  範圍寬高；w = 0 橫向不循環、h = 0 直向不循環 (兩個都 0 = 關掉)；
 *               負數或範圍超出螢幕 (x + w > LCD_WIDTH、y + h > LCD_HEIGHT) 不動作
 * @return 無
 * @note   位置 (錨點那一點) 一直保持在範圍裡：MoveTo / MoveBy 超出就取餘數繞回 (寬 128 時 x = 135 變 7)，
 *         設定當下也會繞回；LCD_Obj_GetPosition 讀到的就是繞回後的位置，不必自己記座標。
 *         物件跨過範圍邊緣時，跨出去的部分畫在對邊 (物件比範圍小時角落最多 4 份；比範圍寬或高時更多份)，範圍外面不畫。
 *         碰撞、LCD_Obj_GetRect、KeepInside 只看本體，不看對邊那份；子物件要循環也要各自設定；LCD_Obj_Copy 會一起複製。
 *         和 LCD_Obj_SetEdge 的 LCD_EDGE_WRAP 不同：那個是方框裡的內容在捲，物件本身不動。
 *         範圍和位置同一種座標：用了鏡頭時是世界座標 (跟著地圖走)，範圍一樣只能在 (0, 0) ~ (127, 63) 裡；
 *         要繞著畫面轉就先 LCD_Obj_SetFixed(obj, true)
 * @example
 * @code
#include "Modules/Board.h"

static LCD_Obj *s_man;

void App_StartWalk(const LCD_Frames *walk) {
    LCD_Pen_SetAnchor(LCD_ANCHOR_ML);                 // 位置 = 左緣中點
    s_man = LCD_Obj_NewAnim(0, LCD_CENTER_Y, walk);
    LCD_Pen_Reset();
    LCD_Obj_SetWrapArea(s_man, LCD_SCREEN);           // 走出右邊就從左邊接回來
}

void App_WalkStep(void) {                             // 主迴圈一直呼叫
    EVERY_MS(walk, 50) {
        LCD_Obj_MoveBy(s_man, 9, 0);
        LCD_Obj_MoveFrame(s_man, 1);
    }
}
 * @endcode
 */
void LCD_Obj_SetWrapArea(LCD_Obj *obj, int16_t x, int16_t y, int16_t w, int16_t h);

/**
 * @brief  [物件] LCD_Obj_Show 顯示物件 (建立時預設就是顯示)；LCD_Obj_Hide 暫時藏起物件
 *         (物件還在，LCD_Obj_Show 就回來；要永久移除用 LCD_Obj_Delete)
 * @param  obj  物件
 * @return 無
 * @note   父物件藏起來時子物件跟著看不到；隱藏中的物件不參與 LCD_Obj_Overlaps / PixelOverlaps
 * @example
 * @code
#include "Modules/Board.h"

void App_Blink(LCD_Obj *cat, bool on) {
    if (on) {
        LCD_Obj_Show(cat);
    } else {
        LCD_Obj_Hide(cat);
    }
}
 * @endcode
 */
void LCD_Obj_Show(LCD_Obj *obj);
void LCD_Obj_Hide(LCD_Obj *obj);                                // 暫時藏起 (Show 再出現)  例：LCD_Obj_Hide(cursor);

/**
 * @brief  [物件] 把物件掛到父物件底下 (角色和頭上的名字、面板和上面的按鈕)：之後父物件移動、隱藏、刪除，子物件跟著
 * @param  obj     子物件
 * @param  parent  父物件；NULL = 拿掉 (位置留在原地)；無效或接成一圈時不動作
 * @return 無
 * @note   位置一律是螢幕座標 (掛上去時不動)；子物件自己也可以再移動；只跟位置，不跟畫筆 (旋轉、放大、墨色)
 * @note   同圖層時子物件畫在父物件上面 (比同圖層沒有父物件的都上面)；可以多層 (子物件再掛子物件)；接成一圈 (掛到自己或自己的子孫) 不動作
 * @example
 * @code
#include "Modules/Board.h"

void App_Label(LCD_Obj *cat) {
    LCD_Obj *name = LCD_Obj_NewText(10, 2, "Cat");
    LCD_Obj_SetParent(name, cat);   // 之後只移動 cat，名字跟著走
}
 * @endcode
 */
void LCD_Obj_SetParent(LCD_Obj *obj, LCD_Obj *parent);

/**
 * @brief  [物件] 設定圖層：數字大的畫在上面；同圖層照物件表的格號 (通常 = 建立順序；刪掉物件後新建的會補進前面的空格，畫在較早建的下面)
 * @param  obj    物件
 * @param  layer  -128 ~ 127，建立時為 0
 * @return 無
 * @note   只改畫的順序，不影響碰撞
 * @example
 * @code
#include "Modules/Board.h"

void App_HudOnTop(LCD_Obj *hud) {
    LCD_Obj_SetLayer(hud, 10);   // HUD 永遠在最上面
}
 * @endcode
 */
void LCD_Obj_SetLayer(LCD_Obj *obj, int8_t layer);

/* ---------------------------------------------------------------------------
 * 6.11 清單 (紀錄、選單、圈數表)：一個會自己捲動的文字框；你只管加行，模組負責保存、排版、捲動、每幀重畫
 *     不用呼叫畫：加、改、捲、選之後下一幀就出現；一次改很多行包在 LCD_Screen_BeginUpdate / EndUpdate 之間
 *     行資料放在程式自己宣告的陣列 (static LCD_ListLine log[20];)，模組不另外佔 RAM；滿了再加會丟掉最舊的一行
 *     排法 (LCD_List_SetOrder)：預設從上往下排；LCD_LIST_NEWEST_BOTTOM 最新的固定在最下面；LCD_LIST_NEWEST_TOP 最新的在最上面
 *     行號與方向一律照畫面：第 0 行 = 最上面那行，往上 = 負數
 *     分欄：字裡的 \t 分欄，"左\t右" 左段靠左、右段靠右；"左\t中\t右" 再加一段置中
 *     每一行照加入時的畫筆：字型 / 墨色 / 底色 / 倍率；錨點的左中右 = 這一行靠左 / 置中 / 靠右 (沒有分欄時)
 *     字串：字面字串 / const 陣列 (在 Flash) 只記指標、不限長度 (有 \t 分欄時左段、中段畫的時候各截成 LCD_LIST_CHARS 字)；其他 (區域陣列、Pushf) 複製最多 LCD_LIST_CHARS 字
 *     捲動：一次一行用 LCD_List_ScrollLines (翻一頁傳 ± 看得到的行數)，像素用 LCD_Obj_Scroll / ScrollTo；預設跟隨：加新行時捲到最新的那一端
 *     清單也是物件，LCD_Obj_* 只用來擺這個框 (移動、隱藏、圖層、外框、刪除)；以下 @param list 是 LCD_Obj_NewList 的回傳值，
 *     不是清單或無效時不動作，查詢回傳 @return 寫的查無值
 *     沒做成函式、自己寫的做法：
 *       選擇到頭停住  (MoveSelect 預設繞回；d = -1 往上 / +1 往下)
 *                     int16_t s = LCD_List_GetSelect(menu) + d; if (s >= 0 && s < LCD_List_GetCount(menu)) LCD_List_SetSelect(menu, s);
 *       捲動到頭繞回  (ScrollLines 預設停住；d = -1 往上 / +1 往下；已在最上面再往上 = 跳到最下面，反之亦然)
 *                     if (LCD_List_ScrollLines(log, 0) & (d < 0 ? LCD_SIDE_TOP : LCD_SIDE_BOTTOM)) LCD_List_ScrollLines(log, -d * LCD_List_GetCount(log)); else LCD_List_ScrollLines(log, d);
 *       捲軸          清單寬度少 4 點，旁邊放 LCD_Obj_NewRectFill 的小方塊，依 LCD_List_GetFirstVisible / GetCount 用 LCD_Obj_MoveTo 移動
 *       排序          資料放自己的陣列排好，BeginUpdate、LCD_List_Clear、一行一行重推、EndUpdate
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [物件] 建立清單物件：在 (x, y) 開一個 w x h 的方框，行資料存在你給的陣列，加的行一行一行往下排
 * @param  x, y   方框位置 (照目前畫筆錨點)
 * @param  w, h   方框寬高 (看得到的範圍)；<= 0 回傳 NULL
 * @param  lines  行陣列 (static / 全域，一直存在)；NULL 回傳 NULL
 * @param  count  陣列幾格 (最多幾行)，用 LCD_LIST_COUNT 自動算；0 回傳 NULL
 * @return 物件 handle；參數不合法、物件表滿或在每幀掛鉤裡呼叫回傳 NULL
 * @note   只記住 lines 指標，不複製；一開始沒有行、沒有選中、跟隨開、排法 LCD_LIST_DOWN
 * @example
 * @code
#include "Modules/Board.h"

static LCD_ListLine s_log[20];

LCD_Obj *App_NewLog(void) {
    return LCD_Obj_NewList(0, 0, LCD_WIDTH, LCD_HEIGHT, s_log, LCD_LIST_COUNT(s_log));
}
 * @endcode
 */
LCD_Obj *LCD_Obj_NewList(int16_t x, int16_t y, int16_t w, int16_t h, LCD_ListLine *lines, uint8_t count);

/**
 * @brief  [內容] 排法：最新的一筆 (LCD_List_Push 系列加的行) 放哪裡
 * @param  list   清單
 * @param  order  LCD_LIST_DOWN (預設) 從最上面往下排，新的接在下面 (選單、一般紀錄)；
 *                LCD_LIST_NEWEST_BOTTOM 最新的固定在最下面，舊的往上推，行數不滿時從下面往上長 (圈數表、聊天)；
 *                LCD_LIST_NEWEST_TOP 最新的在最上面，舊的往下推；其他值不動作
 * @return 無
 * @note   已經有的行跟著換：最新的那一端換邊時整個清單上下顛倒 (最新的還是最新)，選中跟著那一行；跟隨中捲到最新的那一端
 * @note   會蓋掉 LCD_Obj_SetContentAlign 設的對齊 (NEWEST_BOTTOM = 貼下面，其他 = 貼上面)
 * @example
 * @code
#include "Modules/Board.h"

static LCD_ListLine s_laps[20];

LCD_Obj *App_NewLapLog(void) {
    LCD_Obj *laps = LCD_Obj_NewList(0, 0, LCD_WIDTH, LCD_HEIGHT, s_laps, LCD_LIST_COUNT(s_laps));
    LCD_List_SetOrder(laps, LCD_LIST_NEWEST_BOTTOM);   // 最新一圈固定在第 4 行
    return laps;
}
 * @endcode
 */
void LCD_List_SetOrder(LCD_Obj *list, LCD_ListOrder order);

/**
 * @brief  [內容] 加一筆最新的 (畫在 LCD_List_SetOrder 設的那一端；滿了丟掉最舊的；跟隨中捲到最新的那一端)：
 *         LCD_List_Push 文字；LCD_List_Pushf 先 printf 格式化；LCD_List_PushImage 一行圖片 (行高 = 圖高)
 * @param  list       清單
 * @param  str        字串，用 \t 分欄 ("Lap1\t12.34" = 左右兩段)；NULL 不動作
 * @param  fmt, ...   printf 格式，結果最多 LCD_LIST_CHARS 字 (超過截斷)；fmt 為 NULL 不動作
 * @param  img        圖片 (要一直存在)；NULL、data 為 NULL 或寬高 <= 0 不動作
 * @return 無
 * @note   這一行照加入時的畫筆 (字型、墨色、底色、倍率、錨點的左中右)；下一幀重畫
 * @note   跟隨關掉時畫面維持原本那幾行 (丟掉最舊的、或新行插在上面時，捲動位置跟著移)
 * @example
 * @code
#include "Modules/Board.h"

void App_Log(LCD_Obj *log, int n, int sec, int cs) {
    LCD_Pen_SetAnchor(LCD_ANCHOR_TC);
    LCD_List_Push(log, "Ultimate Guess");                   // 置中的一行
    LCD_Pen_Reset();
    LCD_List_Pushf(log, "Lap%d\t%02d.%02d", n, sec, cs);    // 兩段：Lap 靠左、時間靠右
    LCD_List_Pushf(log, "Lap%d\t%02d\t+%d", n, sec, cs);    // 三段：中間那段置中
    LCD_List_PushImage(log, &LCD_ICON_LOCK);
}
 * @endcode
 */
void LCD_List_Push(LCD_Obj *list, const char *str);
void LCD_List_Pushf(LCD_Obj *list, const char *fmt, ...);            // 同 Push，先 printf 格式化  例：LCD_List_Pushf(log, "Lap%d\t%02d", n, s);
void LCD_List_PushImage(LCD_Obj *list, const LCD_Image *img);   // 加一行圖片 (行高 = 圖高)  例：LCD_List_PushImage(log, &LCD_ICON_LOCK);

/**
 * @brief  [內容] 插一行文字在第 index 行前面 (行號照畫面，0 = 最上面)
 * @param  list   清單
 * @param  index  0 = 最上面；< 0 當成 0；>= 行數 = 加在最下面 (排法 LCD_LIST_DOWN / NEWEST_BOTTOM 時同 LCD_List_Push)
 * @param  str    字串；NULL 不動作
 * @return 無
 * @note   選中的行跟著移；滿了丟掉最後一行；不會自動捲動
 * @note   加最新的一筆用 LCD_List_Push 系列 (最新的放上面：LCD_List_SetOrder(list, LCD_LIST_NEWEST_TOP))
 * @example
 * @code
#include "Modules/Board.h"

void App_News(LCD_Obj *news) {
    LCD_List_Insert(news, 1, "SECOND");
}
 * @endcode
 */
void LCD_List_Insert(LCD_Obj *list, int16_t index, const char *str);

/**
 * @brief  [內容] 刪行，下面的往上補：LCD_List_Remove 刪第 index 行；LCD_List_Pop 刪最後一行 (堆疊)；LCD_List_PopTop 刪最上面一行 (佇列)
 * @param  list   清單
 * @param  index  0 ~ 行數 - 1；超出範圍不動作 (Pop / PopTop 沒有行時不動作)
 * @return 無
 * @note   刪掉選中的行時，選中改成補上來的那行 (刪的是最後一行就上一行)；捲動位置重新夾住
 * @example
 * @code
#include "Modules/Board.h"

void App_Trim(LCD_Obj *log) {
    LCD_List_Remove(log, 2);
    LCD_List_PopTop(log);   // 拿掉最舊的
    LCD_List_Pop(log);      // 拿掉最新的
}
 * @endcode
 */
void LCD_List_Remove(LCD_Obj *list, int16_t index);
void LCD_List_Pop(LCD_Obj *list);                               // 拿掉最後一行 (堆疊)；沒有行不動作  例：LCD_List_Pop(log);
void LCD_List_PopTop(LCD_Obj *list);                            // 拿掉最上面一行 (佇列)；沒有行不動作  例：LCD_List_PopTop(log);

/**
 * @brief  [內容] 改第 index 行的文字 (保留那一行的字型、墨色、對齊；改顏色用 LCD_List_SetLineInk)；圖片行會變成文字行
 * @param  list   清單
 * @param  index  0 ~ 行數 - 1；超出範圍不動作
 * @param  str    字串 (RAM 字串複製進來，最多 LCD_LIST_CHARS 字，超過截斷；"..." 常數只記指標，不限長度)；用 \t 分欄：
 *                "Vol\t5" = Vol 靠左、5 靠右；"Lap3\t05.21\t+0.4" = 左段靠左、中段置中、右段靠右；NULL 不動作
 * @return 無
 * @note   \t 的原理：清單只把整串字存起來，每次重畫那一行時才找 \t 切段，所以 Push / Pushf / SetLine 寫進去的都一樣；
 *         有 \t 的行照分段排，那一行原本的對齊不作用。沒有 printf 版本：先用 snprintf 組字串再傳進來
 * @note   選單裡更新數值用 (不必刪了再插)；下一幀重畫
 * @example
 * @code
#include "Modules/Board.h"
#include <stdio.h>

void App_ShowVol(LCD_Obj *menu, int vol) {
    char s[LCD_LIST_CHARS + 1];
    snprintf(s, sizeof(s), "Vol\t%d", vol);   // Vol 靠左、數字靠右
    LCD_List_SetLine(menu, 2, s);
}
 * @endcode
 */
void LCD_List_SetLine(LCD_Obj *list, int16_t index, const char *str);

/**
 * @brief  [內容] 改第 index 行的墨色 (標出最快的一圈、選單裡不能選的項目)，文字不變
 * @param  list   清單
 * @param  index  0 ~ 行數 - 1；超出範圍不動作
 * @param  ink    同 LCD_Pen_SetInk；LCD_PAPER_NONE 或其他值不動作
 * @return 無
 * @note   整行反白 (黑底白字) 用 LCD_List_SetSelect；下一幀重畫
 * @example
 * @code
#include "Modules/Board.h"

void App_MarkBest(LCD_Obj *laps, int16_t best) {
    LCD_Screen_SetGrey(true);
    LCD_List_SetLineInk(laps, best, LCD_INK_GREY2);   // 最快那圈變灰
}
 * @endcode
 */
void LCD_List_SetLineInk(LCD_Obj *list, int16_t index, LCD_Ink ink);

/**
 * @brief  [內容] 讀第 index 行的文字 (分欄的行含 \t)
 * @param  list   清單
 * @param  index  0 ~ 行數 - 1
 * @return 字串；圖片行、超出範圍或不是清單回傳 NULL
 * @note   指向清單裡的資料：那一行被改或刪掉後不可再用
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowChoice(const LCD_Obj *menu) {
    const char *text = LCD_List_GetText(menu, LCD_List_GetSelect(menu));
    if (text != NULL) {
        LCD_Text_PrintLine(3, LCD_ALIGN_CENTER, text);
    }
}
 * @endcode
 */
const char *LCD_List_GetText(const LCD_Obj *list, int16_t index);

/**
 * @brief  [內容] 查詢第 index 行的完整資料 (文字 / 圖片與這一行的畫筆)
 * @param  list   清單
 * @param  index  0 ~ 行數 - 1
 * @return 指向清單裡的那一行 (不複製)；超出範圍、不是清單或無效回傳 NULL
 * @note   那一行被改或刪掉後不可再用
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowLine(const LCD_Obj *log) {
    const LCD_ListLine *line = LCD_List_GetLine(log, 3);
    if (line != NULL && line->img == NULL) {   // 圖片行看 line->img
        LCD_Text_PrintLine(0, LCD_ALIGN_LEFT, (line->str != NULL) ? line->str : line->buf);
    }
}
 * @endcode
 */
const LCD_ListLine *LCD_List_GetLine(const LCD_Obj *list, int16_t index);

/**
 * @brief  [內容] 方框上緣看到的第一行 (只露出下半行也算)
 * @param  list  清單
 * @return 0 起算的行號；空清單、捲過最後一行或不是清單回傳 -1 (LCD_EDGE_FREE 往下捲出方框時仍回傳 0)
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowTop(const LCD_Obj *log) {
    int16_t top = LCD_List_GetFirstVisible(log);
    if (top >= 0) {
        LCD_Text_PrintfXY(100, 0, "%d", (int)top);
    }
}
 * @endcode
 */
int16_t LCD_List_GetFirstVisible(const LCD_Obj *list);

/**
 * @brief  [內容] 以「行」為單位捲動：把第 (目前第一行 + delta) 行對齊方框上緣
 * @param  list   清單
 * @param  delta  > 0 往下幾行、< 0 往上幾行；到頭就停住不動 (要繞回見 6.11「捲動到頭繞回」)；翻一頁傳 ± 看得到的行數；
 *                0 = 不捲，只回傳現在碰到哪一邊
 * @return 同 LCD_Obj_Scroll (LCD_SIDE_* 的組合)。清單寬度 = 方框，所以一定有
 *         LCD_SIDE_LEFT | LCD_SIDE_RIGHT；看上下就看 LCD_SIDE_TOP / BOTTOM；空清單或無效回傳 LCD_SIDE_NONE
 * @note   每行高度可以不同 (字型 / 圖片 / 倍率)，不必自己算行高
 * @example
 * @code
#include "Modules/Board.h"

bool App_ScrollOlder(LCD_Obj *log) {
    return (LCD_List_ScrollLines(log, -1) & LCD_SIDE_TOP) != 0;   // 往上看一行；true = 已到最上面
}
 * @endcode
 */
uint8_t LCD_List_ScrollLines(LCD_Obj *list, int16_t delta);

/**
 * @brief  [內容] 清空所有行 (沒有選中、捲回最上面)
 * @param  list  清單
 * @return 無
 * @note   只清行數，行陣列本身不清；跟隨與排法設定不變
 * @example
 * @code
#include "Modules/Board.h"

void App_NewGame(LCD_Obj *log) {
    LCD_List_Clear(log);
    LCD_List_Push(log, "START");
}
 * @endcode
 */
void LCD_List_Clear(LCD_Obj *list);

/**
 * @brief  [內容] 目前幾行
 * @param  list  清單
 * @return 0 ~ count；不是清單或無效回傳 0
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowCount(const LCD_Obj *log) {
    LCD_Text_PrintfXY(100, 0, "%u", (unsigned int)LCD_List_GetCount(log));
}
 * @endcode
 */
uint8_t LCD_List_GetCount(const LCD_Obj *list);

/**
 * @brief  [內容] 跟隨：加新行時自動捲到最新的那一端 (預設開；紀錄類用，選單可關掉)
 * @param  list  清單
 * @param  on    true = 開 (立刻捲到最新的那一端)；false = 關
 * @return 無
 * @note   關掉後加新行不捲動，畫面維持原本那幾行 (看舊紀錄時不會被新的一筆打斷)
 * @example
 * @code
#include "Modules/Board.h"

void App_MenuMode(LCD_Obj *menu) {
    LCD_List_SetFollow(menu, false);
}
 * @endcode
 */
void LCD_List_SetFollow(LCD_Obj *list, bool on);

/**
 * @brief  [內容] 查詢跟隨是否開著
 * @param  list  清單
 * @return true = 加新行時自動捲到最新的那一端；關著、不是清單或無效回傳 false
 * @example
 * @code
#include "Modules/Board.h"

void App_ToggleFollow(LCD_Obj *log) {
    LCD_List_SetFollow(log, !LCD_List_GetFollow(log));
}
 * @endcode
 */
bool LCD_List_GetFollow(const LCD_Obj *list);

/**
 * @brief  [內容] 以最小捲動量讓第 index 行完整出現在方框內 (不同行高照實際行高算)
 * @param  list   清單
 * @param  index  0 ~ 行數 - 1；超出範圍不動作
 * @return 無
 * @note   已經看得到時不捲動
 * @example
 * @code
#include "Modules/Board.h"

void App_ShowLast(LCD_Obj *log) {
    LCD_List_EnsureLineVisible(log, (int16_t)(LCD_List_GetCount(log) - 1));
}
 * @endcode
 */
void LCD_List_EnsureLineVisible(LCD_Obj *list, int16_t index);

/**
 * @brief  [內容] 選取：LCD_List_SetSelect 選中第 index 行；LCD_List_MoveSelect 往下 (delta > 0) / 往上移 delta 行
 *         選中的行整行反白，並捲到看得到
 * @param  list   清單
 * @param  index  0 ~ 行數 - 1；-1 或超出範圍 = 沒有選中
 * @param  delta  移幾行；超過最後一行回到第一行 (反之亦然；要到頭停住見 6.11「選擇到頭停住」)；沒有選中時 delta > 0 從第 0 行、< 0 從最後一行開始，0 選最後一行
 * @return 無
 * @note   MoveSelect 在空清單不動作；下一幀重畫
 * @example
 * @code
#include "Modules/Board.h"

void App_Menu(LCD_Obj *menu, uint8_t key) {
    if (key == 2u) {
        LCD_List_MoveSelect(menu, -1);
    } else if (key == 8u) {
        LCD_List_MoveSelect(menu, 1);
    } else {
        LCD_List_SetSelect(menu, 0);
    }
}
 * @endcode
 */
void LCD_List_SetSelect(LCD_Obj *list, int16_t index);
void LCD_List_MoveSelect(LCD_Obj *list, int16_t delta);         // 往下 (> 0) / 往上移幾行，超過頭尾繞回  例：LCD_List_MoveSelect(menu, 1);

/**
 * @brief  [內容] 選中第幾行
 * @param  list  清單
 * @return 0 起算；沒有選中或不是清單回傳 -1
 * @example
 * @code
#include "Modules/Board.h"

void App_Confirm(const LCD_Obj *menu) {
    int16_t sel = LCD_List_GetSelect(menu);
    if (sel >= 0) {
        LCD_Text_PrintfLine(3, LCD_ALIGN_LEFT, "PICK %d", (int)sel);
    }
}
 * @endcode
 */
int16_t LCD_List_GetSelect(const LCD_Obj *list);

/* ---------------------------------------------------------------------------
 * 6.12 鏡頭 (整個世界一起位移)：物件的位置是「世界」座標，畫面只顯示鏡頭看到的那一塊 (橫向捲軸、畫面跟著角色、畫面晃動)
 *     鏡頭位置 = 畫面左上角看到的是世界的哪一點；鏡頭往右移，物件在畫面上往左移，物件自己的位置 (GetPosition) 不變
 *     開機 (0, 0)：世界座標 = 畫面座標，沒用鏡頭的程式不受影響；LCD_Init、刪光物件都不會把鏡頭移回 (0, 0)
 *     只移物件：背景 (立即畫的圖形、文字) 和每幀掛鉤畫的固定在畫面上不動
 *     固定在畫面上 (分數、血條、選單)：LCD_Obj_SetFixed；它的子物件也跟著固定
 *     座標：物件函式的座標都是物件自己的座標 (跟鏡頭的 = 世界座標，固定的 = 畫面座標)
 *       GetPosition / GetRect / GetHitbox / MoveTo / KeepInside / IsInside / IsOutside / SetWrapArea 都照這個
 *       畫面上看到的範圍用 LCD_VIEW；LCD_SCREEN 是世界的 (0, 0) ~ (127, 63)，鏡頭沒動時才剛好是畫面
 *       碰撞 (Overlaps / PixelOverlaps)：一個跟鏡頭、一個固定時，照畫面上看到的位置比
 *       SetWrapArea 的範圍只能在世界的 (0, 0) ~ (127, 63) 裡：比畫面大的地圖不能整張循環
 *     到頭：預設不限；LCD_Camera_SetBounds 設地圖範圍，鏡頭到邊就停住；鏡頭沒有繞回 (無限循環背景用圖片物件 + LCD_Obj_SetEdge(LCD_EDGE_WRAP))
 *     連背景一起的硬體上下捲動是另一件事：LCD_Screen_SetScrollLine
 *     沒做成函式、自己寫的做法：
 *       鏡頭跟著角色  LCD_Camera_MoveTo((int16_t)(LCD_Obj_GetPosition(man).x - LCD_CENTER_X), 0);   (先 SetBounds 就會停在地圖邊)
 *       畫面晃一下    LCD_Point c = LCD_Camera_GetPosition(); LCD_Camera_MoveBy(2, 0); 過幾十 ms 再 LCD_Camera_MoveTo(c.x, c.y);
 *                     (用 MoveTo 回原位：在地圖邊時 MoveBy(2) 被擋住，再 MoveBy(-2) 會偏掉)
 * ---------------------------------------------------------------------------
 */
/**
 * @brief  [鏡頭] LCD_Camera_MoveTo 鏡頭移到世界的 (x, y) (畫面左上角看到這一點)；LCD_Camera_MoveBy 從現在位置移動 (dx, dy)
 * @param  x, y    畫面左上角要看到世界的哪一點
 * @param  dx, dy  往右 / 往下移多少 (負數往左 / 往上)
 * @return 有地圖範圍 (LCD_Camera_SetBounds) 時停在範圍的哪一邊：LCD_SIDE_LEFT / RIGHT / TOP / BOTTOM 的組合
 *         (剛好貼齊也算，同 LCD_Obj_KeepInside)；沒有範圍、沒碰到邊，或在每幀掛鉤裡呼叫回傳 LCD_SIDE_NONE
 * @note   跟鏡頭的物件下一幀在畫面上反方向移動，物件自己的位置不變；固定在畫面上的物件 (LCD_Obj_SetFixed) 和背景不動
 * @note   每幀掛鉤裡呼叫不動作
 * @example
 * @code
#include "Modules/Board.h"

#define MAP_W  512                                   // 地圖寬 (4 個畫面)

void App_Follow(LCD_Obj *man) {
    LCD_Camera_SetBounds(0, 0, MAP_W, LCD_HEIGHT);   // 到地圖邊就停 (設一次就好)
    LCD_Camera_MoveTo((int16_t)(LCD_Obj_GetPosition(man).x - LCD_CENTER_X), 0);   // 角色保持在畫面中間
}
 * @endcode
 */
uint8_t LCD_Camera_MoveTo(int16_t x, int16_t y);
uint8_t LCD_Camera_MoveBy(int16_t dx, int16_t dy);              // 從現在位置移動  例：LCD_Camera_MoveBy(1, 0);

/**
 * @brief  [鏡頭] 鏡頭現在在哪：畫面左上角看到的是世界的哪一點
 * @return 位置 (.x, .y)；開機為 (0, 0)
 * @note   跟鏡頭的物件在畫面上的位置 = LCD_Obj_GetPosition(obj) - 這個 (固定在畫面上的不用減)
 * @example
 * @code
#include "Modules/Board.h"

bool App_ManOnLeftHalf(const LCD_Obj *man) {
    int16_t sx = (int16_t)(LCD_Obj_GetPosition(man).x - LCD_Camera_GetPosition().x);   // 畫面上的 x
    return sx < LCD_CENTER_X;
}
 * @endcode
 */
LCD_Point LCD_Camera_GetPosition(void);

/**
 * @brief  [鏡頭] 地圖範圍：畫面只會看到世界的 (x, y, w, h) 裡面，鏡頭移到邊就停住
 * @param  x, y  地圖左上角
 * @param  w, h  地圖寬高；w = 0 橫向不限、h = 0 直向不限 (兩個都 0 = 關掉，開機預設)；
 *               比畫面小時鏡頭貼在 x / y；負數或在每幀掛鉤裡呼叫不動作
 * @return 無
 * @note   設定當下鏡頭也夾進範圍；只管鏡頭，不管物件 (角色走出地圖用 LCD_Obj_KeepInside(man, 0, 0, MAP_W, LCD_HEIGHT))
 * @example
 * @code
#include "Modules/Board.h"

void App_Map(void) {
    LCD_Camera_SetBounds(0, 0, 512, 0);   // 地圖 512 寬：鏡頭 x 停在 0 ~ 384，直向不限
}
 * @endcode
 */
void LCD_Camera_SetBounds(int16_t x, int16_t y, int16_t w, int16_t h);

/**
 * @brief  [位置] 固定在畫面上，不跟鏡頭 (分數、血條、選單)：位置當成畫面座標，鏡頭怎麼移都在同一個地方
 * @param  obj    物件
 * @param  fixed  true = 固定在畫面上；false = 跟鏡頭 (建立時)
 * @return 無
 * @note   父物件固定，子物件也固定；位置的數字不變，所以切換時畫面上會跳鏡頭位置那麼多
 * @example
 * @code
#include "Modules/Board.h"

LCD_Obj *App_Score(void) {
    LCD_Obj *score = LCD_Obj_NewText(0, 0, "0");
    LCD_Obj_SetFixed(score, true);   // 鏡頭移動時分數留在左上角
    return score;
}
 * @endcode
 */
void LCD_Obj_SetFixed(LCD_Obj *obj, bool fixed);

/**
 * @brief  [位置] 有沒有固定在畫面上 (LCD_Obj_SetFixed 設的)
 * @param  obj  物件
 * @return 自己設了固定 true；沒設或物件無效 false
 * @note   只看自己的設定：父物件固定時子物件也固定，但這裡仍回傳子物件自己的設定 (同 LCD_Obj_IsVisible)
 * @example
 * @code
#include "Modules/Board.h"

void App_ToggleFixed(LCD_Obj *obj) {
    LCD_Obj_SetFixed(obj, !LCD_Obj_IsFixed(obj));   // 切換
}
 * @endcode
 */
bool LCD_Obj_IsFixed(const LCD_Obj *obj);

#endif /* LCD_H */
