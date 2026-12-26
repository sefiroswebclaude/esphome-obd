"""Lector OBD-II para ESPHome a través de un ELM327 de Bluetooth clásico (SPP).

Solo ESP32 original: los S3, C3, C6... no tienen Bluetooth clásico.
"""

from esphome import pins
import esphome.codegen as cg
from esphome.components.esp32 import (
    add_idf_sdkconfig_option,
    const,
    include_builtin_idf_component,
    only_on_variant,
    request_bluetooth,
    request_software_coexistence,
)
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_MAC_ADDRESS, CONF_NAME

CODEOWNERS = ["@sefiroswebclaude"]
DEPENDENCIES = ["esp32", "wifi"]
CONFLICTS_WITH = ["esp32_ble"]

CONF_ELM327_BT_ID = "elm327_bt_id"
CONF_LED_PIN = "led_pin"
CONF_PIN_CODE = "pin_code"

elm327_bt_ns = cg.esphome_ns.namespace("elm327_bt")
Elm327Bt = elm327_bt_ns.class_("Elm327Bt", cg.PollingComponent)


def _pin_code(value):
    value = cv.string_strict(value)
    if not 1 <= len(value) <= 16:
        raise cv.Invalid("El PIN debe tener entre 1 y 16 caracteres")
    return value


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(Elm327Bt),
            # Texto que debe contener el nombre Bluetooth del lector.
            cv.Optional(CONF_NAME, default="OBD"): cv.string_strict,
            # Si se indica, no se busca: se conecta directamente.
            cv.Optional(CONF_MAC_ADDRESS): cv.mac_address,
            cv.Optional(CONF_PIN_CODE, default="1234"): _pin_code,
            # Lento: buscando. Rápido: leyendo el coche. Fijo: informe guardado.
            cv.Optional(CONF_LED_PIN): pins.internal_gpio_output_pin_number,
        }
    ).extend(cv.polling_component_schema("10s")),
    only_on_variant(
        supported=[const.VARIANT_ESP32], msg_prefix="El Bluetooth clásico"
    ),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_name_filter(config[CONF_NAME]))
    cg.add(var.set_pin_code(config[CONF_PIN_CODE]))
    if CONF_LED_PIN in config:
        cg.add(var.set_led_pin(config[CONF_LED_PIN]))
    if CONF_MAC_ADDRESS in config:
        cg.add(var.set_mac(config[CONF_MAC_ADDRESS].as_hex))

    request_bluetooth()
    request_software_coexistence()
    include_builtin_idf_component("esp_driver_gpio")
    for name, value in {
        "CONFIG_BT_BLUEDROID_ENABLED": True,
        "CONFIG_BT_CLASSIC_ENABLED": True,
        "CONFIG_BT_SPP_ENABLED": True,
        "CONFIG_BT_BLE_ENABLED": False,
        "CONFIG_BTDM_CTRL_MODE_BLE_ONLY": False,
        "CONFIG_BTDM_CTRL_MODE_BR_EDR_ONLY": True,
        "CONFIG_BTDM_CTRL_MODE_BTDM": False,
    }.items():
        add_idf_sdkconfig_option(name, value)
