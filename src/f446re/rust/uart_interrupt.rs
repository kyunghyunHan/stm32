#![no_std]
#![no_main]

use core::panic::PanicInfo;
use core::ptr::{read_volatile, write_volatile};
use cortex_m::peripheral::NVIC;
use cortex_m_rt::entry;
use stm32f4::stm32f446::{interrupt, Interrupt};

// Base Address
const RCC_BASE: usize = 0x4002_3800;
const GPIOA_BASE: usize = 0x4002_0000;
const GPIOC_BASE: usize = 0x4002_0800;
const SYSCFG_BASE: usize = 0x4001_3800;
const EXTI_BASE: usize = 0x4001_3C00;

// RCC
const RCC_AHB1ENR: usize = RCC_BASE + 0x30;
const RCC_APB2ENR: usize = RCC_BASE + 0x44;

// GPIO
const GPIOA_MODER: usize = GPIOA_BASE + 0x00;
const GPIOA_ODR: usize = GPIOA_BASE + 0x14;
const GPIOC_MODER: usize = GPIOC_BASE + 0x00;

// SYSCFG
const SYSCFG_EXTICR4: usize = SYSCFG_BASE + 0x14;

// EXTI
const EXTI_IMR: usize = EXTI_BASE + 0x00;
const EXTI_RTSR: usize = EXTI_BASE + 0x08;
const EXTI_FTSR: usize = EXTI_BASE + 0x0C;
const EXTI_PR: usize = EXTI_BASE + 0x14;

#[panic_handler]
fn panic(_info: &PanicInfo) -> ! {
    loop {
        cortex_m::asm::nop();
    }
}

// 레지스터 읽기
unsafe fn reg_read(addr: usize) -> u32 {
    unsafe { read_volatile(addr as *const u32) }
}

// 레지스터 쓰기
unsafe fn reg_write(addr: usize, value: u32) {
    unsafe { write_volatile(addr as *mut u32, value) }
}

// 레지스터 비트 설정
unsafe fn reg_set(addr: usize, mask: u32) {
    unsafe {
        reg_write(addr, reg_read(addr) | mask);
    }
}

// 레지스터 비트 초기화
unsafe fn reg_clear(addr: usize, mask: u32) {
    unsafe {
        reg_write(addr, reg_read(addr) & !mask);
    }
}

#[entry]
fn main() -> ! {
    unsafe {
        // 1. GPIOA, GPIOC Clock Enable
        reg_set(RCC_AHB1ENR, (1 << 0) | (1 << 2));
        let _ = reg_read(RCC_AHB1ENR);

        // 2. SYSCFG Clock Enable
        reg_set(RCC_APB2ENR, 1 << 14);
        let _ = reg_read(RCC_APB2ENR);

        // 3. PA5 Output Mode
        reg_clear(GPIOA_MODER, 3 << 10);
        reg_set(GPIOA_MODER, 1 << 10);

        // 4. PC13 Input Mode
        reg_clear(GPIOC_MODER, 3 << 26);

        // 5. EXTI13 인터럽트 설정 중 차단
        reg_clear(EXTI_IMR, 1 << 13);

        // 6. PC13 -> EXTI13 연결
        reg_clear(SYSCFG_EXTICR4, 0xF << 4);
        reg_set(SYSCFG_EXTICR4, 2 << 4);

        // 7. Falling Edge 설정
        reg_clear(EXTI_RTSR, 1 << 13);
        reg_set(EXTI_FTSR, 1 << 13);

        // 8. 기존 Pending Clear
        reg_write(EXTI_PR, 1 << 13);

        // 9. EXTI13 Interrupt Unmask
        reg_set(EXTI_IMR, 1 << 13);

        // 10. NVIC Interrupt Enable
        NVIC::unmask(Interrupt::EXTI15_10);
    }

    loop {
        cortex_m::asm::wfi();
    }
}

// Interrupt Service Routine
#[interrupt]
fn EXTI15_10() {
    unsafe {
        // EXTI13 인터럽트 발생 확인
        if (reg_read(EXTI_PR) & (1 << 13)) != 0 {

            // Pending Bit Clear
            reg_write(EXTI_PR, 1 << 13);

            // PA5 LED Toggle
            let value = reg_read(GPIOA_ODR);
            reg_write(GPIOA_ODR, value ^ (1 << 5));
        }
    }
}