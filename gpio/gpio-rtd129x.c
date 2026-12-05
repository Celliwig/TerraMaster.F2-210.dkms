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
 * FixMe: set_default_gpio / power management
 */

#include <linux/gpio.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/of_irq.h>
#include <linux/of_address.h>
#include <linux/of_device.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/irqdomain.h>
#include <linux/irqchip/chained_irq.h>
#include <linux/slab.h>
#include <linux/interrupt.h>
#include <linux/pinctrl/consumer.h>
#include <linux/irqchip.h>

//#ifdef CONFIG_RTK_XEN_SUPPORT
//#include <xen/xen.h>
//#endif

#include "gpio-rtd129x.h"

#define gpiochip2rtkcntlr(chip)		container_of(chip, struct rtk_gpio_controller, chip)


// Misc functions
////////////////////////////////////////////////////////////////////////////////
#define GPIO_REG_OFST(id)       (id >> 5)	// id / 32
#define GPIO_REG_BIT(id)        (id & 0x1F)	// id % 32
#define GPIO_INT_REG_OFST(id)   (id/31)
#define GPIO_INT_REG_BIT(id)    ((id%31)+1)

#define ioread_reg_bit(reg, bits)    ((readl(reg) >> (bits)) & 0x1)

static inline void iowrite_reg_bit(void *reg, unsigned char bit, unsigned char val)
{
	if (val)
		writel(readl(reg) | (0x1 << bit), reg);
	else
		writel(readl(reg) & ~(0x1 << bit), reg);
}

static u32 gpio_get_reg_offset(const struct rtk_gpio_controller *rtk_gpio_ctlr, u32 reg_type, u32 pin)
{
	const struct rtk_gpio_controller_reggrp *rtk_gpio_reggrp_cfg = rtk_gpio_ctlr->gpio_ctlr_reggrp;
	u32 reg_index, reg_offset = UNKNOW_OFFSET;

	if ((reg_type == RTK_GPIO_REG_UMSK_ISR_GPA) || (reg_type == RTK_GPIO_REG_UMSK_ISR_GPDA))
		reg_index = GPIO_INT_REG_OFST(pin);
	else
		reg_index = GPIO_REG_OFST(pin);

	if (reg_index >= GPIO_REG_ARRAY_SIZE)
		return reg_offset;

	if (!rtk_gpio_reggrp_cfg)
		return reg_offset;

	switch (reg_type) {
	case RTK_GPIO_REG_UMSK_ISR_GPA:
		reg_offset = rtk_gpio_reggrp_cfg->reg_umsk_isr_gpa_off[reg_index];
		break;
	case RTK_GPIO_REG_UMSK_ISR_GPDA:
		reg_offset = rtk_gpio_reggrp_cfg->reg_umsk_isr_gpda_off[reg_index];
		break;
	case RTK_GPIO_REG_DIR:
		reg_offset = rtk_gpio_reggrp_cfg->gpio_dir_offsets[reg_index];
		break;
	case RTK_GPIO_REG_DATO:
		reg_offset = rtk_gpio_reggrp_cfg->gpio_dato_offsets[reg_index];
		break;
	case RTK_GPIO_REG_DATI:
		reg_offset = rtk_gpio_reggrp_cfg->gpio_dati_offsets[reg_index];
		break;
	case RTK_GPIO_REG_IE:
		reg_offset = rtk_gpio_reggrp_cfg->gpio_ie_offsets[reg_index];
		break;
	case RTK_GPIO_REG_DP:
		reg_offset = rtk_gpio_reggrp_cfg->gpio_dp_offsets[reg_index];
		break;
	default:
		RTK_GPIO_DBG("%s: %s: Unknown register type: [%u]", rtk_gpio_reggrp_cfg->gpio_ctlrname, __func__, reg_type);
	}

	return reg_offset;
}


// IRQ functions
////////////////////////////////////////////////////////////////////////////////
static int gpio_irq_check_enabled(struct rtk_gpio_controller *rtk_gpio_ctlr, u32 irq)
{
	u32 ie_offset;

	RTK_GPIO_DBG("%s: %s: irq(%u)", rtk_gpio_ctlr->chip->label, __func__, irq);

	ie_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_IE, irq);
	return ioread_reg_bit(((void *)(rtk_gpio_ctlr->gpio_regs_base) + ie_offset), GPIO_REG_BIT(irq));
}

static void gpio_irq_disable(struct irq_data *d)
{
	u32 ie_offset;
	struct rtk_gpio_controller *rtk_gpio_ctlr = (struct rtk_gpio_controller *)(d->chip_data);

	RTK_GPIO_DBG("%s: %s: d->hwirq(%lu)", rtk_gpio_ctlr->chip->label, __func__, d->hwirq);

	ie_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_IE, d->hwirq);
	iowrite_reg_bit(((void *)rtk_gpio_ctlr->gpio_regs_base + ie_offset), GPIO_REG_BIT(d->hwirq), 0);
}

