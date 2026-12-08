# shutter_hub

ESPHome external component that drives roller shutters through relay switches,
one movement at a time via a shared hub queue. It aggregates shutters into
groups (with optional wall-switch click handling) and runs sun-based automation
(open at sunrise, close at sunset, close on sun-through) using the `sun`
component's azimuth/elevation sensors.

Entities created:

- A `cover` per shutter and per group.
- Optional per-shutter status (`text_sensor`) and position (`sensor`) telemetry.

## Breaking change: sun config moved from shutter to group

Sun-based automation and the window geometry it depends on now live on the
**group**, not on individual shutters. Each group owns ONE window and ONE
sun-through sensor.

Keys that moved from `shutters:` entries to `groups:` entries:

- `open_at_sunrise`
- `close_at_sunset`
- `sunrise_offset`
- `sunset_offset`
- `suppress_sunrise_if_sun_through`
- `close_on_sun_through`
- `window:` (the `width`/`depth`/`height`/`orientation`/`elevation_margin`
  block)
- `sun_through_sensor`

Keys that STAY on the shutter: `up_relay`, `down_relay`, `travel_time`,
`restore`, `device_class`, `name`, and the status/position telemetry toggles.

New group-level defaults make an unconfigured group do nothing at
sunrise/sunset/sun-through (matching the old "unset = no action" behavior):

- `open_at_sunrise` default `false`
- `close_at_sunset` default `false`
- `close_on_sun_through` default `false`
- `sunrise_offset` default `0min`
- `sunset_offset` default `0min`
- `suppress_sunrise_if_sun_through` default `true`
- `window` optional
- `sun_through_sensor` optional

At sunrise/sunset/sun-through the group enqueues each member shutter
individually through the hub queue, skipping any member already at the target
position. A manual command (wall-switch double-click or an HA command on the
group) cancels that group's sun automation for the rest of the day.

## Season and open positions

The hub's optional `cold_season` key takes a `binary_sensor`. While it is on,
the group's `*_cold_season` percentages apply; otherwise (off, before the first
update, or not configured) the `*_warm_season` ones apply. While it is on, sun-through
also does not close the shutters. The season is read when each open starts, after any `sunrise_offset` delay.

```yaml
shutter_hub:
  cold_season: heating_needed   # binary_sensor id
```

Group options (integers 1-100, default `100`, which opens fully):

| Option | Applies to |
|---|---|
| `sunrise_open_percent_cold_season` | sunrise open, cold season |
| `sunrise_open_percent_warm_season` | sunrise open, warm season |
| `backup_open_percent_cold_season` | backup open, cold season |
| `backup_open_percent_warm_season` | backup open, warm season |

At 10 the shutter opens only 10% and stays 90% closed. A shutter that is
already open past the target stays where it is (it is never closed). The
percentages affect only the sunrise open and the backup open; the reopen after
sun-through ends always opens fully.

If a shutter's position is unknown (never moved or restored), a partial open
(sunrise or backup, target below 100%) is skipped and logged; the shutter does
not move. Full opens and all closes run as usual, so the next sunset close
recalibrates the position. A full-open command that arrives during a partial
open extends the move to fully open.

## Group option: `backup_open_time`

Time of day (`"HH:MM"`, seconds optional) at which the group is opened once per
day. If unset, the group is never force-opened. It requires `time_id:` on the
hub (`time` RealTimeClock); configuring it without one is a validation error.

```yaml
shutter_hub:
  time_id: sntp_time
  cold_season: heating_needed
  groups:
    - id: kitchen_shutter
      shutters: [kitchen_shutter_dev]
      open_at_sunrise: true
      sunrise_open_percent_cold_season: 10
      sunrise_open_percent_warm_season: 100
      backup_open_time: "09:30"
      backup_open_percent_cold_season: 50
      backup_open_percent_warm_season: 100
```

When the clock crosses `backup_open_time`, each member that is not already at
or past the season's backup percentage is opened to it, one at a time through
the queue. The group is skipped if it was manually overridden today
(`sunrise_cancelled_today`), is closed by sun-through, or sun-through is
currently active on it (warm season, `close_on_sun_through`). A group without
`open_at_sunrise` is then marked as having had its morning open. After a
reboot past the configured time the backup open does not fire for that day.

## Migration

- Hub-level `backup_open_time` is removed (it is now a validation error).
  It used to open every group with `close_at_sunset: true` and
  `open_at_sunrise: false`. Set `backup_open_time` on each group that should be
  opened; groups without it are never force-opened.
- Hub key `heating_needed` is renamed to `cold_season` (same meaning). Only the
  key changes: `cold_season: heating_needed` keeps referencing a binary sensor
  with id `heating_needed`.

## Hub-level key: `open_all_button`

### `open_all_button` — Open All Shutters button

Generates an ESPHome `button` entity that, when pressed, opens every currently
closed shutter across all groups EXCEPT shutters whose group is closed by
sun-through (`closed_by_sun_through`) or has already been opened/cancelled today
(`sunrise_cancelled_today`). Each shutter moves one at a time through the hub
queue.

```yaml
shutter_hub:
  open_all_button: {}                          # default name "Open All Shutters"
  # or
  open_all_button: { name: "Open All Shutters" }
```

The button name defaults to `Open All Shutters` when omitted.

### Before (sun config on the shutter)

```yaml
shutter_hub:
  shutters:
    - id: kitchen_shutter_dev
      up_relay: relay_up
      down_relay: relay_down
      travel_time: 60s
      open_at_sunrise: true
      close_at_sunset: true
      sunrise_offset: 20min
      suppress_sunrise_if_sun_through: true
      close_on_sun_through: true
      sun_through_sensor: east_sun_through
      window:
        width: 1.9
        depth: 0.4
        height: 2.1
        orientation: EAST
        elevation_margin: 2.0
      restore: true
  groups:
    - id: kitchen_shutter
      shutters:
        - kitchen_shutter_dev
```

### After (sun config on the group)

```yaml
shutter_hub:
  shutters:
    - id: kitchen_shutter_dev
      up_relay: relay_up
      down_relay: relay_down
      travel_time: 60s
      restore: true
  groups:
    - id: kitchen_shutter
      shutters:
        - kitchen_shutter_dev
      open_at_sunrise: true
      close_at_sunset: true
      sunrise_offset: 20min
      suppress_sunrise_if_sun_through: true
      close_on_sun_through: true
      sun_through_sensor: east_sun_through
      window:
        width: 1.9
        depth: 0.4
        height: 2.1
        orientation: EAST
        elevation_margin: 2.0
```
