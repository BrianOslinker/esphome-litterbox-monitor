"""The page at /setup that calibrates the scale and takes the first weights, on the web_server's
port and login (setup_page.h). The YAML says what the box knows (`facts`) and does (`on_...`)."""

import gzip

from esphome import automation
import esphome.codegen as cg
from esphome.components import scale_source, web_server_base
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_RAW_DATA_ID
import esphome.final_validate as fv

from .pack import page_source

DEPENDENCIES = ["esp32", "web_server"]

CONF_SCALE_ID = "scale_id"
CONF_WEIGHTS = "weights"
CONF_FACTS = "facts"

setup_page_ns = cg.esphome_ns.namespace("setup_page")
SetupPage = setup_page_ns.class_("SetupPage", cg.Component)
Facts = setup_page_ns.struct("Facts")

# Name, the trigger's arguments, and whether only the weights part has it.
TRIGGERS = {
    "on_start": ("get_start_trigger", [], False),
    "on_finish": ("get_finish_trigger", [(cg.bool_, "sure")], False),
    "on_save": ("get_save_trigger", [(cg.float_, "zero"), (cg.float_, "per_kg")], False),
    "on_box": ("get_box_trigger", [(cg.float_, "grams"), (cg.bool_, "measured")], True),
    "on_lid": ("get_lid_trigger", [(cg.float_, "grams")], True),
    "on_cat": ("get_cat_trigger", [(cg.int_, "slot"), (cg.float_, "kg")], True),
    # Someone uses the page, at most every 30 s: a box that sleeps stays awake.
    "on_touch": ("get_touch_trigger", [], False),
}


def _need_weight_triggers(config):
    for name, (_, _, weights_only) in TRIGGERS.items():
        if weights_only and config[CONF_WEIGHTS] and name not in config:
            raise cv.Invalid(f"setup_page needs {name}, or weights: false")
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(SetupPage),
            cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
            cv.GenerateID(CONF_RAW_DATA_ID): cv.declare_id(cg.uint8),
            cv.Required(CONF_SCALE_ID): cv.use_id(scale_source.ScaleSource),
            cv.Optional(CONF_WEIGHTS, default=True): cv.boolean,
            cv.Required(CONF_FACTS): cv.lambda_,
            cv.Required("on_start"): automation.validate_automation({}),
            cv.Required("on_finish"): automation.validate_automation({}),
            cv.Required("on_save"): automation.validate_automation({}),
            cv.Optional("on_box"): automation.validate_automation({}),
            cv.Optional("on_lid"): automation.validate_automation({}),
            cv.Optional("on_cat"): automation.validate_automation({}),
            cv.Optional("on_touch"): automation.validate_automation({}),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _need_weight_triggers,
)


def _need_auth(config):
    if "auth" not in fv.full_config.get().get("web_server", {}):
        raise cv.Invalid("setup_page needs web_server: auth")
    return config


FINAL_VALIDATE_SCHEMA = _need_auth


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    var = cg.new_Pvariable(config[CONF_ID], base)
    await cg.register_component(var, config)
    cg.add(var.set_scale(await cg.get_variable(config[CONF_SCALE_ID])))
    cg.add(var.set_weights(config[CONF_WEIGHTS]))
    facts = await cg.process_lambda(config[CONF_FACTS], [(Facts.operator("ref"), "x")], return_type=cg.void)
    cg.add(var.set_facts(facts))
    page = gzip.compress(page_source(config[CONF_WEIGHTS]), 9, mtime=0)
    cg.add(var.set_page(cg.progmem_array(config[CONF_RAW_DATA_ID], list(page)), len(page)))
    for name, (getter, args, _) in TRIGGERS.items():
        for conf in config.get(name, []):
            await automation.build_automation(getattr(var, getter)(), args, conf)
