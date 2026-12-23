"""Runs the ride blueprint in Home Assistant's own test harness.

tests/blueprint/install.sh && pytest tests/blueprint
"""

import asyncio
import json
import shutil
from datetime import timedelta
from pathlib import Path

import pytest
from homeassistant.core import CoreState
from homeassistant.exceptions import HomeAssistantError
from homeassistant.setup import async_setup_component
from homeassistant.util import dt as dt_util
from pytest_homeassistant_custom_component.common import async_fire_time_changed

BLUEPRINT = Path(__file__).parents[2] / "homeassistant/blueprints/automation/tenways_rides.yaml"


class Bike:
    """The bike's entities, and what the automation makes of them."""

    def __init__(self, hass):
        self.hass = hass
        self.calendar = []
        self.events = []
        self.calendar_delay = 0
        self.calendar_error = False

    async def setup(self, run_once=True):
        target = Path(self.hass.config.path("blueprints/automation/tenways/rides.yaml"))
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(BLUEPRINT, target)
        self.hass.services.async_register("calendar", "create_event", self._create_event)
        self.hass.bus.async_listen("tenways_ride", lambda event: self.events.append(event.data))
        helpers = {"baseline": {"max": 255}, "last_ride": {"max": 255}}
        assert await async_setup_component(self.hass, "input_text", {"input_text": helpers})
        self.report(odometer=100.0, ride_time=0, battery=90)
        blueprint = {
            "path": "tenways/rides.yaml",
            "input": {
                "bike": "Bike",
                "odometer": "sensor.odometer",
                "ride_time": "sensor.ride_time",
                "battery": "sensor.battery",
                "calendar": "calendar.rides",
                "baseline": "input_text.baseline",
                "last_ride": "input_text.last_ride",
            },
        }
        automation = {"automation": {"alias": "rides", "use_blueprint": blueprint}}
        assert await async_setup_component(self.hass, "automation", automation)
        await self.hass.async_block_till_done()
        if not run_once:
            return
        await self.hass.services.async_call("automation", "trigger", {"entity_id": "automation.rides"}, blocking=True)
        await self.hass.async_block_till_done()

    async def _create_event(self, call):
        await asyncio.sleep(self.calendar_delay)
        if self.calendar_error:
            raise HomeAssistantError("The calendar is not available")
        self.calendar.append(call.data)

    def report(self, **values):
        for name, value in values.items():
            self.hass.states.async_set(f"sensor.{name}", str(value))

    async def ride_to(self, odometer, **values):
        # The bridge publishes the odometer last.
        self.report(**values, odometer=odometer)
        await self.hass.async_block_till_done()

    async def battery_settles(self):
        # The blueprint stores a battery level that stays put for 30 s.
        async_fire_time_changed(self.hass, dt_util.utcnow() + timedelta(seconds=31))
        await self.hass.async_block_till_done()

    @property
    def rides(self):
        return [event["summary"] for event in self.calendar]

    @property
    def baseline(self):
        return self.stored["odometer"]

    @property
    def stored(self):
        return json.loads(self.hass.states.get("input_text.baseline").state)


@pytest.fixture
async def bike(hass):
    bike = Bike(hass)
    await bike.setup()
    return bike


async def test_first_run_stores_the_baseline(bike):
    assert bike.baseline == 100
    assert bike.rides == []


async def test_ride(bike):
    await bike.ride_to(103.4, ride_time=600, battery=85)
    assert bike.rides == ["Bike: 3.4 km"]
    summary = "3.4 km in 10 min at 20.4 km/h, battery 90% → 85%"
    assert bike.calendar[0]["description"].strip() == summary
    assert bike.hass.states.get("input_text.last_ride").state.endswith(summary)
    assert bike.events[0]["bike"] == "Bike"
    assert bike.events[0]["ride"]["distance_km"] == 3.4
    assert bike.events[0]["ride"]["duration_s"] == 600
    assert bike.baseline == 103.4
    await bike.battery_settles()
    assert bike.stored["battery"] == 85
    assert len(bike.rides) == 1


async def test_minimum_distance(bike):
    await bike.ride_to(103.4)
    await bike.ride_to(103.5)
    assert len(bike.rides) == 1
    assert bike.baseline == 103.4  # so short rides add up
    await bike.ride_to(103.6)
    assert bike.rides[1:] == ["Bike: 0.2 km"]


async def test_odometer_restarts(bike):
    await bike.ride_to(5.0)
    assert bike.rides == []
    assert bike.baseline == 5
    await bike.ride_to(6.0)
    assert bike.rides == ["Bike: 1.0 km"]


async def test_unavailable_bike(bike):
    await bike.ride_to("unavailable")
    await bike.ride_to("unknown")
    assert bike.rides == []
    assert bike.baseline == 100


async def test_change_while_a_ride_is_stored(bike):
    bike.calendar_delay = 0.05
    bike.report(odometer=103.0)
    await asyncio.sleep(0.01)
    bike.report(odometer=103.5)
    await asyncio.sleep(0.3)
    await bike.hass.async_block_till_done()
    assert bike.rides == ["Bike: 3.0 km", "Bike: 0.5 km"]


async def test_failed_calendar_keeps_the_ride(bike):
    bike.calendar_error = True
    await bike.ride_to(103.0)
    assert bike.baseline == 100
    bike.calendar_error = False
    await bike.ride_to(103.5)
    assert bike.rides == ["Bike: 3.5 km"]


async def test_battery_that_stays_put_is_stored(bike):
    bike.report(battery=100)
    await bike.hass.async_block_till_done()
    assert bike.stored["battery"] == 90
    await bike.battery_settles()
    assert bike.stored["battery"] == 100
    assert bike.rides == []


async def test_start_of_home_assistant_stores_the_baseline(hass):
    hass.set_state(CoreState.not_running)
    bike = Bike(hass)
    await bike.setup(run_once=False)
    await hass.async_start()
    await hass.async_block_till_done()
    assert bike.baseline == 100
