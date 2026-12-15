#include "bldc.h"
#include "stm32f429xx.h"

typedef enum { PHASE_OFF, PHASE_PWM, PHASE_LOW } PhaseMode;
static const PhaseMode commutation[6][3] = {
    {PHASE_PWM, PHASE_LOW, PHASE_OFF}, {PHASE_PWM, PHASE_OFF, PHASE_LOW},
    {PHASE_OFF, PHASE_PWM, PHASE_LOW}, {PHASE_LOW, PHASE_PWM, PHASE_OFF},
    {PHASE_LOW, PHASE_OFF, PHASE_PWM}, {PHASE_OFF, PHASE_LOW, PHASE_PWM}};
static BLDC_Status controller;
static bool initialized;

static void outputs_off(void) {
  TIM1->BDTR &= ~TIM_BDTR_MOE;
  TIM1->CCER = 0U;
  /* CCPC also requires COM when disabling channel enables. */
  TIM1->EGR = TIM_EGR_COMG;
  TIM1->CR1 &= ~TIM_CR1_CEN;
}

static bool fault(void) {
  outputs_off();
  controller.state = BLDC_FAULT;
  return false;
}

static bool valid(void) {
  if (!initialized || controller.step < 1U || controller.step > 6U ||
      controller.duty_permille > BLDC_DUTY_MAX ||
      (controller.direction != BLDC_FORWARD &&
       controller.direction != BLDC_REVERSE)) {
    return fault();
  }
  switch (controller.state) {
  case BLDC_STOPPED:
  case BLDC_BLANKING:
  case BLDC_RUNNING:
    return true;
  case BLDC_FAULT:
  default:
    return fault();
  }
}

static void gpio_init(void) {
  RCC->AHB1ENR |= RCC_AHB1ENR_GPIOEEN;
  (void)RCC->AHB1ENR;
  for (uint32_t pin = 8U; pin <= 13U; ++pin) {
    uint32_t shift = pin * 2U;
    GPIOE->OTYPER &= ~(1U << pin);
    /* Both E/NE disabled releases that phase even with OSSR=1.
     * Pull-down defines LED OFF, distinct from actively driven LOW.
     */
    GPIOE->PUPDR = (GPIOE->PUPDR & ~(3U << shift)) | (2U << shift);
    GPIOE->OSPEEDR = (GPIOE->OSPEEDR & ~(3U << shift)) | (2U << shift);
    uint32_t af_shift = (pin % 8U) * 4U;
    GPIOE->AFR[pin / 8U] =
        (GPIOE->AFR[pin / 8U] & ~(15U << af_shift)) | (1U << af_shift);
    GPIOE->MODER = (GPIOE->MODER & ~(3U << shift)) | (2U << shift);
  }
}

bool BLDC_Init(uint32_t tim1_clock_hz) {
  RCC->APB2ENR |= RCC_APB2ENR_TIM1EN;
  (void)RCC->APB2ENR;
  outputs_off();
  initialized = false;
  controller = (BLDC_Status){.state = BLDC_STOPPED,
                             .direction = BLDC_FORWARD,
                             .duty_permille = 500U,
                             .step = 1U};
  /* Verify actual source/dividers, not just an assumed frequency. */
  if (tim1_clock_hz != BLDC_PWM_HZ * BLDC_PWM_COUNTS ||
      (RCC->CR & RCC_CR_HSIRDY) == 0U ||
      (RCC->CFGR & (RCC_CFGR_SWS | RCC_CFGR_HPRE | RCC_CFGR_PPRE2)) != 0U ||
      (RCC->DCKCFGR & RCC_DCKCFGR_TIMPRE) != 0U) {
    return fault();
  }
  RCC->APB2RSTR |= RCC_APB2RSTR_TIM1RST;
  RCC->APB2RSTR &= ~RCC_APB2RSTR_TIM1RST;
  TIM1->CR1 = TIM_CR1_ARPE; /* Upcounter, edge aligned, CKD=0. */
  TIM1->CR2 = TIM_CR2_CCPC; /* Preloaded enables/modes; idle levels LOW. */
  TIM1->PSC = 0U;
  TIM1->ARR = BLDC_PWM_COUNTS - 1U;
  TIM1->RCR = 0U;
  TIM1->CCMR1 = (6U << 4) | TIM_CCMR1_OC1PE | (6U << 12) | TIM_CCMR1_OC2PE;
  TIM1->CCMR2 = (6U << 4) | TIM_CCMR2_OC3PE;
  TIM1->CCR1 = 0U;
  TIM1->CCR2 = 0U;
  TIM1->CCR3 = 0U;
  TIM1->CCER = 0U; /* CCxP=CCxNP=0: active HIGH on all six pins. */
  TIM1->BDTR = 16U | TIM_BDTR_OSSI | TIM_BDTR_OSSR;
  /* DTG=16, tDTS=62.5 ns -> 1 us. MOE/BKE/AOE/LOCK remain zero. */
  TIM1->DIER = 0U;
  TIM1->EGR = TIM_EGR_UG | TIM_EGR_COMG;
  TIM1->SR = 0U;
  gpio_init();
  DBGMCU->APB2FZ |= DBGMCU_APB2_FZ_DBG_TIM1_STOP;
  initialized = true;
  return true;
}

