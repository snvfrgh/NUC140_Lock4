#ifndef SEG7_SHAPES_H
#define SEG7_SHAPES_H

/******************************************************************************
 * @file     Seg7_Shapes.h
 * @brief    七段顯示器圖元與字形精靈圖集 (7-Segment Sprite & Shape Atlas)
 * 
 * @note     本檔收錄七段顯示器之硬體筆畫腳位 (S7_A~G)、幾何圖元、
 *           數字 0~9 與英文字母 A~Z (國際標準混合大小寫) 完整積木庫。
 ******************************************************************************/

#include <stdint.h>
#include "NUC100Series.h"

/******************************************************************************
 * [硬體腳位錯位接法]
 * 筆畫腳位 PE0~PE7 為 Active-Low (經 300Ω 接共陽七段，腳位輸出 0 才亮)；
 * 選位腳位 PC4~PC7 為 Active-High (推 8050 NPN 把 VCC5 接到 COM，輸出 1 選中)。
 * 本檔所有遮罩已轉為「1 = 亮」(S7_NONE = 0x00 全滅)，由 Seg7.c 的 _Seg7_Output() 反相輸出到 PE。
 * 8 根燈管並非照著字母順序對應 PE0~PE7，而是特殊交錯接法：
 *
 *            PE3 (A)
 *          -----------
 *         |           |
 *    PE2  |           | PE4
 *    (F)  |           | (B)
 *         |  PE7 (G)  |
 *          -----------
 *         |           |
 *    PE6  |           | PE0
 *    (E)  |           | (C)
 *         |           |
 *          -----------     . PE1 (DP 小數點)
 *            PE5 (D)
 *
 * 快速對照表：PE7=G, PE6=E, PE5=D, PE4=B, PE3=A, PE2=F, PE1=DP, PE0=C
 ******************************************************************************/
#define S7_NONE 0x00 // 空白 (全滅)
#define S7_ALL 0xFF  // 全亮 (包含小數點)
#define S7_A BIT3    // 頂部
#define S7_B BIT4    // 右上
#define S7_C BIT0    // 右下
#define S7_D BIT5    // 底部
#define S7_E BIT6    // 左下
#define S7_F BIT2    // 左上
#define S7_G BIT7    // 中間
#define S7_DP BIT1   // 小數點
/* ============================================================================
 * 自訂幾何圖案庫 (Geometric Shape Primitives)
 * ============================================================================
 */
/* 方框類 (Squares & Boxes) */
#define S7_SHAPE_SQ_UP (S7_A | S7_B | S7_G | S7_F) /* 上半方框 */
#define S7_SHAPE_SQ_DN (S7_G | S7_C | S7_D | S7_E) /* 下半方框 */
#define S7_SHAPE_BOX                                                           \
  (S7_A | S7_B | S7_C | S7_D | S7_E | S7_F) /* 外圍大方框 (中文「口」) */

/* 橫條類 (Horizontal Bars) */
#define S7_SHAPE_BAR_TOP (S7_A)             /* 頂部橫線 */
#define S7_SHAPE_BAR_MID (S7_G)             /* 中間橫線 (連字號 -) */
#define S7_SHAPE_BAR_BOT (S7_D)             /* 底部橫線 (底線 _) */
#define S7_SHAPE_BAR_2 (S7_A | S7_D)        /* 上下雙橫線 (等號 =) */
#define S7_SHAPE_BAR_3 (S7_A | S7_G | S7_D) /* 上中下三橫線 (中文「三」) */

/* 直條類 (Vertical Columns) */
#define S7_SHAPE_COL_LEFT (S7_F | S7_E)  /* 左側雙豎線 */
#define S7_SHAPE_COL_RIGHT (S7_B | S7_C) /* 右側雙豎線 (數字 1 / 雙直條) */
#define S7_SHAPE_COL_UP_L (S7_F)         /* 左上單豎線 */
#define S7_SHAPE_COL_UP_R (S7_B)         /* 右上單豎線 */
#define S7_SHAPE_COL_DN_L (S7_E)         /* 左下單豎線 */
#define S7_SHAPE_COL_DN_R (S7_C)         /* 右下單豎線 */

/* 拐角與邊角類 (Corners) */
#define S7_SHAPE_CORNER_TL (S7_A | S7_F) /* 左上拐角 ┌ */
#define S7_SHAPE_CORNER_TR (S7_A | S7_B) /* 右上拐角 ┐ */
#define S7_SHAPE_CORNER_BL (S7_D | S7_E) /* 左下拐角 └ */
#define S7_SHAPE_CORNER_BR (S7_D | S7_C) /* 右下拐角 ┘ */

