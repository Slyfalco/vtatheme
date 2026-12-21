# vtatheme

A taiHEN plugin for the PS Vita that lets custom themes do more on the home screen. It's the
Vita side of [VitaTheme Architect](https://github.com/Slyfalco/Vita-Theme-Architect), which
makes the themes and installs this plugin for you when a theme uses it (optional).

A theme that uses it still works without it: the Vita just shows the theme the stock way.

## What a theme can do with it

- Custom waves: the Vita's own waves with your colours and settings, chosen per background.
- Effects: particles, pictures, animations and videos on a page or behind it, the plugin's own
  drawn waves and skies, and backdrops that replace the wave.
- Music: effects, waves, icons and the status bar can move with the theme's background music.
- Home screen animations: how the icons move while you scroll, tilt with the Vita (motion
  depth), icon layouts, and the swipe between LiveArea pages.
- System icons: the theme's own icons for a few stock apps that normal themes can't change
  (PlayStation Store, Welcome Park, Panorama Camera, Package Installer).
- The theme's waves and backdrops show up as choices in the home screen's own background picker.
- In Settings, a custom theme's Information page shows whether the plugin is running and which of
  its features the theme uses.
- Settings pictures: a theme can have its own thumbnail, home screen and lock screen pictures
  showing the plugin's look (`<m_previews>`, with the same tags as `InfomationProperty`). Each is
  optional: one that isn't listed, or whose file isn't in the theme, stays the stock picture, and
  without the plugin (or with it switched off) Settings shows the stock pictures.

All of it is set in the theme's `theme.xml`, in a block the Vita itself ignores.

## Requirements

- A PS Vita or PS TV with HENkaku / taiHEN.
- Made and tested on firmware 3.60. On other firmware, every part that relies on 3.60's
  internals checks first and stays off if they don't match.

## Installing

VitaTheme Architect installs it when you send a theme that needs it (it asks first).

To install it by hand, copy `vtatheme.suprx` to `ur0:tai/` and add it under these sections of
`ur0:tai/config.txt` (keep a copy of the file first), then reboot:

```
*main
ur0:tai/vtatheme.suprx
*NPXS10015
ur0:tai/vtatheme.suprx
*NPXS10016
ur0:tai/vtatheme.suprx
```

`*main` is the home screen; the other two are the Settings app.

## Uninstalling

Remove those lines from `ur0:tai/config.txt` and reboot. Your themes keep working with their
normal stock look.

## Safety

- It never writes to the registry, `app.db`, `ur0:shell`, `vs0:` or your theme files. Its own
  files are in `ur0:data/vtatheme/`.
- To switch it off without uninstalling, make an empty file `ur0:data/vtatheme/disabled`;
  delete it to turn the plugin back on.

## Building

You need the [VitaSDK](https://vitasdk.org).

```
git clone --recursive https://github.com/Slyfalco/vtatheme
cd vtatheme
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Add `-DVTA_DEV=ON` for a development build: it switches itself off for the next boot when the
home screen crashes while it's starting (releases are tested on the Vita and don't do this).

This gives `build/vtatheme.suprx`.

## Credits

It reuses work from engram-vita (home screen animations and the Settings rows), psp2wpp and
psp2waveviewer (the wave data), all MIT, and builds against ScePaf-RE's headers. See
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## How this was made

Parts of this project's code and documentation were generated with AI (Claude Code, by
Anthropic). I designed the plugin and decided how everything should work and look, directed the
work step by step, reviewed what was produced, and changed or fixed the code myself wherever it
needed it.

Every feature was tested on a real PS Vita on firmware 3.60.

## License

MIT. See [LICENSE](LICENSE).
