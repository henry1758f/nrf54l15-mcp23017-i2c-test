/*
 * Copyright (c) 2026 henry1758f
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(mcp23017_read, LOG_LEVEL_INF);

#define MCP23017_ADDR_BASE 0x20
#define MCP23017_ADDR_COUNT 8
#define MCP23017_REG_IODIRA 0x00
#define MCP23017_REG_IODIRB 0x01
#define MCP23017_REG_IOCON 0x0a
#define MCP23017_REG_OLATA 0x14
#define MCP23017_REG_OLATB 0x15
#define SCAN_INTERVAL_MS 1
#define BUTTON_DEBOUNCE_MS 200

#define MCP23017_PORT_A 0
#define MCP23017_PORT_B 1

/* Latency test configuration. */
#define LATENCY_ADDR_MASK 0xff
#define LATENCY_MEASURE_ADDR 0x20
#define LATENCY_MEASURE_PORT MCP23017_PORT_A
#define LATENCY_OUTPUT_MASK BIT(0)
#define LATENCY_CYCLE_INTERVAL_MS 10
#define LATENCY_IRQ_TIMEOUT_US 10000
#define LATENCY_SETTLE_LOW_US 100

#define I2C_NODE DT_NODELABEL(i2c21)
#define BUTTON0_NODE DT_ALIAS(sw0)
#define BUTTON1_NODE DT_ALIAS(sw1)
#define LATENCY_INT_NODE DT_ALIAS(latency_int)

#if LATENCY_MEASURE_PORT == MCP23017_PORT_A
#define LATENCY_MEASURE_PORT_NAME "A"
#elif LATENCY_MEASURE_PORT == MCP23017_PORT_B
#define LATENCY_MEASURE_PORT_NAME "B"
#else
#error "LATENCY_MEASURE_PORT must be MCP23017_PORT_A or MCP23017_PORT_B"
#endif

static const struct device *const i2c_dev = DEVICE_DT_GET(I2C_NODE);
static const struct gpio_dt_spec button0 = GPIO_DT_SPEC_GET(BUTTON0_NODE, gpios);
static const struct gpio_dt_spec button1 = GPIO_DT_SPEC_GET(BUTTON1_NODE, gpios);
static const struct gpio_dt_spec latency_int = GPIO_DT_SPEC_GET(LATENCY_INT_NODE, gpios);
static struct gpio_callback button0_cb;
static struct gpio_callback button1_cb;
static struct gpio_callback latency_int_cb;
static atomic_t button0_event;
static atomic_t button1_event;
static atomic_t latency_irq_waiting;
static atomic_t latency_irq_ready;
static int64_t last_button0_time;
static int64_t last_button1_time;
static uint8_t latency_olata[MCP23017_ADDR_COUNT];
static uint8_t latency_olatb[MCP23017_ADDR_COUNT];
static volatile uint32_t latency_start_cycle;
static volatile uint32_t latency_end_cycle;

static int mcp23017_read_reg(uint8_t addr, uint8_t reg, uint8_t *value)
{
	return i2c_write_read(i2c_dev, addr, &reg, sizeof(reg), value, sizeof(*value));
}

static int mcp23017_write_reg(uint8_t addr, uint8_t reg, uint8_t value)
{
	uint8_t buf[] = { reg, value };

	return i2c_write(i2c_dev, buf, sizeof(buf), addr);
}

static int mcp23017_update_reg(uint8_t addr, uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t reg_value;
	int ret;

	ret = mcp23017_read_reg(addr, reg, &reg_value);
	if (ret < 0) {
		return ret;
	}

	reg_value = (reg_value & ~mask) | (value & mask);

	return mcp23017_write_reg(addr, reg, reg_value);
}

