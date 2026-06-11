/* Remappr Firmware — keyboard_node entry point (M0 skeleton). */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_radio_coprocessor, LOG_LEVEL_INF);

int main(void)
{
	LOG_INF("Remappr radio_coprocessor boot");
	return 0;
}
