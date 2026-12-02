#ifndef BUZZER_NOTES_H
#define BUZZER_NOTES_H

/******************************************************************************
 * @file     Buzzer_Notes.h
 * @brief    標準 88 鍵鋼琴音律庫 + 延伸高音 (Standard 88-Key Piano Note Atlas + Extended Treble)
 * 
 * @note     本檔收錄標準鋼琴 88 鍵科學音高記號 (SPN - Scientific Pitch Notation)
 *           範圍自 A0 (27.5 Hz) 至 C8 (4186 Hz)，符合國際標準十二平均律。
 *           另延伸 C#8 ~ F#9 (編號 89 ~ 106，至 11840 Hz)：板上蜂鳴器實測可清楚發聲到 F#9，G9 起聽不到。
 *           每組音符皆附帶：頻率(Hz)、半週期(us)、唱名(Do-Re-Mi)、簡譜數字(1-7)與等音異名。
 ******************************************************************************/

#include <stdint.h>

// 休止符 (Rest)
#define REST 0

// 音符總數 (88 鍵 + 延伸高音 18 個)；頻率表 / 半週期表索引 1 ~ NOTE_COUNT
#define NOTE_COUNT 106

/* ============================================================================
 * 鋼琴 88 鍵標準音名定義 (1 ~ 88) + 延伸高音 (89 ~ 106)
 * 欄位說明：[音名巨集]  [索引]  // [頻率 Hz] | [半週期 us] | [唱名] | [簡譜] | [說明/等音異名]
 * ============================================================================ */

// --- 第 0 八度 (Octave 0) - 次低音 (Sub-contra) ---
#define NOTE_A0     1  /*   28 Hz | 18182 us | La   | 簡譜 6  */
#define NOTE_AS0    2  /*   29 Hz | 17161 us | La#  | 簡譜 6# | 等音: NOTE_BF0 (降Si) */
#define NOTE_B0     3  /*   31 Hz | 16198 us | Si   | 簡譜 7  */

// --- 第 1 八度 (Octave 1) - 大字二組 / 逆低音 (Contra) ---
#define NOTE_C1     4  /*   33 Hz | 15289 us | Do   | 簡譜 1  */
#define NOTE_CS1    5  /*   35 Hz | 14431 us | Do#  | 簡譜 1# | 等音: NOTE_DF1 (降Re) */
#define NOTE_D1     6  /*   37 Hz | 13621 us | Re   | 簡譜 2  */
#define NOTE_DS1    7  /*   39 Hz | 12856 us | Re#  | 簡譜 2# | 等音: NOTE_EF1 (降Mi) */
#define NOTE_E1     8  /*   41 Hz | 12135 us | Mi   | 簡譜 3  */
#define NOTE_F1     9  /*   44 Hz | 11454 us | Fa   | 簡譜 4  */
#define NOTE_FS1   10  /*   46 Hz | 10811 us | Fa#  | 簡譜 4# | 等音: NOTE_GF1 (降Sol) */
#define NOTE_G1    11  /*   49 Hz | 10204 us | Sol  | 簡譜 5  */
#define NOTE_GS1   12  /*   52 Hz |  9631 us | Sol# | 簡譜 5# | 等音: NOTE_AF1 (降La) */
#define NOTE_A1    13  /*   55 Hz |  9091 us | La   | 簡譜 6  */
#define NOTE_AS1   14  /*   58 Hz |  8581 us | La#  | 簡譜 6# | 等音: NOTE_BF1 (降Si) */
#define NOTE_B1    15  /*   62 Hz |  8099 us | Si   | 簡譜 7  */

// --- 第 2 八度 (Octave 2) - 大字一組 / 倍低音 (Great) ---
#define NOTE_C2    16  /*   65 Hz |  7645 us | Do   | 簡譜 1  */
#define NOTE_CS2   17  /*   69 Hz |  7215 us | Do#  | 簡譜 1# | 等音: NOTE_DF2 (降Re) */
#define NOTE_D2    18  /*   73 Hz |  6810 us | Re   | 簡譜 2  */
#define NOTE_DS2   19  /*   78 Hz |  6428 us | Re#  | 簡譜 2# | 等音: NOTE_EF2 (降Mi) */
#define NOTE_E2    20  /*   82 Hz |  6067 us | Mi   | 簡譜 3  */
#define NOTE_F2    21  /*   87 Hz |  5727 us | Fa   | 簡譜 4  */
#define NOTE_FS2   22  /*   92 Hz |  5405 us | Fa#  | 簡譜 4# | 等音: NOTE_GF2 (降Sol) */
#define NOTE_G2    23  /*   98 Hz |  5102 us | Sol  | 簡譜 5  */
#define NOTE_GS2   24  /*  104 Hz |  4816 us | Sol# | 簡譜 5# | 等音: NOTE_AF2 (降La) */
#define NOTE_A2    25  /*  110 Hz |  4545 us | La   | 簡譜 6  */
#define NOTE_AS2   26  /*  117 Hz |  4290 us | La#  | 簡譜 6# | 等音: NOTE_BF2 (降Si) */
#define NOTE_B2    27  /*  123 Hz |  4050 us | Si   | 簡譜 7  */

