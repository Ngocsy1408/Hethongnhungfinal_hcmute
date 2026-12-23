#ifndef STM32F4XX_HAL_H
#define STM32F4XX_HAL_H

#include <stdint.h>
#include <stdbool.h>

#define SystemCoreClock 84000000UL

/* Định nghĩa DWT Timer */
typedef struct {
    volatile uint32_t CTRL;
    volatile uint32_t CYCCNT;
} DWT_Type;

typedef struct {
    volatile uint32_t DHCSR;
    volatile uint32_t DCRSR;
    volatile uint32_t DCRDR;
    volatile uint32_t DEMCR;
} CoreDebug_Type;

#define DWT                       ((DWT_Type *)0xE0001000UL)
#define CoreDebug                 ((CoreDebug_Type *)0xE000EDF0UL)
#define CoreDebug_DEMCR_TRCENA_Msk (1UL << 24)
#define DWT_CTRL_CYCCNTENA_Msk     (1UL << 0)

/* Định nghĩa GPIO */
typedef struct {
    volatile uint32_t MODER;
    volatile uint32_t OTYPER;
    volatile uint32_t OSPEEDR;
    volatile uint32_t PUPDR;
    volatile uint32_t IDR;
    volatile uint32_t ODR;
    volatile uint32_t BSRR;
    volatile uint32_t LCKR;
    volatile uint32_t AFR[2];
} GPIO_TypeDef;

#define GPIOA ((GPIO_TypeDef *)0x40020000UL)
#define GPIOC ((GPIO_TypeDef *)0x40020800UL)

#define GPIO_PIN_4   ((uint16_t)0x0010)
#define GPIO_PIN_13  ((uint16_t)0x2000)

typedef enum { GPIO_PIN_RESET = 0, GPIO_PIN_SET = 1 } GPIO_PinState;
typedef struct { uint32_t dummy; } SPI_HandleTypeDef;
typedef struct { uint32_t dummy; } UART_HandleTypeDef;

/* Các thanh ghi ngoại vi STM32F401 */
#define RCC_CR        (*(volatile uint32_t *)0x40023800UL)
#define RCC_PLLCFGR   (*(volatile uint32_t *)0x40023804UL)
#define RCC_CFGR      (*(volatile uint32_t *)0x40023808UL)
#define RCC_AHB1ENR   (*(volatile uint32_t *)0x40023830UL)
#define RCC_APB2ENR   (*(volatile uint32_t *)0x40023844UL)
#define FLASH_ACR     (*(volatile uint32_t *)0x40023C00UL)

#define SPI1_CR1      (*(volatile uint32_t *)0x40013000UL)
#define SPI1_SR       (*(volatile uint32_t *)0x40013008UL)
#define SPI1_DR       (*(volatile uint32_t *)0x4001300CUL)

#define USART1_SR     (*(volatile uint32_t *)0x40011000UL)
#define USART1_DR     (*(volatile uint32_t *)0x40011004UL)
#define USART1_BRR    (*(volatile uint32_t *)0x40011008UL)
#define USART1_CR1    (*(volatile uint32_t *)0x4001100CUL)
#define USART1_CR3    (*(volatile uint32_t *)0x40011014UL)

#define DMA2_HIFCR    (*(volatile uint32_t *)0x4002640CUL)
#define DMA2_S7CR     (*(volatile uint32_t *)0x400264B8UL)
#define DMA2_S7NDTR   (*(volatile uint32_t *)0x400264BCUL)
#define DMA2_S7PAR    (*(volatile uint32_t *)0x400264C0UL)
#define DMA2_S7M0AR   (*(volatile uint32_t *)0x400264C4UL)

#define SYST_CSR      (*(volatile uint32_t *)0xE000E010UL)
#define SYST_RVR      (*(volatile uint32_t *)0xE000E014UL)
#define SYST_CVR      (*(volatile uint32_t *)0xE000E018UL)
#define SCB_CPACR     (*(volatile uint32_t *)0xE000ED88UL)

extern volatile uint32_t uwTick;

static inline uint32_t HAL_GetTick(void) { return uwTick; }

static inline void HAL_Delay(uint32_t Delay) {
    uint32_t start = uwTick;
    while ((uwTick - start) < Delay) {}
}

static inline void HAL_GPIO_WritePin(GPIO_TypeDef *GPIOx, uint16_t GPIO_Pin, GPIO_PinState PinState) {
    if (PinState != GPIO_PIN_RESET) GPIOx->BSRR = GPIO_Pin;
    else GPIOx->BSRR = (uint32_t)GPIO_Pin << 16U;
}

static inline void HAL_GPIO_TogglePin(GPIO_TypeDef *GPIOx, uint16_t GPIO_Pin) {
    GPIOx->ODR ^= GPIO_Pin;
}

static inline void HAL_SPI_Transmit(SPI_HandleTypeDef *hspi, uint8_t *pData, uint16_t Size, uint32_t Timeout) {
    (void)hspi; (void)Timeout;
    for (uint16_t i = 0; i < Size; i++) {
        while (!(SPI1_SR & (1U << 1))) {}
        SPI1_DR = pData[i];
        while (!(SPI1_SR & (1U << 0))) {}
        (void)SPI1_DR;
    }
    while (SPI1_SR & (1U << 7)) {}
}

static inline void HAL_SPI_Receive(SPI_HandleTypeDef *hspi, uint8_t *pData, uint16_t Size, uint32_t Timeout) {
    (void)hspi; (void)Timeout;
    for (uint16_t i = 0; i < Size; i++) {
        while (!(SPI1_SR & (1U << 1))) {}
        SPI1_DR = 0xFF;
        while (!(SPI1_SR & (1U << 0))) {}
        pData[i] = (uint8_t)SPI1_DR;
    }
    while (SPI1_SR & (1U << 7)) {}
}

static inline void HAL_UART_Transmit_DMA(UART_HandleTypeDef *huart, uint8_t *pData, uint16_t Size) {
    (void)huart;
    if ((DMA2_S7CR & 1U) == 0) { // Nếu DMA rảnh
        DMA2_HIFCR  = 0x0F400000UL; // Xóa cờ ngắt cũ
        DMA2_S7PAR  = (uint32_t)&USART1_DR;
        DMA2_S7M0AR = (uint32_t)pData;
        DMA2_S7NDTR = Size;
        DMA2_S7CR  |= 1U; // Bắt đầu bắn DMA
    }
}

#endif
