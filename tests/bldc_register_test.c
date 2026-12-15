/* Host test of the real driver with CMSIS register storage substituted.
 * This does NOT simulate timer silicon, COM/preload, or electrical signals.
 */
#include "stm32f429xx.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static TIM_TypeDef fake_tim1;
static GPIO_TypeDef fake_gpioe;
static RCC_TypeDef fake_rcc;
static DBGMCU_TypeDef fake_dbgmcu;
#undef TIM1
#undef GPIOE
#undef RCC
#undef DBGMCU
#define TIM1 (&fake_tim1)
#define GPIOE (&fake_gpioe)
#define RCC (&fake_rcc)
#define DBGMCU (&fake_dbgmcu)

/* Include the production driver to test internal corrupt-state handling too. */
#include "../src/f429zi/register/bldc_driver.c"

static void off(void) {
  assert((TIM1->BDTR & TIM_BDTR_MOE) == 0U);
  assert(TIM1->CCER == 0U);
  assert((TIM1->CR1 & TIM_CR1_CEN) == 0U);
}

static void reset(void) {
  memset(&fake_tim1, 0, sizeof fake_tim1);
  memset(&fake_gpioe, 0, sizeof fake_gpioe);
  memset(&fake_rcc, 0, sizeof fake_rcc);
  RCC->CR = RCC_CR_HSIRDY;
  assert(BLDC_Init(16000000U));
  off();
  assert(TIM1->ARR == 799U && TIM1->PSC == 0U);
  assert(TIM1->CR2 == TIM_CR2_CCPC);
  assert(TIM1->BDTR == (16U | TIM_BDTR_OSSI | TIM_BDTR_OSSR));
  for (unsigned pin = 8U; pin <= 13U; ++pin) {
    assert(((GPIOE->MODER >> (pin * 2U)) & 3U) == 2U);
    assert(((GPIOE->PUPDR >> (pin * 2U)) & 3U) == 2U);
    assert(((GPIOE->AFR[1] >> ((pin - 8U) * 4U)) & 15U) == 1U);
  }
}

static void check_step(unsigned step, unsigned compare) {
  /* Independent expectations from the requested six-output table. */
  static const unsigned high[] = {0, 0, 1, 1, 2, 2};
  static const unsigned low[] = {1, 2, 2, 0, 0, 1};
  const uint32_t ccr[] = {TIM1->CCR1, TIM1->CCR2, TIM1->CCR3};
  unsigned h = high[step - 1U], l = low[step - 1U];
  assert(BLDC_GetStatus().step == step);
  assert(BLDC_GetStatus().state == BLDC_RUNNING);
  assert(TIM1->CCER == ((1U << (h * 4U)) | (1U << (l * 4U + 2U))));
  assert(ccr[h] == compare && ccr[l] == 800U);
  assert(ccr[3U - h - l] == 0U);
  assert((TIM1->BDTR & TIM_BDTR_MOE) != 0U);
  for (unsigned phase = 0; phase < 3; ++phase) {
    assert(((TIM1->CCER >> (phase * 4U)) & 5U) != 5U);
  }
}

static void sequences(BLDC_Direction direction) {
  reset();
  assert(BLDC_SetDirection(direction, 0U));
  assert(BLDC_Start(0U));
  BLDC_Process(1U);
  off();
  for (unsigned n = 0; n < 12; ++n) {
    unsigned step =
        direction == BLDC_FORWARD ? n % 6U + 1U : (6U - n % 6U) % 6U + 1U;
    BLDC_Process(n * 1000U + 2U);
    check_step(step, 400U);
    BLDC_Process(n * 1000U + 999U);
    check_step(step, 400U);
    BLDC_Process((n + 1U) * 1000U);
    assert(BLDC_GetStatus().state == BLDC_BLANKING);
    off();
  }
}

static void duty_and_direction(void) {
  reset();
  assert(BLDC_Start(0U));
  BLDC_Process(2U);
  assert(BLDC_SetDuty(1000U, 10U));
  off();
  BLDC_Process(12U);
  check_step(1U, 800U);
  assert(BLDC_SetDuty(0U, 20U));
  off();
  BLDC_Process(22U);
  off();
  assert(BLDC_GetStatus().state == BLDC_RUNNING);
  assert(BLDC_SetDuty(500U, 30U));
  BLDC_Process(32U);
  check_step(1U, 400U);
  assert(BLDC_SetDirection(BLDC_REVERSE, 40U));
  off();
  BLDC_Process(42U);
  check_step(6U, 400U);
  BLDC_Stop();
  off();
  BLDC_Process(5000U);
  off();
  assert(BLDC_Start(6000U));
  BLDC_Process(6002U);
  check_step(1U, 400U);
}

static void faults(void) {
  reset();
  assert(!BLDC_Commutate(1U, 0U)); /* Cannot commutate while STOPPED. */
  off();
  assert(!BLDC_Start(1U)); /* Latched fault. */
  BLDC_Stop();
  assert(BLDC_Start(2U));
  BLDC_Process(4U);
  assert(!BLDC_Commutate(0U, 5U));
  off();
  reset();
  assert(BLDC_Start(0U));
  assert(!BLDC_Commutate(7U, 0U));
  off();
  reset();
  assert(!BLDC_SetDuty(1001U, 0U));
  off();
  reset();
  assert(!BLDC_SetDirection((BLDC_Direction)99, 0U));
  off();
  reset();
  assert(BLDC_Start(0U));
  controller.state = (BLDC_State)99;
  BLDC_Process(2U);
  assert(BLDC_GetStatus().state == BLDC_FAULT);
  off();
  reset();
  controller.step = 255U;
  BLDC_Process(0U);
  off();
  reset();
  RCC->CFGR = RCC_CFGR_PPRE2_2;
  assert(!BLDC_Init(16000000U));
  off();
  reset();
  assert(!BLDC_Init(180000000U));
  off();
}

static void duty_sweep(void) {
  reset();
  assert(BLDC_Start(0U));
  uint32_t now = 0U;
  for (uint16_t duty = 0U; duty <= 1000U; ++duty) {
    assert(BLDC_SetDuty(duty, now));
    for (uint8_t step = 1U; step <= 6U; ++step) {
      assert(BLDC_Commutate(step, now));
      off();
      now += 2U;
      BLDC_Process(now);
      if (duty == 0U) {
        off();
      } else {
        unsigned compare = (800U * duty + 500U) / 1000U;
        assert(compare >= 1U && compare <= 800U);
        check_step(step, compare);
      }
    }
  }
}

int main(void) {
  sequences(BLDC_FORWARD);
  sequences(BLDC_REVERSE);
  duty_and_direction();
  duty_sweep();
  faults();
  reset();
  assert(BLDC_Start(UINT32_MAX - 1U));
  BLDC_Process(UINT32_MAX);
  off();
  BLDC_Process(0U);
  check_step(1U, 400U);
  BLDC_Process(998U);
  off();
  BLDC_Process(1000U);
  check_step(2U, 400U);
  puts("PASS: forward/reverse, six masks, all 1001 duty values, blanking, "
       "stop/restart, faults, wraparound");
}
