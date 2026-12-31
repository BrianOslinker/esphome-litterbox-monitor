"""Averages a scale's raw counts, for calibration (scale_source.h)."""

import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_SENSOR

DEPENDENCIES = ["sensor"]

scale_source_ns = cg.esphome_ns.namespace("scale_source")
ScaleSource = scale_source_ns.class_("ScaleSource")
SensorScale = scale_source_ns.class_("SensorScale", cg.Component, ScaleSource)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SensorScale),
        # Publishes raw counts, as hx711 does.
        cv.Required(CONF_SENSOR): cv.use_id(sensor.Sensor),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_sensor(await cg.get_variable(config[CONF_SENSOR])))