static void gpio_irq_enable(struct irq_data *d)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = (struct rtk_gpio_controller *)(d->chip_data);
	unsigned long irq_flag;
	u32 gpa_offset, gpada_offset, ie_offset, gpio_int_flag;

	RTK_GPIO_DBG("%s: %s: irq number(%u), hwirq(%lu), group(%s)",
				rtk_gpio_ctlr->chip.label, __func__, d->irq, d->hwirq, d->domain->name);

	spin_lock_irqsave(&rtk_gpio_ctlr->lock, irq_flag);
	gpio_int_flag = 0x1 << GPIO_INT_REG_BIT(d->hwirq);

	gpa_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_UMSK_ISR_GPA, d->hwirq);
	gpada_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_UMSK_ISR_GPDA, d->hwirq);
	ie_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_IE, d->hwirq);

	if ((gpa_offset != UNKNOW_OFFSET) && (gpada_offset != UNKNOW_OFFSET)
						&& (ie_offset != UNKNOW_OFFSET)) {
		/* Clear assert interrupt flag */
		if (readl(rtk_gpio_ctlr->irq_regs_base + gpa_offset) & gpio_int_flag) {
			RTK_GPIO_DBG("%s: %s: write reg: 0x%08llx	val: 0x%08x",
						rtk_gpio_ctlr->chip.label, __func__,
						(u64) (rtk_gpio_ctlr->irq_regs_base + gpa_offset),
						gpio_int_flag);
			writel(gpio_int_flag, rtk_gpio_ctlr->irq_regs_base + gpa_offset);
		}

		/* Clear de-assert interrupt flag */
		if (readl(rtk_gpio_ctlr->irq_regs_base + gpada_offset) & gpio_int_flag) {
			RTK_GPIO_DBG("%s: %s: write reg: 0x%08llx	val: 0x%08x",
						rtk_gpio_ctlr->chip.label, __func__,
						(u64) (rtk_gpio_ctlr->irq_regs_base + gpada_offset),
						gpio_int_flag);
			writel(gpio_int_flag, rtk_gpio_ctlr->irq_regs_base + gpada_offset);
		}

		/* Enable interrupt */
		iowrite_reg_bit(((void *) rtk_gpio_ctlr->gpio_regs_base + ie_offset), GPIO_REG_BIT(d->hwirq), 1);
		RTK_GPIO_DBG("%s: %s: reg IE: 0x%08llx := 0x%08x",
						rtk_gpio_ctlr->chip.label, __func__,
						(u64)(rtk_gpio_ctlr->gpio_regs_base + ie_offset),
						readl(rtk_gpio_ctlr->gpio_regs_base + ie_offset));
	}
	spin_unlock_irqrestore(&rtk_gpio_ctlr->lock, irq_flag);
}

static int gpio_irq_type(struct irq_data *d, unsigned int trigger)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = (struct rtk_gpio_controller *)(d->chip_data);
	u32 dp_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_DP, d->hwirq);

	switch (trigger) {
	case IRQ_TYPE_EDGE_RISING:
	case IRQ_TYPE_LEVEL_HIGH:
		RTK_GPIO_DBG("%s: %s: Pin(%lu) IRQ_TYPE_EDGE_RISING", rtk_gpio_ctlr->chip.label, __func__, d->hwirq);

		iowrite_reg_bit(((void *) rtk_gpio_ctlr->gpio_regs_base + dp_offset), GPIO_REG_BIT(d->hwirq), 1);
		clear_bit(GPIO_REG_BIT(d->hwirq), (unsigned long *) &rtk_gpio_ctlr->gpio_isr_deassert_enable_flag[GPIO_REG_OFST(d->hwirq)]);
		set_bit(GPIO_REG_BIT(d->hwirq), (unsigned long *) &rtk_gpio_ctlr->gpio_isr_assert_enable_flag[GPIO_REG_OFST(d->hwirq)]);
		break;

	case IRQ_TYPE_EDGE_FALLING:
	case IRQ_TYPE_LEVEL_LOW:
		RTK_GPIO_DBG("%s: %s: Pin(%lu) IRQ_TYPE_EDGE_FALLING", rtk_gpio_ctlr->chip.label, __func__, d->hwirq);
		iowrite_reg_bit(((void *) rtk_gpio_ctlr->gpio_regs_base + dp_offset), GPIO_REG_BIT(d->hwirq), 0);
		clear_bit(GPIO_REG_BIT(d->hwirq), (unsigned long *) &rtk_gpio_ctlr->gpio_isr_deassert_enable_flag[GPIO_REG_OFST(d->hwirq)]);
		set_bit(GPIO_REG_BIT(d->hwirq), (unsigned long *) &rtk_gpio_ctlr->gpio_isr_assert_enable_flag[GPIO_REG_OFST(d->hwirq)]);
		break;

	case IRQ_TYPE_EDGE_BOTH:
	case IRQ_TYPE_NONE:
	default:
		RTK_GPIO_DBG("%s: %s: Pin(%lu) trigger(%u)", rtk_gpio_ctlr->chip.label, __func__, d->hwirq, trigger);
		iowrite_reg_bit(((void *) rtk_gpio_ctlr->gpio_regs_base + dp_offset), GPIO_REG_BIT(d->hwirq), 1);
		set_bit(GPIO_REG_BIT(d->hwirq), (unsigned long *) &rtk_gpio_ctlr->gpio_isr_deassert_enable_flag[GPIO_REG_OFST(d->hwirq)]);
		set_bit(GPIO_REG_BIT(d->hwirq), (unsigned long *) &rtk_gpio_ctlr->gpio_isr_assert_enable_flag[GPIO_REG_OFST(d->hwirq)]);
		break;
	}

	return 0;
}

