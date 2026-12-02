/******************************************************************************
 * @file     SDBusy.c
 * @brief    SD 讀寫背景動畫：雙角色沿四邊追逐，中間顯示狀態與警告
 *
 * @details  每 13.065ms 畫一張子畫面，4 張一輪用 FRC 疊出顏色，週期鎖住 LCD 掃描。
 *           中斷透過 s_slot_hook 才碰到繪圖程式，沒呼叫 SDBusy_Begin 時連結器會移除動畫與圖片。
 ******************************************************************************/

#include "Modules/Storage/SDBusy.h"
#include "Modules/Storage/SDBusyArt.h"
#include "Modules/System/BoardConfig.h"
#include "Modules/System/Irq.h"             // IRQ_PRIO_BACKGROUND：全板中斷優先權表
#include "Modules/Display/LCD.h"
#include "Modules/Display/LCD_Font.h"
#include "NUC100Series.h"
#include <stdbool.h>
#include <string.h>

#define COLOR_SUBFRAMES     4                 // 一輪 4 張子畫面
#define COLOR_ODD_SHIFT     (COLOR_SUBFRAMES / 2)  // 奇數列相位差半圈
#define COLOR_LEVELS        (COLOR_SUBFRAMES + 1)  // 黑張數 0 ~ 4
#define COLOR_EVEN_ROWS     0x55              // Page 內偶數列
#define COLOR_ODD_ROWS      0xAA              // Page 內奇數列
#define COLOR_LEVEL_BG      2                 // 背景綠
#define COLOR_LEVEL_LINE    4                 // 輪廓藍
#define COLOR_CONTRAST      176               // 實測有色區間 167 ~ 215 中層次最多
#define COLOR_PERIOD_US10   130650u           // 實測 LCD 掃描週期會在 13063.5 ~ 13067.5us 漂移，取中間
#define COLOR_PERIOD_UNIT   (BOARD_HCLK_HZ / 10000000u)  // 0.1us 的 HCLK 計數

#define BUSY_SLOT_CYCLES    (COLOR_PERIOD_US10 * COLOR_PERIOD_UNIT)
#define BUSY_SLOT_HZ        77u               // 只給 TIMER_Open 開模式，週期由 BUSY_SLOT_CYCLES 決定

#define THUMB_PIXELS        (SDBUSY_THUMB_SIZE * SDBUSY_THUMB_SIZE)
#define THUMB_LAST          (SDBUSY_THUMB_SIZE - 1)
#define BITS_PER_PAGE       8
#define LEVEL_NONE          0xFFu             // 透明

#define PATH_RIGHT_X        (LCD_WIDTH - SDBUSY_THUMB_SIZE)
#define PATH_BOTTOM_Y       (LCD_HEIGHT - SDBUSY_THUMB_SIZE)
#define PATH_TOP_END        PATH_RIGHT_X
#define PATH_RIGHT_END      (PATH_TOP_END + PATH_BOTTOM_Y)
#define PATH_BOTTOM_END     (PATH_RIGHT_END + PATH_RIGHT_X)
#define PATH_LENGTH         (PATH_BOTTOM_END + PATH_BOTTOM_Y)

#define POS_SCALE           16                // 路徑位置與速度的單位：1/16 像素
#define PATH_UNITS          (PATH_LENGTH * POS_SCALE)
#define CONTACT_GAP         22                // 兩隻距離小於等於此值就算咬到
#define GHOST_START         PATH_RIGHT_END    // 右下角
#define SPEED_COUNT         (sizeof(s_busy_speeds) / sizeof(s_busy_speeds[0]))
#define CAT_WALK_FIRST      0
#define CAT_WALK_LAST       10
#define CAT_ATTACK_FIRST    11
#define CAT_ATTACK_LAST     20
#define GHOST_WALK_FIRST    0
#define GHOST_WALK_LAST     39
#define GHOST_ATTACK_FIRST  40
#define GHOST_ATTACK_LAST   59

#define TEXT_CHAR_WIDTH     (LCD_FONT5X7_WIDTH + 1)
#define TEXT_STATUS_Y       24
#define TEXT_WARN_Y         33
#define TEXT_STATUS_CHARS   10                // 兩種狀態字串長度相同
#define TEXT_STAGGER        3                 // 下一個字晚幾輪起跳
#define TEXT_REST           20                // 全部跳完後休息幾輪
#define TEXT_HOP_LEN        6
#define TEXT_PERIOD         (TEXT_STATUS_CHARS * TEXT_STAGGER + TEXT_HOP_LEN + TEXT_REST)
#define WARN_COUNT          2u

