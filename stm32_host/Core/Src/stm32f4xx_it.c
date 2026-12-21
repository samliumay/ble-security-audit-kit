/*
 * Interrupt handlers: SysTick drives HAL_GetTick(), USART2 feeds the RX ring
 * buffer through HAL_UART_IRQHandler -> HAL_UART_RxCpltCallback.
 */
#include "main.h"

void NMI_Handler(void)
{
}

void HardFault_Handler(void)
{
    Error_Handler();
}

void MemManage_Handler(void)
{
    Error_Handler();
}

void BusFault_Handler(void)
{
    Error_Handler();
}

void UsageFault_Handler(void)
{
    Error_Handler();
}

void SVC_Handler(void)
{
}

void DebugMon_Handler(void)
{
}

void PendSV_Handler(void)
{
}

void SysTick_Handler(void)
{
    HAL_IncTick();
}

void USART2_IRQHandler(void)
{
    HAL_UART_IRQHandler(&huart2);
}
