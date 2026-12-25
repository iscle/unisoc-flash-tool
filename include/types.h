#ifndef __TYPES_H__
#define __TYPES_H__

/* Fixed-width integer types (freestanding, no libc) */
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;

typedef signed char        int8_t;
typedef signed short       int16_t;
typedef signed int         int32_t;
typedef signed long long   int64_t;

/* AArch64: pointers are 64-bit */
typedef unsigned long      uintptr_t;
typedef unsigned long      size_t;

typedef int bool;
#define true  1
#define false 0

#define NULL ((void *)0)

#define BIT(n) (1u << (n))

/* Named single bits kept for readability in register code */
#define BIT_0  BIT(0)
#define BIT_1  BIT(1)
#define BIT_2  BIT(2)
#define BIT_3  BIT(3)
#define BIT_4  BIT(4)
#define BIT_5  BIT(5)
#define BIT_6  BIT(6)
#define BIT_7  BIT(7)
#define BIT_8  BIT(8)
#define BIT_11 BIT(11)
#define BIT_14 BIT(14)
#define BIT_15 BIT(15)
#define BIT_16 BIT(16)
#define BIT_17 BIT(17)
#define BIT_18 BIT(18)
#define BIT_19 BIT(19)
#define BIT_20 BIT(20)
#define BIT_21 BIT(21)
#define BIT_24 BIT(24)
#define BIT_25 BIT(25)
#define BIT_26 BIT(26)
#define BIT_28 BIT(28)
#define BIT_29 BIT(29)
#define BIT_30 BIT(30)
#define BIT_31 BIT(31)

#endif /* __TYPES_H__ */