static uint8_t scan_mcp23017_devices(void)
{
	uint8_t online_count = 0;

	LOG_INF("Scanning MCP23017 address range 0x%02x-0x%02x on %s",
		MCP23017_ADDR_BASE,
		MCP23017_ADDR_BASE + MCP23017_ADDR_COUNT - 1,
		i2c_dev->name);

	for (uint8_t addr = MCP23017_ADDR_BASE;
	     addr < MCP23017_ADDR_BASE + MCP23017_ADDR_COUNT;
	     addr++) {
		uint8_t iodira;
		uint8_t iodirb;
		uint8_t iocon;
		int ret;

		ret = mcp23017_read_reg(addr, MCP23017_REG_IODIRA, &iodira);
		if (ret < 0) {
			LOG_INF("0x%02x: not found (%d)", addr, ret);
			continue;
		}

		ret = mcp23017_read_reg(addr, MCP23017_REG_IODIRB, &iodirb);
		if (ret < 0) {
			LOG_WRN("0x%02x: responded, but failed to read IODIRB: %d", addr, ret);
			continue;
		}

		ret = mcp23017_read_reg(addr, MCP23017_REG_IOCON, &iocon);
		if (ret < 0) {
			LOG_WRN("0x%02x: responded, but failed to read IOCON: %d", addr, ret);
			continue;
		}

		online_count++;
		LOG_INF("0x%02x: online, IODIRA=0x%02x IODIRB=0x%02x IOCON=0x%02x",
			addr, iodira, iodirb, iocon);
	}

	LOG_INF("Scan complete: %u MCP23017 device(s) online", online_count);

	return online_count;
}

static bool latency_addr_enabled(uint8_t addr)
{
	uint8_t addr_index = addr - MCP23017_ADDR_BASE;

	return addr_index < MCP23017_ADDR_COUNT && (LATENCY_ADDR_MASK & BIT(addr_index)) != 0;
}

static uint8_t latency_addr_index(uint8_t addr)
{
	return addr - MCP23017_ADDR_BASE;
}

static void latency_arm_irq(void)
{
	atomic_set(&latency_irq_ready, 0);
	atomic_set(&latency_irq_waiting, 1);
	latency_start_cycle = k_cycle_get_32();
}

static void latency_disarm_irq(void)
{
	atomic_set(&latency_irq_waiting, 0);
}

static void latency_report_result(uint8_t addr)
{
	uint32_t delta_cycles;
	uint64_t delta_ns;
	uint32_t waited_us = 0;

	while (!atomic_get(&latency_irq_ready) && waited_us < LATENCY_IRQ_TIMEOUT_US) {
		k_busy_wait(10);
		waited_us += 10;
	}

	if (!atomic_get(&latency_irq_ready)) {
		latency_disarm_irq();
		LOG_WRN("Latency 0x%02x %s0: timeout after %u us",
			addr, LATENCY_MEASURE_PORT_NAME, LATENCY_IRQ_TIMEOUT_US);
		return;
	}

	delta_cycles = latency_end_cycle - latency_start_cycle;
	delta_ns = k_cyc_to_ns_floor64(delta_cycles);

	LOG_INF("Latency 0x%02x %s0: %llu ns (%u cycles)",
		addr, LATENCY_MEASURE_PORT_NAME, delta_ns, delta_cycles);
}

static int mcp23017_prepare_latency_outputs(uint8_t addr)
{
	uint8_t addr_index = latency_addr_index(addr);
	int ret;

	ret = mcp23017_update_reg(addr, MCP23017_REG_IODIRA, LATENCY_OUTPUT_MASK, 0);
	if (ret < 0) {
		return ret;
	}

	ret = mcp23017_update_reg(addr, MCP23017_REG_IODIRB, LATENCY_OUTPUT_MASK, 0);
	if (ret < 0) {
		return ret;
	}

	ret = mcp23017_read_reg(addr, MCP23017_REG_OLATA, &latency_olata[addr_index]);
	if (ret < 0) {
		return ret;
	}

	latency_olata[addr_index] &= ~LATENCY_OUTPUT_MASK;
	ret = mcp23017_write_reg(addr, MCP23017_REG_OLATA, latency_olata[addr_index]);
	if (ret < 0) {
		return ret;
	}

	ret = mcp23017_read_reg(addr, MCP23017_REG_OLATB, &latency_olatb[addr_index]);
	if (ret < 0) {
		return ret;
	}

	latency_olatb[addr_index] &= ~LATENCY_OUTPUT_MASK;
	return mcp23017_write_reg(addr, MCP23017_REG_OLATB, latency_olatb[addr_index]);
}

