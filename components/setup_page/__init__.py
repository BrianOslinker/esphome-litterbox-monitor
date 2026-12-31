"""The page at /setup that calibrates the scale and takes the first weights, on the web_server's
port and login (setup_page.h). It reads and sets the litterbox component itself."""

import gzip

from esphome import automation
import esphome.codegen as cg
from esphome.components import litterbox, scale_source, web_server_base
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_RAW_DATA_ID
import esphome.final_validate as fv

from .pack import page_source

DEPENDENCIES = ["esp32", "web_server"]

CONF_LITTERBOX_ID = "litterbox_id"
CONF_SCALE_SOURCE_ID = "scale_source_id"
CONF_WEIGHTS = "weights"
# Someone uses the page, at most every 30 s: a box that sleeps stays awake.
CONF_ON_TOUCH = "on_touch"

setup_page_ns = cg.esphome_ns.namespace("setup_page")
SetupPage = setup_page_ns.class_("SetupPage", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SetupPage),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
        cv.GenerateID(CONF_RAW_DATA_ID): cv.declare_id(cg.uint8),
        cv.GenerateID(CONF_LITTERBOX_ID): cv.use_id(litterbox.Litterbox),
        cv.GenerateID(CONF_SCALE_SOURCE_ID): cv.use_id(scale_source.ScaleSource),
        cv.Optional(CONF_WEIGHTS, default=True): cv.boolean,
        cv.Optional(CONF_ON_TOUCH): automation.validate_automation({}),
    }
).extend(cv.COMPONENT_SCHEMA)


def _need_auth(config):
    if "auth" not in fv.full_config.get().get("web_server", {}):
        raise cv.Invalid("setup_page needs web_server: auth")
    return config


FINAL_VALIDATE_SCHEMA = _need_auth


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    var = cg.new_Pvariable(config[CONF_ID], base)
    await cg.register_component(var, config)
    cg.add(var.set_litterbox(await cg.get_variable(config[CONF_LITTERBOX_ID])))
    cg.add(var.set_scale(await cg.get_variable(config[CONF_SCALE_SOURCE_ID])))
    cg.add(var.set_weights(config[CONF_WEIGHTS]))
    page = gzip.compress(page_source(config[CONF_WEIGHTS]), 9, mtime=0)
    cg.add(var.set_page(cg.progmem_array(config[CONF_RAW_DATA_ID], list(page)), len(page)))
    for conf in config.get(CONF_ON_TOUCH, []):
        await automation.build_automation(var.get_touch_trigger(), [], conf)
