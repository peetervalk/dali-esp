import logging

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import light
from esphome.components.light import LightType
from esphome.const import CONF_ID, CONF_INTERNAL, CONF_NAME, CONF_PLATFORM
import esphome.final_validate as fv

from .. import DaliComponent, dali_ns

DEPENDENCIES = ["dali"]

_LOGGER = logging.getLogger(__name__)

DaliLightOutput = dali_ns.class_("DaliLightOutput", light.LightOutput)
DaliSpareLights = dali_ns.class_("DaliSpareLights", cg.Component)
DaliSpareLightState = dali_ns.class_("DaliSpareLightState", light.LightState)

CONF_DALI_ID        = "dali_id"
CONF_TARGET_TYPE    = "target_type"
CONF_TARGET_ADDRESS = "target_address"
CONF_QUERY_ADDRESS  = "query_address"
CONF_MEMBER_GROUPS  = "member_groups"
CONF_MIN_LEVEL      = "min_level"
CONF_MAX_LEVEL      = "max_level"
CONF_DIMMING_CURVE  = "dimming_curve"
CONF_SPARES         = "spares"
CONF_SPARE_LIGHTS   = "spare_lights"

# Must match MAX_LIGHT_ENTITIES in dali_component.cpp and DALI_LIGHTS_MAX in
# dali_lights.h: the lights the component keeps track of, the YAML's and the
# device's together.
MAX_LIGHTS = 32

# Must match DaliAddressType enum values in dali_frame.h
TARGET_TYPES = {
    "short": 0,       # DALI_ADDR_SHORT
    "group": 1,       # DALI_ADDR_GROUP
    "broadcast": 2,   # DALI_ADDR_BROADCAST
}

DIMMING_CURVES = {
    "auto": 0xFF,
    "standard": 0,
    "linear": 1,
}

# cv.enum() hands back the config KEY (an EnumValue, which is a str), not the
# mapped C++ value — the mapping is applied later, at codegen. Compare against
# the key here: comparing against TARGET_TYPES["group"] asks whether "group" == 1,
# which is never true, and the check below silently never runs.
def _validate_target_address(config):
    if config.get(CONF_TARGET_TYPE) == "group":
        addr = config.get(CONF_TARGET_ADDRESS, 0)
        if addr > 15:
            raise cv.Invalid(
                f"target_address for group must be 0-15, got {addr}",
                [CONF_TARGET_ADDRESS],
            )
    min_level = config.get(CONF_MIN_LEVEL)
    max_level = config.get(CONF_MAX_LEVEL)
    if min_level is not None and max_level is not None and min_level > max_level:
        raise cv.Invalid("min_level must not exceed max_level")
    return config


_LIGHT_SCHEMA = cv.All(
    light.light_schema(DaliLightOutput, LightType.BRIGHTNESS_ONLY).extend(
        {
            cv.GenerateID(CONF_DALI_ID): cv.use_id(DaliComponent),
            cv.Required(CONF_TARGET_TYPE): cv.enum(TARGET_TYPES, lower=True),
            cv.Optional(CONF_TARGET_ADDRESS, default=0): cv.int_range(min=0, max=63),
            # Optional QUERY_ACTUAL_LEVEL short-address override. A short target
            # queries itself by default. A group target does not need this: the
            # component asks the bus which addresses are in the group and seeds
            # a representative itself, and a scan replaces that with verified
            # membership. Set it only to pin a particular member — or for a
            # broadcast target, where "everyone" has no member to derive.
            cv.Optional(CONF_QUERY_ADDRESS): cv.int_range(min=0, max=63),
            # List of DALI group numbers (0-15) this entity belongs to.
            # Only needed for short-address entities so that group-addressed
            # dispatch results also update this entity's state in HA.
            cv.Optional(CONF_MEMBER_GROUPS, default=[]): cv.All(
                cv.ensure_list(cv.int_range(min=0, max=15)),
                cv.Length(max=16),
            ),
            cv.Optional(CONF_MIN_LEVEL): cv.int_range(min=1, max=254),
            cv.Optional(CONF_MAX_LEVEL): cv.int_range(min=1, max=254),
            cv.Optional(CONF_DIMMING_CURVE, default="auto"): cv.enum(
                DIMMING_CURVES, lower=True
            ),
        }
    ),
    _validate_target_address,
)

# ── Spare lights ──────────────────────────────────────────────────────────────
#
# `spares: N` in place of a target: N lights that are nothing until the operator
# sets them up on the device, with the shell's `light` verb or on its web page.
# Each is a whole DALI light, compiled in hidden, because ESPHome creates no
# entity after the build. See dali_spare_lights.h.

