from esphome import automation, pins
import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import (
    CONF_CLK_PIN,
    CONF_ID,
    ENTITY_CATEGORY_DIAGNOSTIC,
    ICON_SCALE,
    STATE_CLASS_MEASUREMENT,
)

DEPENDENCIES = ["esp32"]

quad_hx711_ns = cg.esphome_ns.namespace("quad_hx711")
QuadHX711Sensor = quad_hx711_ns.class_(
    "QuadHX711Sensor", sensor.Sensor, cg.PollingComponent
)

CONF_DOUT_PINS = "dout_pins"
CONF_TRIMS = "trims"
CONF_ON_SNAPSHOT = "on_snapshot"
CHANNELS = [f"cell_{i}" for i in range(1, 5)]

CONFIG_SCHEMA = (
    sensor.sensor_schema(
        QuadHX711Sensor,
        icon=ICON_SCALE,
        accuracy_decimals=0,
        state_class=STATE_CLASS_MEASUREMENT,
    )
    .extend(
        {
            cv.Required(CONF_CLK_PIN): pins.internal_gpio_output_pin_number,
            cv.Required(CONF_DOUT_PINS): cv.All(
                cv.ensure_list(pins.internal_gpio_input_pin_number),
                cv.Length(min=4, max=4),
            ),
            cv.Optional(CONF_TRIMS, default=[1.0, 1.0, 1.0, 1.0]): cv.All(
                cv.ensure_list(cv.float_), cv.Length(min=4, max=4)
            ),
            **{
                cv.Optional(ch): sensor.sensor_schema(
                    icon=ICON_SCALE,
                    accuracy_decimals=0,
                    state_class=STATE_CLASS_MEASUREMENT,
                    entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
                )
                for ch in CHANNELS
            },
            cv.Optional(CONF_ON_SNAPSHOT): automation.validate_automation({}),
        }
    )
    .extend(cv.polling_component_schema("100ms"))
)


async def to_code(config):
    var = await sensor.new_sensor(config)
    await cg.register_component(var, config)
    cg.add(var.set_sck_pin(config[CONF_CLK_PIN]))
    for i, pin in enumerate(config[CONF_DOUT_PINS]):
        cg.add(var.set_dout_pin(i, pin))
    for i, trim in enumerate(config[CONF_TRIMS]):
        cg.add(var.set_trim(i, trim))
    for i, ch in enumerate(CHANNELS):
        if ch in config:
            s = await sensor.new_sensor(config[ch])
            cg.add(var.set_channel_sensor(i, s))
    if CONF_ON_SNAPSHOT in config:
        for conf in config[CONF_ON_SNAPSHOT]:
            await automation.build_automation(
                var.get_snapshot_trigger(), [(cg.std_string, "x")], conf
            )