static void gpio_irq_handler(struct irq_desc *desc)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr;
	u32 gpada_offset, gpa_offset;
	u32 gpioNr, i;
	u32 event, status;
	u32 hw_irq = 12345678, linux_irq;
	u32 irq_had_fired = 0;

	/* rtk_gpio_controller for MISC or ISO */
	rtk_gpio_ctlr = (struct rtk_gpio_controller *)irq_desc_get_handler_data(desc);

	RTK_GPIO_DBG("%s: %s", rtk_gpio_ctlr->chip.label, __func__);

	/* Get interrupt status */
	event = readl(rtk_gpio_ctlr->reg_isr) & (rtk_gpio_ctlr->gpio_isr_deassert_int | rtk_gpio_ctlr->gpio_isr_assert_int);
	RTK_GPIO_DBG("%s: %s: event(0x%08x)", rtk_gpio_ctlr->chip.label, __func__, event);
	if (event == 0)
		return;

	/* Handle gpio deassert */
	if (event & (rtk_gpio_ctlr->gpio_isr_deassert_int)) {
		gpioNr = 0;
		RTK_GPIO_DBG("%s: %s: de-assert interrupt", rtk_gpio_ctlr->chip.label, __func__);
		while (gpioNr < (rtk_gpio_ctlr->chip.ngpio)) {
			gpada_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_UMSK_ISR_GPDA, gpioNr);

			/* Get regs_umsk_isr_gpda0 or regs_umsk_isr_gpda1 */
			status = readl(rtk_gpio_ctlr->irq_regs_base + gpada_offset) >> 1;
			writel(status << 1, rtk_gpio_ctlr->irq_regs_base + gpada_offset);

			i = gpioNr;
			while (status && i < (rtk_gpio_ctlr->chip.ngpio)) {	/*i<MISC gpio number(60) or ISO gpio number(20)*/
				/*printk("status = %08x\n", status);*/
				if ((status & 0x1) && gpio_irq_check_enabled(rtk_gpio_ctlr, i)) {
					hw_irq = i;
					linux_irq = irq_find_mapping(rtk_gpio_ctlr->irq_mux_domain, hw_irq);
					if (linux_irq) {
						RTK_GPIO_DBG("%s: %s: line: %d", rtk_gpio_ctlr->chip.label,, __func__, __LINE__);
						RTK_GPIO_DBG("hw_irq = %d,  deassertflg[0x%08llx] = %x", hw_irq, (u64)(&rtk_gpio_ctlr->gpio_isr_deassert_enable_flag[GPIO_REG_OFST(hw_irq)]), rtk_gpio_ctlr->gpio_isr_deassert_enable_flag[GPIO_REG_OFST(hw_irq)]);
						if ((1<<GPIO_REG_BIT(hw_irq)) & (rtk_gpio_ctlr->gpio_isr_deassert_enable_flag[GPIO_REG_OFST(hw_irq)])) {
							generic_handle_irq(linux_irq);
							irq_had_fired++;
						}
					} else {
						pr_err("%s: %s: can not specified linux irq number for hwirq=%d .", 
								rtk_gpio_ctlr->chip.label, __func__, hw_irq);
					}
				}
				i++;
				status >>= 1;
				RTK_GPIO_DBG("%s: %s: line: %d", rtk_gpio_ctlr->chip.label, __func__, __LINE__);
			}

			gpioNr += 31;
			RTK_GPIO_DBG("%s: %s: line: %d", rtk_gpio_ctlr->chip.label, __func__, __LINE__);
		}

	}

	RTK_GPIO_DBG("%s: %s: line: %d", rtk_gpio_ctlr->chip.label, __func__, __LINE__);

	/* Handle gpio assert */
	if (event & (rtk_gpio_ctlr->gpio_isr_assert_int)) {
		gpioNr = 0;
		RTK_GPIO_DBG("%s: %s: assert interrupt", rtk_gpio_ctlr->chip.label, __func__);
		while (gpioNr < (rtk_gpio_ctlr->chip.ngpio)) {
			gpa_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_UMSK_ISR_GPA, gpioNr);

			status = readl(rtk_gpio_ctlr->irq_regs_base + gpa_offset) >> 1;
			writel(status << 1, rtk_gpio_ctlr->irq_regs_base + gpa_offset);

			i = gpioNr;
			while (status && i < (rtk_gpio_ctlr->chip.ngpio)) {
				if ((status & 0x1) && gpio_irq_check_enabled(rtk_gpio_ctlr, i)) {
					hw_irq = i;
					linux_irq = irq_find_mapping(rtk_gpio_ctlr->irq_mux_domain, hw_irq);
					if (linux_irq) {
						RTK_GPIO_DBG("%s: %s: line: %d", rtk_gpio_ctlr->chip.label, __func__, __LINE__);
						RTK_GPIO_DBG("hw_irq = %d,  assertflg[0x%08llx] = %x", hw_irq, (u64)(&rtk_gpio_ctlr->gpio_isr_assert_enable_flag[GPIO_REG_OFST(hw_irq)]), rtk_gpio_ctlr->gpio_isr_assert_enable_flag[GPIO_REG_OFST(hw_irq)]);
						if ((1<<GPIO_REG_BIT(hw_irq)) & (rtk_gpio_ctlr->gpio_isr_assert_enable_flag[GPIO_REG_OFST(hw_irq)])) {
							RTK_GPIO_DBG("%s: %s:  line: %d", rtk_gpio_ctlr->chip.label, __func__, __LINE__);
							generic_handle_irq(linux_irq);
							irq_had_fired++;
						}
					} else {
						pr_err("%s: %s: can not specified linux irq number for hwirq=%d .",
								rtk_gpio_ctlr->chip.label, __func__, hw_irq);
					}
				}
				i++;
				status >>= 1;
				RTK_GPIO_DBG("%s: %s: line: %d", rtk_gpio_ctlr->chip.label, __func__, __LINE__);
			}
			gpioNr += 31;
			RTK_GPIO_DBG("%s: %s: line: %d", rtk_gpio_ctlr->chip.label, __func__, __LINE__);
		}
	}

	RTK_GPIO_DBG("%s: %s: irq_had_fired = %d", rtk_gpio_ctlr->chip.label, __func__, irq_had_fired);
	writel(event, rtk_gpio_ctlr->reg_isr);
	if (!irq_had_fired) {
		RTK_GPIO_DBG("%s: %s: gpio irq(hwirq=%d) has triggered but no dispatch", rtk_gpio_ctlr->chip.label, __func__, hw_irq);
		RTK_GPIO_DBG("to user handler (12345678 mean something Wrong)");
	}

	return;
}

