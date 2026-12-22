
#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

/* Base Address */
#define RCC_BASE       0x40023800UL
#define GPIOA_BASE     0x40020000UL
#define GPIOB_BASE     0x40020400UL
#define I2C1_BASE      0x40005400UL

/* RCC */
#define RCC_CR         REG32(RCC_BASE + 0x00)
#define RCC_CFGR       REG32(RCC_BASE + 0x08)
#define RCC_APB1RSTR   REG32(RCC_BASE + 0x20)
#define RCC_AHB1ENR    REG32(RCC_BASE + 0x30)
#define RCC_APB1ENR    REG32(RCC_BASE + 0x40)

/* GPIOA - LED */
#define GPIOA_MODER    REG32(GPIOA_BASE + 0x00)
#define GPIOA_BSRR     REG32(GPIOA_BASE + 0x18)

/* GPIOB - I2C */
#define GPIOB_MODER    REG32(GPIOB_BASE + 0x00)
#define GPIOB_OTYPER   REG32(GPIOB_BASE + 0x04)
#define GPIOB_OSPEEDR  REG32(GPIOB_BASE + 0x08)
#define GPIOB_PUPDR    REG32(GPIOB_BASE + 0x0C)
#define GPIOB_AFRH     REG32(GPIOB_BASE + 0x24)

/* I2C1 */
#define I2C_CR1        REG32(I2C1_BASE + 0x00)
#define I2C_CR2        REG32(I2C1_BASE + 0x04)
#define I2C_OAR1       REG32(I2C1_BASE + 0x08)
#define I2C_DR         REG32(I2C1_BASE + 0x10)
#define I2C_SR1        REG32(I2C1_BASE + 0x14)
#define I2C_SR2        REG32(I2C1_BASE + 0x18)
#define I2C_CCR        REG32(I2C1_BASE + 0x1C)
#define I2C_TRISE      REG32(I2C1_BASE + 0x20)

/* SysTick */
#define SYST_CSR       REG32(0xE000E010UL)
#define SYST_RVR       REG32(0xE000E014UL)
#define SYST_CVR       REG32(0xE000E018UL)

/* I2C flags */
#define SB             (1U << 0)
#define ADDR           (1U << 1)
#define BTF            (1U << 2)
#define RXNE           (1U << 6)
#define TXE            (1U << 7)
#define AF             (1U << 10)

#define START          (1U << 8)
#define STOP           (1U << 9)
#define ACK            (1U << 10)

#define TOF_ADDR       0x29U
#define MODEL_ID_REG   0x010FU

/* 디버거 확인용 */
volatile uint8_t model_id;
volatile uint32_t sensor_detected;
volatile uint32_t error_flags;

static void delay_ms(uint32_t ms)
{
    SYST_RVR = 16000U - 1U;
    SYST_CVR = 0;
    SYST_CSR = 5;

    while (ms--)
    {
        while (!(SYST_CSR & (1U << 16)))
        {
        }
    }

    SYST_CSR = 0;
}

static void clock_init(void)
{
    RCC_CR |= 1U;

    while (!(RCC_CR & (1U << 1)))
    {
    }

    /* HSI 16MHz, AHB/APB divider = 1 */
    RCC_CFGR = 0;

    while (RCC_CFGR & (3U << 2))
    {
    }
}

static void gpio_init(void)
{
    /* GPIOA, GPIOB clock enable */
    RCC_AHB1ENR |= (1U << 0) | (1U << 1);
    (void)RCC_AHB1ENR;

    /* PA5: LED output */
    GPIOA_MODER &= ~(3U << 10);
    GPIOA_MODER |=  (1U << 10);

    /* PB8, PB9: Alternate Function */
    GPIOB_MODER &= ~((3U << 16) | (3U << 18));
    GPIOB_MODER |=  ((2U << 16) | (2U << 18));

    /* Open Drain */
    GPIOB_OTYPER |= (1U << 8) | (1U << 9);

    /* High speed */
    GPIOB_OSPEEDR |= (2U << 16) | (2U << 18);

    /* Internal Pull-up: 테스트용 */
    GPIOB_PUPDR &= ~((3U << 16) | (3U << 18));
    GPIOB_PUPDR |=  ((1U << 16) | (1U << 18));

    /* PB8/PB9: AF4 = I2C1 */
    GPIOB_AFRH &= ~0xFFU;
    GPIOB_AFRH |= 0x44U;
}