typedef struct {
    const SDBusy_Step *steps;
    uint8_t walk_first, walk_last, attack_first, attack_last;
    uint8_t speed;
    uint8_t step, cycle;
    bool    done;                 // 攻擊動畫已播完
    bool    mirrored;             // 左右翻面
    uint8_t turn;                 // 順時針轉幾個 90 度，地板在腳下
    uint8_t x, y;
    int16_t pos;                  // 四邊路徑上的位置 (1/16 像素)
    uint8_t levels[THUMB_PIXELS]; // 轉向後每個像素的階數
} Actor_t;

typedef enum { TURN_FLOOR_BOTTOM, TURN_FLOOR_LEFT, TURN_FLOOR_TOP, TURN_FLOOR_RIGHT } FloorTurn_t;
typedef enum { SCENE_WALK, SCENE_ATTACK } SceneState_t;

static Actor_t s_cat = { s_busy_cat_steps, CAT_WALK_FIRST, CAT_WALK_LAST, CAT_ATTACK_FIRST, CAT_ATTACK_LAST };
static Actor_t s_ghost = { s_busy_ghost_steps, GHOST_WALK_FIRST, GHOST_WALK_LAST, GHOST_ATTACK_FIRST, GHOST_ATTACK_LAST };
static SceneState_t s_scene = SCENE_WALK;
static int8_t s_direction = 1;                // 1 = 順時針，-1 = 逆時針
static uint8_t s_text_tick = 0;
static uint8_t s_text_cycle = 0;
static uint8_t s_speed_index = 0;
static uint8_t s_frame_index = 0;
static bool s_ready = false;
static bool s_running = false;
static volatile SDBusy_State s_state = SDBUSY_READING;
static volatile uint32_t s_slots = 0;
static volatile uint32_t s_overruns = 0;
static void (* volatile s_slot_hook)(void) = 0;

static const char * const s_status_text[] = { "READING SD", "WRITING SD" };
static const char * const s_warn_text[WARN_COUNT] = { "NO POWER OFF", "NO SD REMOVAL" };
static const uint8_t s_text_hop[TEXT_HOP_LEN] = { 2, 4, 5, 5, 4, 2 };

static const uint8_t s_phase_map[2][2] = { {0, 2}, {3, 1} };  // 2x2 交錯相位：抵消整片閃爍且沒有固定移動方向
static uint8_t s_level_data[COLOR_LEVELS][COLOR_SUBFRAMES];   // 階數在各子畫面相位的 Page 資料
static uint8_t s_frame[LCD_FRAMEBUFFER_SIZE];
static uint8_t s_saved_contrast = LCD_CONTRAST_DEFAULT;   // SDBusy_Begin 之前的對比度 (End 時還原)
static bool s_saved_grey = false;                         // SDBusy_Begin 之前灰階開著 (動畫期間關掉，End 再開)

// 建立階數資料表：奇數列相位差半圈
static void _SDBusy_BuildLevelData(void) {
    for (uint8_t level = 0; level < COLOR_LEVELS; level++) {
        for (uint8_t f = 0; f < COLOR_SUBFRAMES; f++) {
            uint8_t odd_f = (uint8_t)((f + COLOR_ODD_SHIFT) % COLOR_SUBFRAMES);
            s_level_data[level][f] = (uint8_t)(((f < level) ? COLOR_EVEN_ROWS : 0) |
                                               ((odd_f < level) ? COLOR_ODD_ROWS : 0));
        }
    }
}

static void _SDBusy_DrawBackground(uint8_t f) {
    for (uint8_t page = 0; page < LCD_FRAMEBUFFER_SIZE / LCD_WIDTH; page++) {
        for (uint8_t x = 0; x < LCD_WIDTH; x++) {
            uint8_t phase = (uint8_t)((f + s_phase_map[page & 1u][x & 1u]) % COLOR_SUBFRAMES);
            s_frame[x + page * LCD_WIDTH] = s_level_data[COLOR_LEVEL_BG][phase];
        }
    }
}

