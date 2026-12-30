// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Realtek pulse-width-modulation controller driver
 *
 * Copyright 2026 Celliwig <celliwig@nym.hush.com>
 *
 * Based on:
 *  - pwm-rtk.c: Copyright (C) 2017 Realtek Semiconductor Corporation.
 *  - pwm-mediatek.c : Copyright (C) 2015 John Crispin <blogic@openwrt.org> / 2017 Zhi Mao <zhi.mao@mediatek.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 */


#include <linux/err.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/clk.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pwm.h>
#include <linux/slab.h>
#include <linux/types.h>


/* Definitions */
#define RTK_NUM_PWM		4

#define RTK_DEF_PWM_IDX		(0)		// default use PWM idx set to 0
#define RTK_PWM_REG_OCD		(0x0)
#define RTK_PWM_REG_CD		(0x4)
#define RTK_PWM_REG_CSD		(0x8)
#define RTK_PWM_SHIFT_OCD	(8)
#define RTK_PWM_SHIFT_CD	(8)
#define RTK_PWM_SHIFT_CSD	(4)
#define RTK_PWM_MASK_OCD	(0xff)
#define RTK_PWM_MASK_CD		(0xff)
#define RTK_PWM_MASK_CSD	(0xf)
#define RTK_PWM_DEFAULT_OCD	(0xff)
#define RTK_PWM_DEFAULT_CD	(0x1)
#define RTK_PWM_DEFAULT_CSD	(0x1)


/* Structures */
struct rtd1295_pwm_channel {
	int		out_freq;
	int		duty_rate;
	int		clksrc_div;
	int		clkout_div;
	int		clk_duty;
	bool		enabled;
};

struct rtd1295_pwm_chip {
        struct device           	*dev;
        void __iomem            	*mmio_base;
        int                     	base_freq;
	struct rtd1295_pwm_channel	channels[RTK_NUM_PWM];
        spinlock_t      		lock;
};


// Misc functions
////////////////////////////////////////////////////////////////////////////////
static inline struct rtd1295_pwm_chip *to_rtd1295_pwm_chip(struct pwm_chip *chip)
{
	return pwmchip_get_drvdata(chip);
}

static int __channel_set_clk_duty(struct rtd1295_pwm_chip *rpc, int pwm_ch, int duty_rate) {
	int clkout_div = rpc->channels[pwm_ch].clkout_div;

	if (duty_rate < 0) duty_rate = 0;
	if (duty_rate > 100) duty_rate = 100;

	rpc->channels[pwm_ch].duty_rate = duty_rate;
	rpc->channels[pwm_ch].clk_duty = (duty_rate * (clkout_div + 1) / 100) - 1;

	if (rpc->channels[pwm_ch].clk_duty < 0) rpc->channels[pwm_ch].clk_duty = 0;
	if (rpc->channels[pwm_ch].clk_duty > clkout_div) rpc->channels[pwm_ch].clk_duty = clkout_div;

	return 0;
}

static int __channel_set_real_freq_by_target_div(struct rtd1295_pwm_chip *rpc, int pwm_ch, int clksrc_div, int clkout_div)
{
	int base_freq = rpc->base_freq;
	int real_freq, div;

	div = BIT(clksrc_div + 1) * (clkout_div + 1);
	real_freq = base_freq / div;

	rpc->channels[pwm_ch].clkout_div = clkout_div;
	rpc->channels[pwm_ch].clksrc_div = clksrc_div;

	rpc->channels[pwm_ch].out_freq = real_freq;

	pr_debug("%s: real_freq=%d, osd=%d, ocd=%d\n",
			__func__, rpc->channels[pwm_ch].out_freq, rpc->channels[pwm_ch].clksrc_div, rpc->channels[pwm_ch].clkout_div);

	return real_freq;
}

static int __channel_set_real_freq_by_target_freq(struct rtd1295_pwm_chip *rpc, int pwm_ch, int target_freq) {
	int base_freq = rpc->base_freq;
	int real_freq;
	int ocd, csd, div, opt_div;
	div = base_freq / target_freq;

	{
		// give a div to get max ocd and min csd
		int min_ocd = 0;
		int max_ocd = 255;
		int min_csd = 0;
		int max_csd = 15;
		int i;
		// find max bit
		for (i = 0; i < 32; i++) {
			if ((div << i) & BIT(31)) {
				break;
			}
		}
		csd = (32 - (i + 8)) - 1;
		if (csd > max_csd) {
			csd = max_csd;
		} else if (csd < min_csd) {
			csd = min_csd;
		}

		ocd = (div >> (csd + 1)) - 1;
		if (ocd > max_ocd) {
			ocd = max_ocd;
		} else if (ocd < min_ocd) {
			ocd = min_ocd;
		}

		opt_div = BIT(csd + 1) * (ocd + 1);
		pr_debug("%s: target_div=%d, real_div=%d, osd=%d, ocd=%d\n", __func__, div, opt_div, csd, ocd);
	}

	real_freq = base_freq / opt_div;
	rpc->channels[pwm_ch].clkout_div = ocd;
	rpc->channels[pwm_ch].clksrc_div = csd;

	rpc->channels[pwm_ch].out_freq = real_freq;

	pr_debug("%s: hwpwm=%d, target_freq=%d, real_freq=%d, osd=%d, ocd=%d\n",
			__func__, pwm_ch, target_freq,
			rpc->channels[pwm_ch].out_freq,
			rpc->channels[pwm_ch].clksrc_div,
			rpc->channels[pwm_ch].clkout_div);

	return real_freq;
}