/* 開口容器類 (Cups & Caps) */
#define S7_SHAPE_CUP (S7_F | S7_E | S7_D | S7_C | S7_B) /* 開口朝上 U 型 */
#define S7_SHAPE_CAP (S7_F | S7_A | S7_B | S7_E | S7_C) /* 開口朝下 倒 U / 門型 */

/* 常用符號 (Common Symbols) */
#define S7_SHAPE_DEGREE (S7_SHAPE_SQ_UP)    /* 度數符號 ° (上半方框)；減號 - 用 S7_SHAPE_BAR_MID */

/* ============================================================================
 * 數字形狀類 (Digits 0~9，純七段，不含小數點)
 * ============================================================================
 */
/*
 *   ---
 *  |   |
 *
 *  |   |
 *   ---
 */
#define S7_SHAPE_0 (S7_SHAPE_BOX) /* 0: 外圍一圈 (口) */

/*
 *
 *      |
 *
 *      |
 *
 */
#define S7_SHAPE_1 (S7_SHAPE_COL_RIGHT) /* 1: 右側雙豎線 */

/*
 *   ---
 *      |
 *   ---
 *  |
 *   ---
 */
#define S7_SHAPE_2 (S7_A | S7_B | S7_G | S7_E | S7_D) /* 2 */

/*
 *   ---
 *      |
 *   ---
 *      |
 *   ---
 */
#define S7_SHAPE_3 (S7_A | S7_B | S7_G | S7_C | S7_D) /* 3 */

/*
 *
 *  |   |
 *   ---
 *      |
 *
 */
#define S7_SHAPE_4 (S7_F | S7_G | S7_B | S7_C) /* 4 */

/*
 *   ---
 *  |
 *   ---
 *      |
 *   ---
 */
#define S7_SHAPE_5 (S7_A | S7_F | S7_G | S7_C | S7_D) /* 5 */

/*
 *   ---
 *  |
 *   ---
 *  |   |
 *   ---
 */
#define S7_SHAPE_6 (S7_A | S7_F | S7_G | S7_E | S7_D | S7_C) /* 6 */

/*
 *   ---
 *      |
 *
 *      |
 *
 */
#define S7_SHAPE_7 (S7_A | S7_B | S7_C) /* 7 */

/*
 *   ---
 *  |   |
 *   ---
 *  |   |
 *   ---
 */
#define S7_SHAPE_8 (S7_SHAPE_BOX | S7_G) /* 8: 七段全亮 (不含小數點) */

/*
 *   ---
 *  |   |
 *   ---
 *      |
 *   ---
 */
#define S7_SHAPE_9 (S7_A | S7_B | S7_C | S7_D | S7_F | S7_G) /* 9 */

/* ============================================================================
 * 英文字母形狀類 (Letters A~Z，標準混合大小寫最佳辨識度表)
 * ============================================================================
 */
/*
 *   ---
 *  |   |
 *   ---
 *  |   |
 *
 */
#define S7_SHAPE_A (S7_A | S7_B | S7_C | S7_E | S7_F | S7_G) /* A: 方正大寫 A */

/*
 *
 *  |
 *   ---
 *  |   |
 *   ---
 */
#define S7_SHAPE_B                                                             \
  (S7_C | S7_D | S7_E | S7_F | S7_G) /* b: 必用小寫，避免與 8 混淆 */

/*
 *   ---
 *  |
 *
 *  |
 *   ---
 */
#define S7_SHAPE_C (S7_A | S7_D | S7_E | S7_F) /* C: 大寫 C */

/*
 *
 *      |
 *   ---
 *  |   |
 *   ---
 */
#define S7_SHAPE_D                                                             \
  (S7_B | S7_C | S7_D | S7_E | S7_G) /* d: 必用小寫，避免與 0 混淆 */

/*
 *   ---
 *  |
 *   ---
 *  |
 *   ---
 */
#define S7_SHAPE_E (S7_A | S7_D | S7_E | S7_F | S7_G) /* E: 大寫 E */

/*
 *   ---
 *  |
 *   ---
 *  |
 *
 */
#define S7_SHAPE_F (S7_A | S7_E | S7_F | S7_G) /* F: 大寫 F */

/*
 *   ---
 *  |
 *
 *  |   |
 *   ---
 */
#define S7_SHAPE_G                                                             \
  (S7_A | S7_C | S7_D | S7_E | S7_F) /* G: 大寫 G (像 6 無中橫) */

/*
 *
 *  |   |
 *   ---
 *  |   |
 *
 */
#define S7_SHAPE_H (S7_B | S7_C | S7_E | S7_F | S7_G) /* H: 大寫 H */

/*
 *
 *
 *
 *      |
 *
 */
#define S7_SHAPE_I (S7_C) /* i: 右下單豎線 (小寫 i) */

/*
 *
 *      |
 *
 *  |   |
 *   ---
 */
#define S7_SHAPE_J (S7_B | S7_C | S7_D | S7_E) /* J: 大寫 J */

