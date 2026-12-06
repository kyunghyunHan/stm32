
#include <stdint.h>

/*
 * STM32F429ZI - Boot Memory Mapping Monitor
 * HAL 사용 안 함 / Register Only
 *
 * USART3 : 115200bps, 8N1
 * TX     : PD8 (AF7)
 * RX     : PD9 (AF7)
 * Clock  : HSI 16MHz, PCLK1 16MHz
 *
 * 기능:
 * - SYSCFG_MEMRMP 레지스터 읽기
 * - BOOT 메모리 매핑 상태 UART 출력
 * - 's' 입력 시 다시 출력
 */

#define REG32(addr) (*(volatile uint32_t *)(addr))

// Base Address
#define RCC_BASE       0x40023800UL
#define GPIOD_BASE     0x40020C00UL
#define USART3_BASE    0x40004800UL
#define SYSCFG_BASE    0x40013800UL

// RCC
#define RCC_AHB1ENR    REG32(RCC_BASE + 0x30UL)
#define RCC_APB1ENR    REG32(RCC_BASE + 0x40UL)
#define RCC_APB2ENR    REG32(RCC_BASE + 0x44UL)

// GPIO
#define GPIOD_MODER    REG32(GPIOD_BASE + 0x00UL)
#define GPIOD_OTYPER   REG32(GPIOD_BASE + 0x04UL)
#define GPIOD_OSPEEDR  REG32(GPIOD_BASE + 0x08UL)
#define GPIOD_PUPDR    REG32(GPIOD_BASE + 0x0CUL)
#define GPIOD_AFRH     REG32(GPIOD_BASE + 0x24UL)

// USART3
#define USART3_SR      REG32(USART3_BASE + 0x00UL)
#define USART3_DR      REG32(USART3_BASE + 0x04UL)
#define USART3_BRR     REG32(USART3_BASE + 0x08UL)
#define USART3_CR1     REG32(USART3_BASE + 0x0CUL)
#define USART3_CR2     REG32(USART3_BASE + 0x10UL)
#define USART3_CR3     REG32(USART3_BASE + 0x14UL)

// SYSCFG
#define SYSCFG_MEMRMP  REG32(SYSCFG_BASE + 0x00UL)

// UART 문자 전송
static void UART3_SendChar(char c)
{
    while (!(USART3_SR & (1UL << 7))) {}

    USART3_DR = (uint8_t)c;
}

// UART 문자열 전송
static void UART3_SendString(const char *str)
{
    while (*str)
    {
        UART3_SendChar(*str++);
    }
}

// 32비트 값을 16진수로 출력
static void UART3_SendHex(uint32_t value)
{
    const char hex[] = "0123456789ABCDEF";

    UART3_SendString("0x");

    for (int shift = 28; shift >= 0; shift -= 4)
    {
        UART3_SendChar(hex[(value >> shift) & 0xFUL]);
    }
}

// USART3 초기화
static void UART3_Init(void)
{
    // GPIOD Clock Enable
    RCC_AHB1ENR |= (1UL << 3);

    // USART3 Clock Enable
    RCC_APB1ENR |= (1UL << 18);

    // PD8, PD9 Alternate Function
    GPIOD_MODER &= ~((3UL << 16) | (3UL << 18));
    GPIOD_MODER |=  ((2UL << 16) | (2UL << 18));

    // Push-Pull
    GPIOD_OTYPER &= ~((1UL << 8) | (1UL << 9));

    // High Speed
    GPIOD_OSPEEDR |= (3UL << 16) | (3UL << 18);

    // Pull-Up
    GPIOD_PUPDR &= ~((3UL << 16) | (3UL << 18));
    GPIOD_PUPDR |=  ((1UL << 16) | (1UL << 18));

    // AF7 = USART3
    GPIOD_AFRH &= ~((0xFUL << 0) | (0xFUL << 4));
    GPIOD_AFRH |=  ((7UL << 0) | (7UL << 4));

    // USART 설정
    USART3_CR1 = 0;
    USART3_CR2 = 0;
    USART3_CR3 = 0;

    // PCLK1 = 16MHz / Baud = 115200
    USART3_BRR = 0x008B;

    // UE, TE, RE Enable
    USART3_CR1 = (1UL << 13) |
                 (1UL << 3) |
                 (1UL << 2);
}

// 메모리 매핑 상태 출력
static void Boot_Mode_Print(uint32_t mem_mode)
{
    UART3_SendString("\r\n===== BOOT MEMORY =====\r\n");

    UART3_SendString("MEM_MODE = ");
    UART3_SendHex(mem_mode);
    UART3_SendString("\r\n");

    switch (mem_mode)
    {
        case 0:
            UART3_SendString(
                "Main Flash mapped at 0x00000000\r\n");
            break;

        case 1:
            UART3_SendString(
                "System Memory mapped at 0x00000000\r\n");
            break;

        case 3:
            UART3_SendString(
                "Embedded SRAM1 mapped at 0x00000000\r\n");
            break;

        case 2:
            UART3_SendString(
                "FMC external memory mapping\r\n");
            break;

        default:
            UART3_SendString(
                "Other / reserved mapping\r\n");
            break;
    }

    UART3_SendString("=======================\r\n");
}

int main(void)
{
    // SYSCFG Clock Enable
    RCC_APB2ENR |= (1UL << 14);

    // 현재 매핑을 초기화 전에 읽기
    uint32_t boot_mode = SYSCFG_MEMRMP & 0x7UL;

    // USART3 초기화
    UART3_Init();

    // 현재 메모리 매핑 출력
    Boot_Mode_Print(boot_mode);

    UART3_SendString("s : Show Memory Mapping\r\n");

    while (1)
    {
        if (USART3_SR & (1UL << 5))
        {
            char c = (char)(USART3_DR & 0xFFUL);

            if (c == 's' || c == 'S')
            {
                Boot_Mode_Print(SYSCFG_MEMRMP & 0x7UL);
            }
        }
    }
}