static int __channel_set_real_period_by_target_period(struct rtd1295_pwm_chip *rpc, int pwm_ch, int target_period_ns) {
	int base_ns = 1000000000;
	int real_period_ns;
	int target_freq, real_freq;

	target_freq = base_ns / target_period_ns;
	real_freq = __channel_set_real_freq_by_target_freq(rpc, pwm_ch, target_freq);
	real_period_ns = base_ns / real_freq;

	pr_debug("%s: hwpwm=%d, target_period_ns=%d (freq=%d), real_period_ns=%d (real_freq=%d), osd=%d, ocd=%d\n",
			__func__, pwm_ch, target_period_ns, target_freq, real_period_ns, real_freq,
			rpc->channels[pwm_ch].clksrc_div, rpc->channels[pwm_ch].clkout_div);

	return real_period_ns;
}

static void __rtd1295_set_register(struct rtd1295_pwm_chip *rpc, int pwm_ch)
{
	u32 value;
	int clkout_div = 0;
	int clk_duty = 0;
	int clksrc_div = 0;

	if (rpc == NULL) {
		pr_err("%s: Error, no PWM chip given!\n", __func__);
		return;
	}

	if (rpc->channels[pwm_ch].enabled) {
		clkout_div = rpc->channels[pwm_ch].clkout_div;
		clk_duty = rpc->channels[pwm_ch].clk_duty;
		clksrc_div = rpc->channels[pwm_ch].clksrc_div;
	}

	pr_debug("%s: set index %d OCD=%d,CD=%d,CSD=%d\n",
			__func__, pwm_ch, clkout_div, clk_duty, clksrc_div);

	spin_lock(&rpc->lock);

	value = readl(rpc->mmio_base + RTK_PWM_REG_OCD);
	value &= ~(RTK_PWM_MASK_OCD << (pwm_ch * RTK_PWM_SHIFT_OCD));
	value |= clkout_div << (pwm_ch * RTK_PWM_SHIFT_OCD);
	writel(value, rpc->mmio_base + RTK_PWM_REG_OCD);

	value = readl(rpc->mmio_base + RTK_PWM_REG_CD);
	value &= ~(RTK_PWM_MASK_CD << (pwm_ch * RTK_PWM_SHIFT_CD));
	value |= clk_duty << (pwm_ch * RTK_PWM_SHIFT_CD);
	writel(value, rpc->mmio_base + RTK_PWM_REG_CD);

	value = readl(rpc->mmio_base + RTK_PWM_REG_CSD);
	value &= ~(RTK_PWM_MASK_CSD << (pwm_ch * RTK_PWM_SHIFT_CSD));
	value |= clksrc_div << (pwm_ch * RTK_PWM_SHIFT_CSD);
	writel(value, rpc->mmio_base + RTK_PWM_REG_CSD);

	spin_unlock(&rpc->lock);

	pr_debug("%s: done! \n", __func__);
}


// PWM functions
////////////////////////////////////////////////////////////////////////////////
static int rtd1295_pwm_config(struct pwm_chip *chip, struct pwm_device *pwm,
                            int duty_ns, int period_ns)
{
	struct rtd1295_pwm_chip *rpc = to_rtd1295_pwm_chip(chip);
	int real_period_ns, duty_rate;

	pr_debug("%s: hwpwm=%d, enable=%d duty_ns=%d period_ns=%d\n",
			__func__, pwm->hwpwm, rpc->channels[pwm->hwpwm].enabled, duty_ns, period_ns);
	real_period_ns = __channel_set_real_period_by_target_period(rpc, pwm->hwpwm, period_ns);
	duty_rate = duty_ns *100 / period_ns;

	__channel_set_clk_duty(rpc, pwm->hwpwm, duty_rate);

	__rtd1295_set_register(rpc, pwm->hwpwm);

	return 0;
}

static void rtd1295_pwm_disable(struct pwm_chip *chip, struct pwm_device *pwm)
{
	struct rtd1295_pwm_chip *rpc = to_rtd1295_pwm_chip(chip);

	pr_debug("%s: disable PWM: %u\n", __func__, pwm->hwpwm);
	rpc->channels[pwm->hwpwm].enabled = false;
	__rtd1295_set_register(rpc, pwm->hwpwm);
}

static int rtd1295_pwm_enable(struct pwm_chip *chip, struct pwm_device *pwm)
{
	struct rtd1295_pwm_chip *rpc = to_rtd1295_pwm_chip(chip);

	pr_debug("%s: hwpwm=%d, enable=%d\n", __func__, pwm->hwpwm, rpc->channels[pwm->hwpwm].enabled);
	rpc->channels[pwm->hwpwm].enabled = true;
	__rtd1295_set_register(rpc, pwm->hwpwm);

	return 0;
}

