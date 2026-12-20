# theme.xml reference

This page lists everything vtatheme reads from a custom theme's `theme.xml`: every element and
attribute, the value formats, the defaults, and what happens to values that are out of range.

A theme that uses these still works without the plugin. The Vita ignores the extra elements and
shows the theme the stock way: the background images, the stock waves named in `m_waveType`, and
the stock icons.

You don't have to write any of this by hand. VitaTheme Architect's Plugin Studio writes all of it
for you. This page is for people who want to know exactly what the plugin accepts, or who edit
`theme.xml` themselves.

## Where things go

Plugin data lives in two places:

- **Per background** (per home page): extra children inside each `BackgroundParam`.
- **Theme-wide**: one `m_vtaExtensions` element inside `HomeProperty`.

A minimal example with one background that uses a custom wave, one effect and a scroll animation:

```xml
<?xml version="1.0" encoding="utf-8"?>
<theme format-ver="01.00" package="0">
  <HomeProperty>
    <m_bgParam>
      <BackgroundParam>
        <m_imageFilePath>br1.png</m_imageFilePath>
        <m_thumbnailFilePath>tbr1.png</m_thumbnailFilePath>
        <m_waveType>12</m_waveType>
        <m_fontColor>ffffffff</m_fontColor>
        <m_fontShadow>1</m_fontShadow>
        <!-- read by the plugin -->
        <m_customWave>1</m_customWave>
        <m_effects>1</m_effects>
        <m_scrollAnimation>1</m_scrollAnimation>
      </BackgroundParam>
    </m_bgParam>
    <!-- the stock icon elements (m_browser, m_settings, ...) stay as they are -->
    <m_vtaExtensions themeId="my-theme">
      <m_customWaves>
        <CustomWave id="1" basedOn="stock:12">
          <Material>
            <color r="1.0" g="0.55" b="0.2" a="1.0"/>
          </Material>
        </CustomWave>
      </m_customWaves>
      <m_customAnimations>
        <ScrollAnimation id="1" effects="cascade"/>
      </m_customAnimations>
      <m_effects>
        <Effect id="1" image="sparkle.png">
          <Emitter max="12" rate="3" size="12 20"/>
        </Effect>
      </m_effects>
    </m_vtaExtensions>
  </HomeProperty>
  <!-- InfomationBarProperty, InfomationProperty, StartScreenProperty as usual -->
</theme>
```

The plugin looks for `theme` > `HomeProperty` > `m_vtaExtensions`. If there is no
`m_vtaExtensions`, the plugin does nothing for that theme, even if a `BackgroundParam` has plugin
children.

## How the file is read

The plugin uses a small, forgiving reader rather than a full XML parser. Things worth knowing:

- `theme.xml` must be at most 512 KB, or the plugin won't read it.
- Comments (`<!-- ... -->`) are ignored. Unknown elements and attributes are skipped.
- An invalid value only drops that value. The rest of the element is still used.
- Element and attribute names are case-sensitive.
- Where the plugin looks for one element (for example `m_customWaves` or a background's
  `m_effects`), it uses the first one it finds at that level. Later duplicates are ignored.
- Attribute values can use double or single quotes. A malformed attribute (no `=`, or an unquoted
  value) stops the reading of that element's attributes, so the attributes after it are lost.
- Text is used exactly as written. Entities such as `&amp;` are not decoded, so keep file names to
  plain characters.

### Values

| Kind | Format |
|---|---|
| Whole number | An optional `-`, then up to 9 digits, and nothing else (no `+`, no decimal point). Used for ids, `m_waveType` and similar. |
| Number | An optional sign, digits, an optional fraction (`.5` and `5.` both work) and an optional exponent (`1e3`). It must be between -10,000,000 and 10,000,000. Anything else is invalid. |
| Number list | Numbers separated by spaces (not commas). Reading stops at the first thing that isn't a number. |
| Range | `"min max"`. One number sets both. Anything else keeps the default. |
| Colour | `"r g b"`, three numbers from 0 to 1. Fewer than three numbers keeps the default; each number is clamped to 0..1. |
| Word | One of a fixed set of words, matched exactly. An unknown word counts as not written. |

In the tables below, **ignored** means an out-of-range value is dropped and the default stays.
**Clamped** means it is pulled into the range.

