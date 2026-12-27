#pragma once

// Same camera, display, speaker and BOOT button as the S3CAM base board.
#include "../bread-compact-wifi-s3cam/config.h"

#ifndef CONFIG_LCD_ST7789_240X240
#error "The TV monitor requires the 240x240 ST7789 display"
#endif
