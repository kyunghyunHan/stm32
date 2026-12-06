#![no_std]
#![no_main]
use core::panic::PanicInfo;
use core::ptr::{read_volatile, write_volatile};
use cortex_m_rt::entry;

const RCC_BASE: usize = 0x4002_3800;
const GPIOA_BASE: usize = 0x4002_0000;
const USART2_BASE: usize = 0x4000_4400;
const GPIOC_BASE: usize = 0x4002_0800;

// RCC
const RCC_AHB1ENR: usize = RCC_BASE + 0x30;
const RCC_APB1ENR: usize = RCC_BASE + 0x40;

// GPIOA
const GPIOA_MODER: usize = GPIOA_BASE + 0x00;
const GPIOA_ODR: usize = GPIOA_BASE + 0x14;
const GPIOA_AFRL: usize = GPIOA_BASE + 0x20;
const GPIOC_MODER: usize = GPIOC_BASE + 0x00;

// USART2
const USART2_SR: usize = USART2_BASE + 0x00;
const USART2_DR: usize = USART2_BASE + 0x04;
const USART2_BRR: usize = USART2_BASE + 0x08;
const USART2_CR1: usize = USART2_BASE + 0x0C;
const USART2_CR2: usize = USART2_BASE + 0x10;
const USART2_CR3: usize = USART2_BASE + 0x14;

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
    unsafe { write_volatile(addr as *mut u32, value) };
}

// 레지스터 특정 비트 설정
unsafe fn reg_set(addr: usize, mask: u32) {
    unsafe {
        reg_write(addr, reg_read(addr) | mask);
    }
}
#[entry]
fn main() -> ! {
    unsafe {
        let value = reg_read(RCC_AHB1ENR);
        reg_write(RCC_AHB1ENR, value | (1 << 2) | (1 << 0));
        let _ = reg_read(RCC_AHB1ENR);

        let value = reg_read(GPIOC_MODER);
        reg_write(GPIOC_MODER, value & !(3 << 26));
        loop {}
    }
}
