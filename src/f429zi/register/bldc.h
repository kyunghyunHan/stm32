#ifndef BLDC_H
#define BLDC_H
#include <stdbool.h>
#include <stdint.h>

#define BLDC_PWM_HZ 20000U
#define BLDC_PWM_COUNTS 800U
#define BLDC_DUTY_MAX 1000U /* Permille: 500 = 50%, 1000 = 100%. */
#define BLDC_STEP_MS 1000U
#define BLDC_BLANK_MS 2U /* At least 1 ms with a 1 ms quantized clock. */

typedef enum { BLDC_FORWARD, BLDC_REVERSE } BLDC_Direction;
typedef enum {
  BLDC_STOPPED,
  BLDC_BLANKING,
  BLDC_RUNNING,
  BLDC_FAULT
} BLDC_State;
typedef struct {
  BLDC_State state;
  BLDC_Direction direction;
  uint16_t duty_permille;
  uint8_t step; /* Public steps: 1..6, including the pending step. */
  uint32_t since_ms;
} BLDC_Status;

/* Single owner: main/a control task; never call concurrently from ISRs.
 * now_ms is a monotonic wrapping uint32_t clock from the application.
 * Invalid inputs latch FAULT. Stop then Start recovers an input fault;
 * reinitialize if controller storage or clock configuration was corrupted.
 */
bool BLDC_Init(uint32_t tim1_clock_hz);
bool BLDC_Start(uint32_t now_ms);
void BLDC_Stop(void);
bool BLDC_SetDuty(uint16_t permille, uint32_t now_ms);
bool BLDC_SetDirection(BLDC_Direction direction, uint32_t now_ms);
bool BLDC_Commutate(uint8_t step, uint32_t now_ms);
void BLDC_Process(uint32_t now_ms);
BLDC_Status BLDC_GetStatus(void);
#endif