### Screen units

Effects use pixels on the 960 x 544 screen, with the origin at the top left and y going down.
Angles are in degrees.

### Music bands

Several settings follow the theme's background music. They name a band, usually followed by
numbers: `"band amount"`. The bands are:

| Band | Meaning |
|---|---|
| `level` | Overall loudness, 0..1, measured against the song's loudest part, so light parts stay lower than heavy ones |
| `bass`, `mid`, `treble` | Loudness in that range, 0..1 |
| `beat` | On a beat, as strong as the bass is loud then (up to 1), then falls away |
| `peak` | On any loud hit in the music (a drum, a drop), as strong as the music is loud then (up to 1), then falls away quickly |
| `bar0` to `bar15` | 16 frequency bars from low to high (`bar05` also works) |

An unknown band name means the setting is off. The numbers after the band are clamped to -1..10
before any per-setting limit is applied. Numbers you leave out keep the setting's default.

The Vita owner can turn music following off in the plugin's settings, so treat it as a bonus.

## When the plugin is active

After reading, the plugin only treats a theme as a plugin theme if at least one of these is true:

- a background uses a custom wave that loaded,
- a background lists an effect that loaded,
- there is at least one usable `ScrollAnimation`,
- `MotionDepth` is on, or `IconLayout` uses a layout other than `grid` (for the home screen or
  folders),
- `AppPageAnimation` does something,
- a system icon is set,
- `MusicUI` follows the music with at least one of its settings.

So a theme whose plugin block only has custom waves that no background uses is treated as having
no plugin data.

## Per background: BackgroundParam

These go inside each `BackgroundParam` in `HomeProperty/m_bgParam`, next to the stock children.
The plugin reads up to 16 `BackgroundParam` entries, in order.

| Element | Value | Default | Notes |
|---|---|---|---|
| `m_imageFilePath` | stock | | Read so the plugin can match the background to its home page. |
| `m_waveType` | whole number | | Stock. A custom wave on this background needs a valid `m_waveType` from 0 to 30; without one the custom wave is dropped. The stock wave is also what shows without the plugin. |
| `m_customWave` | whole number | 0 (none) | The `id` of a `CustomWave`. An id that doesn't match a loaded custom wave is dropped. |
| `m_effects` | number list | none | Ids of `Effect`s to show on this background. Only the first 4 numbers are read. Each must be from 1 to 999 (a fraction is cut off); others are dropped, as are ids that don't match a loaded effect. |
| `m_scrollAnimation` | whole number | the theme's default | `0` for the stock scroll, or the `id` of a `ScrollAnimation`. A missing, negative or invalid value uses the default set by `m_customAnimations scroll=`. |
| `m_hideImage` | whole number | 0 | `1`: with the plugin, the background image is not shown and the page's wave-layer effects (a `WaveRender`, or effects with `attach="background" depth="behindImage"`) are drawn on black instead. The image is still the fallback without the plugin. It only applies when the page has such an effect. |

A background never shows a custom wave together with an effect that replaces the wave. If a
background names a custom wave and also lists an effect that hides the wave and is attached to
the background (see `hideWave` and `attach` under Effects), the custom wave is dropped from that
background.

```xml
<BackgroundParam>
  <m_imageFilePath>br2.png</m_imageFilePath>
  <m_thumbnailFilePath>tbr2.png</m_thumbnailFilePath>
  <m_waveType>3</m_waveType>
  <m_effects>2 5</m_effects>
  <m_hideImage>1</m_hideImage>
  <m_scrollAnimation>0</m_scrollAnimation>
</BackgroundParam>
```

## Theme-wide: m_vtaExtensions

```xml
<m_vtaExtensions themeId="...">
  <m_customWaves>...</m_customWaves>
  <m_customAnimations>...</m_customAnimations>
  <m_effects>...</m_effects>
  <MusicUI .../>
  <m_systemIcons>...</m_systemIcons>
</m_vtaExtensions>
```

The children can come in any order. `themeId` is read (up to 63 characters), but nothing depends
on it at the moment.

## Custom waves: m_customWaves

A custom wave is one of the Vita's own stock waves with some values changed. The plugin reads the
stock wave's values from the Vita, then applies only what you write.

