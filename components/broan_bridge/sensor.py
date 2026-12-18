import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import sensor
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC, STATE_CLASS_TOTAL_INCREASING

from . import CONF_BROAN_BRIDGE_ID, BroanBridge

DEPENDENCIES = ["broan_bridge"]

SENSORS = {
    "erv_frames": "set_erv_frames_sensor",
    "panel_frames": "set_panel_frames_sensor",
    "controller_frames": "set_controller_frames_sensor",
    "errors": "set_errors_sensor",
    "erv_errors": "set_erv_errors_sensor",
    "panel_errors": "set_panel_errors_sensor",
}

_counter = sensor.sensor_schema(
    accuracy_decimals=0,
    state_class=STATE_CLASS_TOTAL_INCREASING,
    entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
)

CONFIG_SCHEMA = cv.Schema(
    {cv.GenerateID(CONF_BROAN_BRIDGE_ID): cv.use_id(BroanBridge)}
    | {cv.Optional(key): _counter for key in SENSORS}
)


async def to_code(config):
    bridge = await cg.get_variable(config[CONF_BROAN_BRIDGE_ID])
    for key, setter in SENSORS.items():
        if key in config:
            sens = await sensor.new_sensor(config[key])
            cg.add(getattr(bridge, setter)(sens))