static void i2c_init(void)
{
    RCC_APB1ENR |= (1U << 21);
    (void)RCC_APB1ENR;

    /* I2C peripheral reset */
    RCC_APB1RSTR |=  (1U << 21);
    RCC_APB1RSTR &= ~(1U << 21);

    I2C_CR1 = 0;

    /* APB1 = 16MHz */
    I2C_CR2 = 16;
    I2C_OAR1 = (1U << 14);

    /* Standard mode 100kHz */
    I2C_CCR = 80;
    I2C_TRISE = 17;

    /* Peripheral enable */
    I2C_CR1 = 1;
}

static int wait_flag(uint32_t flag)
{
    uint32_t timeout = 1000000;

    while (timeout--)
    {
        uint32_t sr1 = I2C_SR1;

        if (sr1 & 0xDF00U)
        {
            error_flags = sr1;
            return -1;
        }

        if (sr1 & flag)
        {
            return 0;
        }
    }

    error_flags = I2C_SR1;
    return -1;
}

static void clear_addr(void)
{
    (void)I2C_SR1;
    (void)I2C_SR2;
}

static int tof_read_id(uint8_t *id)
{
    uint32_t timeout = 1000000;

    /* BUSY 확인 */
    while (I2C_SR2 & (1U << 1))
    {
        if (--timeout == 0)
            return -1;
    }

    /* START */
    I2C_CR1 |= START;

    if (wait_flag(SB) != 0)
        goto error;

    /* Slave address + Write */
    I2C_DR = TOF_ADDR << 1;

    if (wait_flag(ADDR) != 0)
        goto error;

    clear_addr();

    /* 여기까지 성공하면 센서 ACK 확인 */
    sensor_detected = 1;

    /* 16-bit register address: 0x010F */
    if (wait_flag(TXE) != 0)
        goto error;

    I2C_DR = MODEL_ID_REG >> 8;

    if (wait_flag(TXE) != 0)
        goto error;

    I2C_DR = MODEL_ID_REG & 0xFF;

    if (wait_flag(BTF) != 0)
        goto error;

    /* Repeated START */
    I2C_CR1 |= START;

    if (wait_flag(SB) != 0)
        goto error;

    /* Slave address + Read */
    I2C_DR = (TOF_ADDR << 1) | 1U;

    if (wait_flag(ADDR) != 0)
        goto error;

    /* 1 byte만 수신하므로 NACK */
    I2C_CR1 &= ~ACK;

    clear_addr();

    /* STOP 생성 */
    I2C_CR1 |= STOP;

    if (wait_flag(RXNE) != 0)
        goto error;

    *id = (uint8_t)I2C_DR;

    return 0;

error:

    if (I2C_SR2 & 1U)
        I2C_CR1 |= STOP;

    return -1;
}

int main(void)
{
    uint8_t id = 0;

    clock_init();
    gpio_init();
    i2c_init();

    delay_ms(100);

    while (1)
    {
        sensor_detected = 0;
        model_id = 0;
        error_flags = 0;

        if (tof_read_id(&id) == 0 && id == 0xEA)
        {
            model_id = id;

            /* 정상: LED ON */
            GPIOA_BSRR = (1U << 5);

            delay_ms(1000);
        }
        else
        {
            /* 실패: LED 점멸 */
            GPIOA_BSRR = (1U << 5);
            delay_ms(200);

            GPIOA_BSRR = (1U << 21);
            delay_ms(200);

            i2c_init();
        }
    }
}

/* Startup */
void Reset_Handler(void)
{
    __asm volatile ("cpsid i");

    REG32(0xE000ED08UL) = 0x08000000UL;

    main();

    while (1)
    {
    }
}

void Default_Handler(void)
{
    while (1)
    {
    }
}

/* Interrupt Vector Table */
__attribute__((section(".isr_vector"), used))
const uintptr_t vector_table[] =
{
    0x20020000UL,
    (uintptr_t)Reset_Handler,

    [2 ... 15] = (uintptr_t)Default_Handler
};