```xml
<m_customWaves>
  <CustomWave id="1" basedOn="stock:5">
    <Selector>
      <color0 r="0.9" g="0.3" b="0.5" a="1"/>
    </Selector>
    <Fog index="1">
      <d_scale>0.8</d_scale>
    </Fog>
    <WaveInstance>
      <scale x="1.2" y="1.0" z="1.0" w="1.0"/>
    </WaveInstance>
    <Music section="WaveInstance" field="scale" band="bass" add="0 0.4 0"/>
  </CustomWave>
</m_customWaves>
```

Up to 16 `CustomWave` elements are read.

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `id` | whole number above 0 | required | Without a valid id the wave is skipped. |
| `basedOn` | `stock:N`, N from 0 to 30 | `stock:0` | The stock wave to start from. Any other value, or N out of range, means `stock:0`. |

Other attributes (such as `name`) are ignored by the plugin. If the stock wave can't be read on
the Vita, the custom wave is skipped.

A custom wave that writes every field doesn't depend on its stock wave at all; `basedOn` then only
matters for fields left out. VitaTheme Architect writes custom waves this way, starting from a
preset.

Custom waves that no background uses are still loaded and offered in the home screen's
background picker.

### Sections and fields

A `CustomWave` contains section elements, and each section contains field elements. A section can
appear more than once; they are applied in order, so later values win. `Fog` has two blocks:
`index="1"` selects the second one, anything else (or no `index`) the first.

Fields marked **4** hold four numbers. Write one number for every other field.

| Section | Fields |
|---|---|
| `Selector` | `color0` 4, `color1` 4 |
| `Material` | `color` 4, `diffuse_coeff`, `specular_coeff`, `specular_power`, `fresnel_front`, `fresnel_control`, `fresnel_coeff`, `refraction_coeff`, `refraction_amount`, `second_reflection` |
| `PointLightSphere` | `theta_phi` 4, `attn` 4 (a b c d), `ambient_color` 4, `diffuse_color` 4, `distance`, `fade` |
| `Fog` | `color` 4, `density` 4 (a b c d), `light_color` 4, `d_scale`, `d_offset` |
| `Sky` | `theta_phi` 4, `sun_color` 4, `zenith_color` 4, `horizon_color` 4, `distance`, `sun_power`, `sun_control`, `wave_fog_alpha`, `radius`, `xscale`, `side_angle`, `horizon_angle`, `horizon_blend_range`, `horizon_curvature`, `sky_blend_start`, `sky_blend_range`, `pos_distortion_scale`, `grad_distortion_scale`, `horizon_distortion_scale` |
| `FFTWave` | `gravity`, `A`, `logA`, `patch_size`, `wind_speed`, `wind_dir`, `time_step` |
| `WaveInstance` | `translation` 4, `rotation` 4, `scale` 4, `center_color` 4, `edge_color` 4, `cross_section` 4, `cross_section_flat` 4, `distortion_scale`, `global_scale`, `uv_scale`, `uv_rotate`, `center_power`, `edge_power`, `decay`, `shadow_nor_blend` |
| `WaveRenderer` | `edge_fog` 4, `pitch_max`, `pitch_rest`, `pitch_min`, `pitch_debug`, `roll_max`, `roll_max_zone`, `zoom`, `camera_chase` |

Field names that don't belong to the section are ignored.

`FFTWave` `time_step` is the wave's speed. 0.025 is the speed every stock wave moves at, whatever
time_step its stock values hold: the Vita itself never moves a wave by that value. The plugin moves
a custom wave by its own `time_step` when it differs from its stock wave's, and at the stock speed
when it is the same. `gravity` and `patch_size` change the wave's shape, not its speed.

### Writing a field

A field can be written in three ways. The plugin uses the first that applies:

1. `values="v0 v1 v2 v3"`: up to four numbers, in order. Reading stops at the first invalid one.
   When `values` is present, the other forms are not looked at.
2. Component attributes. Most fields take `r g b a` and also `x y z w` (both name the same four
   components; if both are written, `x y z w` wins). `attn` and `density` take `a b c d` only.
   You can write just some components; the others keep the stock value.
3. A single number as the element's text: `<zoom>1.1</zoom>`. This sets the first component.

On a one-number field, only write one value. Extra values (a second number in `values`, or `y`,
`z`, `w`) go into the fields that follow it.

