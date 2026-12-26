import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import (
    DEVICE_CLASS_DISTANCE,
    DEVICE_CLASS_SPEED,
    DEVICE_CLASS_TEMPERATURE,
    DEVICE_CLASS_VOLTAGE,
    STATE_CLASS_MEASUREMENT,
    UNIT_CELSIUS,
    UNIT_KILOMETER,
    UNIT_KILOMETER_PER_HOUR,
    UNIT_PERCENT,
    UNIT_REVOLUTIONS_PER_MINUTE,
    UNIT_VOLT,
)

from . import CONF_ELM327_BT_ID, Elm327Bt

CONF_BATTERY_VOLTAGE = "battery_voltage"

# nombre: (PID del modo 01, esquema)
PID_SENSORS = {
    "engine_load": (0x04, dict(unit_of_measurement=UNIT_PERCENT, accuracy_decimals=1, icon="mdi:engine")),
    "coolant_temperature": (0x05, dict(unit_of_measurement=UNIT_CELSIUS, accuracy_decimals=0, device_class=DEVICE_CLASS_TEMPERATURE)),
    "manifold_pressure": (0x0B, dict(unit_of_measurement="kPa", accuracy_decimals=0, icon="mdi:gauge")),
    "rpm": (0x0C, dict(unit_of_measurement=UNIT_REVOLUTIONS_PER_MINUTE, accuracy_decimals=0, icon="mdi:engine")),
    "speed": (0x0D, dict(unit_of_measurement=UNIT_KILOMETER_PER_HOUR, accuracy_decimals=0, device_class=DEVICE_CLASS_SPEED)),
    "intake_temperature": (0x0F, dict(unit_of_measurement=UNIT_CELSIUS, accuracy_decimals=0, device_class=DEVICE_CLASS_TEMPERATURE)),
    "mass_air_flow": (0x10, dict(unit_of_measurement="g/s", accuracy_decimals=2, icon="mdi:weather-windy")),
    "fuel_level": (0x2F, dict(unit_of_measurement=UNIT_PERCENT, accuracy_decimals=1, icon="mdi:gas-station")),
    "distance_since_cleared": (0x31, dict(unit_of_measurement=UNIT_KILOMETER, accuracy_decimals=0, device_class=DEVICE_CLASS_DISTANCE)),
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ELM327_BT_ID): cv.use_id(Elm327Bt),
        cv.Optional(CONF_BATTERY_VOLTAGE): sensor.sensor_schema(
            unit_of_measurement=UNIT_VOLT,
            accuracy_decimals=1,
            device_class=DEVICE_CLASS_VOLTAGE,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        **{
            cv.Optional(key): sensor.sensor_schema(
                state_class=STATE_CLASS_MEASUREMENT, **opts
            )
            for key, (_, opts) in PID_SENSORS.items()
        },
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_ELM327_BT_ID])
    if CONF_BATTERY_VOLTAGE in config:
        sens = await sensor.new_sensor(config[CONF_BATTERY_VOLTAGE])
        cg.add(parent.set_voltage_sensor(sens))
    for key, (pid, _) in PID_SENSORS.items():
        if key in config:
            sens = await sensor.new_sensor(config[key])
            cg.add(parent.add_pid_sensor(pid, sens))
