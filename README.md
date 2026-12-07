# EarthRitu

**A native PlayStation 5 weather app built on a living Earth.**

EarthRitu renders the planet itself — real satellite imagery, real forecast
fields, real aircraft and satellites — and lets you read the weather on it
instead of in a list. Every screen is built for a television and a DualSense:
one globe, one reticle, and the weather under it.

![Temperature over New Delhi](docs/screenshots/temperature.png)

## What it does

- **A real globe, not a map tile.** The Earth is drawn as a sphere with a
  cross-faded imagery basemap (Esri satellite or terrain), coastlines, country
  borders, and labels that appear as you zoom: countries and capitals always,
  states, provinces and their capitals below ~5,000 km, cities and rivers
  closer in.
- **Live weather fields at 0.25°.** Temperature, rainfall, mean sea-level
  pressure and wind are downloaded from NOAA GFS, converted on the console and
  drawn as textures on the globe. The temperature and rain layers shade the
  whole planet; pressure draws isobars with inline labels; wind draws animated
  streamlines.
- **A reticle that reads the map.** Cross flies to the city under the centre
  reticle and opens its forecast; every labelled city carries its current
  temperature (or rain rate, pressure, wind speed) in a small pill.
- **Forecast scrubbing.** Hold L3 and move the right stick to move through the
  next hours of the model without leaving the globe; release to return to live.
- **Flights and satellites.** Live ADS-B aircraft with callsigns and routes,
  and a propagated satellite catalogue with orbit paths.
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
| Live aircraft | adsb.lol, OpenSky Network |
| Orbital elements | CelesTrak |
| Tropical systems | NASA EONET, NOAA NHC |
| Cities, borders, rivers | Natural Earth |

Full attribution and licences are in the app under **Settings → Credits**.

## Requirements

A PlayStation 5 running homebrew, and a network connection for live data. The
app is a native title (`PPSA99060`), not a web wrapper. Settings, the tile
cache and forecast caches stay on the console; there is no account, no
analytics and no telemetry.

## Building

See [BUILD-PS5.md](BUILD-PS5.md) for the toolchain, or download the latest
release from the releases page.

## Licence

GPL-3.0-or-later. EarthRitu is designed, engineered and tested by
MasterShivnath007.