static __maybe_unused int mux_irq_domain_xlate(struct irq_domain *d,
		struct device_node *controller, const u32 *intspec, u32 intsize,
		unsigned long *out_hwirq, u32 *out_type)
{
	RTK_GPIO_DBG("[%s] device_node.name = %s", __func__, controller->name);

	if (/*d->of_node*/to_of_node(d->fwnode) != controller)
		return -EINVAL;

	if (intsize < 1)
		return -EINVAL;

	*out_hwirq = intspec[0];
	*out_type = 0;
	RTK_GPIO_DBG("[%s] out_hwirq = %ld", __func__, *out_hwirq);
	return 0;
}

static int mux_irq_domain_map(struct irq_domain *d, u32 irq, irq_hw_number_t hw)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = d->host_data;

	if (!rtk_gpio_ctlr) {
		RTK_GPIO_DBG("[%s] rtk_gpio_ctlr is NULL", __func__);
		return -EINVAL;
	}

	RTK_GPIO_DBG("%s: %s: irq=%d , irq_hw_number=%d", rtk_gpio_ctlr->chip->label, __func__, irq, (u32)hw);

	irq_set_chip(irq, &rtk_gpio_ctlr->gp_irq_chip);
	irq_set_chip_data(irq, (__force void *)rtk_gpio_ctlr);
	irq_set_handler_data(irq, rtk_gpio_ctlr);
	irq_set_handler(irq, handle_simple_irq);
	//set_irq_flags(irq, IRQF_VALID);

	return 0;
}

static const struct irq_domain_ops mux_irq_domain_ops = {
	.xlate	= mux_irq_domain_xlate,
	.map	= mux_irq_domain_map,
};

static int rtk_gpio_irq_setup(struct device_node *node,
		struct rtk_gpio_controller *rtk_gpio_ctlr,
		const struct rtk_gpio_controller_reggrp *rtk_gpio_reggrp_cfg)
{
	unsigned int bank_deassert_irq, bank_assert_irq;

	RTK_GPIO_DBG("%s: %s: setup GPIO IRQ controller", rtk_gpio_ctlr->chip.label, __func__);

	rtk_gpio_ctlr->gp_irq_chip.name			= node->name;
	rtk_gpio_ctlr->gp_irq_chip.flags		= IRQCHIP_SET_TYPE_MASKED;
	rtk_gpio_ctlr->gp_irq_chip.irq_disable		= gpio_irq_disable;
	rtk_gpio_ctlr->gp_irq_chip.irq_enable		= gpio_irq_enable;
	rtk_gpio_ctlr->gp_irq_chip.irq_set_type		= gpio_irq_type;

	bank_assert_irq = irq_of_parse_and_map(node, 0);
	if (!bank_assert_irq) {
		pr_alert("%s: %s: failed to parse OF irq.\n", rtk_gpio_ctlr->chip.label, __func__);
		return -ENXIO;
	}

	bank_deassert_irq = irq_of_parse_and_map(node, 1);
	if (!bank_deassert_irq) {
		pr_alert("%s: %s: failed to parse OF irq.\n", rtk_gpio_ctlr->chip.label, __func__);
		return -ENXIO;
	}

	rtk_gpio_ctlr->bank_assert_irq			= bank_assert_irq;
	rtk_gpio_ctlr->bank_deassert_irq		= bank_deassert_irq;
	RTK_GPIO_DBG("%s: %s: bank_assert_irq=%d", rtk_gpio_ctlr->chip->label, __func__, rtk_gpio_ctlr->bank_assert_irq);
	RTK_GPIO_DBG("%s: %s: bank_deassert_irq=%d", rtk_gpio_ctlr->chip->label, __func__, rtk_gpio_ctlr->bank_deassert_irq);

	rtk_gpio_ctlr->irq_mux_domain = irq_domain_add_simple(node,
								rtk_gpio_ctlr->chip.ngpio,
								rtk_gpio_ctlr->linux_irq_base,
								&mux_irq_domain_ops, rtk_gpio_ctlr);

	WARN(!rtk_gpio_ctlr->irq_mux_domain, "%s: %s: IRQ domain init failed\n", rtk_gpio_ctlr->chip.label, __func__);

	irq_set_chained_handler(rtk_gpio_ctlr->bank_deassert_irq, (irq_flow_handler_t)gpio_irq_handler);
	irq_set_handler_data(rtk_gpio_ctlr->bank_deassert_irq, rtk_gpio_ctlr);

	irq_set_chained_handler(rtk_gpio_ctlr->bank_assert_irq, (irq_flow_handler_t)gpio_irq_handler);
	irq_set_handler_data(rtk_gpio_ctlr->bank_assert_irq, rtk_gpio_ctlr);

	return 0;
}


