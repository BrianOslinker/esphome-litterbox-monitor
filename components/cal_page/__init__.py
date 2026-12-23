"""The /status page and the guided four-cell calibration at /calibrate, on the web_server's port and login."""

import gzip
from pathlib import Path

from esphome import automation
import esphome.codegen as cg
from esphome.components import sensor, web_server_base
from esphome.components.quad_hx711.sensor import QuadHX711Sensor
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_RAW_DATA_ID

DEPENDENCIES = ["esp32", "web_server"]

CONF_SCALE_ID = "scale_id"
CONF_WEIGHT_ID = "weight_id"
CONF_ON_ACTIVE = "on_active"
CONF_ON_APPLY = "on_apply"
CONF_ON_AWAKE = "on_awake"
CONF_STATUS_DATA_ID = "status_data_id"

cal_page_ns = cg.esphome_ns.namespace("cal_page")
CalPage = cal_page_ns.class_("CalPage", cg.Component)
Calibration = cal_page_ns.struct("Calibration")

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(CalPage),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
        cv.GenerateID(CONF_RAW_DATA_ID): cv.declare_id(cg.uint8),
        cv.GenerateID(CONF_STATUS_DATA_ID): cv.declare_id(cg.uint8),
        cv.Required(CONF_SCALE_ID): cv.use_id(QuadHX711Sensor),
        # Calibrated, untared weight in kg: what the page's last step shows.
        cv.Required(CONF_WEIGHT_ID): cv.use_id(sensor.Sensor),
        # Someone has the page open (at most every 30 s): stay awake.
        cv.Optional(CONF_ON_ACTIVE): automation.validate_automation({}),
        # Stay awake was pressed on /status.
        cv.Required(CONF_ON_AWAKE): automation.validate_automation({}),
        # Save was pressed: x.trim[4], x.coef (counts/kg), x.tare (counts). Call
        # saved() at the end, once it is all in flash.
        cv.Required(CONF_ON_APPLY): automation.validate_automation({}),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    var = cg.new_Pvariable(config[CONF_ID], base)
    await cg.register_component(var, config)
    cg.add(var.set_scale(await cg.get_variable(config[CONF_SCALE_ID])))
    cg.add(var.set_weight(await cg.get_variable(config[CONF_WEIGHT_ID])))
    for file, data_id, setter in (
        ("index.html", CONF_RAW_DATA_ID, var.set_page),
        ("status.html", CONF_STATUS_DATA_ID, var.set_status_page),
    ):
        page = gzip.compress((Path(__file__).parent / file).read_bytes(), 9, mtime=0)
        cg.add(setter(cg.progmem_array(config[data_id], list(page)), len(page)))
    for conf in config.get(CONF_ON_ACTIVE, []):
        await automation.build_automation(var.get_active_trigger(), [], conf)
    for conf in config[CONF_ON_AWAKE]:
        await automation.build_automation(var.get_awake_trigger(), [], conf)
    for conf in config[CONF_ON_APPLY]:
        await automation.build_automation(var.get_apply_trigger(), [(Calibration, "x")], conf)
