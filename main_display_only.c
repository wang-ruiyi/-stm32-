/**
 ******************************************************************************
 * @file    main_display_only.c
 * @brief   STM32F103 四位七段数码管 — 仅显示/演示逻辑（做法1 粘贴源）
 *
 * 不含：main()、SystemClock_Config、MX_GPIO_Init、MX_TIM2_Init、
 *       HAL_TIM_Base_MspInit、Error_Handler。
 * CubeMX 负责时钟/GPIO/TIM2/NVIC；本文件负责段码、扫描、三阶段 FSM。
 *
 * --------------------------------------------------------------------------
 * 【做法1 — 与 CubeMX 生成工程合并的精确粘贴位置】
 * --------------------------------------------------------------------------
 *
 * 方式 A（推荐）：将本文件与 main_display_only.h 加入工程 Core/Src、Core/Inc，
 * 在 main.c 的 USER CODE 区仅粘贴下方「片段」；勿重复 MX_* 与 htim2 定义。
 *
 * 方式 B：把本文件中对应段落复制进 CubeMX 生成的 USER CODE 块（勿整文件替换 main.c）。
 *
 * 1) Core/Src/main.c — USER CODE BEGIN Includes
 *    #include "main_display_only.h"
 *
 * 2) Core/Src/main.c — USER CODE BEGIN PV 之前或 Private defines 区
 *    （若用方式 A 加独立 .c，则跳过；宏 DIGIT_ACTIVE_HIGH 等已在下方本文件内）
 *
 * 3) Core/Src/main.c — USER CODE BEGIN 2（MX_* 调用之后、while(1) 之前）
 *    App_Display_Init();
 *    if (HAL_TIM_Base_Start_IT(&htim2) != HAL_OK) {
 *      Error_Handler();
 *    }
 *
 * 4) Core/Src/main.c — USER CODE BEGIN 3（while(1) 循环内）
 *    App_Display_Task();
 *
 * 5) Core/Src/main.c — USER CODE BEGIN 4
 *    或 stm32f1xx_hal_tim.c 同工程中的回调区 / 用户自定义 HAL 回调文件：
 *    粘贴 HAL_TIM_PeriodElapsedCallback 片段（见本文件末尾注释块）。
 *
 * 6) Core/Src/stm32f1xx_it.c — TIM2_IRQHandler
 *    保持 CubeMX 生成，必须为：
 *      void TIM2_IRQHandler(void) {
 *        HAL_TIM_IRQHandler(&htim2);
 *      }
 *    不要在此直接调用 App_Display_ScanTick（由 HAL 回调链触发）。
 *
 * 7) Core/Inc/main.h — USER CODE BEGIN Private defines 或 ET Includes 后
 *    extern TIM_HandleTypeDef htim2;
 *    （htim2 由 CubeMX 在 main.c 中定义，it.c 与回调需此声明）
 *
 * 引脚：PA0..PA3 位选 DIG1..4，PB0..PB7 段 a..g + dp。详见 CUBEMX_SETUP.txt。
 ******************************************************************************
 */

#include "main.h"
#include "main_display_only.h"

/*==================== 用户按硬件修改 ====================*/
#define DIGIT_ACTIVE_HIGH   1u  /* 1=高电平选中该位；0=低电平选中 */
#define SEG_ACTIVE_HIGH     1u  /* 1=高电平点亮段（共阴）；0=共阳取反 */

#define SEG_GPIO_PORT       GPIOB
#define DIG_GPIO_PORT       GPIOA

/* PB0..PB6 = a..g, PB7 = dp */
static const uint16_t seg_pins[8] = {
  GPIO_PIN_0, GPIO_PIN_1, GPIO_PIN_2, GPIO_PIN_3,
  GPIO_PIN_4, GPIO_PIN_5, GPIO_PIN_6, GPIO_PIN_7
};

/* PA0..PA3 = 从左到右 DIG1..DIG4（最高位在左） */
static const uint16_t dig_pins[4] = {
  GPIO_PIN_0, GPIO_PIN_1, GPIO_PIN_2, GPIO_PIN_3
};

#define DIGIT_COUNT         4u

/* 节拍：HAL_GetTick 毫秒 */
#define STEP_HOLD_MS        600u
#define BLINK_HALF_MS       200u
#define BLINK_CYCLES        3u   /* 质数：亮-暗 计 1 次闪烁，共 3 次 */

/*==================== 段码表（共阴，点亮为 1） ====================*/
static const uint8_t kFont[10] = {
  0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};