// GPIO functions
////////////////////////////////////////////////////////////////////////////////
static inline int __rtk_gpio_direction(struct gpio_chip *chip,
		unsigned int offset, bool out)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = gpiochip2rtkcntlr(chip);
	unsigned long flags;
	u32 mask = 1 << (offset % 32);
	u32 dir_offset;
	u32 temp;

	RTK_GPIO_DBG("%s: %s: offset(%u) out(%u)", chip->label, __func__, offset, out);

	/* Get register */
	dir_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_DIR, offset);

	spin_lock_irqsave(&rtk_gpio_ctlr->lock, flags);
	temp = __raw_readl((rtk_gpio_ctlr->gpio_regs_base) + dir_offset);
	if (out)
		temp |= mask;
	else
		temp &= ~mask;
	__raw_writel(temp, (rtk_gpio_ctlr->gpio_regs_base) + dir_offset);
	RTK_GPIO_DBG("%s: %s: offset(%u)  addr(0x%08llx)  temp(0x%08x)",
			chip->label, __func__, offset,
			(u64) ((rtk_gpio_ctlr->gpio_regs_base) + dir_offset),
			temp);
	spin_unlock_irqrestore(&rtk_gpio_ctlr->lock, flags);

	return 0;
}

static int __rtk_gpio_set_debounce(struct gpio_chip *chip,
		unsigned int offset, unsigned int debounce/*microsecond(us)*/)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = gpiochip2rtkcntlr(chip);

	RTK_GPIO_DBG("%s: offset(%u) := debounce(%d)", chip->label, offset, debounce);

	if (debounce >= 30*1000) {			// 30ms
		debounce = RTK_GPIO_DEBOUNCE_30ms;
	} else if (debounce >= 20*1000) {		// 20ms
		debounce = RTK_GPIO_DEBOUNCE_20ms;
	} else if (debounce >= 10*1000) {		// 10ms
		debounce = RTK_GPIO_DEBOUNCE_10ms;
	} else if (debounce >= 1000) {			// 1ms
		debounce = RTK_GPIO_DEBOUNCE_1ms;
	} else if (debounce >= 100) {			// 100us
		debounce = RTK_GPIO_DEBOUNCE_100us;
	} else {
		debounce = RTK_GPIO_DEBOUNCE_10us;
	}

	if (rtk_gpio_ctlr->gpio_ctlrtype == RTK_GPIO_CTLR_MISC) {
		writel((0x8 | debounce) << ((offset >> 4) * 4), ((void *)rtk_gpio_ctlr->reg_deb));
		return 0;
	} else if (rtk_gpio_ctlr->gpio_ctlrtype == RTK_GPIO_CTLR_ISO) {
		writel((0x8 | debounce), ((void *)rtk_gpio_ctlr->reg_deb));
		return 0;
	}

	pr_err("%s: failed to set debounce:  offset(%u) := debounce(%u)\n", chip->label, offset, debounce);
	return -EINVAL;
}

static void __rtk_gpio_set_output(struct gpio_chip *chip, unsigned int offset, int value)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = gpiochip2rtkcntlr(chip);
	u32 dato_offset;

	RTK_GPIO_DBG("%s: %s: offset(%u) <- value(%d)", chip->label, __func__, offset, value);

	dato_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_DATO, offset);
	if (value) {
		iowrite_reg_bit(((void *)rtk_gpio_ctlr->gpio_regs_base + dato_offset), GPIO_REG_BIT(offset), 1);
	} else {
		iowrite_reg_bit(((void *)rtk_gpio_ctlr->gpio_regs_base + dato_offset), GPIO_REG_BIT(offset), 0);
	}
}

static int rtk_gpio_direction_in(struct gpio_chip *chip, unsigned int offset)
{
	RTK_GPIO_DBG("%s: %s: offset(%u)", chip->label, __func__, offset);

	return __rtk_gpio_direction(chip, offset, RTK_GPIO_DIR_IN);
}

static int rtk_gpio_direction_out(struct gpio_chip *chip,
		unsigned int offset, int value)
{
	RTK_GPIO_DBG("%s: %s: offset(%u) value(%d)", chip->label, __func__, offset, value);

	__rtk_gpio_set_output(chip, offset, value);
	return __rtk_gpio_direction(chip, offset, RTK_GPIO_DIR_OUT);
}

static void rtk_gpio_free(struct gpio_chip *chip, unsigned int offset)
{
	RTK_GPIO_DBG("%s: %s: offset(%u)", chip->label, __func__, offset);

	pinctrl_gpio_free(chip, offset);
}