### Music in a custom wave

`<Music section="..." field="..." band="..." add="..."/>` makes a field follow the music: every
frame, `add` times the band's value is added to the field while the wave is on screen. Up to 8
`Music` elements per custom wave are used.

| Attribute | Value | Notes |
|---|---|---|
| `section` | a section name | Required. `Fog` always means the first fog block here. |
| `field` | a field of that section | Required. |
| `band` | a music band | Required. Numbers after the band name are not used here. |
| `add` | 1 to 4 numbers | Required. One number per component, each clamped to -100..100. |

A `Music` element missing any of these is ignored.

## Animations: m_customAnimations

```xml
<m_customAnimations scroll="1">
  <ScrollAnimation id="1" effects="cascade fade" random="1" ease="out"/>
  <ScrollAnimation id="2" effects="cube_out" intensity="0.6" tilt="0"/>
  <MotionDepth style="float" strength="subtle"/>
  <IconLayout layout="book" strength="normal" folders="grid"/>
  <AppPageAnimation effects="cube_in"/>
</m_customAnimations>
```

`scroll` on `m_customAnimations` is the default scroll animation for every background that doesn't
set its own `m_scrollAnimation`: a `ScrollAnimation` id, or `0` (the default) for the stock scroll.

### ScrollAnimation

How the home screen icons move while you scroll between pages. Up to 8 are read. One is kept only
if it has a valid `id` (a whole number above 0) and does something: at least one known effect, or
a `fadeOut` or `fadeIn`.

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `id` | whole number above 0 | required | |
| `effects` | space-separated names | none | Up to 4 known names are used, applied in order. Unknown names are skipped. Names: `stay_put`, `stairs`, `cascade`, `wave`, `chomp`, `vortex`, `scatter`, `cube_out`, `cube_in`, `hinge`, `card`, `blinds`, `spin`, `shrink`, `fade`. |
| `random` | `1` | off | One of the listed effects per swipe, instead of all of them. |
| `intensity` | 0..2 | 1 | Ignored when out of range. |
| `fadeOut` | `during`, `landing` | none | The page you leave fades out during the swipe, or as the next page lands. |
| `fadeIn` | `during`, `landing` | none | The page you go to fades in during the swipe, or as it lands. |
| `tilt` | `0` | on | `0` flattens the icons instead of turning them in 3D. |
| `ease` | `linear`, `in`, `out`, `inOut`, `outBack` | `linear` | How the swipe's progress is shaped. |
| `spread` | 0..0.9 | 0.5 | For `stairs` and `cascade`: how far apart the icons leave. Ignored when out of range. |
| `perspective` | 300..5000 | 1000 | The 3D eye distance in pixels; nearer is deeper. Ignored when out of range. |
| `overlapFade` | `0` | on | `0` stops icons fading as they pass into the other page's half. |

### MotionDepth

The home screen icons follow the Vita's tilt. Without this element it's off.

| Attribute | Value | Default |
|---|---|---|
| `style` | `off`, `float`, `turn`, `both` | `float` |
| `strength` | `subtle`, `normal`, `strong`, `max` (or `0` to `3`) | `normal` |

### IconLayout

How the home screen icons, and the icons in an open folder, are laid out.

| Attribute | Value | Default |
|---|---|---|
| `layout` | `grid`, `book`, `sphere`, `sphereInside` | `grid` (stock) |
| `strength` | `subtle`, `normal`, `strong`, `max` (or `0` to `3`) | `normal` |
| `folders` | `grid`, `book`, `sphere`, `sphereInside` | `grid` (stock) |
| `folderStrength` | `subtle`, `normal`, `strong`, `max` (or `0` to `3`) | `normal` |

### AppPageAnimation

How the LiveArea pages turn as you swipe between them. It takes the same attributes as
`ScrollAnimation` except `id`, but only the effects `cube_in` and `shrink` are accepted here;
other names are dropped.

Instead of the effects, you can describe the swipe by hand with keyframes. When there are keys,
they are used instead of the effects.

```xml
<AppPageAnimation>
  <Forward>
    <Leaving>
      <Key at="0"/>
      <Key at="1" x="-200" alpha="0" ease="in"/>
    </Leaving>
    <Arriving>
      <Key at="0" scale="0.8" alpha="0"/>
      <Key at="1" scale="1" alpha="1" ease="out"/>
    </Arriving>
  </Forward>
</AppPageAnimation>
```

