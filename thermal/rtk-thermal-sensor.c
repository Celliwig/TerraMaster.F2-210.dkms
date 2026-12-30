// SPDX-License-Identifier: GPL-2.0+
/*
 * Realtek RTK129x SoC Thermal Sensor Driver
 *
 * Copyright 2026 Celliwig <celliwig@nym.hush.com>
 *
 */


#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/delay.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/thermal.h>
#include "thermal_core.h"

#define NUM_SENSORS			2
/* Thermal sensor offsets */
#define RTK_THERM_REG_CTRL0		0x00
#define RTK_THERM_REG_CTRL1		0x04
#define RTK_THERM_REG_CTRL2		0x08
#define RTK_THERM_REG_CTRL3		0x0C
#define RTK_THERM_REG_CTRL4		0x10
#define RTK_THERM_REG_CTRL5		0x14
#define RTK_THERM_REG_STATUS1		0x18
#define RTK_THERM_REG_STATUS2		0x1C

/* Sensor channel structure */
struct thermal_sensor_channel {
	void __iomem	*base;
	int		id;
};

/* Modules private data */
struct rtk_thermal_sensor_priv {
	struct thermal_sensor_channel	sensors[NUM_SENSORS];
};


// Hardware functions
////////////////////////////////////////////////////////////////////////////////
static inline int __sign_ext(int sign_bit, unsigned int val)
{
	/* FixMe: This looks wrong, ORing with 'val' without stripping unused/sign bits */
        return (0 - (BIT(sign_bit) & val)) | val;
}

/* Check sensor status */
static inline int __rtd129x_sensor_check_status(struct thermal_sensor_channel *tsc)
{
        unsigned int val = readl(tsc->base + RTK_THERM_REG_STATUS2);
        return ((val == 0) || (val == 0x3FFFFF));
}

/* Get temperature from sensor */
static inline int __rtd129x_sensor_get_temp(struct thermal_sensor_channel *tsc)
{
        unsigned int val = readl(tsc->base + RTK_THERM_REG_STATUS1);
        return (__sign_ext(18, val) * 1000) / 1024;
}

/* Reset hardware sensor */
static void __rtd129x_sensor_reset(struct thermal_sensor_channel *tsc)
{
	writel(0x01904001, tsc->base + RTK_THERM_REG_CTRL2);
	writel(0x01924001, tsc->base + RTK_THERM_REG_CTRL2);
	usleep_range(25000, 26000);
}


// Thermal functions
////////////////////////////////////////////////////////////////////////////////
static int rtk_sensor_get_temp(struct thermal_zone_device *tz, int *temp)
{
	struct thermal_sensor_channel *tsc = thermal_zone_device_priv(tz);
	int tmp_temp = 0;

        tmp_temp = __rtd129x_sensor_get_temp(tsc);
	if (tmp_temp < -3000 || tmp_temp > 150000 || __rtd129x_sensor_check_status(tsc)) {
		dev_info(&tz->device, "sensor error: temp=%d, status={%08x, %08x}\n",
			tmp_temp, readl(tsc->base + RTK_THERM_REG_STATUS1),
			readl(tsc->base + RTK_THERM_REG_STATUS2));

		__rtd129x_sensor_reset(tsc);
	        tmp_temp = __rtd129x_sensor_get_temp(tsc);
	}
	*temp = tmp_temp;

	return 0;
}

static const struct thermal_zone_device_ops rtk_thermal_sensor_ops = {
	.get_temp = rtk_sensor_get_temp,
};


// Module initialisation
////////////////////////////////////////////////////////////////////////////////
static int rtk_thermal_sensor_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rtk_thermal_sensor_priv *priv;
	struct thermal_zone_device *tz;
	int i;

	/* Allocate storage */
	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv) {
		pr_err("%s: failed to allocate storage!\n", __func__);
		return -ENOMEM;
	}

	/* Add sensors */
	for (i = 0; i < NUM_SENSORS; i++) {
		priv->sensors[i].id = i;

		/* Map MMIO region by index */
		priv->sensors[i].base = devm_platform_ioremap_resource(pdev, i);
		if (IS_ERR(priv->sensors[i].base))
			return dev_err_probe(dev, PTR_ERR(priv->sensors[i].base), "Failed to map MMIO for sensor: %d\n", i);

		/* Initialise sensor */
		__rtd129x_sensor_reset(&priv->sensors[i]);

		/* Bind sensor to the matching thermal-zones entry in DTS */
		tz = devm_thermal_of_zone_register(dev, i, &priv->sensors[i], &rtk_thermal_sensor_ops);
		if (IS_ERR(tz))
			return dev_err_probe(dev, PTR_ERR(tz), "Failed to register thermal zone: %d\n", i);
	}

	return 0;
}

static const struct of_device_id rtk_thermal_sensor_of_match[] = {
	{ .compatible = "realtek,rtd129x-soc-thermal-sensor" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, rtk_thermal_sensor_of_match);

static struct platform_driver rtk_thermal_sensor = {
	.probe	= rtk_thermal_sensor_probe,
	.driver	= {
		.name = "rtk-thermal-sensor",
		.of_match_table = rtk_thermal_sensor_of_match,
	},
};
module_platform_driver(rtk_thermal_sensor);

MODULE_AUTHOR("Celliwig <celliwig@nym.hush.com>");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("RTK129x SoC Thermal Sensor Driver");
