import zlib

from esphome import automation
import esphome.codegen as cg
from esphome.components import esp32_ble, esp32_ble_client, esp32_ble_tracker, time, udp
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_MAC_ADDRESS, CONF_NAME, CONF_TIME_ID
from esphome.core import CORE, TimePeriod

CODEOWNERS = []
DEPENDENCIES = ["esp32_ble_tracker", "time"]
AUTO_LOAD = ["esp32_ble_client"]

pvvx_time_sync_ns = cg.esphome_ns.namespace("pvvx_time_sync")
PvvxTimeSync = pvvx_time_sync_ns.class_("PvvxTimeSync", esp32_ble_client.BLEClientBase)
SyncNowAction = pvvx_time_sync_ns.class_("SyncNowAction", automation.Action)

CONF_DEVICES = "devices"
CONF_SYNC_INTERVAL = "sync_interval"
CONF_RETRY_INTERVAL = "retry_interval"
CONF_BACKOFF_INTERVAL = "backoff_interval"
CONF_STARTUP_DELAY = "startup_delay"
CONF_MAX_FAILURES = "max_failures"
CONF_MIN_RSSI = "min_rssi"
CONF_UDP_ID = "udp_id"
CONF_BROADCAST_INTERVAL = "broadcast_interval"

DEVICE_SCHEMA = cv.Schema(
    {
        cv.Required(CONF_MAC_ADDRESS): cv.mac_address,
        cv.Optional(CONF_NAME, default=""): cv.string,
    }
)


def _unique_devices(devices):
    seen = set()
    for device in devices:
        mac = device[CONF_MAC_ADDRESS].as_hex
        if mac in seen:
            raise cv.Invalid(f"Duplicate device {device[CONF_MAC_ADDRESS]}")
        seen.add(mac)
    return devices


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(PvvxTimeSync),
            cv.Required(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
            cv.Required(CONF_DEVICES): cv.All(
                cv.ensure_list(DEVICE_SCHEMA), cv.Length(min=1, max=32), _unique_devices
            ),
            cv.Optional(CONF_SYNC_INTERVAL, default="24h"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=TimePeriod(minutes=1), max=TimePeriod(days=30)),
            ),
            cv.Optional(CONF_RETRY_INTERVAL, default="60s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=TimePeriod(seconds=5), max=TimePeriod(hours=24)),
            ),
            cv.Optional(CONF_BACKOFF_INTERVAL, default="15min"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=TimePeriod(seconds=10), max=TimePeriod(days=7)),
            ),
            cv.Optional(CONF_STARTUP_DELAY, default="60s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(max=TimePeriod(hours=1)),
            ),
            cv.Optional(CONF_MAX_FAILURES, default=3): cv.int_range(min=1, max=20),
            cv.Optional(CONF_MIN_RSSI, default=-90): cv.int_range(min=-127, max=0),
            cv.Optional(CONF_UDP_ID): cv.use_id(udp.UDPComponent),
            cv.Optional(CONF_BROADCAST_INTERVAL, default="30s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=TimePeriod(seconds=5), max=TimePeriod(minutes=10)),
            ),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(esp32_ble_tracker.ESP_BLE_DEVICE_SCHEMA),
    esp32_ble.consume_connection_slots(1, "pvvx_time_sync"),
)


async def to_code(config):
    esp32_ble.register_bt_logger(esp32_ble.BTLoggers.GATT, esp32_ble.BTLoggers.SMP)
    cg.add_define("USE_ESP32_BLE_UUID")

    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await esp32_ble_tracker.register_client(var, config)

    rtc = await cg.get_variable(config[CONF_TIME_ID])
    cg.add(var.set_time(rtc))

    for device in config[CONF_DEVICES]:
        cg.add(var.add_device(device[CONF_MAC_ADDRESS].as_hex, device[CONF_NAME]))

    cg.add(var.set_sync_interval(config[CONF_SYNC_INTERVAL].total_milliseconds))
    cg.add(var.set_retry_interval(config[CONF_RETRY_INTERVAL].total_milliseconds))
    cg.add(var.set_backoff_interval(config[CONF_BACKOFF_INTERVAL].total_milliseconds))
    cg.add(var.set_startup_delay(config[CONF_STARTUP_DELAY].total_milliseconds))
    cg.add(var.set_max_failures(config[CONF_MAX_FAILURES]))
    cg.add(var.set_min_rssi(config[CONF_MIN_RSSI]))
    cg.add(var.set_node_id(zlib.crc32(CORE.name.encode("utf-8"))))

    if CONF_UDP_ID in config:
        udp_var = await cg.get_variable(config[CONF_UDP_ID])
        cg.add(udp_var.set_should_listen())
        cg.add(udp_var.set_should_broadcast())
        cg.add(var.set_udp(udp_var))
        cg.add(var.set_broadcast_interval(config[CONF_BROADCAST_INTERVAL].total_milliseconds))


SYNC_NOW_SCHEMA = automation.maybe_simple_id(
    {cv.GenerateID(): cv.use_id(PvvxTimeSync)}
)


@automation.register_action(
    "pvvx_time_sync.sync_now", SyncNowAction, SYNC_NOW_SCHEMA, synchronous=True
)
async def sync_now_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    return var
