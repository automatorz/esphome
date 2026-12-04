# pvvx_time_sync

Sets the clock of pvvx-firmware BLE thermometers (LYWSD03MMC, BHR9041GL, ...) from an ESP32.

One BLE client (one connection slot) visits the configured thermometers one at a time: it waits for an
advertisement, connects, writes the local time to the pvvx command characteristic (`0x1F10` / `0x1F1F`,
command `0x23`), and disconnects. The device count does not affect `esp32_ble` `max_connections`.

Only the set-time command is sent. The stock `pvvx_mithermometer` display platform also sends the
"show external LCD data" command (`0x22`) with zeroed numbers, which is why the display showed `0.0`.

## Usage

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/automatorz/esphome
    components: [pvvx_time_sync]

time:
  - platform: homeassistant
    id: ha_time

esp32_ble_tracker:

# Optional: lets boards agree on which one syncs each thermometer.
# Use a dedicated instance (its own port) so it does not mix with other udp users.
udp:
  id: sync_udp
  port: 18512

pvvx_time_sync:
  time_id: ha_time
  udp_id: sync_udp
  devices:
    - mac_address: A4:C1:38:AA:BB:01
      name: Living room
    - mac_address: A4:C1:38:AA:BB:02
      name: Bedroom
```

The same `devices` list (for example from a shared package) goes on every board.

## Options

| Option | Default | Description |
| --- | --- | --- |
| `time_id` | required | Time source. Local time is sent, so set a timezone. |
| `devices` | required | List of `mac_address` and optional `name` (1 to 32). |
| `sync_interval` | `24h` | How often each thermometer is re-synced. |
| `retry_interval` | `60s` | Wait after a failed attempt (plus random jitter). |
| `max_failures` | `3` | Consecutive failures before the board backs off for a device. |
| `backoff_interval` | `15min` | Back-off after `max_failures`; other boards take over meanwhile. |
| `min_rssi` | `-90` | A device heard weaker than this is not synced by this board. |
| `startup_delay` | `60s` | Wait after boot so peer broadcasts are received first. |
| `udp_id` | none | Enables board-to-board coordination. |
| `broadcast_interval` | `30s` | How often the board shares what it hears (only with `udp_id`). |

Action `pvvx_time_sync.sync_now` forces all devices to be re-synced on their next advertisement.

## Multiple boards

Without `udp_id`, every board that hears a thermometer syncs it independently. This is harmless (the
write is idempotent and a busy thermometer simply refuses the second connection, which is retried later),
but each connection costs thermometer battery.

With `udp_id`, boards broadcast smoothed RSSI and last-sync age per thermometer. For each thermometer only
the board with the strongest signal syncs it (ties go to the lower node id), and the others learn the
sync age and stay idle. If the chosen board fails `max_failures` times in a row it announces itself as
ineligible and the next best board takes over. Peers are trusted on the local network; packets are not
authenticated.

## Notes

- Thermometers must advertise as connectable (the pvvx default) and have no pin code set.
- A display stuck on `0.0` from the stock component stays until the external data expires or the
  thermometer restarts (battery out and back in).