// --- 第 3 八度 (Octave 3) - 小字組 / 低音 (Small) ---
#define NOTE_C3    28  /*  131 Hz |  3822 us | Do   | 簡譜 1  */
#define NOTE_CS3   29  /*  139 Hz |  3608 us | Do#  | 簡譜 1# | 等音: NOTE_DF3 (降Re) */
#define NOTE_D3    30  /*  147 Hz |  3405 us | Re   | 簡譜 2  */
#define NOTE_DS3   31  /*  156 Hz |  3214 us | Re#  | 簡譜 2# | 等音: NOTE_EF3 (降Mi) */
#define NOTE_E3    32  /*  165 Hz |  3034 us | Mi   | 簡譜 3  */
#define NOTE_F3    33  /*  175 Hz |  2863 us | Fa   | 簡譜 4  */
#define NOTE_FS3   34  /*  185 Hz |  2703 us | Fa#  | 簡譜 4# | 等音: NOTE_GF3 (降Sol) */
#define NOTE_G3    35  /*  196 Hz |  2551 us | Sol  | 簡譜 5  */
#define NOTE_GS3   36  /*  208 Hz |  2408 us | Sol# | 簡譜 5# | 等音: NOTE_AF3 (降La) */
#define NOTE_A3    37  /*  220 Hz |  2273 us | La   | 簡譜 6  */
#define NOTE_AS3   38  /*  233 Hz |  2145 us | La#  | 簡譜 6# | 等音: NOTE_BF3 (降Si) */
#define NOTE_B3    39  /*  247 Hz |  2025 us | Si   | 簡譜 7  */

// --- 第 4 八度 (Octave 4) - 中央 C 音域 (One-line / Mid) ---
#define NOTE_C4    40  /*  262 Hz |  1911 us | Do   | 簡譜 1  | (中央 C / Middle C) */
#define NOTE_CS4   41  /*  277 Hz |  1804 us | Do#  | 簡譜 1# | 等音: NOTE_DF4 (降Re) */
#define NOTE_D4    42  /*  294 Hz |  1703 us | Re   | 簡譜 2  */
#define NOTE_DS4   43  /*  311 Hz |  1607 us | Re#  | 簡譜 2# | 等音: NOTE_EF4 (降Mi) */
#define NOTE_E4    44  /*  330 Hz |  1517 us | Mi   | 簡譜 3  */
#define NOTE_F4    45  /*  349 Hz |  1432 us | Fa   | 簡譜 4  */
#define NOTE_FS4   46  /*  370 Hz |  1351 us | Fa#  | 簡譜 4# | 等音: NOTE_GF4 (降Sol) */
#define NOTE_G4    47  /*  392 Hz |  1276 us | Sol  | 簡譜 5  */
#define NOTE_GS4   48  /*  415 Hz |  1204 us | Sol# | 簡譜 5# | 等音: NOTE_AF4 (降La) */
#define NOTE_A4    49  /*  440 Hz |  1136 us | La   | 簡譜 6  | (標準調音基準音 A440) */
#define NOTE_AS4   50  /*  466 Hz |  1073 us | La#  | 簡譜 6# | 等音: NOTE_BF4 (降Si) */
#define NOTE_B4    51  /*  494 Hz |  1012 us | Si   | 簡譜 7  */

// --- 第 5 八度 (Octave 5) - 高音域 (Two-line / Treble) ---
#define NOTE_C5    52  /*  523 Hz |   956 us | Do   | 簡譜 1  */
#define NOTE_CS5   53  /*  554 Hz |   902 us | Do#  | 簡譜 1# | 等音: NOTE_DF5 (降Re) */
#define NOTE_D5    54  /*  587 Hz |   851 us | Re   | 簡譜 2  */
#define NOTE_DS5   55  /*  622 Hz |   804 us | Re#  | 簡譜 2# | 等音: NOTE_EF5 (降Mi) */
#define NOTE_E5    56  /*  659 Hz |   758 us | Mi   | 簡譜 3  */
#define NOTE_F5    57  /*  698 Hz |   716 us | Fa   | 簡譜 4  */
#define NOTE_FS5   58  /*  740 Hz |   676 us | Fa#  | 簡譜 4# | 等音: NOTE_GF5 (降Sol) */
#define NOTE_G5    59  /*  784 Hz |   638 us | Sol  | 簡譜 5  */
#define NOTE_GS5   60  /*  831 Hz |   602 us | Sol# | 簡譜 5# | 等音: NOTE_AF5 (降La) */
#define NOTE_A5    61  /*  880 Hz |   568 us | La   | 簡譜 6  */
#define NOTE_AS5   62  /*  932 Hz |   536 us | La#  | 簡譜 6# | 等音: NOTE_BF5 (降Si) */
#define NOTE_B5    63  /*  988 Hz |   506 us | Si   | 簡譜 7  */

