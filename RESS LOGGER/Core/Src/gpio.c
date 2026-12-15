/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    gpio.c
  * @brief   This file provides code for the configuration
  *          of all used GPIO pins.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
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
#include "gpio.h"

/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/*----------------------------------------------------------------------------*/
/* Configure GPIO                                                             */
/*----------------------------------------------------------------------------*/
/* USER CODE BEGIN 1 */

/* USER CODE END 1 */

/** Configure pins as
        * Analog
        * Input
        * Output
        * EVENT_OUT
        * EXTI
*/
void MX_GPIO_Init(void)
{

  GPIO_InitTypeDef GPIO_InitStruct = {0};

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOE_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();

  /* Output levels first: every SPI chip select idles HIGH (one shared bus,
   * no external pull-ups), relays OFF, ESP32 released from reset. */
  HAL_GPIO_WritePin(GPIOA, SD_CS_Pin|FLASH_CS_Pin, GPIO_PIN_SET);
  HAL_GPIO_WritePin(W5500_1_CS_GPIO_Port, W5500_1_CS_Pin, GPIO_PIN_SET);
  HAL_GPIO_WritePin(W5500_1_RST_GPIO_Port, W5500_1_RST_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(RELAY1_GPIO_Port, RELAY1_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(RELAY2_GPIO_Port, RELAY2_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(ESP_RST_GPIO_Port, ESP_RST_Pin, GPIO_PIN_SET);

  /* Push-pull outputs, port A: SD_CS, FLASH_CS, RELAY1 */
  GPIO_InitStruct.Pin = SD_CS_Pin|FLASH_CS_Pin|RELAY1_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /* Push-pull outputs, port B: W5500 CS */
  GPIO_InitStruct.Pin = W5500_1_CS_Pin;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /* Push-pull outputs, port C: W5500 RST, RELAY2, ESP32 reset */
  GPIO_InitStruct.Pin = W5500_1_RST_Pin|RELAY2_Pin|ESP_RST_Pin;
  HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

  /* Opto outputs: their only board pull-up goes through an LED, which does not
   * reach a clean high level, so the internal pull-up is used as well. */
  GPIO_InitStruct.Pin = DI1_Pin|DI2_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /* The ADS1115 ALERT line has an on-board pull-up */
  GPIO_InitStruct.Pin = ADC_ALERT_Pin;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  GPIO_InitStruct.Pin = W5500_1_INT_Pin;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(W5500_1_INT_GPIO_Port, &GPIO_InitStruct);

}

/* USER CODE BEGIN 2 */

/* USER CODE END 2 */
