/*
 * Realtek GPIO driver
 *
 * Copyright (c) 2017 Realtek Semiconductor Corp.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * Updated 2026 - Celliwig <celliwig@nym.hush.com>
 *
 */


#ifndef _GPIO_RTD129X_H_
#define _GPIO_RTD129X_H_

#include <linux/io.h>
#include <linux/spinlock.h>
#include <linux/gpio.h>


// Macros
////////////////////////////////////////////////////////////////////////////////
/* Logging macros */
//#define RTK_GPIO_DEBUG
#ifdef RTK_GPIO_DEBUG
#define RTK_GPIO_DBG(fmt, ...) pr_info("[GPIO DBG] " fmt "\n", ## __VA_ARGS__)
#else
#define RTK_GPIO_DBG(fmt, ...)
#endif
#define RTK_GPIO_INF(fmt, ...) pr_info("[GPIO] " fmt "\n", ## __VA_ARGS__)
#define RTK_GPIO_ERR(fmt, ...) pr_err("[GPIO Error] " fmt "\n", ## __VA_ARGS__)


// Definitions
////////////////////////////////////////////////////////////////////////////////
#define UNKNOW_OFFSET	0xFFFF

/* GPIO controller type */
enum RTK_GPIO_CTLR_TYPE {
	RTK_GPIO_CTLR_NONE = 0,
	RTK_GPIO_CTLR_MISC,
	RTK_GPIO_CTLR_ISO,
};

/* GPIO register type */
enum {
	RTK_GPIO_REG_UMSK_ISR_GPA = 0,
	RTK_GPIO_REG_UMSK_ISR_GPDA,
	RTK_GPIO_REG_DIR,
	RTK_GPIO_REG_DATO,
	RTK_GPIO_REG_DATI,
	RTK_GPIO_REG_IE,
	RTK_GPIO_REG_DP
};

/* GPIO input debounce */
enum {
	RTK_GPIO_DEBOUNCE_37ns = 0,
	RTK_GPIO_DEBOUNCE_1us,
	RTK_GPIO_DEBOUNCE_10us,
	RTK_GPIO_DEBOUNCE_100us,
	RTK_GPIO_DEBOUNCE_1ms,
	RTK_GPIO_DEBOUNCE_10ms,
	RTK_GPIO_DEBOUNCE_20ms,
	RTK_GPIO_DEBOUNCE_30ms,
};

/* GPIO signal direction */
#define RTK_GPIO_DIR_IN		0
#define RTK_GPIO_DIR_OUT	1

/* GPIO default output state */
#define RTK_GPIO_OUT_LOW	0
#define RTK_GPIO_OUT_HIGH	1


// Structures
////////////////////////////////////////////////////////////////////////////////
#define GPIO_REG_ARRAY_SIZE	 4

struct rtk_gpio_controller_reggrp {
	const char	*gpio_ctlrname;						/* GPIO controller name */
	u32		gpio_ctlrtype;
	u32		group_index;						/* Index used to identify group */
	u32		linux_irq_base;
	void __iomem	*irq_membase;
	u32		gpio_isr_deassert_int;
	u32		gpio_isr_assert_int;
	u32		reg_isr_off;
	u32		reg_umsk_isr_gpa_off[GPIO_REG_ARRAY_SIZE];
	u32		reg_umsk_isr_gpda_off[GPIO_REG_ARRAY_SIZE];
	void __iomem	*gpio_membase;
//	u32		mem_size;
	u32		gpio_dir_offsets[GPIO_REG_ARRAY_SIZE];			/* GPIO: direction I/O */
	u32		gpio_dato_offsets[GPIO_REG_ARRAY_SIZE];			/* GPIO: data out */
	u32		gpio_dati_offsets[GPIO_REG_ARRAY_SIZE];			/* GPIO: data in */
	u32		gpio_ie_offsets[GPIO_REG_ARRAY_SIZE];			/* GPIO: interrupt enable */
	u32		gpio_dp_offsets[GPIO_REG_ARRAY_SIZE];			/* GPIO: */
	u32		gpio_dbnc_offset;					/* GPIO: input debounce */
};