static inline void _SDBusy_PutPixel(uint8_t x, uint8_t y, uint8_t level, uint8_t f) {
    uint8_t page = (uint8_t)(y / BITS_PER_PAGE);
    uint8_t bit = (uint8_t)(1u << (y % BITS_PER_PAGE));
    uint8_t phase = (uint8_t)((f + s_phase_map[page & 1u][x & 1u]) % COLOR_SUBFRAMES);
    uint8_t *cell = &s_frame[x + page * LCD_WIDTH];

    if (s_level_data[level][phase] & bit) {
        *cell |= bit;
    } else {
        *cell &= (uint8_t)~bit;
    }
}

static inline bool _SDBusy_MaskBit(const uint8_t *mask, uint8_t x, uint8_t y) {
    return (mask[x + (y / BITS_PER_PAGE) * SDBUSY_THUMB_SIZE] >> (y % BITS_PER_PAGE)) & 1u;
}

// 依地板方向與面向，把目前影格轉成每個像素的階數
static void _SDBusy_BuildLevels(Actor_t *a) {
    const SDBusy_Step *step = &a->steps[a->step];
    const SDBusy_Thumb *t = &s_busy_thumbs[step->image];

    for (uint8_t y = 0; y < SDBUSY_THUMB_SIZE; y++) {
        for (uint8_t x = 0; x < SDBUSY_THUMB_SIZE; x++) {
            uint8_t level = LEVEL_NONE;
            uint8_t sx = a->mirrored ? (uint8_t)(THUMB_LAST - x) : x;
            uint8_t dx, dy;

            if (_SDBusy_MaskBit(t->line, x, y)) {
                level = COLOR_LEVEL_LINE;
            } else if (_SDBusy_MaskBit(t->accent, x, y)) {
                level = step->accent_level;
            } else if (_SDBusy_MaskBit(t->main, x, y) && step->main_level != COLOR_LEVEL_BG) {
                level = step->main_level;
            }

            if (a->turn == TURN_FLOOR_LEFT) {
                dx = (uint8_t)(THUMB_LAST - y);
                dy = sx;
            } else if (a->turn == TURN_FLOOR_TOP) {
                dx = (uint8_t)(THUMB_LAST - sx);
                dy = (uint8_t)(THUMB_LAST - y);
            } else if (a->turn == TURN_FLOOR_RIGHT) {
                dx = y;
                dy = (uint8_t)(THUMB_LAST - sx);
            } else {
                dx = sx;
                dy = y;
            }
            a->levels[dx + dy * SDBUSY_THUMB_SIZE] = level;
        }
    }
}

static void _SDBusy_DrawActor(const Actor_t *a, uint8_t f) {
    const uint8_t *level = a->levels;

    for (uint8_t y = 0; y < SDBUSY_THUMB_SIZE; y++) {
        for (uint8_t x = 0; x < SDBUSY_THUMB_SIZE; x++, level++) {
            if (*level != LEVEL_NONE) _SDBusy_PutPixel((uint8_t)(a->x + x), (uint8_t)(a->y + y), *level, f);
        }
    }
}

// 由路徑位置算出左上角座標與地板方向
static void _SDBusy_Place(Actor_t *a) {
    int16_t p = (int16_t)(a->pos / POS_SCALE);

    if (p < PATH_TOP_END) {
        a->x = (uint8_t)p;
        a->y = 0;
        a->turn = TURN_FLOOR_TOP;
    } else if (p < PATH_RIGHT_END) {
        a->x = PATH_RIGHT_X;
        a->y = (uint8_t)(p - PATH_TOP_END);
        a->turn = TURN_FLOOR_RIGHT;
    } else if (p < PATH_BOTTOM_END) {
        a->x = (uint8_t)(PATH_RIGHT_X - (p - PATH_RIGHT_END));
        a->y = PATH_BOTTOM_Y;
        a->turn = TURN_FLOOR_BOTTOM;
    } else {
        a->x = 0;
        a->y = (uint8_t)(PATH_BOTTOM_Y - (p - PATH_BOTTOM_END));
        a->turn = TURN_FLOOR_LEFT;
    }
}

// 兩隻角色依目前位置放好、建好各自的影格資料
static void _SDBusy_PlaceBoth(void) {
    _SDBusy_Place(&s_cat);
    _SDBusy_Place(&s_ghost);
    _SDBusy_BuildLevels(&s_cat);
    _SDBusy_BuildLevels(&s_ghost);
}

