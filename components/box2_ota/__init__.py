"""Box 2: go back to the previous firmware by itself when a new one fails its test."""

from esphome import automation
import esphome.codegen as cg
from esphome.components.esp32 import add_idf_sdkconfig_option
from esphome.components.quad_hx711.sensor import QuadHX711Sensor
import esphome.config_validation as cv
from esphome.const import CONF_DISABLED, CONF_ID, CONF_SAFE_MODE, __version__
import esphome.final_validate as fv

DEPENDENCIES = ["esp32", "mqtt", "ota", "wifi"]

# ESPHome versions whose internals have been checked against this component:
# - esp32/hal.cpp, arch_init(): USE_OTA_ROLLBACK is all that stops it from
#   accepting a new image at once, and safe_mode is the only thing that accepts
#   one later (besides ota_backend_esp_idf.cpp, when an upload starts: its
#   begin() has to try the UpdateLock, which we hold on trial, before that)
# - wifi_component.h, ota_hold_(): holding that lock stops Wi-Fi from
#   reconnecting while the hotspot is up, and does nothing else
# - esp32/__init__.py: turns undo off without safe mode, but leaves the
#   sdkconfig option and the define to us; its name in the ESP-IDF it uses
# - esp32/hal.cpp and __init__.py: the task watchdog watches the main loop and
#   resets the chip
# - esp32/preferences.cpp: FORMAT_LATEST_SUPPORTED. An older image that finds a
#   newer format erases every setting, calibration included, so an update that
#   raises it can't be undone cleanly.
CHECKED_VERSIONS = ("2026.12.2",)

CONF_SCALE_ID = "scale_id"
CONF_CALIBRATION_TARE = "calibration_tare"
CONF_CALIBRATION_COEFFICIENT = "calibration_coefficient"
CONF_ON_ACCEPTED = "on_accepted"

box2_ota_ns = cg.esphome_ns.namespace("box2_ota")
Box2Ota = box2_ota_ns.class_("Box2Ota", cg.Component)


def _check_version(config):
    if __version__ not in CHECKED_VERSIONS:
        raise cv.Invalid(
            f"box2_ota relies on ESPHome internals that were checked in {', '.join(CHECKED_VERSIONS)} only, "
            f"and this is {__version__}. If they changed, a bad update may no longer be undone. Go through the "
            "list above CHECKED_VERSIONS in components/box2_ota/__init__.py, then add this version to it."
        )
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(Box2Ota),
            cv.Required(CONF_SCALE_ID): cv.use_id(QuadHX711Sensor),
            # Counts at 0 kg and counts per kg (1 = not calibrated).
            cv.Required(CONF_CALIBRATION_TARE): cv.returning_lambda,
            cv.Required(CONF_CALIBRATION_COEFFICIENT): cv.returning_lambda,
            # The new firmware stays (it passed, or there was nothing to go back to).
            cv.Optional(CONF_ON_ACCEPTED): automation.validate_automation({}),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _check_version,
)


def _final_validate(config):
    # The ota component loads safe_mode by itself, so it has to be turned off.
    safe_mode = fv.full_config.get().get(CONF_SAFE_MODE)
    if safe_mode is not None and not safe_mode[CONF_DISABLED]:
        raise cv.Invalid(
            "box2_ota needs 'safe_mode: disabled: true'. Safe mode accepts a new firmware after a minute, "
            "whether or not it works, and counts every wake from deep sleep as a failed boot."
        )
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_scale(await cg.get_variable(config[CONF_SCALE_ID])))
    for key, setter in (
        (CONF_CALIBRATION_TARE, var.set_calibration_tare),
        (CONF_CALIBRATION_COEFFICIENT, var.set_calibration_coefficient),
    ):
        cg.add(setter(await cg.process_lambda(config[key], [], return_type=cg.float_)))
    for conf in config.get(CONF_ON_ACCEPTED, []):
        await automation.build_automation(var.get_accepted_trigger(), [], conf)

    # ESPHome turns its undo support off when safe mode is disabled. The define
    # stops arch_init() from accepting a new image at once; the option makes the
    # bootloader keep it on trial.
    cg.add_define("USE_OTA_ROLLBACK")
    add_idf_sdkconfig_option("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE", True)
    # The bootloader's 9 s watchdog keeps running until Box2Ota::start(), so a
    # hang before ESPHome's own watchdog starts ends in a reset as well.
    add_idf_sdkconfig_option("CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE", True)
