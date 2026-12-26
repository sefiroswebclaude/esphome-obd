import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC

from . import CONF_ELM327_BT_ID, Elm327Bt

CONF_STATUS = "status"
CONF_PROTOCOL = "protocol"
CONF_TROUBLE_CODES = "trouble_codes"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ELM327_BT_ID): cv.use_id(Elm327Bt),
        cv.Optional(CONF_STATUS): text_sensor.text_sensor_schema(
            icon="mdi:bluetooth", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
        ),
        cv.Optional(CONF_PROTOCOL): text_sensor.text_sensor_schema(
            icon="mdi:car-cog", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
        ),
        cv.Optional(CONF_TROUBLE_CODES): text_sensor.text_sensor_schema(
            icon="mdi:engine-outline"
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ELM327_BT_ID])
    for key in (CONF_STATUS, CONF_PROTOCOL, CONF_TROUBLE_CODES):
        if key in config:
            sens = await text_sensor.new_text_sensor(config[key])
            cg.add(getattr(parent, f"set_{key}_sensor")(sens))
