# GTA San Andreas treadmill mod

Pick a walking route on the map of San Andreas; CJ walks it by himself at the speed your treadmill belt is moving.
The speed comes from an NPE Runn sensor over Bluetooth. Distance, time, completed routes and best times are saved,
a route can be stopped and continued later, and the real kilometres raise CJ's stamina and muscle and burn his fat.
While a route is on, CJ cannot be hurt and gets no wanted level.

## What it needs

- GTA San Andreas with the **1.0 US** `gta_sa.exe` (5,190,656 bytes). The Steam exe is a different version and must be
  downgraded first; the plugin does not load into it.
- An ASI loader in the game folder (Ultimate ASI Loader as `dinput8.dll`).
- Linux with BlueZ (the usual Bluetooth service), the game run under Wine or Proton. The sensor part is a Linux
  program; on real Windows the mod runs but gets no speed.

## Build

    git clone --recursive <this repo>     # plugin-sdk comes in as the submodule deps/plugin-sdk
    tools/build.sh            # clang-cl + the MSVC SDK in /opt/msvc -> build/treadmill.asi; g++ -> build/treadmill_sensor

Every push to master that changes the code is built by `.github/workflows/release.yml` and published as a release
(`treadmill-X.Y.Z.zip`). The version is semver from the commit subjects since the last tag: `feat:` raises the minor,
`type!:` or a `BREAKING CHANGE` footer the major, anything else the patch (`tools/next-version.sh`).

## Install

Copy into the game's `scripts/` folder: `build/treadmill.asi`, `build/treadmill_sensor`, `dist/treadmill.ini`, `dist/treadmill_routes.txt`.

## Play

1. Start the game and choose **Treadmill** in the main menu (between Start Game and Options). It starts a game of its
   own, without the story, and opens the map with all routes. Arrows choose, **Enter** starts (or continues where you
   stopped), **R** starts the route over, **F6** closes and opens the map.
2. Walk. **F6** while walking stops and saves the place.

The mod does nothing in a game started with Start Game or loaded from a save: the menu entry is all it adds until
Treadmill is chosen. It reads its files, starts the sensor program and writes its log only then. A treadmill session
uses no save game; CJ's fat, stamina and muscle are kept in `treadmill_progress.txt` and put back at each start.

Nothing else has to be started. `treadmill_sensor` is a small Linux program that the plugin starts with the session
and that ends with it: it finds the sensor by its name ("Runn...", or `Address=` in the ini), connects through BlueZ
and passes the speed to the plugin; it reconnects by itself, and the map and the HUD show what it is doing
("Sensor: searching", "Sensor connected"). It is a program of its own because Wine gives a Windows plugin no way to
a Bluetooth LE sensor. The sensor needs no pairing, but nothing else (a phone app) may be connected to it.

## Files

| File | |
|---|---|
| `treadmill.ini` | sensor name or address, menu key, walk/run/sprint limits, fitness per km, peaceful mode, HUD |
| `treadmill_routes.txt` | the routes: `route <id>`, `name`, `desc`, lines of `x y z`, `end`. Edit by hand or regenerate |
| `treadmill_progress.txt` | written by the mod: lifetime total, CJ's body, and per route completions, best time, stopping place |
| `treadmill.log` | what the mod did |

`tools/make_routes.py` builds the routes file from the game's own path nodes: each route is a list of landmarks in
`ROUTES`, joined along pavements and road edges. Add a route there and run it with the game folder as its argument.

## Testing without a desktop

`tools/run.sh [-t seconds] [KEY=value ...]` runs the game under Wine on a hidden display with the fresh build (the first run
needs `GAME_DIR`, a 1.0 US install it links to but never writes, and `ASI_LOADER`, Ultimate ASI Loader's `dinput8.dll`;
ThirteenAG's widescreen fix is added when its files are in `deps/widescreenfix/`);
`tools/shot.sh out.png` takes a screenshot. Keys (they go into a `[Test]` section of the ini):
`AutoNewGame=1` a treadmill session without the front end, `AutoRoute=<id>` start that route at once,
`AutoMenu=1` open the map with that route chosen, `StartAt=<m>`, `AutoStopAfter=<s>`, `Log=1` a line per second,
`FakeKmh=<km/h>` a constant speed without the sensor. `build/treadmill_sensor` run by hand prints what it reads.

## Licence

MIT, see `LICENSE`. [plugin-sdk](https://github.com/DK22Pac/plugin-sdk) is under its own licence. No game files are included.