static int mcp23017_set_latency_outputs(uint8_t addr, bool high)
{
	uint8_t value = high ? LATENCY_OUTPUT_MASK : 0;
	uint8_t addr_index = latency_addr_index(addr);
	bool measure_this_addr = addr == LATENCY_MEASURE_ADDR;
	int ret;

	latency_olata[addr_index] = (latency_olata[addr_index] & ~LATENCY_OUTPUT_MASK) | value;
	latency_olatb[addr_index] = (latency_olatb[addr_index] & ~LATENCY_OUTPUT_MASK) | value;

	if (measure_this_addr && high && LATENCY_MEASURE_PORT == MCP23017_PORT_A) {
		latency_arm_irq();
	}

	ret = mcp23017_write_reg(addr, MCP23017_REG_OLATA, latency_olata[addr_index]);
	if (ret < 0) {
		if (measure_this_addr && high && LATENCY_MEASURE_PORT == MCP23017_PORT_A) {
			latency_disarm_irq();
		}
		return ret;
	}

	if (measure_this_addr && high && LATENCY_MEASURE_PORT == MCP23017_PORT_A) {
		latency_report_result(addr);
	}

	if (measure_this_addr && high && LATENCY_MEASURE_PORT == MCP23017_PORT_B) {
		latency_arm_irq();
	}

	ret = mcp23017_write_reg(addr, MCP23017_REG_OLATB, latency_olatb[addr_index]);
	if (ret < 0) {
		if (measure_this_addr && high && LATENCY_MEASURE_PORT == MCP23017_PORT_B) {
			latency_disarm_irq();
		}
		return ret;
	}

	if (measure_this_addr && high && LATENCY_MEASURE_PORT == MCP23017_PORT_B) {
		latency_report_result(addr);
	}

	return 0;
}

static void latency_prepare_all_devices(void)
{
	for (uint8_t addr = MCP23017_ADDR_BASE;
	     addr < MCP23017_ADDR_BASE + MCP23017_ADDR_COUNT;
	     addr++) {
		int ret;

		if (!latency_addr_enabled(addr)) {
			continue;
		}

		ret = mcp23017_prepare_latency_outputs(addr);
		if (ret < 0) {
			LOG_WRN("Latency prepare failed for 0x%02x: %d", addr, ret);
		}
	}
}

static void latency_run_cycle(void)
{
	for (uint8_t addr = MCP23017_ADDR_BASE;
	     addr < MCP23017_ADDR_BASE + MCP23017_ADDR_COUNT;
	     addr++) {
		int ret;

		if (!latency_addr_enabled(addr)) {
			continue;
		}

		ret = mcp23017_set_latency_outputs(addr, false);
		if (ret < 0) {
			LOG_WRN("Latency low command failed for 0x%02x: %d", addr, ret);
		}
	}

	k_busy_wait(LATENCY_SETTLE_LOW_US);

	for (uint8_t addr = MCP23017_ADDR_BASE;
	     addr < MCP23017_ADDR_BASE + MCP23017_ADDR_COUNT;
	     addr++) {
		int ret;

		if (!latency_addr_enabled(addr)) {
			continue;
		}

		ret = mcp23017_set_latency_outputs(addr, true);
		if (ret < 0) {
			LOG_WRN("Latency high command failed for 0x%02x: %d", addr, ret);
		}
	}
}

static void button0_pressed(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	int64_t now = k_uptime_get();

	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	if (now - last_button0_time < BUTTON_DEBOUNCE_MS) {
		return;
	}

	last_button0_time = now;
	atomic_set(&button0_event, 1);
}