`Forward` is the swipe towards the apps (the page on the right comes in), `Back` the other way.
Each holds a `Leaving` track (the page going away) and an `Arriving` track (the page coming in).
If you write only one direction, the other is the same mirrored (x and the y and z turns flipped).

Each track takes up to 8 `Key` elements. A key only sets what it lists; the rest carry over from
the key before. The first key starts from: no offset, scale 1, no turn, alpha 1, slide 1, linear.

| Attribute | Value | Notes |
|---|---|---|
| `at` | 0..1 | Required: the swipe's progress (0 starts, 1 has landed). A key without a valid `at`, or with an `at` lower than the key before, is skipped. |
| `x`, `y` | pixels | Offset from where the page would be. x goes right, y goes **up**. Clamped to -2000..2000. |
| `scale` | | Clamped to 0..4. |
| `rotX`, `rotY`, `rotZ` | degrees | Clamped to -360..360. |
| `alpha` | | Clamped to 0..1. |
| `slide` | | How much the page follows the swipe: 1 as stock, 0 stays put. Clamped to -1..2. |
| `ease` | `linear`, `in`, `out`, `inOut`, `outBack`, `step` | The curve into this key. An unknown word means `linear`. |

## Effects: m_effects

Effects are pictures, particles, animations, videos, music bars and the plugin's own drawn waves.
Each `Effect` is defined once here and shown on a background by listing its id in that
background's `m_effects`.

```xml
<m_effects>
  <Effect id="1" image="petal.png" depth="front">
    <Emitter max="20" rate="5" area="0 -20 960 0" angle="260 280" speed="20 50" spin="-90 90"/>
  </Effect>
  <Effect id="2" image="glow_00.png" frames="8" fps="12" frameLoop="pingpong">
    <Track loop="pingpong">
      <Key t="0" x="200" y="150" size="64"/>
      <Key t="4" x="760" y="150" ease="inOut"/>
    </Track>
  </Effect>
</m_effects>
```

Up to 32 effects are read. An effect that no background lists is only kept if it is a
`WaveRender` or a full-screen backdrop (see below), since those can be picked in the home screen's
background picker. Other unused effects are skipped and don't take a place.

### Effect attributes

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `id` | whole number above 0 | required | To list it in a background's `m_effects`, keep it below 1000. |
| `image` | file name | required | A file inside the theme folder, up to 63 characters. Rejected if it contains `..` or `:`, or starts with `/`. Not needed for a `WaveRender`. PNG works; `.dds` and `.gxt` pictures and `.vtv` videos (made by VitaTheme Architect) are also loaded. |
| `depth` | `front`, `behindImage` | behind the icons | `front`: in front of the icons. `behindImage`: only with `attach="background"`; behind the background image, in front of the wave. |
| `attach` | `page`, `background` | `page`, or `background` when `hideWave="1"` | `page` scrolls with its page. `background` stays still like the wave, in front of the background image. Any value other than `background` means `page`. |
| `hideWave` | `1` | off | The page's wave is off while this shows. |
| `frames` | whole number | 1 | An animated picture: `image` names frame 0 and the number before its extension counts up for the rest, keeping its width (`glow_00.png`, `glow_01.png`, ...). The name must end in 1 to 6 digits. Clamped to 1..24, or 1..9000 with `stream="1"`. |
| `fps` | 0.1..60 | 10 | Frames a second. Ignored when out of range. |
| `frameLoop` | `pingpong` | repeat | Frames forwards then back. |
| `stream` | `1` | off | The frames are read from the memory card as they play (for long animations). |
| `start` | `afterFade` | off | Held still while the page fades in, then it starts moving. |
| `prewarm` | `0` | on | By default a page appears with the effect already mid-flight. `0` starts it empty. |
| `pulse` | `"band size alpha"` | off | Music: the size is scaled by `1 + size x value` and the alpha by `1 - alpha + alpha x value`. `alpha` is capped at 1. |
| `musicRate` | `"band amount"` | off | Music: particles are spawned faster with the band. |
| `tile` | `1` | off | Tracks only: the picture repeats to fill the screen. |
| `scroll` | `"x y"` | `0 0` | Tracks only: pixels a second the picture (or its tiling) moves, x right, y down. Both numbers are needed, each -2000..2000, or it's ignored. |

