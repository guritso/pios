#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
uint32_t pan_random(void);
#define LWIP_RAND() pan_random()
#define LWIP_PLATFORM_DIAG(x) ((void)0)
#define LWIP_PLATFORM_ASSERT(x) abort()
#define LWIP_NO_INTTYPES_H 1
#define LWIP_NO_UNISTD_H 1
#define LWIP_NO_CTYPE_H 1
#define LWIP_NO_LIMITS_H 0
