/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    jpeg.c
  * @brief   This file provides code for the configuration
  *          of the JPEG instances.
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
#include "jpeg.h"

/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

JPEG_HandleTypeDef hjpeg;
DMA_HandleTypeDef handle_HPDMA1_Channel13;
DMA_HandleTypeDef handle_HPDMA1_Channel12;

/* JPEG init function */
void MX_JPEG_Init(void)
{

  /* USER CODE BEGIN JPEG_Init 0 */

  /* USER CODE END JPEG_Init 0 */

  /* USER CODE BEGIN JPEG_Init 1 */

  /* USER CODE END JPEG_Init 1 */
  hjpeg.Instance = JPEG;
  if (HAL_JPEG_Init(&hjpeg) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN JPEG_Init 2 */

  /* USER CODE END JPEG_Init 2 */

}

void HAL_JPEG_MspInit(JPEG_HandleTypeDef* jpegHandle)
{

  DMA_IsolationConfigTypeDef IsolationConfiginput= {0};
  if(jpegHandle->Instance==JPEG)
  {
  /* USER CODE BEGIN JPEG_MspInit 0 */

  /* USER CODE END JPEG_MspInit 0 */
    /* JPEG clock enable */
    __HAL_RCC_JPEG_CLK_ENABLE();

    /* JPEG DMA Init (use HPDMA1 Ch12/Ch13 which have 64-byte FIFOs to
     * accommodate 8-word = 32-byte JPEG bursts without FIFO overflow/stall;
     * Ch0..Ch11 only have 16-byte FIFOs) */
    /* HPDMA1_REQUEST_JPEG_TX Init (Output: JPEG->DOR -> Memory) */
    handle_HPDMA1_Channel13.Instance = HPDMA1_Channel13;
    handle_HPDMA1_Channel13.Init.Request = HPDMA1_REQUEST_JPEG_TX;
    handle_HPDMA1_Channel13.Init.BlkHWRequest = DMA_BREQ_SINGLE_BURST;
    handle_HPDMA1_Channel13.Init.Direction = DMA_PERIPH_TO_MEMORY;
    handle_HPDMA1_Channel13.Init.SrcInc = DMA_SINC_FIXED;
    handle_HPDMA1_Channel13.Init.DestInc = DMA_DINC_INCREMENTED;
    handle_HPDMA1_Channel13.Init.SrcDataWidth = DMA_SRC_DATAWIDTH_WORD;
    handle_HPDMA1_Channel13.Init.DestDataWidth = DMA_DEST_DATAWIDTH_WORD;
    handle_HPDMA1_Channel13.Init.Priority = DMA_HIGH_PRIORITY;
    handle_HPDMA1_Channel13.Init.SrcBurstLength = 8;
    handle_HPDMA1_Channel13.Init.DestBurstLength = 8;
    handle_HPDMA1_Channel13.Init.TransferAllocatedPort = DMA_SRC_ALLOCATED_PORT1|DMA_DEST_ALLOCATED_PORT0;
    handle_HPDMA1_Channel13.Init.TransferEventMode = DMA_TCEM_BLOCK_TRANSFER;
    handle_HPDMA1_Channel13.Init.Mode = DMA_NORMAL;
    if (HAL_DMA_Init(&handle_HPDMA1_Channel13) != HAL_OK)
    {
      Error_Handler();
    }

    __HAL_LINKDMA(jpegHandle, hdmaout, handle_HPDMA1_Channel13);

    if (HAL_DMA_ConfigChannelAttributes(&handle_HPDMA1_Channel13, DMA_CHANNEL_PRIV|DMA_CHANNEL_SEC
                              |DMA_CHANNEL_SRC_SEC|DMA_CHANNEL_DEST_SEC) != HAL_OK)
    {
      Error_Handler();
    }

    IsolationConfiginput.CidFiltering = DMA_ISOLATION_ON;
    IsolationConfiginput.StaticCid = DMA_CHANNEL_STATIC_CID_1;
    if (HAL_DMA_SetIsolationAttributes(&handle_HPDMA1_Channel13, &IsolationConfiginput) != HAL_OK)
    {
      Error_Handler();
    }

    /* HPDMA1_REQUEST_JPEG_RX Init (Input: Memory -> JPEG->DIR) */
    handle_HPDMA1_Channel12.Instance = HPDMA1_Channel12;
    handle_HPDMA1_Channel12.Init.Request = HPDMA1_REQUEST_JPEG_RX;
    handle_HPDMA1_Channel12.Init.BlkHWRequest = DMA_BREQ_SINGLE_BURST;
    handle_HPDMA1_Channel12.Init.Direction = DMA_MEMORY_TO_PERIPH;
    handle_HPDMA1_Channel12.Init.SrcInc = DMA_SINC_INCREMENTED;
    handle_HPDMA1_Channel12.Init.DestInc = DMA_DINC_FIXED;
    handle_HPDMA1_Channel12.Init.SrcDataWidth = DMA_SRC_DATAWIDTH_WORD;
    handle_HPDMA1_Channel12.Init.DestDataWidth = DMA_DEST_DATAWIDTH_WORD;
    handle_HPDMA1_Channel12.Init.Priority = DMA_HIGH_PRIORITY;
    handle_HPDMA1_Channel12.Init.SrcBurstLength = 8;
    handle_HPDMA1_Channel12.Init.DestBurstLength = 8;
    handle_HPDMA1_Channel12.Init.TransferAllocatedPort = DMA_SRC_ALLOCATED_PORT0|DMA_DEST_ALLOCATED_PORT1;
    handle_HPDMA1_Channel12.Init.TransferEventMode = DMA_TCEM_BLOCK_TRANSFER;
    handle_HPDMA1_Channel12.Init.Mode = DMA_NORMAL;
    if (HAL_DMA_Init(&handle_HPDMA1_Channel12) != HAL_OK)
    {
      Error_Handler();
    }

    __HAL_LINKDMA(jpegHandle, hdmain, handle_HPDMA1_Channel12);

    if (HAL_DMA_ConfigChannelAttributes(&handle_HPDMA1_Channel12, DMA_CHANNEL_PRIV|DMA_CHANNEL_SEC
                              |DMA_CHANNEL_SRC_SEC|DMA_CHANNEL_DEST_SEC) != HAL_OK)
    {
      Error_Handler();
    }
    
    IsolationConfiginput.CidFiltering = DMA_ISOLATION_ON;
    IsolationConfiginput.StaticCid = DMA_CHANNEL_STATIC_CID_1;
    if (HAL_DMA_SetIsolationAttributes(&handle_HPDMA1_Channel12, &IsolationConfiginput) != HAL_OK)
    {
      Error_Handler();
    }

    /* JPEG interrupt Init (shares priority 6 with HPDMA1 Ch12/Ch13 so
     * JPEG_DMAInCpltCallback / JPEG_DMAOutCpltCallback / HAL_JPEG_IRQHandler
     * never preempt each other's non-atomic RMW on JPEG->CR or EndProcess) */
    HAL_NVIC_SetPriority(JPEG_IRQn, 6, 0);
    HAL_NVIC_EnableIRQ(JPEG_IRQn);
  /* USER CODE BEGIN JPEG_MspInit 1 */

  /* USER CODE END JPEG_MspInit 1 */
  }
}

void HAL_JPEG_MspDeInit(JPEG_HandleTypeDef* jpegHandle)
{

  if(jpegHandle->Instance==JPEG)
  {
  /* USER CODE BEGIN JPEG_MspDeInit 0 */

  /* USER CODE END JPEG_MspDeInit 0 */
    /* Peripheral clock disable */
    __HAL_RCC_JPEG_CLK_DISABLE();

    /* JPEG DMA DeInit */
    HAL_DMA_DeInit(jpegHandle->hdmaout);
    HAL_DMA_DeInit(jpegHandle->hdmain);

    /* JPEG interrupt Deinit */
    HAL_NVIC_DisableIRQ(JPEG_IRQn);
  /* USER CODE BEGIN JPEG_MspDeInit 1 */

  /* USER CODE END JPEG_MspDeInit 1 */
  }
}

/* USER CODE BEGIN 1 */

/* USER CODE END 1 */