static void button1_pressed(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	int64_t now = k_uptime_get();

	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	if (now - last_button1_time < BUTTON_DEBOUNCE_MS) {
		return;
	}

	last_button1_time = now;
	atomic_set(&button1_event, 1);
}

static void latency_int_triggered(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	if (atomic_cas(&latency_irq_waiting, 1, 0)) {
		latency_end_cycle = k_cycle_get_32();
		atomic_set(&latency_irq_ready, 1);
	}
}

static int configure_button(const struct gpio_dt_spec *button,
			    struct gpio_callback *callback,
			    gpio_callback_handler_t handler,
			    const char *name)
{
	int ret;

	if (!gpio_is_ready_dt(button)) {
		LOG_ERR("%s GPIO device is not ready", name);
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(button, GPIO_INPUT);
	if (ret < 0) {
		LOG_ERR("Failed to configure %s: %d", name, ret);
		return ret;
	}

	ret = gpio_pin_interrupt_configure_dt(button, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to configure %s interrupt: %d", name, ret);
		return ret;
	}

	gpio_init_callback(callback, handler, BIT(button->pin));
	ret = gpio_add_callback(button->port, callback);
	if (ret < 0) {
		LOG_ERR("Failed to add %s callback: %d", name, ret);
		return ret;
	}

	return 0;
}

int main(void)
{
	bool continuous_scan = false;
	bool latency_mode = false;
	int ret;

	if (!device_is_ready(i2c_dev)) {
		LOG_ERR("I2C bus %s is not ready", i2c_dev->name);
		return 0;
	}

	ret = configure_button(&button0, &button0_cb, button0_pressed, "BUTTON0");
	if (ret < 0) {
		return 0;
	}

	ret = configure_button(&button1, &button1_cb, button1_pressed, "BUTTON1");
	if (ret < 0) {
		return 0;
	}

	if (!gpio_is_ready_dt(&latency_int)) {
		LOG_ERR("Latency interrupt GPIO device is not ready");
		return 0;
	}

	ret = gpio_pin_configure_dt(&latency_int, GPIO_INPUT);
	if (ret < 0) {
		LOG_ERR("Failed to configure latency interrupt input: %d", ret);
		return 0;
	}

	ret = gpio_pin_interrupt_configure_dt(&latency_int, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to configure latency interrupt: %d", ret);
		return 0;
	}

	gpio_init_callback(&latency_int_cb, latency_int_triggered, BIT(latency_int.pin));
	ret = gpio_add_callback(latency_int.port, &latency_int_cb);
	if (ret < 0) {
		LOG_ERR("Failed to add latency interrupt callback: %d", ret);
		return 0;
	}

	LOG_INF("BUTTON0 toggles scan, BUTTON1 toggles latency test");
	LOG_INF("Latency target: addr 0x%02x %s0, address mask 0x%02x",
		LATENCY_MEASURE_ADDR, LATENCY_MEASURE_PORT_NAME, LATENCY_ADDR_MASK);
	scan_mcp23017_devices();

	while (true) {
		if (atomic_cas(&button0_event, 1, 0)) {
			continuous_scan = !continuous_scan;
			if (continuous_scan) {
				latency_mode = false;
			}
			LOG_INF("Continuous scan %s", continuous_scan ? "started" : "stopped");
		}

		if (atomic_cas(&button1_event, 1, 0)) {
			latency_mode = !latency_mode;
			if (latency_mode) {
				continuous_scan = false;
				latency_prepare_all_devices();
			}
			LOG_INF("Latency test %s", latency_mode ? "started" : "stopped");
		}

		if (latency_mode) {
			latency_run_cycle();
			k_msleep(LATENCY_CYCLE_INTERVAL_MS);
		} else if (continuous_scan) {
			scan_mcp23017_devices();
			k_msleep(SCAN_INTERVAL_MS);
		} else {
			k_msleep(50);
		}
	}

	return 0;
}