static int rtk_gpio_get(struct gpio_chip *chip, unsigned int offset)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = gpiochip2rtkcntlr(chip);
	u32 dati_offset, dato_offset, dir_offset;
	u32 mask = 1 << (offset % 32);
	u32 temp, value;

	RTK_GPIO_DBG("%s: %s: offset(%u)", chip->label, __func__, offset);

	dir_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_DIR, offset);
	temp = __raw_readl((rtk_gpio_ctlr->gpio_regs_base) + dir_offset);
	/* Check signal direction */
	if (temp & mask) {
		/* Direction: out */
		dato_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_DATO, offset);
		value = ioread_reg_bit(((void *)rtk_gpio_ctlr->gpio_regs_base + dato_offset), GPIO_REG_BIT(offset));
	} else {  
		/* Direction: in */
		dati_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_DATI, offset);
		value = ioread_reg_bit(((void *)rtk_gpio_ctlr->gpio_regs_base + dati_offset), GPIO_REG_BIT(offset));
	}

	return value;
}

static int rtk_gpio_get_direction(struct gpio_chip *chip, unsigned int offset)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = gpiochip2rtkcntlr(chip);
	u32 mask = 1 << (offset % 32);
	u32 dir_offset;
	u32 temp, dir;

	RTK_GPIO_DBG("%s: %s: offset(%u)\n", chip->label, __func__, offset);

	dir_offset = gpio_get_reg_offset(rtk_gpio_ctlr, RTK_GPIO_REG_DIR, offset);
	temp = __raw_readl((rtk_gpio_ctlr->gpio_regs_base) + dir_offset);
	dir = (temp & mask) ? 0 : 1;

	return dir;
}

static int rtk_gpio_of_xlate(struct gpio_chip *chip,
		const struct of_phandle_args *gpiospec, u32 *flags)
{
	u32 pin;

	RTK_GPIO_DBG("%s: %s: base(%d), args[0]=%d", chip->label, __func__, chip->base, gpiospec->args[0]);

	/* Check that there are the right number of arguments */
	if (WARN_ON(chip->of_gpio_n_cells < 1))
		return -EINVAL;
	if (WARN_ON(gpiospec->args_count < chip->of_gpio_n_cells))
		return -EINVAL;
	if (gpiospec->args[0] > chip->ngpio)
		return -EINVAL;

	/* Get pin number */
	pin = gpiospec->args[0];

	/* Check GPIO pin direction */
	if (gpiospec->args[1] == RTK_GPIO_DIR_IN) {
		/* GPIO: input */
		if (rtk_gpio_direction_in(chip, pin)) {
			pr_err("%s: %s: failed to set pin direction: in[%u]\n", chip->label, __func__, pin);
			return -EINVAL;
		}

		if (flags) {
			/* low active flag */
			*flags = gpiospec->args[2];
		}
	} else {
		/* GPIO: output */
		if (gpiospec->args[2] == RTK_GPIO_OUT_LOW) {
			/* GPIO direction, output low*/
			if (rtk_gpio_direction_out(chip, pin, RTK_GPIO_OUT_LOW))
				pr_err("%s: %s: failed to set pin direction: out[%u]\n", chip->label, __func__, pin);
		} else if (gpiospec->args[2] == RTK_GPIO_OUT_HIGH) {
			/* GPIO direction, output high */
			if (rtk_gpio_direction_out(chip, pin, RTK_GPIO_OUT_HIGH))
				pr_err("%s: %s: failed to set pin direction: out[%u]\n", chip->label, __func__, pin);
		} else {
			pr_err("%s: %s: failed to set pin direction out[%u]\n", chip->label, __func__, pin);
			return -EINVAL;
		}
	}

	return gpiospec->args[0];
}

static int rtk_gpio_request(struct gpio_chip *chip, unsigned int offset)
{
	RTK_GPIO_DBG("%s: %s: offset(%u)", chip->label, __func__, offset);

	return pinctrl_gpio_request(chip, offset);
}

static int rtk_gpio_set_config(struct gpio_chip *chip, unsigned offset, unsigned long config)
{
	u32 debounce;
	int ret = -ENOTSUPP;

	switch (pinconf_to_config_param(config)) {
	case PIN_CONFIG_BIAS_DISABLE:
	case PIN_CONFIG_BIAS_PULL_UP:
	case PIN_CONFIG_BIAS_PULL_DOWN:
		ret = gpiochip_generic_config(chip, offset, config);
		break;
	case PIN_CONFIG_INPUT_DEBOUNCE:
		debounce = pinconf_to_config_argument(config);
		ret = __rtk_gpio_set_debounce(chip, offset, debounce);
		break;
	default:
		break;
	}

	return ret;
}

static int rtk_gpio_to_irq(struct gpio_chip *chip, unsigned int offset)
{
	struct rtk_gpio_controller *rtk_gpio_ctlr = gpiochip2rtkcntlr(chip);
	u32 linux_irq = 0;

	linux_irq = irq_create_mapping(rtk_gpio_ctlr->irq_mux_domain, offset);
	RTK_GPIO_DBG("%s: %s: offset(%u) => linux_irq(%u)", chip->label, __func__, offset, linux_irq);

	if (!linux_irq) {
		pr_err("%s: can not find specified Linux IRQ number for hwirq=%d .\n", chip->label, offset);
		return -EINVAL;
	}
	return linux_irq;
}