An effect is one of four kinds, decided by its children:

1. **Particles**: it has an `Emitter`. An effect with an `image` and none of the children below is
   also a particle effect, using the default emitter.
2. **Bars**: no `Emitter`, and a `Bars` child.
3. **Tracks**: no `Emitter` or `Bars`, and at least one usable `Track`.
4. **WaveRender**: it has a `WaveRender` child. This wins over the other kinds.

### Emitter

Particles: copies of the picture spawned in an area that move, spin, grow and fade. The defaults
give a gentle drift up from the bottom edge.

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `max` | 1..32 | 16 | Particles alive at once. Ignored when out of range. |
| `rate` | 0..200 | 4 | Spawned per second. Ignored when out of range. |
| `life` | range, seconds | `3 5` | Each value must be 0.05..120, or it becomes 4. |
| `area` | `"x y w h"` | `0 544 960 0` | The spawn rectangle. All four numbers are needed. |
| `speed` | range, px/s | `30 60` | |
| `angle` | range, degrees | `80 100` | 0 is right, 90 is up. |
| `gravity` | `"x y"`, px/s² | `0 0` | x right, y down. Both numbers are needed. |
| `size` | range, px | `16 24` | Size at spawn. Each value must be 1..256, or it becomes 16. |
| `grow` | 0..20 | 1 | Size multiplier at the end of life. Ignored when out of range. |
| `spin` | range, degrees/s | `0 0` | |
| `alpha` | range | `1 0` | Opacity at birth and at death, each clamped to 0..1. |
| `fadeIn` | 0..10 seconds | 0.3 | Each particle's fade in from 0. Ignored when out of range. |
| `color` | colour | `1 1 1` | Multiplies the picture. |

### Bars

A music visualiser: one stretched copy of the picture per bar, with heights from the music.

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `count` | 1..32 | 16 | Ignored when out of range. |
| `area` | `"x y w h"` | `80 300 800 200` | All four numbers are needed; w must be above 0 and up to 4000, h above 0 and up to 2000. |
| `gap` | 0..0.9 | 0.25 | The part of each bar's slot left empty. Ignored when out of range. |
| `mirror` | `1` | off | Bars grow both ways from the middle instead of standing on the bottom edge. |
| `alpha` | 0..1 | 1 | Ignored when out of range. |
| `color` | colour | `1 1 1` | |

### Track

A picture moved along keyframes. An effect takes up to 4 `Track` elements; a track without a usable
key is skipped. Each copy of a track is one sprite, and an effect has at most 32, so `copies` is
cut down when the tracks would need more.

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `loop` | `pingpong`, `once` | repeat | |
| `copies` | 1..8 | 1 | Copies of the track, each `offset` seconds later. Ignored when out of range. |
| `offset` | 0..600 seconds | 0 | Ignored when out of range. |

Each track takes up to 12 `Key` elements. A key only sets what it lists; the rest carry over from
the key before. The first key starts from: x 480, y 272 (the centre), size 32, no rotation,
alpha 1, white, linear.

| Attribute | Value | Notes |
|---|---|---|
| `t` | 0..3600 seconds | Required. A key without a valid `t`, or with a `t` lower than the key before, is skipped. |
| `x`, `y` | pixels | The picture's centre. Clamped to -2000..3000. |
| `size` | `"w"` or `"w h"`, pixels | One number sets both. Clamped to 0..2048. |
| `rot` | degrees, clockwise | Clamped to -36000..36000. |
| `alpha` | | Clamped to 0..1. |
| `color` | colour | Multiplies the picture. Needs all three numbers. |
| `ease` | `linear`, `in`, `out`, `inOut`, `step` | The easing from this key to the next. An unknown word means `linear`. |

With `tile="1"`, the first track's key sizes set the tile size (keys smaller than 8 px either way
are not counted).

### Full-screen backdrops

A track effect attached to the background (not tiled, without `hideWave`) whose first track keeps
the picture over the whole screen at full alpha in every key is treated as a backdrop. "Whole
screen" means the picture reaches from x 1 or less to 959 or more, and from y 33 or less (the
status bar may stay uncovered) to 543 or more. If the picture file has no see-through colours, the
stock wave is turned off on that page, since it could never be seen. A backdrop can be picked in
the home screen's background picker even when no background lists it.