struct rtk_gpio_controller {
	struct gpio_chip				chip;
	struct irq_chip					gp_irq_chip;
	unsigned int					bank_deassert_irq;
	unsigned int					bank_assert_irq;
	struct irq_domain				*irq_mux_domain;
	spinlock_t					lock;
	u32						gpio_isr_deassert_int;
	u32						gpio_isr_assert_int;
	u64						gpio_isr_deassert_enable_flag[GPIO_REG_ARRAY_SIZE];
	u64						gpio_isr_assert_enable_flag[GPIO_REG_ARRAY_SIZE];
	u32						linux_irq_base;
	const struct rtk_gpio_controller_reggrp		*gpio_ctlr_reggrp;
	u32						gpio_ctlrtype;
	u32 						group_index;
	void __iomem					*reg_isr;
	void __iomem					*irq_regs_base;
	void __iomem					*gpio_regs_base;
	void __iomem					*reg_deb;
};


// GPIO controller register definitions
////////////////////////////////////////////////////////////////////////////////
/* GPIO Controller: misc */
static const struct rtk_gpio_controller_reggrp rtk_gpio_controller_reggrp_misc = {
	.gpio_ctlrname = "rtk_misc_gpio",
	.gpio_ctlrtype = RTK_GPIO_CTLR_MISC,
	.group_index = 0,
	/* 160(predefine base)+64(intc_mux) */
	.linux_irq_base = 224,
	/* Bit20, de-assert interrupt flag */
	.gpio_isr_deassert_int = 0x00100000,
	/* Bit19, assert interrupt flag */
	.gpio_isr_assert_int = 0x00080000,
	/* MIS_ISR */
	.reg_isr_off = 0xc,
	/* MIS_UMSK_ISR_GP0A, UMSK_ISR_GP1A, UMSK_ISR_GP2A, UMSK_ISR_GP3A */
	.reg_umsk_isr_gpa_off = {0x40, 0x44, 0xa4, 0xb8},
	/* MIS_UMSK_ISR_GP0DA, UMSK_ISR_GP1DA, UMSK_ISR_GP2DA, UMSK_ISR_GP3DA */
	.reg_umsk_isr_gpda_off = {0x54, 0x58, 0xa8, 0xbc},
	/* MIS_GP0DIR, GP1DIR, GP2DIR, GP3DIR */
	.gpio_dir_offsets = {0x00, 0x04, 0x08, 0x0c},
	/* MIS_GP0DATO, GP1DATO, GP2DATO, GP3DATO */
	.gpio_dato_offsets = {0x10, 0x14, 0x18, 0x1c},
	/* MIS_GP0DATI, GP1DATI, GP2DATI, GP3DATI */
	.gpio_dati_offsets = {0x20, 0x24, 0x28, 0x2c},
	/* MIS_GP0IE, GP1IE, GP2IE, GP3IE */
	.gpio_ie_offsets = {0x30, 0x34, 0x38, 0x3c},
	/* MIS_GP0DP, GP1DP, GP2DP, GP3DP */
	.gpio_dp_offsets = {0x40, 0x44, 0x48, 0x4c},
	/*MIS_GPDEB */
	.gpio_dbnc_offset = 0x50,
};

/* GPIO Controller: iso */
static const struct rtk_gpio_controller_reggrp rtk_gpio_controller_reggrp_iso = {
	.gpio_ctlrname = "rtk_iso_gpio",
	.gpio_ctlrtype = RTK_GPIO_CTLR_ISO,
	.group_index = 1,
	/* 160(predefine base)+64(intc_mux)+101(misc_gpio) */
	.linux_irq_base = 325,
	/* Bit20, de-assert interrupt flag */
	.gpio_isr_deassert_int = 0x00100000,
	/* Bit19, assert interrupt flag */
	.gpio_isr_assert_int = 0x00080000,
	/* ISO_ISR */
	.reg_isr_off = 0x0,
	/* ISO_UMSK_ISR_GPA0, UMSK_ISR_GPA1 */
	.reg_umsk_isr_gpa_off = {0x08, 0xe0},
	/* ISO_UMSK_ISR_GPDA0, UMSK_ISR_GPDA1 */
	.reg_umsk_isr_gpda_off = {0x0c, 0xe4},
	/* ISO_GPDIR, GPDIR_1 */
	.gpio_dir_offsets = {0x00, 0x18},
	/* ISO_GPDATO, GPDATO_1 */
	.gpio_dato_offsets = {0x04, 0x1c},
	/* ISO_GPDATI, GPDATI_1 */
	.gpio_dati_offsets = {0x08, 0x20},
	/* ISO_GPIE, GPIE_1 */
	.gpio_ie_offsets = {0x0c, 0x24},
	/* ISO_GPDP, GPDP_1 */
	.gpio_dp_offsets = {0x10, 0x28},
	/* ISO_GPDEB */
	.gpio_dbnc_offset = 0x14,
};


#endif //_GPIO_RTD129X_H_
