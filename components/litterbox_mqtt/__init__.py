"""The litter box on an MQTT broker: what it says and takes is in docs/MQTT.md.

Home Assistant discovery isn't here yet.
"""

import esphome.codegen as cg
from esphome.components import mqtt, sensor, text_sensor
import esphome.config_validation as cv
from esphome.core import CORE
import esphome.final_validate as fv
from esphome.const import CONF_ID, CONF_KEEPALIVE, CONF_MQTT_ID, CONF_TOPIC

from ..litterbox import Litterbox

DEPENDENCIES = ["litterbox", "mqtt"]

CONF_LITTERBOX_ID = "litterbox_id"
CONF_CONFIRM_VISITS = "confirm_visits"
CONF_CHIP_TEMPERATURE_ID = "chip_temperature_id"
CONF_RESET_REASON_ID = "reset_reason_id"
CONF_CAL_PAGE = "cal_page"

LitterboxMqtt = cg.esphome_ns.namespace("litterbox").class_(
    "LitterboxMqtt", cg.Component
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(LitterboxMqtt),
        cv.GenerateID(CONF_LITTERBOX_ID): cv.use_id(Litterbox),
        cv.GenerateID(CONF_MQTT_ID): cv.use_id(mqtt.MQTTClientComponent),
        # The box's own root.
        cv.Required(CONF_TOPIC): cv.publish_topic,
        # Send visits at QoS 1 and keep them until the broker has them. The box needs
        # RAM for a second copy of the longest one, and nothing else may send at QoS 1.
        cv.Optional(CONF_CONFIRM_VISITS, default=False): cv.boolean,
        # Sent in `stats` as chip_temp_c and reset_reason.
        cv.Optional(CONF_CHIP_TEMPERATURE_ID): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_RESET_REASON_ID): cv.use_id(text_sensor.TextSensor),
        # The box serves /setup, and `stats` says so.
        cv.Optional(CONF_CAL_PAGE, default=False): cv.boolean,
    }
).extend(cv.COMPONENT_SCHEMA)


def _final_validate(config):
    # Commands wait on the broker, which sends them again only to a new subscription.
    if fv.full_config.get()["mqtt"].get("persist_subscriptions"):
        raise cv.Invalid("litterbox_mqtt can't work with 'persist_subscriptions' under mqtt")
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config):
    box = await cg.get_variable(config[CONF_LITTERBOX_ID])
    client = await cg.get_variable(config[CONF_MQTT_ID])
    var = cg.new_Pvariable(config[CONF_ID], box, client, config[CONF_TOPIC])
    cg.add(var.set_keepalive(CORE.config["mqtt"][CONF_KEEPALIVE]))
    cg.add(var.set_confirm_visits(config[CONF_CONFIRM_VISITS]))
    cg.add(var.set_cal_page(config[CONF_CAL_PAGE]))
    if CONF_CHIP_TEMPERATURE_ID in config:
        cg.add(var.set_chip_temperature(await cg.get_variable(config[CONF_CHIP_TEMPERATURE_ID])))
    if CONF_RESET_REASON_ID in config:
        cg.add(var.set_reset_reason(await cg.get_variable(config[CONF_RESET_REASON_ID])))
    await cg.register_component(var, config)