// --- 第 6 八度 (Octave 6) - 倍高音域 (Three-line / High) ---
#define NOTE_C6    64  /* 1047 Hz |   478 us | Do   | 簡譜 1  */
#define NOTE_CS6   65  /* 1109 Hz |   451 us | Do#  | 簡譜 1# | 等音: NOTE_DF6 (降Re) */
#define NOTE_D6    66  /* 1175 Hz |   426 us | Re   | 簡譜 2  */
#define NOTE_DS6   67  /* 1245 Hz |   402 us | Re#  | 簡譜 2# | 等音: NOTE_EF6 (降Mi) */
#define NOTE_E6    68  /* 1319 Hz |   379 us | Mi   | 簡譜 3  */
#define NOTE_F6    69  /* 1397 Hz |   358 us | Fa   | 簡譜 4  */
#define NOTE_FS6   70  /* 1480 Hz |   338 us | Fa#  | 簡譜 4# | 等音: NOTE_GF6 (降Sol) */
#define NOTE_G6    71  /* 1568 Hz |   319 us | Sol  | 簡譜 5  */
#define NOTE_GS6   72  /* 1661 Hz |   301 us | Sol# | 簡譜 5# | 等音: NOTE_AF6 (降La) */
#define NOTE_A6    73  /* 1760 Hz |   284 us | La   | 簡譜 6  */
#define NOTE_AS6   74  /* 1865 Hz |   268 us | La#  | 簡譜 6# | 等音: NOTE_BF6 (降Si) */
#define NOTE_B6    75  /* 1976 Hz |   253 us | Si   | 簡譜 7  */

// --- 第 7 八度 (Octave 7) - 超高音域 (Four-line / Top) ---
#define NOTE_C7    76  /* 2093 Hz |   239 us | Do   | 簡譜 1  */
#define NOTE_CS7   77  /* 2217 Hz |   225 us | Do#  | 簡譜 1# | 等音: NOTE_DF7 (降Re) */
#define NOTE_D7    78  /* 2349 Hz |   213 us | Re   | 簡譜 2  */
#define NOTE_DS7   79  /* 2489 Hz |   201 us | Re#  | 簡譜 2# | 等音: NOTE_EF7 (降Mi) */
#define NOTE_E7    80  /* 2637 Hz |   190 us | Mi   | 簡譜 3  */
#define NOTE_F7    81  /* 2794 Hz |   179 us | Fa   | 簡譜 4  */
#define NOTE_FS7   82  /* 2960 Hz |   169 us | Fa#  | 簡譜 4# | 等音: NOTE_GF7 (降Sol) */
#define NOTE_G7    83  /* 3136 Hz |   159 us | Sol  | 簡譜 5  */
#define NOTE_GS7   84  /* 3322 Hz |   150 us | Sol# | 簡譜 5# | 等音: NOTE_AF7 (降La) */
#define NOTE_A7    85  /* 3520 Hz |   142 us | La   | 簡譜 6  */
#define NOTE_AS7   86  /* 3729 Hz |   134 us | La#  | 簡譜 6# | 等音: NOTE_BF7 (降Si) */
#define NOTE_B7    87  /* 3951 Hz |   127 us | Si   | 簡譜 7  */

// --- 第 8 八度 (Octave 8) - 極高音 (Five-line / Highest) ---
#define NOTE_C8    88  /* 4186 Hz |   119 us | Do   | 簡譜 1  */

/* ----------------------------------------------------------------------------
 * 延伸高音 (超出鋼琴 88 鍵)：板上蜂鳴器實測可清楚發聲到 F#9
 * ---------------------------------------------------------------------------- */
