"""Broan / VanEE / Venmar ERV RS485 man-in-the-middle bridge.

The ERV only serves one RS485 client. This component sits between the ERV and its
wall panel on two RS485 ports, forwards their frames, and shares the panel's
client slot with the nspitko `broan` component through a virtual UART.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import uart
from esphome.const import CONF_ID

CODEOWNERS = ["@hansaya"]
DEPENDENCIES = ["uart"]
MULTI_CONF = False

CONF_BROAN_BRIDGE_ID = "broan_bridge_id"
CONF_ERV_UART_ID = "erv_uart_id"
CONF_PANEL_UART_ID = "panel_uart_id"
CONF_CONTROLLER_UART = "controller_uart"
CONF_ERV_ADDRESS = "erv_address"
CONF_PANEL_ADDRESS = "panel_address"
CONF_CONTROLLER_ADDRESS = "controller_address"
CONF_CONTROLLER_EVERY = "controller_every"
CONF_PANEL_TIMEOUT = "panel_timeout"
CONF_CONTROLLER_HOLD_TIMEOUT = "controller_hold_timeout"
CONF_LOG_FRAMES = "log_frames"

broan_bridge_ns = cg.esphome_ns.namespace("broan_bridge")
BroanBridge = broan_bridge_ns.class_("BroanBridge", cg.Component)
VirtualUART = broan_bridge_ns.class_("VirtualUART", uart.UARTComponent)

address = cv.All(cv.hex_int, cv.int_range(min=0, max=0x20))

CONTROLLER_UART_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(VirtualUART),
        # Not used on the wire; here so devices on this UART pass their settings checks.
        cv.Optional("baud_rate", default=38400): cv.positive_int,
        cv.Optional("data_bits", default=8): cv.int_range(min=5, max=8),
        cv.Optional("parity", default="NONE"): cv.one_of("NONE", "EVEN", "ODD", upper=True),
        cv.Optional("stop_bits", default=1): cv.one_of(1, 2, int=True),
    }
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(BroanBridge),
        cv.Required(CONF_ERV_UART_ID): cv.use_id(uart.UARTComponent),
        cv.Required(CONF_PANEL_UART_ID): cv.use_id(uart.UARTComponent),
        cv.Required(CONF_CONTROLLER_UART): CONTROLLER_UART_SCHEMA,
        cv.Optional(CONF_ERV_ADDRESS, default=0x10): address,
        # 0 = learn it from the panel's reply to the ERV's power-up ping.
        cv.Optional(CONF_PANEL_ADDRESS, default=0): address,
        # The address the broan component uses (fixed at 0x12 in that component).
        cv.Optional(CONF_CONTROLLER_ADDRESS, default=0x12): address,
        cv.Optional(CONF_CONTROLLER_EVERY, default=2): cv.int_range(min=1, max=100),
        cv.Optional(CONF_PANEL_TIMEOUT, default="15s"): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_CONTROLLER_HOLD_TIMEOUT, default="1500ms"): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_LOG_FRAMES, default=False): cv.boolean,
    }
).extend(cv.COMPONENT_SCHEMA)


def _check_distinct(config):
    if config[CONF_ERV_UART_ID] == config[CONF_PANEL_UART_ID]:
        raise cv.Invalid("erv_uart_id and panel_uart_id must be two different UARTs")
    return config


FINAL_VALIDATE_SCHEMA = _check_distinct


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    erv = await cg.get_variable(config[CONF_ERV_UART_ID])
    panel = await cg.get_variable(config[CONF_PANEL_UART_ID])
    cg.add(var.set_erv_uart(erv))
    cg.add(var.set_panel_uart(panel))

    vconf = config[CONF_CONTROLLER_UART]
    vuart = cg.new_Pvariable(vconf[CONF_ID])
    cg.add(vuart.set_baud_rate(vconf["baud_rate"]))
    cg.add(vuart.set_data_bits(vconf["data_bits"]))
    cg.add(vuart.set_stop_bits(vconf["stop_bits"]))
    cg.add(var.set_controller_uart(vuart))

    cg.add(var.set_erv_address(config[CONF_ERV_ADDRESS]))
    cg.add(var.set_panel_address(config[CONF_PANEL_ADDRESS]))
    cg.add(var.set_controller_address(config[CONF_CONTROLLER_ADDRESS]))
    cg.add(var.set_controller_every(config[CONF_CONTROLLER_EVERY]))
    cg.add(var.set_panel_timeout(config[CONF_PANEL_TIMEOUT]))
    cg.add(var.set_controller_hold_timeout(config[CONF_CONTROLLER_HOLD_TIMEOUT]))
    cg.add(var.set_log_frames(config[CONF_LOG_FRAMES]))