#define SEG_BLANK  0x00u
#define SEG_MINUS  0x40u  /* 仅 g 段 */

static uint8_t g_seg_code[4];
static uint8_t g_mux_index;

typedef enum {
  PHASE_NEG_INT = 0,
  PHASE_NEG_FRAC,
  PHASE_POS_INT
} phase_t;

static phase_t g_phase;
static int32_t g_p1;          /* -9 .. -1 */
static int32_t g_p2_tenth;    /* -9 .. -1 表示 -0.9 .. -0.1 */
static int32_t g_p3;          /* 0 .. 20 */

static uint32_t g_deadline_ms;

typedef enum {
  P3_SHOW = 0,
  P3_BLINK
} p3_ui_t;

static p3_ui_t g_p3_ui;
static uint8_t g_p3_blink_left;
static uint8_t g_p3_blink_on;
static uint32_t g_p3_blink_deadline_ms;

/* ---------- 段/位驱动 ---------- */

static void seg_write_raw(uint8_t code)
{
  uint8_t c = code;
  if (!SEG_ACTIVE_HIGH) {
    c = (uint8_t)~c;
  }
  for (uint32_t b = 0; b < 8u; b++) {
    GPIO_PinState st = ((c >> b) & 1u) ? GPIO_PIN_SET : GPIO_PIN_RESET;
    HAL_GPIO_WritePin(SEG_GPIO_PORT, seg_pins[b], st);
  }
}

static void digit_all_off(void)
{
  for (uint32_t i = 0; i < DIGIT_COUNT; i++) {
    HAL_GPIO_WritePin(DIG_GPIO_PORT, dig_pins[i],
                      DIGIT_ACTIVE_HIGH ? GPIO_PIN_RESET : GPIO_PIN_SET);
  }
}

static void digit_select(uint8_t idx)
{
  digit_all_off();
  if (idx < DIGIT_COUNT) {
    HAL_GPIO_WritePin(DIG_GPIO_PORT, dig_pins[idx],
                      DIGIT_ACTIVE_HIGH ? GPIO_PIN_SET : GPIO_PIN_RESET);
  }
}

/* TIM 更新中断里调用，建议周期 1~3 ms（本工程 2 ms） */
void App_Display_ScanTick(void)
{
  digit_all_off();
  seg_write_raw(0);

  uint8_t k = g_mux_index;
  seg_write_raw(g_seg_code[k]);
  digit_select(k);

  g_mux_index++;
  if (g_mux_index >= DIGIT_COUNT) {
    g_mux_index = 0;
  }
}

static void buf_blank(void)
{
  for (uint32_t i = 0; i < DIGIT_COUNT; i++) {
    g_seg_code[i] = SEG_BLANK;
  }
}

static void buf_apply_p3_overlay(void)
{
  if (g_phase == PHASE_POS_INT && g_p3_ui == P3_BLINK && g_p3_blink_on == 0u) {
    buf_blank();
  }
}

static void layout_uint(uint32_t v, char line[4])
{
  char digits[4];
  int n = 0;
  if (v == 0u) {
    digits[n++] = '0';
  } else {
    while (v > 0u && n < 4) {
      digits[n++] = (char)('0' + (v % 10u));
      v /= 10u;
    }
  }
  int pad = 4 - n;
  int p = 0;
  while (pad-- > 0) {
    line[p++] = ' ';
  }
  while (n > 0) {
    line[p++] = digits[--n];
  }
}

static uint8_t asc_seg(char ch, uint8_t dp)
{
  uint8_t s = SEG_BLANK;
  if (ch >= '0' && ch <= '9') {
    s = kFont[(uint8_t)(ch - '0')];
  } else if (ch == '-') {
    s = SEG_MINUS;
  } else if (ch == ' ') {
    s = SEG_BLANK;
  }
  if (dp) {
    s |= 0x80u;
  }
  return s;
}

static void show_signed_int32(int32_t v)
{
  char line[4];
  if (v < 0) {
    uint32_t u = (uint32_t)(-(v + 1)) + 1u;
    layout_uint(u, line);
    int first = -1;
    for (int i = 0; i < 4; i++) {
      if (line[i] != ' ') {
        first = i;
        break;
      }
    }
    if (first > 0) {
      line[first - 1] = '-';
    } else if (first == 0) {
      line[0] = '-';
    }
  } else {
    layout_uint((uint32_t)v, line);
  }
  for (uint32_t i = 0; i < DIGIT_COUNT; i++) {
    g_seg_code[i] = asc_seg(line[i], 0);
  }
  buf_apply_p3_overlay();
}

