# NUCLEO-F429ZI: TIM1 6-Step을 LED 6개로 검증

실제 인버터/모터를 연결하지 않는 LED 검증용이다. GPIO 점등 우회 없이 PE8~PE13을
항상 AF1로 유지하며 TIM1 CH1~3 및 CH1N~3N으로 출력한다.
초기값은 정방향, 50%, 20 kHz, 1000 ms 단계 간격이다.

## 프로젝트 및 실행 경로 분석

저장소는 F446/F429/F767, C HAL/레지스터, Rust 예제 모음이다. 모든 C 파일을
한 펌웨어로 링크하는 구조가 아니다. `Makefile`의 BOARD/MODE/EXAMPLE 선택이
실제 빌드 입력을 결정한다. 루트 `test.c`, `team/`, 다른 F429 예제 및 Rust Cargo
설정은 이 펌웨어에 링크되지 않는다. 기존 사용자 파일 `src/f429zi/register/t`도
빌드 대상이 아니다.

이 예제의 전체 실행 경로:

1. 외부 Cube F4 SDK의 `startup_stm32f429xx.s`에서 Reset_Handler 실행.
2. CMSIS `system_stm32f4xx.c`의 SystemInit으로 FPU 등 초기화.
3. startup이 .data 복사, .bss 초기화, C constructor 초기화 후 main 호출.
4. `bldc_six_step.c`에서 HSI와 버스 클록, 드라이버, 1 ms SysTick 초기화.
5. SysTick_Handler는 tick만 증가. main이 BLDC_Process를 호출하고 WFI로 대기.

링크 스크립트는 `system/STM32F429ZI_FLASH.ld`: Flash 2 MiB, 일반 SRAM 192 KiB,
CCM 미사용, 초기 SP=0x20030000. `system/runtime.c`는 _init/_fini를 제공한다.
Register 모드에서는 HAL 드라이버와 `system/stm32f4xx_it.c`를 링크하지 않는다.
startup의 weak SysTick 별칭은 이 앱의 단일 strong 핸들러로 교체된다.
TIM1 DIER=0이므로 TIM1 ISR 소유권/중복 핸들러가 없다.
VS Code의 기존 기본 태스크는 F446 Rust용이므로 아래 Make 명령을 사용한다.

| 파일 | 책임 |
|---|---|
| `src/f429zi/register/bldc_six_step.c` | 클록, SysTick, main |
| `src/f429zi/register/bldc.h` | 제어 API, 상태/방향, 시간/듀티 단위 |
| `src/f429zi/register/bldc_driver.c` | TIM1/GPIO, 테이블, 상태 머신 |
| `tests/bldc_register_test.c` | 호스트에서 CMSIS 레지스터 저장소 대체 테스트 |

## 고정 배선 검증