_SPARE_LIGHT_SCHEMA = light.light_schema(
    DaliLightOutput, LightType.BRIGHTNESS_ONLY
).extend({cv.GenerateID(): cv.declare_id(DaliSpareLightState)})


def _make_spares(config):
    config[CONF_SPARE_LIGHTS] = [
        _SPARE_LIGHT_SCHEMA({CONF_NAME: f"DALI spare {i + 1}", CONF_INTERNAL: True})
        for i in range(config[CONF_SPARES])
    ]
    return config


_SPARES_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(DaliSpareLights),
            cv.GenerateID(CONF_DALI_ID): cv.use_id(DaliComponent),
            cv.Required(CONF_SPARES): cv.int_range(min=1, max=MAX_LIGHTS),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _make_spares,
)


def CONFIG_SCHEMA(config):
    if isinstance(config, dict) and CONF_SPARES in config:
        return _SPARES_SCHEMA(config)
    return _LIGHT_SCHEMA(config)


def _final_validate(config):
    """One set of spares, and no more lights in all than are kept track of."""
    if CONF_SPARES not in config:
        return config
    ours = [
        entry
        for entry in fv.full_config.get().get("light", [])
        if entry.get(CONF_PLATFORM) == "dali"
        and entry.get(CONF_DALI_ID) == config[CONF_DALI_ID]
    ]
    if sum(CONF_SPARES in entry for entry in ours) > 1:
        raise cv.Invalid(f"only one entry can have {CONF_SPARES}", path=[CONF_SPARES])
    in_yaml = sum(CONF_SPARES not in entry for entry in ours)
    if in_yaml + config[CONF_SPARES] > MAX_LIGHTS:
        raise cv.Invalid(
            f"{in_yaml} lights in the YAML and {config[CONF_SPARES]} spares are more "
            f"than the {MAX_LIGHTS} there is room for; at most "
            f"{max(MAX_LIGHTS - in_yaml, 0)} can be spare",
            path=[CONF_SPARES],
        )
    for bus in cv.ensure_list(lambda value: value)(fv.full_config.get().get("dali", [])):
        if bus.get(CONF_ID) == config[CONF_DALI_ID] and "shell" not in bus:
            _LOGGER.warning(
                "%s: %s reserves lights that are set up in the shell or on its web "
                "page, and the dali: block has no shell:",
                CONF_SPARES,
                config[CONF_SPARES],
            )
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def _spares_to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_dali_component(await cg.get_variable(config[CONF_DALI_ID])))

    count = config[CONF_SPARES]
    cg.add_global(cg.RawStatement(
        f"static esphome::dali::DaliSpareLight dali_spare_lights[{count}];\n"
        f"static DaliLightDef dali_lights_running[{count}];\n"
        f"static DaliLightDef dali_lights_edited[{count}];"
    ))
    cg.add(var.set_storage(
        cg.RawExpression("dali_spare_lights"),
        cg.RawExpression("dali_lights_running"),
        cg.RawExpression("dali_lights_edited"),
        count,
    ))
    for conf in config[CONF_SPARE_LIGHTS]:
        output = await light.new_light(conf)
        cg.add(var.add_spare(output, await cg.get_variable(conf[CONF_ID])))


async def to_code(config):
    if CONF_SPARES in config:
        await _spares_to_code(config)
        return

    var = await light.new_light(config)

    parent = await cg.get_variable(config[CONF_DALI_ID])
    cg.add(var.set_target(config[CONF_TARGET_TYPE], config[CONF_TARGET_ADDRESS]))

    if CONF_MIN_LEVEL in config:
        cg.add(var.set_min_level_override(config[CONF_MIN_LEVEL]))
    if CONF_MAX_LEVEL in config:
        cg.add(var.set_max_level_override(config[CONF_MAX_LEVEL]))
    # Key comparison, not DIMMING_CURVES["auto"] — see the note on cv.enum above.
    # "auto" means "take whatever the bus reports", so it must emit no override at
    # all: sending the 0xFF sentinel as a curve makes the profile fail validation,
    # which logs a warning per light and discards any min/max override with it.
    if config[CONF_DIMMING_CURVE] != "auto":
        cg.add(var.set_dimming_curve_override(config[CONF_DIMMING_CURVE]))

    # member_groups must be set before set_dali_component because
    # set_dali_component calls register_light which snapshots member_groups_.
    groups = config.get(CONF_MEMBER_GROUPS, [])
    if groups:
        bitmask = 0
        for g in groups:
            bitmask |= (1 << g)
        cg.add(var.set_member_groups(bitmask))

    cg.add(var.set_dali_component(parent))

    if CONF_QUERY_ADDRESS in config:
        cg.add(var.set_query_address(config[CONF_QUERY_ADDRESS]))