#define NOTE_CS8   89  /*  4435 Hz |  113 us | Do#  | 簡譜 1# | 等音: NOTE_DF8 (降Re) */
#define NOTE_D8    90  /*  4699 Hz |  106 us | Re   | 簡譜 2  */
#define NOTE_DS8   91  /*  4978 Hz |  100 us | Re#  | 簡譜 2# | 等音: NOTE_EF8 (降Mi) */
#define NOTE_E8    92  /*  5274 Hz |   95 us | Mi   | 簡譜 3  */
#define NOTE_F8    93  /*  5588 Hz |   89 us | Fa   | 簡譜 4  */
#define NOTE_FS8   94  /*  5920 Hz |   84 us | Fa#  | 簡譜 4# | 等音: NOTE_GF8 (降Sol) */
#define NOTE_G8    95  /*  6272 Hz |   80 us | Sol  | 簡譜 5  */
#define NOTE_GS8   96  /*  6645 Hz |   75 us | Sol# | 簡譜 5# | 等音: NOTE_AF8 (降La) */
#define NOTE_A8    97  /*  7040 Hz |   71 us | La   | 簡譜 6  */
#define NOTE_AS8   98  /*  7459 Hz |   67 us | La#  | 簡譜 6# | 等音: NOTE_BF8 (降Si) */
#define NOTE_B8    99  /*  7902 Hz |   63 us | Si   | 簡譜 7  */

// --- 第 9 八度 (Octave 9) - 延伸極高音 (實測只到 F#9) ---
#define NOTE_C9   100  /*  8372 Hz |   60 us | Do   | 簡譜 1  */
#define NOTE_CS9  101  /*  8870 Hz |   56 us | Do#  | 簡譜 1# | 等音: NOTE_DF9 (降Re) */
#define NOTE_D9   102  /*  9397 Hz |   53 us | Re   | 簡譜 2  */
#define NOTE_DS9  103  /*  9956 Hz |   50 us | Re#  | 簡譜 2# | 等音: NOTE_EF9 (降Mi) */
#define NOTE_E9   104  /* 10548 Hz |   47 us | Mi   | 簡譜 3  */
#define NOTE_F9   105  /* 11175 Hz |   45 us | Fa   | 簡譜 4  */
#define NOTE_FS9  106  /* 11840 Hz |   42 us | Fa#  | 簡譜 4# | 等音: NOTE_GF9 (降Sol) */

/* ============================================================================
 * 等音異名降半音 (Flat / Enharmonic) 別名巨集
 * ============================================================================ */
#define NOTE_BF0   NOTE_AS0
#define NOTE_DF1   NOTE_CS1
#define NOTE_EF1   NOTE_DS1
#define NOTE_GF1   NOTE_FS1
#define NOTE_AF1   NOTE_GS1
#define NOTE_BF1   NOTE_AS1
#define NOTE_DF2   NOTE_CS2
#define NOTE_EF2   NOTE_DS2
#define NOTE_GF2   NOTE_FS2
#define NOTE_AF2   NOTE_GS2
#define NOTE_BF2   NOTE_AS2
#define NOTE_DF3   NOTE_CS3
#define NOTE_EF3   NOTE_DS3
#define NOTE_GF3   NOTE_FS3
#define NOTE_AF3   NOTE_GS3
#define NOTE_BF3   NOTE_AS3
#define NOTE_DF4   NOTE_CS4
#define NOTE_EF4   NOTE_DS4
#define NOTE_GF4   NOTE_FS4
#define NOTE_AF4   NOTE_GS4
#define NOTE_BF4   NOTE_AS4
#define NOTE_DF5   NOTE_CS5
#define NOTE_EF5   NOTE_DS5
#define NOTE_GF5   NOTE_FS5
#define NOTE_AF5   NOTE_GS5
#define NOTE_BF5   NOTE_AS5
#define NOTE_DF6   NOTE_CS6
#define NOTE_EF6   NOTE_DS6
#define NOTE_GF6   NOTE_FS6
#define NOTE_AF6   NOTE_GS6
#define NOTE_BF6   NOTE_AS6
#define NOTE_DF7   NOTE_CS7
#define NOTE_EF7   NOTE_DS7
#define NOTE_GF7   NOTE_FS7
#define NOTE_AF7   NOTE_GS7
#define NOTE_BF7   NOTE_AS7
#define NOTE_DF8   NOTE_CS8
#define NOTE_EF8   NOTE_DS8
#define NOTE_GF8   NOTE_FS8
#define NOTE_AF8   NOTE_GS8
#define NOTE_BF8   NOTE_AS8
#define NOTE_DF9   NOTE_CS9
#define NOTE_EF9   NOTE_DS9
#define NOTE_GF9   NOTE_FS9

/* ============================================================================
 * 頻率表 (Hz) 與半週期表 (us) 宣告 (索引 0 為休止符，1 ~ NOTE_COUNT 為各音符)
 * ============================================================================ */
extern const uint16_t Buzzer_NoteFreqHz[NOTE_COUNT + 1];        /* 頻率 (Hz)，例：Buzzer_NoteFreqHz[NOTE_A4] = 440 */
extern const uint16_t Buzzer_NoteHalfPeriodUs[NOTE_COUNT + 1];  /* 半週期 (微秒 us)，阻塞式 On/Off 自己產生方波時用 */

#endif /* BUZZER_NOTES_H */
