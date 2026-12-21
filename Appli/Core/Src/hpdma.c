/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    hpdma.c
  * @brief   This file provides code for the configuration
  *          of the HPDMA instances.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2025 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "hpdma.h"

/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/* HPDMA1 init function */
void MX_HPDMA1_Init(void)
{

    /* Peripheral clock enable */
    __HAL_RCC_HPDMA1_CLK_ENABLE();

    /* HPDMA1 interrupt Init (Ch12/Ch13 + JPEG_IRQn share priority 6 so
     * JPEG_DMAInCpltCallback / JPEG_DMAOutCpltCallback / HAL_JPEG_IRQHandler
     * never preempt each other's non-atomic RMW on JPEG->CR) */
    HAL_NVIC_SetPriority(HPDMA1_Channel12_IRQn, 6, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel12_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel13_IRQn, 6, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel13_IRQn);

    HAL_NVIC_SetPriority(HPDMA1_Channel2_IRQn, 3, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel2_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel3_IRQn, 4, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel3_IRQn);
	  HAL_NVIC_SetPriority(HPDMA1_Channel4_IRQn, 3, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel4_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel5_IRQn, 4, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel5_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel6_IRQn, 3, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel6_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel7_IRQn, 4, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel7_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel8_IRQn, 3, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel8_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel9_IRQn, 4, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel9_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel10_IRQn, 3, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel10_IRQn);
    HAL_NVIC_SetPriority(HPDMA1_Channel11_IRQn, 4, 0);
    HAL_NVIC_EnableIRQ(HPDMA1_Channel11_IRQn);
}

/* USER CODE BEGIN 1 */

/* USER CODE END 1 */