### WaveRender

The plugin's own wave, drawn in the stock wave's place. An effect with a `WaveRender` always:

- turns the stock wave off on its page, whatever else is written,
- sits on the wave layer, behind the background image,
- is a single, non-tiled, non-streamed picture.

It's drawn at half resolution and shown at double size. It doesn't need an `image`.

```xml
<Effect id="3">
  <WaveRender area="0 150 960 320" color="0.3 0.5 1" edge="0.85 0.92 1" music="bass 0.5">
    <Sky top="0.02 0.03 0.12" horizon="0.1 0.18 0.45" bottom="0.03 0.05 0.18"/>
    <Layer style="ribbon" alpha="0.2"/>
    <Layer style="line" waves="1.5" speed="-0.6" glow="1"/>
  </WaveRender>
</Effect>
```

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `area` | `"x y w h"` | `0 150 960 320` | All four numbers are needed, w 64..960 and h 32..544, or the default stays. |
| `blend` | `add` | off | Light adds up where layers cross. |
| `intro` | `psp` | off | Plays the PSP's start-up once after a boot or theme change, the first time the wave shows on the home screen (after the lock screen): the background is there at once and the wave is one long hump that races right (a whole wave passes in about a second, flattening while it is fastest), slows to a creep by about 2.5 seconds, then carries on as the PSP's idle wave: the same long wave drifting slowly right for good (three quarters of the look; the layers' own shapes the rest, so it stays lively). Its outline is played back from measurements of a real PSP. Swiping to it from another WaveRender page morphs that wave into the start-up's first moment, then the start-up plays. |
| `layers` | 1..4 | 3 | Only used when there are no `Layer` children. Ignored when out of range. |

The `WaveRender` element also takes every layer attribute below; those are the defaults for all
its layers. Up to 4 `Layer` children are read, drawn back to front, and each one changes only what
it lists. Each layer's `phase` is shifted by 1.7 per layer before its own attributes apply.

Without `Layer` children, the `WaveRender` draws `layers` copies of its settings, each a little
different: faster, with more waves across, and fainter towards the back.

#### Layer attributes

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `style` | `ribbon`, `line`, `fill`, `fillUp`, `dots`, `bars`, `sheet`, `sparkle`, `surface`, `crest`, `crestUp` | `ribbon` | `fill` fills under the curve, `fillUp` above it. `sparkle`: 4 × `count` specks born on the curve that drift away from it and fade as they age (`thickness` sets their size). `surface`: a see-through sheet `count` strips deep (6..48), drawn as light, so it glows where it folds; `thickness` is how soft the folds are, `tilt` how far the whole sheet slowly rocks its slope. `crest`: a thin bright line whose light falls away below it over `thickness` × 4 of the height; `crestUp` the same, falling away above. |
| `shape` | `sine`, `saw`, `square`, `triangle`, `noise`, `flat`, `spectrum`, `spectrumMid` | `sine` | The curve. `spectrum` and `spectrumMid` follow the live music bars. |
| `mirror` | 0..1 | 0 | 0.5 or more adds a reflected copy around the centre line. |
| `count` | 2..64 | 24 | Dots or bars across. |
| `color` | colour | `0.3 0.5 1` | The body. |
| `edge` | colour | `0.85 0.92 1` | The edge glow. |
| `color2`, `edge2` | colour | `color`, `edge` | The colours it shifts towards (`colorCycle`, `colorMusic`). Setting either one starts both from `color` and `edge`. |
| `colorEnd`, `edgeEnd` | colour | off | The colours at the right end; the wave fades from `color`/`edge` along its length. Setting either one starts both from `color` and `edge`. |
| `colorCycle` | 0..600 seconds | 0 (off) | Time to shift to the second colours and back. |
| `alpha` | 0..1 | 0.3 | Body opacity. |
| `glow` | 0..1 | 0.9 | Edge glow opacity. |
| `height` | 0..0.5 | 0.22 | The swing, as a fraction of the area's height. |
| `thickness` | 0.01..0.5 | 0.1 | As a fraction of the area's height. |
| `speed` | -10..10 | 1 | Negative goes the other way. |
| `waves` | 0.1..8 | 1 | Waves across. |
| `phase` | -100..100 | 0 | Radians added to the shape. |
| `y` | 0..1 | 0.5 | The centre line, 0 at the top of the area to 1 at the bottom. |
| `rise` | -1..1 | 0 | The centre line slants, as a fraction of the height, left to right. |
| `tilt` | -1..1 | 0 | One end bigger than the other (perspective). |
| `twist` | 0..8 | 1 | `sheet`: folds across the picture. |
| `strands` | 0..32 | 0 | `sheet`: thin light lines along it. |
| `music` | `"band amount"` | off | The swing grows with the band. |
| `glowMusic` | `"band amount"` | off | The edges brighten with the band. |
| `colorMusic` | `"band amount"` | off | Shifts towards `color2`/`edge2` with the band. |
| `ripple` | `"band amount"` | off | A bump runs out along the wave on each hit. |
| `speedMusic` | `"band amount"` | off | Flows faster with the band. |

Numbers out of range are ignored (the default stays); colours are clamped.

#### Sky

An optional `Sky` child of `WaveRender` draws a gradient behind the wave, so the screen isn't just
black. It takes one more of the 32 effect places; if there's no room left, there is no sky.

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `top` | colour | `0.02 0.03 0.12` | |
| `horizon` | colour | `0.1 0.18 0.45` | |
| `bottom` | colour | `0.03 0.05 0.18` | |
| `at` | 0.01..0.99 | 0.6 | Where the horizon colour is, 0 top to 1 bottom. Ignored when out of range. |
| `area` | `"x y w h"` | `0 0 960 544` | Numbers you leave out keep the default. |
| `music` | `"band amount"` | off | Brighter with the band. |
| `glow`, `glow2` | `"x y radius r g b"` | none | A soft round light added to the gradient: `x y` 0..1 of the area (may sit outside it), `radius` a fraction of its width (0..2), colour -1..1 (negative darkens). Round on the screen. |

## Music on the home screen: MusicUI

```xml
<MusicUI iconPulse="beat 0.1" iconTint="bass 0.4 1 0.6 0.8" statusTint="level 0.3 0.5 0.8 1" screenShake="peak 0.5"/>
```

| Attribute | Value | Default | Notes |
|---|---|---|---|
| `iconPulse` | `"band amount"` | off | The home icons pulse in size. `amount` is clamped to -0.3..0.3. |
| `iconTint` | `"band amount r g b"` | off | The home icons are tinted towards the colour. `amount` and each colour number are clamped to 0..1; the colour defaults to white. |
| `statusTint` | `"band amount r g b"` | off | The same for the status bar. |
| `screenShake` | `"band sensitivity"` | off | Each home page's icons shake together as one group. `sensitivity` is clamped to 0..1 (default 0.5); 1 shakes up to 16 pixels. The picture, its effects, the wave, status bar and page dots stay still. |

## System icons: m_systemIcons

Icons for four stock apps that a normal theme can't change.

```xml
<m_systemIcons>
  <m_store><m_iconFilePath>icon_store.png</m_iconFilePath></m_store>
  <m_welcomePark><m_iconFilePath>icon_welcomepark.png</m_iconFilePath></m_welcomePark>
  <m_panoramicCamera><m_iconFilePath>icon_panorama.png</m_iconFilePath></m_panoramicCamera>
  <m_packageInstaller><m_iconFilePath>icon_pkginstaller.png</m_iconFilePath></m_packageInstaller>
</m_systemIcons>
```

| Element | App |
|---|---|
| `m_store` | PlayStation Store |
| `m_welcomePark` | Welcome Park |
| `m_panoramicCamera` | Panorama Camera |
| `m_packageInstaller` | Package Installer |

Each is optional. `m_iconFilePath` is a file in the theme folder, 1 to 63 characters. The file must
be in the stock icon format, or the app keeps its normal icon:

- PNG, 128 x 128 pixels,
- 8-bit indexed colour (a palette image),
- at most 64 KB.

The plugin also finds these with a quick plain-text search early in boot, before it reads the
rest of the theme. Write the tags exactly as shown, with no attributes on them, and don't leave a
commented-out copy of the block in the file.
