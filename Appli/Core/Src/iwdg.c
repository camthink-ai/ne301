/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    iwdg.c
  * @brief   This file provides code for the configuration
  *          of the IWDG instances.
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
#include "iwdg.h"

/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

IWDG_HandleTypeDef hiwdg;

/* IWDG init function */
void MX_IWDG_Init(void)
{

  /* USER CODE BEGIN IWDG_Init 0 */

  /* USER CODE END IWDG_Init 0 */

  /* USER CODE BEGIN IWDG_Init 1 */

  /* USER CODE END IWDG_Init 1 */
  hiwdg.Instance = IWDG;
  hiwdg.Init.Prescaler = IWDG_PRESCALER_256;
  hiwdg.Init.Window = 2048;
  hiwdg.Init.Reload = 2048;       // 32kHz / 256 = 128Hz -> 7.8125ms
                                  // 2048 * 7.8125ms = 16s
  hiwdg.Init.EWI = 256;           // Early Wakeup IRQ ~2s before reset (at ~14s)
  if (HAL_IWDG_Init(&hiwdg) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN IWDG_Init 2 */
  /* Preempt all RTOS threads and peripheral ISRs to snapshot stuck context
   * into Backup SRAM before the hardware reset fires 2s later. */
  HAL_NVIC_ClearPendingIRQ(IWDG_IRQn);
  HAL_NVIC_SetPriority(IWDG_IRQn, 0, 0);
  HAL_NVIC_EnableIRQ(IWDG_IRQn);
  /* USER CODE END IWDG_Init 2 */

}

/* USER CODE BEGIN 1 */

/* USER CODE END 1 */
