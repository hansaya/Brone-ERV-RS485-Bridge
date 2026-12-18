import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor
from esphome.const import DEVICE_CLASS_CONNECTIVITY, ENTITY_CATEGORY_DIAGNOSTIC

from . import CONF_BROAN_BRIDGE_ID, BroanBridge

DEPENDENCIES = ["broan_bridge"]

CONF_PANEL_CONNECTED = "panel_connected"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_BROAN_BRIDGE_ID): cv.use_id(BroanBridge),
        cv.Optional(CONF_PANEL_CONNECTED): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_CONNECTIVITY,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
    }
)


async def to_code(config):
    bridge = await cg.get_variable(config[CONF_BROAN_BRIDGE_ID])
    if CONF_PANEL_CONNECTED in config:
        sens = await binary_sensor.new_binary_sensor(config[CONF_PANEL_CONNECTED])
        cg.add(bridge.set_panel_connected_binary_sensor(sens))
