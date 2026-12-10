/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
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

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32f4xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
/* HW v2 pin map (schematic "REES Control Only 2") */
#define W5500_1_RST_Pin GPIO_PIN_5
#define W5500_1_RST_GPIO_Port GPIOC
#define W5500_1_INT_Pin GPIO_PIN_4
#define W5500_1_INT_GPIO_Port GPIOC
#define W5500_1_CS_Pin GPIO_PIN_12
#define W5500_1_CS_GPIO_Port GPIOB
#define SD_CS_Pin GPIO_PIN_4
#define SD_CS_GPIO_Port GPIOA
#define FLASH_CS_Pin GPIO_PIN_15
#define FLASH_CS_GPIO_Port GPIOA
#define RELAY1_Pin GPIO_PIN_7          /* OUT_0, active HIGH */
#define RELAY1_GPIO_Port GPIOA
#define RELAY2_Pin GPIO_PIN_0          /* OUT_1, active HIGH */
#define RELAY2_GPIO_Port GPIOC
#define DI1_Pin GPIO_PIN_5             /* IN_0, opto output: LOW = input active */
#define DI1_GPIO_Port GPIOA
#define DI2_Pin GPIO_PIN_6             /* IN_1 */
#define DI2_GPIO_Port GPIOA
#define ADC_ALERT_Pin GPIO_PIN_1       /* ADS1115 ALERT/RDY, open drain */
#define ADC_ALERT_GPIO_Port GPIOA
#define ESP_RST_Pin GPIO_PIN_3         /* drives ESP32 EN */
#define ESP_RST_GPIO_Port GPIOC

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
