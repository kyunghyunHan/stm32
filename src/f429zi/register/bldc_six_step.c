#include "bldc.h"
#include "stm32f429xx.h"

/* Override with CFLAGS=-DBLDC_DEMO_DIRECTION=BLDC_REVERSE to test reverse. */
#ifndef BLDC_DEMO_DIRECTION
#define BLDC_DEMO_DIRECTION BLDC_FORWARD
#endif

static volatile uint32_t tick_ms;

void SysTick_Handler(void) {
  ++tick_ms; /* No driver state access, delays or commutation in the ISR. */
}

static void clock_init(void) {
  RCC->CR |= RCC_CR_HSION;
  while ((RCC->CR & RCC_CR_HSIRDY) == 0U) {
  }
  RCC->CFGR &= ~RCC_CFGR_SW;
  while ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_HSI) {
  }
  RCC->CFGR &= ~(RCC_CFGR_HPRE | RCC_CFGR_PPRE1 | RCC_CFGR_PPRE2);
  RCC->DCKCFGR &= ~RCC_DCKCFGR_TIMPRE;
  SystemCoreClockUpdate();
  /* SYSCLK=HCLK=PCLK2=TIM1CLK=16 MHz; APB2 /1 has no x2 factor. */
}

int main(void) {
  clock_init();
  if (!BLDC_Init(SystemCoreClock) ||
      SysTick_Config(SystemCoreClock / 1000U) != 0U ||
      !BLDC_SetDirection(BLDC_DEMO_DIRECTION, tick_ms) ||
      !BLDC_Start(tick_ms)) {
    BLDC_Stop();
    while (1) {
    }
  }
  while (1) {
    BLDC_Process(tick_ms);
    __WFI(); /* SysTick wakes the foreground state machine every 1 ms. */
  }
}
