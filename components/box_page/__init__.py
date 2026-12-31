"""The box's own page at /status, the same for every kind of box, on the web_server's port and login."""

import gzip
from pathlib import Path

from esphome import automation
import esphome.codegen as cg
from esphome.components import litterbox, web_server_base
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_RAW_DATA_ID

DEPENDENCIES = ["esp32", "web_server"]

CONF_ON_AWAKE = "on_awake"
CONF_LITTERBOX_ID = "litterbox_id"
CONF_TITLE = "title"

box_page_ns = cg.esphome_ns.namespace("box_page")
BoxPage = box_page_ns.class_("BoxPage", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(BoxPage),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
        cv.GenerateID(CONF_RAW_DATA_ID): cv.declare_id(cg.uint8),
        cv.GenerateID(CONF_LITTERBOX_ID): cv.use_id(litterbox.Litterbox),
        cv.Required(CONF_TITLE): cv.string_strict,
        # Stay awake was pressed: only for a box that sleeps.
        cv.Optional(CONF_ON_AWAKE): automation.validate_automation({}),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    var = cg.new_Pvariable(config[CONF_ID], base)
    await cg.register_component(var, config)
    cg.add(var.set_litterbox(await cg.get_variable(config[CONF_LITTERBOX_ID])))
    cg.add(var.set_title(config[CONF_TITLE]))
    page = gzip.compress((Path(__file__).parent / "status.html").read_bytes(), 9, mtime=0)
    cg.add(var.set_page(cg.progmem_array(config[CONF_RAW_DATA_ID], list(page)), len(page)))
    if CONF_ON_AWAKE in config:
        cg.add(var.set_sleeps(True))
    for conf in config.get(CONF_ON_AWAKE, []):
        await automation.build_automation(var.get_awake_trigger(), [], conf)