/*
 *
 *  |   |
 *   ---
 *  |   |
 *
 */
#define S7_SHAPE_K (S7_B | S7_C | S7_E | S7_F | S7_G) /* K: 沿用 H 輪廓 */

/*
 *
 *  |
 *
 *  |
 *   ---
 */
#define S7_SHAPE_L (S7_D | S7_E | S7_F) /* L: 大寫 L */

/*
 *
 *
 *   ---
 *  |   |
 *
 */
#define S7_SHAPE_M (S7_C | S7_E | S7_G) /* m: 沿用 n 輪廓 */

/*
 *
 *
 *   ---
 *  |   |
 *
 */
#define S7_SHAPE_N (S7_C | S7_E | S7_G) /* n: 必用小寫，無法顯示斜線 */

/*
 *
 *
 *   ---
 *  |   |
 *   ---
 */
#define S7_SHAPE_O                                                             \
  (S7_C | S7_D | S7_E | S7_G) /* o: 必用小寫下半圈，避免與 0 混淆 */

/*
 *   ---
 *  |   |
 *   ---
 *  |
 *
 */
#define S7_SHAPE_P (S7_A | S7_B | S7_E | S7_F | S7_G) /* P: 大寫 P */

/*
 *   ---
 *  |   |
 *   ---
 *      |
 *
 */
#define S7_SHAPE_Q (S7_A | S7_B | S7_C | S7_F | S7_G) /* q: 像 9 */

/*
 *
 *
 *   ---
 *  |
 *
 */
#define S7_SHAPE_R (S7_E | S7_G) /* r: 必用小寫，避免與 P 混淆 */

/*
 *   ---
 *  |
 *   ---
 *      |
 *   ---
 */
#define S7_SHAPE_S (S7_A | S7_C | S7_D | S7_F | S7_G) /* S: 大寫 S (像 5) */

/*
 *
 *  |
 *   ---
 *  |
 *   ---
 */
#define S7_SHAPE_T (S7_D | S7_E | S7_F | S7_G) /* t: 必用小寫倒 F */

/*
 *
 *  |   |
 *
 *  |   |
 *   ---
 */
#define S7_SHAPE_U (S7_B | S7_C | S7_D | S7_E | S7_F) /* U: 大寫 U */

/*
 *
 *
 *
 *  |   |
 *   ---
 */
#define S7_SHAPE_V (S7_C | S7_D | S7_E) /* v: 小寫 u 輪廓 */

/*
 *
 *  |   |
 *
 *  |   |
 *   ---
 */
#define S7_SHAPE_W (S7_B | S7_C | S7_D | S7_E | S7_F) /* W: 沿用 U 輪廓 */

/*
 *
 *  |   |
 *   ---
 *  |   |
 *
 */
#define S7_SHAPE_X (S7_B | S7_C | S7_E | S7_F | S7_G) /* X: 沿用 H 輪廓 */

/*
 *
 *  |   |
 *   ---
 *      |
 *   ---
 */
#define S7_SHAPE_Y                                                             \
  (S7_B | S7_C | S7_D | S7_F | S7_G) /* Y: 大寫 Y (像 4 無頂橫) */

/*
 *   ---
 *      |
 *   ---
 *  |
 *   ---
 */
#define S7_SHAPE_Z (S7_A | S7_B | S7_D | S7_E | S7_G) /* Z: 像 2 */

/* ============================================================================
 * 外圈繞圈路徑 (Circle Path)
 * ============================================================================
 * 一顆七段外圈的 6 根燈管，從頂部開始順時針排列 (中間 G 不在路徑上)：
 *
 *         [0] A
 *        -------
 *  [5] F|       |B [1]
 *       |       |
 *        -------
 *  [4] E|       |C [2]
 *       |       |
 *        -------
 *         [3] D
 *
 * 用編號就能算出外圈上的第幾根，不用記筆畫：
 *   順時針轉圈   Seg7_VRAM_Set(0, S7_CIRCLE_PATH[i]);  i = (i + 1) % S7_CIRCLE_PATH_LEN;
 *   逆時針轉圈   i = (i == 0) ? S7_CIRCLE_PATH_LEN - 1 : i - 1;
 *   外圈進度條   for (k = 0; k < level; k++) mask |= S7_CIRCLE_PATH[k];   (level 0 ~ 6)
 *   多光點同轉   S7_CIRCLE_PATH[(i + 3) % S7_CIRCLE_PATH_LEN] = 對角那一根
 * 定時轉圈：EVERY_MS(spin, 100) { 上面「順時針轉圈」那一行 }
 * ============================================================================
 */
#define S7_CIRCLE_PATH_LEN 6u
extern const uint8_t S7_CIRCLE_PATH[S7_CIRCLE_PATH_LEN];

#endif /* SEG7_SHAPES_H */