static void _SDBusy_Walk(Actor_t *a) {
    a->pos = (int16_t)((a->pos + s_direction * a->speed + PATH_UNITS) % PATH_UNITS);
    if (++a->cycle >= a->steps[a->step].cycles) {
        a->cycle = 0;
        a->step = (a->step >= a->walk_last) ? a->walk_first : (uint8_t)(a->step + 1);
    }
}

static void _SDBusy_Attack(Actor_t *a) {
    if (a->done) return;
    if (++a->cycle >= a->steps[a->step].cycles) {
        a->cycle = 0;
        if (a->step >= a->attack_last) {
            a->done = true;
        } else {
            a->step++;
        }
    }
}

static void _SDBusy_StartAttack(Actor_t *a) {
    a->step = a->attack_first;
    a->cycle = 0;
    a->done = false;
}

static void _SDBusy_StartWalk(Actor_t *a) {
    a->step = a->walk_first;
    a->cycle = 0;
}

static int16_t _SDBusy_Gap(void) {
    int16_t ahead = (int16_t)((s_ghost.pos - s_cat.pos) * s_direction);
    return (int16_t)((ahead + PATH_UNITS) % PATH_UNITS);
}

static void _SDBusy_NextSpeeds(void) {
    s_cat.speed = s_busy_speeds[s_speed_index].cat;
    s_ghost.speed = s_busy_speeds[s_speed_index].ghost;
    s_speed_index = (uint8_t)((s_speed_index + 1u) % SPEED_COUNT);
}

static void _SDBusy_Advance(void) {
    if (s_scene == SCENE_WALK) {
        _SDBusy_Walk(&s_cat);
        _SDBusy_Walk(&s_ghost);
        if (_SDBusy_Gap() <= CONTACT_GAP * POS_SCALE) {
            s_scene = SCENE_ATTACK;
            _SDBusy_StartAttack(&s_cat);
            _SDBusy_StartAttack(&s_ghost);
        }
    } else {
        _SDBusy_Attack(&s_cat);
        _SDBusy_Attack(&s_ghost);
        if (s_cat.done && s_ghost.done) {
            s_scene = SCENE_WALK;
            s_direction = (int8_t)-s_direction;
            _SDBusy_NextSpeeds();
            _SDBusy_StartWalk(&s_cat);
            _SDBusy_StartWalk(&s_ghost);
        }
    }

    // 原圖面向左；另一隻被咬時回頭面對白貓
    s_cat.mirrored = s_direction < 0;
    s_ghost.mirrored = (s_direction < 0) != (s_scene == SCENE_ATTACK);
    _SDBusy_PlaceBoth();

    s_text_tick = (uint8_t)((s_text_tick + 1) % TEXT_PERIOD);
    if (s_text_tick == 0) s_text_cycle++;
}

static void _SDBusy_DrawLine(const char *str, uint8_t y, bool hop, uint8_t f) {
    uint8_t chars = (uint8_t)strlen(str);
    uint8_t left = (uint8_t)((LCD_WIDTH - (chars * TEXT_CHAR_WIDTH - 1)) / 2);

    for (uint8_t c = 0; c < chars; c++) {
        const uint8_t *glyph = &LCD_Font5x7[((uint8_t)str[c] - LCD_FONT_FIRST_CHAR) * LCD_FONT5X7_WIDTH];
        int16_t t = (int16_t)(s_text_tick - c * TEXT_STAGGER);
        uint8_t y0 = (uint8_t)(y - ((hop && t >= 0 && t < TEXT_HOP_LEN) ? s_text_hop[t] : 0));
        uint8_t x0 = (uint8_t)(left + c * TEXT_CHAR_WIDTH);

        for (uint8_t i = 0; i < LCD_FONT5X7_WIDTH; i++) {
            uint8_t column = glyph[i];
            for (uint8_t row = 0; column != 0; row++, column >>= 1) {
                if (column & 1u) _SDBusy_PutPixel((uint8_t)(x0 + i), (uint8_t)(y0 + row), COLOR_LEVEL_LINE, f);
            }
        }
    }
}

