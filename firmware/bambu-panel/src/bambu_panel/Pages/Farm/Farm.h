#pragma once

#include "Page.h"

/* 多机看板：Bambuddy 里每台打印机的状态、温度，以及画面模式下的相机格子 */
extern const page_t page_farm;

/* True when Bambuddy is online with two or more printers: the wall has something to show. */
bool farm_available(void);