static void show_neg_zero_point(int32_t tenth_neg)
{
  uint32_t d = (uint32_t)(-tenth_neg);
  g_seg_code[0] = asc_seg('-', 0);
  g_seg_code[1] = asc_seg('0', 1);
  g_seg_code[2] = asc_seg((char)('0' + d), 0);
  g_seg_code[3] = SEG_BLANK;
  buf_apply_p3_overlay();
}

static uint8_t is_listed_prime(int32_t n)
{
  switch (n) {
    case 2: case 3: case 5: case 7: case 11: case 13: case 17: case 19:
      return 1u;
    default:
      return 0u;
  }
}

static void p3_blink_begin(uint32_t now_ms)
{
  g_p3_ui = P3_BLINK;
  g_p3_blink_left = BLINK_CYCLES;
  g_p3_blink_on = 1u;
  g_p3_blink_deadline_ms = now_ms + BLINK_HALF_MS;
  show_signed_int32(g_p3);
}

static void schedule(uint32_t ms)
{
  g_deadline_ms = HAL_GetTick() + ms;
}

static void restart_all(void)
{
  g_phase = PHASE_NEG_INT;
  g_p1 = -9;
  g_p2_tenth = -9;
  g_p3 = 0;
  g_p3_ui = P3_SHOW;
  show_signed_int32(g_p1);
  schedule(STEP_HOLD_MS);
}

static void advance_p3_after_prime_blink(void)
{
  if (g_p3 < 20) {
    g_p3++;
  }
  g_p3_ui = P3_SHOW;
  if (g_p3 > 20) {
    restart_all();
    return;
  }
  show_signed_int32(g_p3);
  schedule(STEP_HOLD_MS);
}

static void tick_fsm(uint32_t now)
{
  if (g_phase == PHASE_POS_INT && g_p3_ui == P3_BLINK) {
    if ((int32_t)(now - g_p3_blink_deadline_ms) >= 0) {
      g_p3_blink_deadline_ms = now + BLINK_HALF_MS;
      g_p3_blink_on ^= 1u;
      if (g_p3_blink_on != 0u) {
        if (g_p3_blink_left > 0u) {
          g_p3_blink_left--;
        }
      }
      show_signed_int32(g_p3);
      if (g_p3_blink_left == 0u && g_p3_blink_on != 0u) {
        advance_p3_after_prime_blink();
      }
    }
    return;
  }

  if ((int32_t)(now - g_deadline_ms) < 0) {
    return;
  }

  switch (g_phase) {
    case PHASE_NEG_INT:
      if (g_p1 < -1) {
        g_p1++;
        show_signed_int32(g_p1);
        schedule(STEP_HOLD_MS);
      } else {
        g_phase = PHASE_NEG_FRAC;
        g_p2_tenth = -9;
        show_neg_zero_point(g_p2_tenth);
        schedule(STEP_HOLD_MS);
      }
      break;

    case PHASE_NEG_FRAC:
      if (g_p2_tenth < -1) {
        g_p2_tenth++;
        show_neg_zero_point(g_p2_tenth);
        schedule(STEP_HOLD_MS);
      } else {
        g_phase = PHASE_POS_INT;
        g_p3 = 0;
        g_p3_ui = P3_SHOW;
        show_signed_int32(g_p3);
        schedule(STEP_HOLD_MS);
      }
      break;

    case PHASE_POS_INT:
      if (g_p3 >= 20) {
        restart_all();
        break;
      }
      if (is_listed_prime(g_p3)) {
        p3_blink_begin(now);
      } else {
        g_p3++;
        if (g_p3 > 20) {
          restart_all();
          break;
        }
        show_signed_int32(g_p3);
        schedule(STEP_HOLD_MS);
      }
      break;

    default:
      restart_all();
      break;
  }
}

void App_Display_Init(void)
{
  g_mux_index = 0;
  restart_all();
}

void App_Display_Task(void)
{
  tick_fsm(HAL_GetTick());
}

/*
 * ---------- 粘贴到 main.c USER CODE BEGIN 4（或工程 HAL 回调区）----------
 *
 * void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
 * {
 *   if (htim->Instance == TIM2) {
 *     App_Display_ScanTick();
 *   }
 * }
 *
 * -------------------------------------------------------------------------
 */