// 畫完一張子畫面送出；一輪結束才推進動畫，換圖不打斷顏色
static void _SDBusy_DrawSlot(void) {
    _SDBusy_DrawBackground(s_frame_index);
    _SDBusy_DrawLine(s_status_text[s_state], TEXT_STATUS_Y, true, s_frame_index);
    _SDBusy_DrawLine(s_warn_text[s_text_cycle % WARN_COUNT], TEXT_WARN_Y, false, s_frame_index);
    _SDBusy_DrawActor(&s_ghost, s_frame_index);
    _SDBusy_DrawActor(&s_cat, s_frame_index);
    LCD_Screen_Present(s_frame);            // 整張直接送：不經過畫筆、背景刷新與物件合成 (Begin 時已用批次把它們擋住)

    s_frame_index = (uint8_t)((s_frame_index + 1) % COLOR_SUBFRAMES);
    if (s_frame_index == 0) _SDBusy_Advance();

    s_slots++;
    if (TIMER_GetIntFlag(TIMER1) == 1) s_overruns++;
}

void TMR1_IRQHandler(void) {
    if (TIMER_GetIntFlag(TIMER1) == 1) {
        TIMER_ClearIntFlag(TIMER1);
        if (s_slot_hook != 0) s_slot_hook();
    }
}

// 用 HCLK 計數才能精確到 0.1us，鎖住 LCD 掃描週期
static void _SDBusy_TimerInit(void) {
    SYS_UnlockReg();
    CLK_EnableModuleClock(TMR1_MODULE);
    CLK_SetModuleClock(TMR1_MODULE, CLK_CLKSEL1_TMR1_S_HCLK, 0);
    SYS_LockReg();

    TIMER_Open(TIMER1, TIMER_PERIODIC_MODE, BUSY_SLOT_HZ);
    TIMER_SET_PRESCALE_VALUE(TIMER1, 0);
    TIMER_SET_CMP_VALUE(TIMER1, BUSY_SLOT_CYCLES);
    TIMER_EnableInt(TIMER1);
    NVIC_SetPriority(TMR1_IRQn, IRQ_PRIO_BACKGROUND);   // 最低：不擋 Timer0 掃描
    NVIC_EnableIRQ(TMR1_IRQn);
}

static void _SDBusy_Init(void) {
    _SDBusy_BuildLevelData();
    s_ghost.pos = GHOST_START * POS_SCALE;
    _SDBusy_NextSpeeds();
    _SDBusy_PlaceBoth();
    s_slot_hook = _SDBusy_DrawSlot;
    _SDBusy_TimerInit();
    s_ready = true;
}

void SDBusy_Begin(SDBusy_State state) {
    // 中斷內以 s_state 當陣列索引取字串，不合法的值一律當 READING，避免讀到陣列外
    s_state = (state == SDBUSY_WRITING) ? SDBUSY_WRITING : SDBUSY_READING;
    if (s_running) return;

    if (!s_ready) _SDBusy_Init();
    // 灰階先關：有物件 / 掛鉤時 PendSV 送灰階子畫面不看批次，會和動畫輪流送 (End 再開回來；灰點併成黑點，End 會清屏)
    s_saved_grey = LCD_Screen_GetGrey();
    if (s_saved_grey) LCD_Screen_SetGrey(false);
    // 動畫期間獨佔螢幕：開一個批次，LCD 的背景刷新與物件 / 掛鉤合成都會跳過，不會蓋掉子畫面、
    // 也不會打亂子畫面鎖住掃描週期的時間 (主程式用過 LCD 物件時背景刷新是開著的)
    LCD_Screen_BeginUpdate();
    s_saved_contrast = LCD_Screen_GetContrast();
    LCD_Screen_SetContrast(COLOR_CONTRAST);
    s_running = true;
    TIMER_Start(TIMER1);
}

void SDBusy_End(void) {
    if (!s_running) return;

    TIMER_Stop(TIMER1);
    TIMER_ClearIntFlag(TIMER1);
    NVIC_ClearPendingIRQ(TMR1_IRQn);
    s_running = false;
    LCD_Screen_SetContrast(s_saved_contrast);
    LCD_Screen_Clear();                     // 還在批次內：只清顯存
    LCD_Screen_EndUpdate();                 // 交還螢幕：送出清空的畫面 (有物件 / 掛鉤時由合成重畫)
    if (s_saved_grey) LCD_Screen_SetGrey(true);   // 灰階開回來 (對比度跟著換成灰階用的，關掉時還原成上面這個)
}

uint32_t SDBusy_GetSlotCount(void) {
    return s_slots;
}

uint32_t SDBusy_GetOverrunCount(void) {
    return s_overruns;
}
