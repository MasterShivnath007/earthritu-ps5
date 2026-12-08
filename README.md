# EarthRitu

**A native PlayStation 5 weather app built on a living Earth.**

EarthRitu renders the planet itself — real satellite imagery and real forecast
fields — and lets you read the weather on it instead of in a list. Every screen is built for a television and a DualSense:
one globe, one reticle, and the weather under it.

![EarthRitu: the Earth from space](docs/screenshots/earth-from-space.png)

## What it does

- **A real globe, not a map tile.** The Earth is drawn as a sphere with a
  cross-faded imagery basemap (Esri satellite or terrain), coastlines, country
  borders, and labels that appear as you zoom: countries and capitals always,
  states, provinces and their capitals below ~5,000 km, cities and rivers
  closer in.
- **Weather over the whole planet.** Temperature and mean sea-level pressure
  are downloaded from NOAA GFS at 0.25°, rainfall from geostationary satellite
  fields and the model, wind from the model grid. Fields are converted on the
  console and drawn on the globe; a legend under each filter carries the scale.
- **A reticle that reads the map.** Cross flies to the city under the centre
  reticle; every labelled city carries its current temperature, or its wind speed when
  the wind layer is on, in a small pill.
- **Search and discover.** Triangle opens place search; R3 flies to a surprise
  destination with its forecast.
- **Screensaver.** Leave the controller alone and the interface fades into a
  frosted-glass panel: city, local time with sunrise/sunset awareness, an
  animated condition icon, temperature, feels-like, wind, the next six hours
  and three days. The globe keeps drifting behind it.
- **Controller-first.** Every action has a button; the Controller map in
  Settings lists exactly the bindings that exist, with the same drawn keys as
  the console UI.
- **Honest data.** Every layer names its source in Credits, and the app tells
  you when a refresh is running instead of pretending.

## Filters

The left rail switches the weather filter. Each one is the same globe with a
different field drawn on it.

### Temperature

![Temperature filter over New Delhi](docs/screenshots/temperature.png)

A 0.25° heatmap from the current GFS run, shaded from deep blue to red, with
the reading under every city. The temperature layer takes the terrain basemap
so the field reads against neutral ground.

### Rain

![Rain filter over New Delhi](docs/screenshots/rain.png)

Observed rainfall from geostationary satellite cloud fields and, with the
rain-source toggle, the model's precipitation rate. The legend is in mm/h, so
a shower reads the same on the map as in the panel.

### Pressure

![Pressure filter over New Delhi](docs/screenshots/pressure.png)

Mean sea-level pressure with isobars, inline hPa labels that sit on their own
line, and H/L centres with values. Contour spacing follows the zoom: wider
from orbit, tighter at city scale.

### Wind

![Wind filter over New Delhi](docs/screenshots/wind.png)

Animated streamlines over the temperature field, with direction and speed
under each city. Press Square to toggle the streamlines on any filter.

## Screensaver

![Screensaver widget over India](docs/screenshots/screensaver.png)

Press Circle once to hide the interface, twice to enter the screensaver. The
scene is captured behind a frosted-glass card that carries:

- city, local time, date, and the observation time so stale data is never
  hidden;
- an animated day/night condition icon;
- temperature, condition, feels-like and wind with a direction arrow;
- the next six hours and the next three days, with precipitation chance;
- a slow drift to protect the panel from burn-in.

Any input dismisses it, and the press that dismisses it is swallowed so the
panel does not immediately return.

## Data

| Layer | Source |
|---|---|
| Forecast fields (temperature, pressure, wind, rain) | NOAA GFS via UCAR THREDDS |
| Point forecasts and station temperatures | Open-Meteo |
| Satellite imagery, terrain, streets | Esri, EOX, © OpenStreetMap contributors |
| Cities, borders, rivers | Natural Earth |

Full attribution and licences are in the app under **Settings → Credits**.

## Requirements

A PlayStation 5 running homebrew, and a network connection for live data. The
app is a native title (`PPSA99060`), not a web wrapper. Settings, the tile
cache and forecast caches stay on the console; there is no account, no
analytics and no telemetry.

**Built and tested on PS5 system software 8.20.** EarthRitu calls no
firmware-version-gated APIs — the same GL and runtime surface is used on every
firmware the loader supports — so a failure on another firmware is diagnosable
from the standard app log.

## Building

See [BUILD-PS5.md](BUILD-PS5.md) for the toolchain, or download the latest
release from the releases page.

## Does it run on your console?

EarthRitu is built and tested on PS5 system software 8.20. If you run it on
another firmware, please tell us what happened — it takes a minute and it is
the only way the app gets verified across versions.

[Open a console report](https://github.com/MasterShivnath007/earthritu-ps5/issues/new?template=console-report.yml)
— it asks for your firmware version, how you installed it, and whether it
launched. Include the last lines of `nimbus-trace.log` from the app folder if
it did not start.

Use Issues for bug reports; do not put personal information (account names,
IP addresses, serial numbers) in a report.

## Licence

GPL-3.0-or-later. EarthRitu is designed, engineered and tested by
MasterShivnath007.