void BLDC_Stop(void) {
  outputs_off();
  controller.state = BLDC_STOPPED;
}

bool BLDC_Commutate(uint8_t step, uint32_t now_ms) {
  if (!valid() || step < 1U || step > 6U ||
      (controller.state != BLDC_RUNNING && controller.state != BLDC_BLANKING)) {
    return fault();
  }
  outputs_off();
  controller.step = step;
  controller.since_ms = now_ms;
  controller.state = BLDC_BLANKING;
  return true;
}

bool BLDC_Start(uint32_t now_ms) {
  if (!valid() || controller.state != BLDC_STOPPED) {
    return fault();
  }
  /* Reverse starts 1,6,5,4,3,2; forward starts 1,2,3,4,5,6. */
  controller.state = BLDC_BLANKING;
  return BLDC_Commutate(1U, now_ms);
}

bool BLDC_SetDuty(uint16_t permille, uint32_t now_ms) {
  if (!valid() || permille > BLDC_DUTY_MAX) {
    return fault();
  }
  if (permille == controller.duty_permille) {
    return true;
  }
  controller.duty_permille = permille;
  if (controller.state == BLDC_RUNNING || controller.state == BLDC_BLANKING) {
    return BLDC_Commutate(controller.step, now_ms);
  }
  return true;
}

bool BLDC_SetDirection(BLDC_Direction direction, uint32_t now_ms) {
  if (!valid() || (direction != BLDC_FORWARD && direction != BLDC_REVERSE)) {
    return fault();
  }
  if (direction == controller.direction) {
    return true;
  }
  controller.direction = direction;
  if (controller.state == BLDC_RUNNING || controller.state == BLDC_BLANKING) {
    uint8_t next = direction == BLDC_FORWARD
                       ? (uint8_t)(controller.step % 6U + 1U)
                       : (uint8_t)((controller.step + 4U) % 6U + 1U);
    return BLDC_Commutate(next, now_ms);
  }
  return true;
}

static bool apply_step(void) {
  volatile uint32_t *const ccr[3] = {&TIM1->CCR1, &TIM1->CCR2, &TIM1->CCR3};
  uint32_t enables = 0U;
  uint32_t pwm_phases = 0U;
  uint32_t low_phases = 0U;
  uint32_t compare =
      (BLDC_PWM_COUNTS * controller.duty_permille + BLDC_DUTY_MAX / 2U) /
      BLDC_DUTY_MAX;
  for (uint32_t phase = 0U; phase < 3U; ++phase) {
    switch (commutation[controller.step - 1U][phase]) {
    case PHASE_PWM:
      *ccr[phase] = compare;
      enables |= 1U << (phase * 4U);
      ++pwm_phases;
      break;
    case PHASE_LOW:
      /* OCxN alone is NOT inverted (RM0090 17.3.11).
       * CCR=800 > ARR=799 makes PWM1 continuously active.
       */
      *ccr[phase] = BLDC_PWM_COUNTS;
      enables |= 1U << (phase * 4U + 2U);
      ++low_phases;
      break;
    case PHASE_OFF:
      *ccr[phase] = 0U;
      break;
    default:
      return fault();
    }
  }
  if (pwm_phases != 1U || low_phases != 1U) {
    return fault();
  }
  for (uint32_t phase = 0U; phase < 3U; ++phase) {
    if (((enables >> (phase * 4U)) & 5U) == 5U) {
      return fault();
    }
  }
  /* 0% coasts: also disable the selected LOW output. */
  if (controller.duty_permille == 0U) {
    outputs_off();
    return true;
  }
  /* Timer stopped and MOE=0 throughout blanking.
   * UG commits CCR/ARR, resets CNT; COMG commits enables together.
   */
  TIM1->EGR = TIM_EGR_UG;
  TIM1->CCER = enables;
  TIM1->EGR = TIM_EGR_COMG;
  TIM1->SR = 0U;
  TIM1->BDTR |= TIM_BDTR_MOE;
  TIM1->CR1 |= TIM_CR1_CEN;
  return true;
}

void BLDC_Process(uint32_t now_ms) {
  if (!valid()) {
    return;
  }
  switch (controller.state) {
  case BLDC_STOPPED:
    outputs_off();
    break;
  case BLDC_BLANKING:
    if ((uint32_t)(now_ms - controller.since_ms) >= BLDC_BLANK_MS &&
        apply_step()) {
      controller.state = BLDC_RUNNING;
      /* Keep the transition timestamp: blanking is part of the
       * 1000 ms step interval, not an extra delay on every step.
       */
    }
    break;
  case BLDC_RUNNING:
    if ((uint32_t)(now_ms - controller.since_ms) >= BLDC_STEP_MS) {
      uint8_t next = controller.direction == BLDC_FORWARD
                         ? (uint8_t)(controller.step % 6U + 1U)
                         : (uint8_t)((controller.step + 4U) % 6U + 1U);
      (void)BLDC_Commutate(next, now_ms);
    }
    break;
  case BLDC_FAULT:
  default:
    (void)fault();
    break;
  }
}

BLDC_Status BLDC_GetStatus(void) { return controller; }