// Module initialisation
////////////////////////////////////////////////////////////////////////////////
//static void set_default_gpio(struct device_node *node)
//{
//	int num_gpios, n;
//
//	num_gpios = of_gpio_count(node);
//	if (num_gpios > 0) {
//		for (n = 0; n < num_gpios; n++) {
//			int gpio = of_get_gpio_flags(node, n, NULL);
//
//			RTK_GPIO_DBG("[%s]  %s  line: %d",
//					__FILE__, __func__, __LINE__);
//			if (gpio >= 0) {
//				if (!gpio_is_valid(gpio))
//					pr_err("[GPIO] %s: gpio %d is not valid\n",
//						__func__, gpio);
//
//				if (gpio_request(gpio, node->name))
//					pr_err("[GPIO] %s: gpio %d is in use\n",
//						__func__, gpio);
//
//				gpio_free(gpio);
//			} else {
//				pr_err("[GPIO] %s: Could not get gpio from of\n",
//					__func__);
//			}
//		}
//	} else {
//		RTK_GPIO_INF("No default gpio need to set");
//	}
//}

static int rtk_gpio_probe(struct platform_device *pdev)
{
	const struct rtk_gpio_controller_reggrp *rtk_gpio_reggrp_cfg = NULL;
	struct rtk_gpio_controller *rtk_gpio_ctlr;
	struct device_node *node = NULL;
	void __iomem *irq_regs_base;
	void __iomem *gpio_regs_base;
	u32 gpio_numbers;
	u32 gpio_base;
//	int i;

	/* Get devicetree data */
	node = pdev->dev.of_node;
	if (!node) {
		pr_err("gpio-rtd129x: failed to retrieve OF node!\n");
		return -ENODEV;
	}

	/* Get GPIO controller register group configuration */
	rtk_gpio_reggrp_cfg = device_get_match_data(&pdev->dev);
	if (!rtk_gpio_reggrp_cfg) {
		pr_err("gpio-rtd129x: failed to retrieve controller register group configuration for: %s\n", node->name);
		return -EINVAL;
	}
	pr_info("[%s] initialising GPIO controller\n", rtk_gpio_reggrp_cfg->gpio_ctlrname);

	/* Allocate controller structure */
	rtk_gpio_ctlr = devm_kzalloc(&pdev->dev, sizeof(struct rtk_gpio_controller), GFP_KERNEL);
	if (!rtk_gpio_ctlr) {
		pr_err("%s: failed to allocate controller structure.\n", rtk_gpio_reggrp_cfg->gpio_ctlrname);
		return -ENOMEM;
	}
	/* FixMe: Totally bizarre, clearing memory which is already cleared to the wrong size */
	//memset(rtk_gpio_ctlr, 0, sizeof(struct rtk_gpio_controller_reggrp));

	/* Get GPIO controller range */
	/* FixMe: can't this be set in the register group config */
	if (of_property_read_u32_array(node, "Realtek,gpio_numbers",
		&gpio_numbers, 1)) {
		pr_err("%s: Don't know GPIO range.\n", rtk_gpio_reggrp_cfg->gpio_ctlrname);
		return -EINVAL;
	}
	/* FixMe: depricated, GPIO base shouldn't be hard wired */
	if (of_property_read_u32_index(node, "Realtek,gpio_base",
		0, &gpio_base)) {
		pr_err("%s: Don't know GPIO base.\n", rtk_gpio_reggrp_cfg->gpio_ctlrname);
		return -EINVAL;
	}

	/* Configure GPIO controller */
	rtk_gpio_ctlr->chip.base		= gpio_base;
	rtk_gpio_ctlr->chip.label		= rtk_gpio_reggrp_cfg->gpio_ctlrname;
	rtk_gpio_ctlr->chip.ngpio		= gpio_numbers;
	rtk_gpio_ctlr->chip.of_gpio_n_cells	= 3;				/* Must match #gpio-cells = <> in DTB */
	rtk_gpio_ctlr->chip.parent		= &pdev->dev;
	/* GPIO functions */
	rtk_gpio_ctlr->chip.direction_input	= rtk_gpio_direction_in;
	rtk_gpio_ctlr->chip.direction_output	= rtk_gpio_direction_out;
	rtk_gpio_ctlr->chip.free		= rtk_gpio_free;
	rtk_gpio_ctlr->chip.get			= rtk_gpio_get;
	rtk_gpio_ctlr->chip.get_direction	= rtk_gpio_get_direction;
	rtk_gpio_ctlr->chip.of_xlate		= rtk_gpio_of_xlate;
	rtk_gpio_ctlr->chip.request		= rtk_gpio_request;
	rtk_gpio_ctlr->chip.set			= __rtk_gpio_set_output;
	rtk_gpio_ctlr->chip.set_config		= rtk_gpio_set_config;
	rtk_gpio_ctlr->chip.to_irq		= rtk_gpio_to_irq;

	/* Initialise spinlock */
	spin_lock_init(&rtk_gpio_ctlr->lock);

	/* Get GPIO IRQ controller base address */
	irq_regs_base = of_iomap(node, 0);
	if (!irq_regs_base) {
		pr_err("%s: unable to map irq_regs_base registers\n", rtk_gpio_reggrp_cfg->gpio_ctlrname);
		return -EINVAL;
	}
	/* Get GPIO controller base address */
	gpio_regs_base = of_iomap(node, 1);
	if (!gpio_regs_base) {
		pr_err("%s: unable to map gpio_regs_base registers\n", rtk_gpio_reggrp_cfg->gpio_ctlrname);
		return -EINVAL;
	}

	/* Configure GPIO IRQ controller */
	rtk_gpio_ctlr->gpio_isr_deassert_int	= rtk_gpio_reggrp_cfg->gpio_isr_deassert_int;
	rtk_gpio_ctlr->gpio_isr_assert_int	= rtk_gpio_reggrp_cfg->gpio_isr_assert_int;
	rtk_gpio_ctlr->linux_irq_base		= rtk_gpio_reggrp_cfg->linux_irq_base;


	rtk_gpio_ctlr->gpio_ctlr_reggrp		= rtk_gpio_reggrp_cfg;
	rtk_gpio_ctlr->gpio_ctlrtype		= rtk_gpio_reggrp_cfg->gpio_ctlrtype;
	rtk_gpio_ctlr->group_index		= rtk_gpio_reggrp_cfg->group_index;
	rtk_gpio_ctlr->irq_regs_base		= (void __iomem *) irq_regs_base;
	rtk_gpio_ctlr->gpio_regs_base		= (void __iomem *) gpio_regs_base;
	rtk_gpio_ctlr->reg_isr			= (void __iomem *) irq_regs_base + rtk_gpio_reggrp_cfg->reg_isr_off;
	rtk_gpio_ctlr->reg_deb			= (void __iomem *) gpio_regs_base + rtk_gpio_reggrp_cfg->gpio_dbnc_offset;

	/* Register GPIO controller */
	if (gpiochip_add_data(&rtk_gpio_ctlr->chip, NULL)) {
		pr_err("%s: failed to register GPIO controller!\n", rtk_gpio_reggrp_cfg->gpio_ctlrname);
		return -EINVAL;
	}

	/* Register GPIO IRQ controller */
	rtk_gpio_irq_setup(node, rtk_gpio_ctlr, rtk_gpio_reggrp_cfg);

	/* Save controller struct */ 
	platform_set_drvdata(pdev, rtk_gpio_ctlr);

	/* Initial default GPIOs */
//	set_default_gpio(node);

	return 0;
}