[ST UM1974 Rev 11](https://www.st.com/resource/en/user_manual/dm00244518-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf)의
Table 17 (p.56), Table 21 (p.70)과
[ST DS9405 Rev 14](https://www.st.com/resource/en/datasheet/stm32f429zi.pdf)의
Table 12 (p.80) 기준으로 일치한다. 배선 변경 없음.

| 역할 | GPIO | 현재 위치 | 하드웨어 기능 | AF |
|---|---|---|---|---|
| U_HIGH | PE9 | D6 / CN10-4 | TIM1_CH1 | AF1 |
| U_LOW | PE8 | CN12-40 | TIM1_CH1N | AF1 |
| V_HIGH | PE11 | D5 / CN10-6 | TIM1_CH2 | AF1 |
| V_LOW | PE10 | CN12-47 | TIM1_CH2N | AF1 |
| W_HIGH | PE13 | D3 / CN10-10 | TIM1_CH3 | AF1 |
| W_LOW | PE12 | CN12-49 | TIM1_CH3N | AF1 |

각 GPIO → 전류 제한 저항 → LED 애노드, LED 캐소드 → 보드 GND.
내장 LED가 아니라 위 핀에 연결된 외부 LED 6개를 사용한다.

## 출력 원리와 기존 증상

근거는 [ST RM0090 Rev 21](https://www.st.com.cn/resource/en/reference_manual/dm00031020-stm32f405415-stm32f407417-stm32f427437-and-stm32f429439-advanced-armbased-32bit-mcus-stmicroelectronics.pdf)의
17.3.10~17.3.14, 17.4.2/6/9/18, Table 96(p.582)이다.

`CCxE`는 CHx, `CCxNE`는 CHxN 활성화다. `CCxP/CCxNP=0`은 active-high,
1은 극성 반전이다. 이 코드에서는 두 극성 비트를 모두 0으로 유지한다.

| CCxE | CCxNE | MOE=1, 극성=0일 때 |
|---|---|---|
| 1 | 0 | CHx가 OCxREF를 출력 |
| 0 | 1 | CHxN이 OCxREF를 **반전 없이** 출력 |
| 1 | 1 | CHx/CHxN이 dead time을 둔 상보 출력 — 이 예제에서는 금지 |
| 0 | 0 | 해당 상의 두 출력은 타이머가 구동하지 않음 |

처음 제공한 코드의 LOW 설정(`CCR=0`, CCxNE만 활성화)은 CHxN을 LOW로 만든다.
따라서 HIGH PWM LED 하나만 켜지는 증상을 설명할 수 있다.
이전 작업본에는 이미 CCR=800 수정이 있었다. 그 작업본에서도 하나만 켜졌다면
소스 수정만으로 실제 원인을 확정할 수 없으며, 아래 ELF 재다운로드와 실측이 필요하다.

상향 계수 CNT=0..799에서 PWM1(OCxM=110)은 CNT<CCR일 때 active,
PWM2(OCxM=111)는 그 반대다. 실제 구현은 세 채널 모두 PWM1이다.

| CCR | PWM1 OCxREF | PWM2 OCxREF |
|---|---|---|
| 0 | 0% | 100% |
| 400 | 50% | 50%, PWM1과 반대 위상 |
| 799 | 799/800 = 99.875% | 0.125% |
| 800 (=ARR+1) | 100% | 0% |

LOW 상은 CCR=800 + CCxNE만 사용한다. HIGH 상은 CCR=400 + CCxE만 사용한다.
CCR=ARR을 정확한 100%로 취급하지 않는다.
API는 0..1000 permille이며 비교값을 가까운 카운트로 반올림한다(해상도 1/800).
0% 명령은 예외적으로 LOW 상도 끄는 전체 OFF 정책이다. 100%는 선택한 두 LED가
계속 켜지며, 50%에서는 HIGH LED가 PWM 평균 밝기, LOW LED가 연속 점등이다.

## 클록과 레지스터

앱이 HSI 선택 완료를 SWS로 확인하고 AHB/APB1/APB2를 /1, TIMPRE=0으로 설정한다.
SystemCoreClockUpdate 후 드라이버가 HSIRDY/SWS/HPRE/PPRE2/TIMPRE를 다시 검사한다.
지원하는 설정과 다르면 FAULT로 정지한다.

```text
SYSCLK = HCLK = PCLK2 = TIM1CLK = 16 MHz (HSI 명목값)
fPWM = TIM1CLK / ((PSC+1) × (ARR+1))
     = 16,000,000 / (1 × 800) = 20,000 Hz
PSC=0, ARR=799, CCR_PWM=400, CCR_LOW=800
```

APB2 분주가 /1이므로 타이머 x2 배율을 적용하지 않는다. HSI 실제 오차에 따라
실측 PWM/1초 시간에도 오차가 생긴다. 펌웨어가 물리적 주파수를 측정한 것은 아니다.

| 레지스터 | 설정 이유 |
|---|---|
| CR1 | ARPE=1, CMS=0, DIR=0, CKD=0 |
| CR2 | CCPC=1: E/NE 및 OCxM을 COM 이벤트로 반영. OISx/OISxN=0 |
| CCMR1/2 | CCxS=00, OCxM=110, OCxPE=1: PWM1 및 CCR preload |
| CCER | 선택한 HIGH E 한 개 + 다른 상 LOW NE 한 개. 극성 비트 모두 0 |
| BDTR | DTG=16, OSSI=1, OSSR=1. MOE는 출력 준비 후 켬 |
| EGR | UG: CCR/ARR 반영·CNT 초기화. COMG: E/NE 동시 반영 |
| DIER | 0: TIM1 인터럽트/DMA 미사용 |

DTG=16, CKD=0에서 tDTS=62.5 ns, dead time 설정은 1 us다.
하지만 이 구동 패턴은 같은 채널의 E/NE를 동시에 켜지 않으므로 일반 상보 PWM처럼
매 PWM 에지에 1 us 공백이 생긴다고 기대해서는 안 된다. CCER 변경 보호를 DTG에
의존하지 않고 별도의 전체 OFF 구간을 둔다.

OSSR=1이면 사용 중인 상의 비활성 반대쪽 핀은 inactive LOW로 구동한다.
MOE=0일 때 OSSI/OIS로 idle 상태를 지정한다. 다만 E=NE=0이면 타이머가 해당 상의
핀을 해제하므로, **OSSI/OSSR만으로 모든 핀이 push-pull LOW라고 말할 수 없다.**
모든 핀의 AF 내부 풀다운(PUPDR=10)이 정지/미사용 상의 LED OFF 전위를 정한다.
GPIO 모드로 바꾸는 우회는 사용하지 않는다.

BKE/AOE는 0: 외부 break 입력과 자동 재시작은 사용하지 않는다.
DBG_TIM1_STOP은 디버거 halt 중 카운터를 동결하지만 LED 상태를 자동 OFF하지 않는다.

## 상태 머신과 API

```mermaid
stateDiagram-v2
    [*] --> STOPPED
    STOPPED --> BLANKING: Start
    BLANKING --> RUNNING: 2 ms 경과 / UG+COMG+MOE
    RUNNING --> BLANKING: 다음 step / duty·direction 변경
    RUNNING --> STOPPED: Stop
    BLANKING --> STOPPED: Stop
    STOPPED --> FAULT: 잘못된 입력
    RUNNING --> FAULT: 잘못된 입력·상태
    BLANKING --> FAULT: 잘못된 입력·상태
    FAULT --> STOPPED: 명시적 Stop
```

전환 순서: MOE=0 → CCER=0+COMG → CEN=0 → 비차단 blanking →
CCR 세 개 기록 → UG → 새 CCER+COMG → MOE=1 → CEN=1.
소프트웨어가 같은 상의 E/NE 동시 활성화 및 PWM/LOW 상 개수를 검사한다.
오류는 MOE/CCER/CEN을 모두 끄고 FAULT에 유지된다. 정상 입력으로 자동 복구하지 않는다.
입력 오류는 Stop 후 Start로 재시작한다. 내부 상태/클록 훼손은 Init부터 다시 해야 한다.

`BLDC_Process()`를 1 ms마다 호출하면 nominal 1000 ms 간격으로 전환을 요청한다.
blanking은 그 1000 ms 안에 포함되며, 정상 LED 구간은 약 998 ms다.
2 tick 대기는 tick 경계 직전에 전환되어도 최소 약 1 ms를 확보하기 위한 것이다.
처리가 늦어지면 OFF 구간/단계 간격이 늘어나며, 누락된 단계를 급히 따라잡지 않는다.

| API | 동작 |
|---|---|
| BLDC_Init(tim1_clock_hz) | 하드웨어 설정 후 STOPPED, 50%, 정방향 |
| BLDC_Start(now_ms) | Step 1부터 blanking 후 시작 |
| BLDC_Stop() | 즉시 전체 출력 비활성화 |
| BLDC_SetDuty(permille, now_ms) | 0..1000; 운전 중이면 blanking 후 반영 |
| BLDC_SetDirection(direction, now_ms) | 정/역 설정; 운전 중 새 방향의 인접 step으로 안전 전환 |
| BLDC_Commutate(step, now_ms) | 1..6 명시적 단계 요청; STOPPED에서 호출하면 FAULT |
| BLDC_Process(now_ms) | 시간 기반 상태 머신 진행 |
| BLDC_GetStatus() | 현재 상태/방향/duty/step snapshot |

```c
/* Init 후, foreground/control task에서 호출하는 예시 */
BLDC_SetDuty(500U, now_ms);                 /* 50% */
BLDC_SetDirection(BLDC_REVERSE, now_ms);    /* 역순 */
BLDC_Start(now_ms);                        /* 실제 출력은 Process에서 활성화 */
/* 매 주기 */
BLDC_Process(now_ms);
/* 정지 요청 시 */
BLDC_Stop();
```

정방향은 1→2→3→4→5→6→1, 역방향은 1→6→5→4→3→2→1.
모든 API는 단일 foreground/task 소유다. 향후 Hall ISR은 이벤트만 전달하고,
control task에서 Commutate를 호출하도록 구성한다. Hall 도입 시 Process의 자동
1초 스케줄러를 Hall 이벤트 스케줄러로 교체한다. RPM 계산/PID는 상위 제어 계층에서
수행하고 SetDuty로 전달할 수 있다. FreeRTOS 도입 시 SysTick 소유권은 커널에 넘기고
ms 시간과 Process 호출을 task에서 제공한다. 고속 구동에는 ms 대신 하드웨어 timer 기반
전환 시각 및 더 짧은 blanking 설계가 추가로 필요하다. 현재 그 기능들은 구현하지 않았다.

## 로직 분석기 예상값 — 아직 실측하지 않음

6개 입력을 PE9/PE8/PE11/PE10/PE13/PE12에 연결하고 GND를 공통으로 한다.
PWM 관찰에는 10 MS/s 이상, 긴 시퀀스에는 7초 이상 캡처 또는 전환 트리거를 사용한다.

P=20 kHz 50% PWM, 1=연속 HIGH, 0=OFF.

| Step | U_H | U_L | V_H | V_L | W_H | W_L | 활성 CCER |
|---|---|---|---|---|---|---|---|
| 1 | P | 0 | 0 | 1 | 0 | 0 | 0x0041 |
| 2 | P | 0 | 0 | 0 | 0 | 1 | 0x0401 |
| 3 | 0 | 0 | P | 0 | 0 | 1 | 0x0410 |
| 4 | 0 | 1 | P | 0 | 0 | 0 | 0x0014 |
| 5 | 0 | 1 | 0 | 0 | P | 0 | 0x0104 |
| 6 | 0 | 0 | 0 | 1 | P | 0 | 0x0140 |

Step 1 안에서 예상되는 정상 구간:

```text
시간       0 us       25 us       50 us       75 us      100 us
U_H PE9    ┌──────────┐           ┌──────────┐
           │          │           │          │
           ┘          └───────────┘          └───────────
V_L PE10   ───────────────────────────────────────────── HIGH
나머지     _____________________________________________ LOW
```

주기 약 50 us, HIGH/LOW 각 약 25 us다. 전환 순간에는 여섯 출력 모두 OFF인
blanking 구간이 들어간다. 첫 펄스/전환 직후 펄스는 MOE와 CEN 활성화 순서에 따라
정상 펄스와 길이가 조금 다를 수 있으므로 steady-state와 전환 구간을 따로 확인한다.
같은 상의 H/L이 동시에 HIGH인 구간이 없는지 반드시 6개 채널을 함께 관찰한다.

Step 1에서 CCR1/2/3=400/800/0, CCER=0x41, BDTR=0x8C10,
CCMR1=0x6868, CCMR2=0x68, CR2=1이 예상된다(steady-state).
프로그램이 실행 중일 때 읽고, debugger halt는 타이머를 동결한다는 점에 유의한다.

계속 LED 하나만 켜지면 새 ELF 다운로드/검증 여부, 위 CCR/CCER/MOE 값,
LED 극성/저항/GND와 물리 핀 번호를 순서대로 확인한다. 파형 측정 없이 배선이나
칩 동작을 확인했다고 간주하지 않는다.

## 빌드·다운로드 및 검증 범위

```sh
# 정방향 (기본)
make BOARD=f429zi MODE=register EXAMPLE=bldc_six_step EXTRA_WARNINGS=-Werror

# 역방향을 별도 디렉터리에 빌드
make BOARD=f429zi MODE=register EXAMPLE=bldc_six_step EXTRA_WARNINGS=-Werror \
  CFLAGS=-DBLDC_DEMO_DIRECTION=BLDC_REVERSE \
  BUILD_DIR=target/f429/register/bldc_six_step_reverse

# 호스트 소프트웨어 테스트
make test-bldc

# 기본 정방향 펌웨어 다운로드 후 실행
openocd -f interface/stlink.cfg -f target/stm32f4x.cfg \
  -c "adapter speed 1000" \
  -c "program target/f429/register/bldc_six_step/bldc_six_step.elf verify reset exit"
```

역방향 다운로드는 위 경로의 디렉터리를 `bldc_six_step_reverse`로 바꾼다.
이번 변경의 보드 다운로드는 자동 실행하지 않았다.

확인한 항목: ARM GCC 정/역방향 -Werror 빌드·링크, 호스트의 정/역 12단계,
전체 1001개 duty 값×6단계, 상별 동시 활성화 방지, blanking, 정지/재시작,
잘못된 step/direction/duty/state/클록, uint32 시간 wraparound.
호스트는 실제 드라이버를 CMSIS 레지스터 메모리에 실행한다. 타이머 silicon의
COM/preload/dead-time 동작이나 핀 전압/파형을 시뮬레이션한 테스트가 아니다.
최종 ELF의 vector와 심볼도 검사해 SysTick 충돌/HAL 링크 부재를 확인한다.

추가 F429 예제 전체 -Werror 검사에서는 기존 `gpio_button_toggle_raw.c:39`의
미사용 button 변수 경고 때문에 중단됐다. 해당 예제는 이 펌웨어에 링크되지 않으며
범위 밖 기존 코드는 수정하지 않았다. 전체 저장소가 모두 검사를 통과했다는 뜻은 아니다.

현재 수정본의 LED 두 개 동시 점등, 실제 20 kHz/blanking/dead time 파형은
아직 측정하지 않았다. 이전 대화의 다운로드 성공은 이전 펌웨어에 대한 결과다.
