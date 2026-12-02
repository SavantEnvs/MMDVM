/* Host stand-in for the STM32 device header (mayhem integration).
 * The firmware core only needs the C library from it; the hardware register
 * drivers (IOSTM/SerialSTM/STMUART) are not built on the host. */
#ifndef MMDVM_HOST_STM32F4XX_H
#define MMDVM_HOST_STM32F4XX_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#endif