static int rtd1295_pwm_apply(struct pwm_chip *chip, struct pwm_device *pwm,
			      const struct pwm_state *state)
{
	int ret = 0;

	if (state->polarity != PWM_POLARITY_NORMAL)
		return -EINVAL;

	if (!state->enabled) {
		if (pwm->state.enabled) {
			rtd1295_pwm_disable(chip, pwm);
		}

		return 0;
	}

	ret = rtd1295_pwm_config(chip, pwm, state->duty_cycle, state->period);
	if (ret) {
		pr_err("%s: failed to configure PWM channel!\n", __func__);
		return ret;
	}

	if (!pwm->state.enabled)
		ret = rtd1295_pwm_enable(chip, pwm);

	return ret;
}

static const struct pwm_ops rtd1295_pwm_ops = {
	.apply = rtd1295_pwm_apply,
};


// Module initialisation
////////////////////////////////////////////////////////////////////////////////
static int rtd1295_pwm_probe(struct platform_device *pdev)
{
	struct pwm_chip *chip;
	struct rtd1295_pwm_chip *rpc;
	struct device_node *node = pdev->dev.of_node;
	struct device_node *tmp_node;
	char channel_name[8];
	u32 val=0;
	int ret;

	/* Allocate storage */
	chip = devm_pwmchip_alloc(&pdev->dev, RTK_NUM_PWM, sizeof(*rpc));
	if (IS_ERR(chip)) {
		pr_err("%s: failed to allocate storage!\n", __func__);
		return PTR_ERR(chip);
	}
	rpc = to_rtd1295_pwm_chip(chip);

	rpc->mmio_base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(rpc->mmio_base)) {
		pr_err("%s: failed to retrieve MMIO base!\n", __func__);
		return PTR_ERR(rpc->mmio_base);
	}

	spin_lock_init(&rpc->lock);

	rpc->dev = &pdev->dev;
	rpc->base_freq = 27000000;
	/* Initialise PWM channels */
	for (unsigned int i = 0; i < RTK_NUM_PWM; i++) {
		rpc->channels[i].out_freq = 0;
		rpc->channels[i].clkout_div = RTK_PWM_MASK_OCD;
		rpc->channels[i].clksrc_div = RTK_PWM_DEFAULT_CD;
		rpc->channels[i].clk_duty = RTK_PWM_DEFAULT_CSD;
		rpc->channels[i].duty_rate = 0;
		rpc->channels[i].enabled = false;

		/* Create node name */
		snprintf(channel_name, sizeof(channel_name), "pwm_%u", i);

		/* Get node */
		tmp_node = of_get_child_by_name(node, channel_name);
		if (!tmp_node) {
			dev_err(&pdev->dev, "could not find sub-node: %s\n", channel_name);
			return -EINVAL;
		}

		/* Get properties */
		if (!of_property_read_u32(tmp_node, "clkout_div", &val))
			rpc->channels[i].clkout_div = val;
		if (!of_property_read_u32(tmp_node, "clksrc_div", &val))
			rpc->channels[i].clksrc_div = val;
		__channel_set_real_freq_by_target_div(rpc, i, rpc->channels[i].clksrc_div, rpc->channels[i].clkout_div);
		if (!of_property_read_u32(tmp_node, "enable", &val))
			rpc->channels[i].enabled = val;
		if(!of_property_read_u32(tmp_node, "duty_rate", &val))
			__channel_set_clk_duty(rpc, i, val);

		pr_info("%s: pwm_channel=(%d) enable=(%d) duty_rate=(%d) clksrc_div=(%d) clkout_div=(%d)---  \n", __func__, i,
				rpc->channels[i].enabled,
				rpc->channels[i].duty_rate,
				rpc->channels[i].clksrc_div,
				rpc->channels[i].clkout_div);
		pr_info("%s - default output frequency = %dHz ---  \n",
				__func__, rpc->channels[i].out_freq);
	}

	chip->ops = &rtd1295_pwm_ops;

	ret = devm_pwmchip_add(&pdev->dev, chip);
	if (ret < 0)
		return dev_err_probe(&pdev->dev, ret, "pwmchip_add() failed\n");

	return 0;
}


static const struct of_device_id rtd1295_pwm_of_match[] = {
	{ .compatible = "Realtek,rtd1295-pwm"  },
	{ /* sentinel */ },
};
MODULE_DEVICE_TABLE(of, rtd1295_pwm_of_match);

static struct platform_driver rtd1295_pwm_driver = {
	.driver	= {
		.name = "rtd1295-pwm",
		.of_match_table = rtd1295_pwm_of_match,
	},
	.probe	= rtd1295_pwm_probe,
};
module_platform_driver(rtd1295_pwm_driver);


MODULE_AUTHOR("Celliwig <celliwig@nym.hush.com>");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("RTK1295 PWM controller Driver");
