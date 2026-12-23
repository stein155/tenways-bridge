import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import button
from esphome.const import ENTITY_CATEGORY_CONFIG

from . import CONF_TENWAYS_ID, TENWAYS_CHILD_SCHEMA, tenways_ns

DEPENDENCIES = ["tenways"]

CONF_CLEAR_TRIP = "clear_trip"

TenwaysClearTripButton = tenways_ns.class_("TenwaysClearTripButton", button.Button)

CONFIG_SCHEMA = TENWAYS_CHILD_SCHEMA.extend(
    {
        cv.Optional(CONF_CLEAR_TRIP): button.button_schema(
            TenwaysClearTripButton,
            icon="mdi:map-marker-remove",
            entity_category=ENTITY_CATEGORY_CONFIG,
        ),
    }
)


async def to_code(config):
    if clear_trip_config := config.get(CONF_CLEAR_TRIP):
        btn = await button.new_button(clear_trip_config)
        await cg.register_parented(btn, config[CONF_TENWAYS_ID])
