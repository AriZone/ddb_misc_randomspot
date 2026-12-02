# ddb_misc_randomspot

A [DeaDBeeF](https://deadbeef.sourceforge.io/) plugin that starts long
recordings (radio broadcasts, podcasts, DJ sets) at a random position.
DeaDBeeF's own **Shuffle** setting still decides *which* track plays; this
plugin decides *where in it* playback starts.

## Features

- **Playback → Random start position: On/Off** — toggle, saved in the config.
  When On:
  - a track that starts because the previous one ended is sought to a random spot;
  - **Next** does the same: next track (per Shuffle), random spot;
  - double-click / Enter, **Previous**, and **Play** from stopped still start
    at the beginning.

  When Off, nothing changes.
- **Playback → Play random spot** — picks a random track from the current
  playlist and starts it at a random spot immediately (works whether the toggle
  is on or off).
- Random range: from 0 to *length − margin*. The margin defaults to 60 s and is
  set under **Preferences → Plugins → Random spot**.
- Cue sheet tracks (and other sub-tracks), streams, and tracks shorter than the
  margin are left alone.
- The first track after DeaDBeeF starts is never touched, so *resume last
  session* keeps its position.

Both actions can be bound to hotkeys, or to a **Button** widget in Design Mode.

## Requirements

DeaDBeeF with plugin API 1.18 or newer (current master is fine), glibc 2.36+ (`arc4random_uniform`).

## Build and install

```sh
make
make install        # -> ~/.local/lib/deadbeef/ddb_misc_randomspot.so
```

Variables: `DDB_INC` (directory containing `deadbeef/deadbeef.h`, default
`/usr/local/include`), `CC`, `CFLAGS`, `DESTDIR_PLUGIN`.

Restart DeaDBeeF after installing. Decisions are logged to stderr with the
prefix `randomspot:` (can be turned off in the plugin settings).

## License

ISC — see [LICENSE](LICENSE).