// Power management
////////////////////////////////////////////////////////////////////////////////
//static int rtk_gpio_suspend(struct platform_device *pdev, pm_message_t state)
//{
//	struct rtk_gpio_controller *rtk_gpio_ctlr;
//
//	rtk_gpio_ctlr = platform_get_drvdata(pdev);
//
//#ifdef CONFIG_RTK_XEN_SUPPORT
//	if (xen_domain() && !xen_initial_domain()) {
//		printk(KERN_INFO "[GPIO] skip %s in DomU, label(%s)\n", __func__, rtk_gpio_ctlr->chip.label);
//		return 0;
//	}
//#endif
//
//	pr_info("[GPIO] Enter %s, label(%s)\n",
//		__func__, rtk_gpio_ctlr->chip.label);
//
//	disable_irq(rtk_gpio_ctlr->bank_assert_irq);
//	disable_irq(rtk_gpio_ctlr->bank_deassert_irq);
//
//	pr_info("[GPIO] Exit %s\n", __func__);
//
//	return 0;
//}

//static int rtk_gpio_resume(struct platform_device *pdev)
//{
//	struct rtk_gpio_controller *rtk_gpio_ctlr;
//	struct device_node *node = pdev->dev.of_node;
//
//	if (!node) {
//		pr_err("rtk gpio: error, OF node not available.\n");
//		return -ENODEV;
//	}
//
//	rtk_gpio_ctlr = platform_get_drvdata(pdev);
//
//#ifdef CONFIG_RTK_XEN_SUPPORT
//	if (xen_domain() && !xen_initial_domain()) {
//		printk(KERN_INFO "[GPIO] skip %s in DomU, label(%s)\n", __func__, rtk_gpio_ctlr->chip.label);
//		return 0;
//	}
//#endif
//
//	pr_info("[GPIO] Enter %s, label(%s)\n",
//		__func__, rtk_gpio_ctlr->chip.label);
//
//	/* Initial default gpios */
//	set_default_gpio(node);
//
//	enable_irq(rtk_gpio_ctlr->bank_assert_irq);
//	enable_irq(rtk_gpio_ctlr->bank_deassert_irq);
//
//	pr_info("[GPIO] Exit %s\n", __func__);
//
//	return 0;
//}


static const struct of_device_id rtk_gpio_of_match[] = {
	{ .compatible = "realtek,rtk-misc-gpio-irq-mux", .data = &rtk_gpio_controller_reggrp_misc },
	{ .compatible = "realtek,rtk-iso-gpio-irq-mux", .data = &rtk_gpio_controller_reggrp_iso },
	{ /* Sentinel */ },
};

static struct platform_driver rtk_gpio_driver = {
	.driver = {
			   .name = "rtk_gpio",
			   .owner = THIS_MODULE,
			   .of_match_table = rtk_gpio_of_match,
			   },
	.probe = rtk_gpio_probe,
//	.suspend = rtk_gpio_suspend,
//	.resume = rtk_gpio_resume,
};


MODULE_DEVICE_TABLE(of, rtk_gpio_of_match);
module_platform_driver(rtk_gpio_driver);

MODULE_AUTHOR("Realtek Semiconductor Corporation");
MODULE_DESCRIPTION("Realtek RTD129x GPIO controller");
MODULE_LICENSE("GPL v2");
