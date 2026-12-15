# SingularXYZ RTK

---
version: alpha
name: SingularXYZ RTK
description: High-density GNSS engineering console in Google Settings and Pixel utility style — calm tonal clarity, outdoor sunlight legibility, and zero decorative noise.
colors:
  primary: "#435e91"
  surfaceTint: "#435e91"
  onPrimary: "#ffffff"
  primaryContainer: "#d8e2ff"
  onPrimaryContainer: "#2a4678"
  secondary: "#565e71"
  onSecondary: "#ffffff"
  secondaryContainer: "#dbe2f9"
  onSecondaryContainer: "#3f4759"
  tertiary: "#715574"
  onTertiary: "#ffffff"
  tertiaryContainer: "#fbd7fc"
  onTertiaryContainer: "#583e5b"
  error: "#ba1a1a"
  onError: "#ffffff"
  errorContainer: "#ffdad6"
  onErrorContainer: "#93000a"
  background: "#f9f9ff"
  onBackground: "#1a1b20"
  surface: "#f9f9ff"
  onSurface: "#1a1b20"
  surfaceVariant: "#e1e2ec"
  onSurfaceVariant: "#44474f"
  outline: "#74777f"
  outlineVariant: "#c4c6d0"
  shadow: "#000000"
  scrim: "#000000"
  inverseSurface: "#2f3036"
  inverseOnSurface: "#f0f0f7"
  inversePrimary: "#adc7ff"
  primaryFixed: "#d8e2ff"
  onPrimaryFixed: "#001a41"
  primaryFixedDim: "#adc7ff"
  onPrimaryFixedVariant: "#2a4678"
  secondaryFixed: "#dbe2f9"
  onSecondaryFixed: "#131b2c"
  secondaryFixedDim: "#bfc6dc"
  onSecondaryFixedVariant: "#3f4759"
  tertiaryFixed: "#fbd7fc"
  onTertiaryFixed: "#29132d"
  tertiaryFixedDim: "#debcdf"
  onTertiaryFixedVariant: "#583e5b"
  surfaceDim: "#d9d9e0"
  surfaceBright: "#f9f9ff"
  surfaceContainerLowest: "#ffffff"
  surfaceContainerLow: "#f3f3fa"
  surfaceContainer: "#ededf4"
  surfaceContainerHigh: "#e8e7ee"
  surfaceContainerHighest: "#e2e2e9"
typography:
  display-large:
    fontFamily: Google Sans
    fontSize: 48px
    fontWeight: 400
    lineHeight: 1.1
  display-medium:
    fontFamily: Google Sans
    fontSize: 40px
    fontWeight: 400
    lineHeight: 1.1
  display-small:
    fontFamily: Google Sans
    fontSize: 34px
    fontWeight: 400
    lineHeight: 1.1
  headline-large:
    fontFamily: Google Sans
    fontSize: 29px
    fontWeight: 400
    lineHeight: 1.2
  headline-medium:
    fontFamily: Google Sans
    fontSize: 25px
    fontWeight: 400
    lineHeight: 1.2
  headline-small:
    fontFamily: Google Sans
    fontSize: 21px
    fontWeight: 400
    lineHeight: 1.2
  title-large:
    fontFamily: Google Sans
    fontSize: 18px
    fontWeight: 500
    lineHeight: 1.2
  title-medium:
    fontFamily: Google Sans
    fontSize: 15px
    fontWeight: 500
    lineHeight: 1.2
  title-small:
    fontFamily: Google Sans
    fontSize: 13px
    fontWeight: 500
    lineHeight: 1.2
  body-large:
    fontFamily: Roboto
    fontSize: 15px
    fontWeight: 400
    lineHeight: 1.5
  body-medium:
    fontFamily: Roboto
    fontSize: 13px
    fontWeight: 400
    lineHeight: 1.5
  body-small:
    fontFamily: Roboto
    fontSize: 11px
    fontWeight: 400
    lineHeight: 1.5
  label-large:
    fontFamily: Roboto
    fontSize: 13px
    fontWeight: 500
    lineHeight: 1.4
  label-medium:
    fontFamily: Roboto
    fontSize: 11px
    fontWeight: 500
    lineHeight: 1.4
  label-small:
    fontFamily: Roboto
    fontSize: 9px
    fontWeight: 500
    lineHeight: 1.4
rounded:
  xs: 4px
  sm: 8px
  md: 12px
  lg: 16px
  xl: 24px
  full: 9999px
spacing:
  xs: 4px
  sm: 8px
  md: 16px
  lg: 24px
  xl: 48px
components:
  button-primary:
    backgroundColor: "{colors.primary}"
    textColor: "{colors.onPrimary}"
    typography: "{typography.label-large}"
    rounded: "{rounded.full}"
    padding: "{spacing.md}"
    height: "40px"
  button-primary-hover:
    backgroundColor: "{colors.primary}"
    textColor: "{colors.onPrimary}"
    stateLayer: "{colors.onPrimary}"
    stateLayerOpacity: "8%"
  button-primary-pressed:
    backgroundColor: "{colors.primary}"
    textColor: "{colors.onPrimary}"
    stateLayer: "{colors.onPrimary}"
    stateLayerOpacity: "10%"
  button-primary-disabled:
    backgroundColor: "{colors.onSurface}"
    backgroundOpacity: "12%"
    textColor: "{colors.onSurface}"
    textOpacity: "38%"
  button-secondary:
    backgroundColor: "{colors.secondaryContainer}"
    textColor: "{colors.onSecondaryContainer}"
    typography: "{typography.label-large}"
    rounded: "{rounded.full}"
    padding: "{spacing.md}"
    height: "40px"
  button-secondary-hover:
    backgroundColor: "{colors.secondaryContainer}"
    textColor: "{colors.onSecondaryContainer}"
    stateLayer: "{colors.onSecondaryContainer}"
    stateLayerOpacity: "8%"
  button-text:
    backgroundColor: "transparent"
    textColor: "{colors.primary}"
    typography: "{typography.label-large}"
    rounded: "{rounded.full}"
    padding: "{spacing.sm}"
    height: "40px"
  button-text-hover:
    backgroundColor: "transparent"
    textColor: "{colors.primary}"
    stateLayer: "{colors.primary}"
    stateLayerOpacity: "8%"
  input-field:
    backgroundColor: "{colors.surfaceContainerHighest}"
    textColor: "{colors.onSurface}"
    typography: "{typography.body-large}"
    rounded: "{rounded.xs}"
    padding: "{spacing.md}"
    height: "56px"
    outlineColor: "{colors.outline}"
    outlineWidth: "1px"
  input-field-focused:
    backgroundColor: "{colors.surfaceContainerHighest}"
    textColor: "{colors.onSurface}"
    outlineColor: "{colors.primary}"
    outlineWidth: "2px"
  input-field-error:
    backgroundColor: "{colors.surfaceContainerHighest}"
    textColor: "{colors.error}"
    outlineColor: "{colors.error}"
    outlineWidth: "2px"
  input-field-disabled:
    backgroundColor: "{colors.onSurface}"
    backgroundOpacity: "4%"
    textColor: "{colors.onSurface}"
    textOpacity: "38%"
    outlineColor: "{colors.onSurface}"
    outlineOpacity: "12%"
    outlineWidth: "1px"
  card:
    backgroundColor: "{colors.surfaceContainerLow}"
    textColor: "{colors.onSurface}"
    rounded: "{rounded.md}"
    padding: "{spacing.md}"
  chip:
    backgroundColor: "{colors.surfaceContainerLow}"
    textColor: "{colors.onSurfaceVariant}"
    typography: "{typography.label-large}"
    rounded: "{rounded.sm}"
    padding: "{spacing.sm}"
    height: "32px"
  chip-selected:
    backgroundColor: "{colors.secondaryContainer}"
    textColor: "{colors.onSecondaryContainer}"
  tooltip:
    backgroundColor: "{colors.inverseSurface}"
    textColor: "{colors.inverseOnSurface}"
    typography: "{typography.body-small}"
    rounded: "{rounded.xs}"
    padding: "{spacing.sm}"
---

## Overview

SingularXYZ RTK is an offline-first embedded configuration and telemetry console served directly by an ESP32 GNSS receiver over its local SoftAP (`192.168.10.12`). Field surveyors and firmware engineers open it on phones in direct sunlight to verify RTK fix convergence and correction links, and on laptops at the bench to tune NMEA/RTCM output catalogs, 4G NTRIP casters, geofences, certificates, and OTA updates. The interface borrows the calm discipline of Google Settings and Pixel system utilities: quiet tonal surfaces, high information density without visual crowding, and strict separation between live telemetry readouts and transactional configuration controls.

Status always leads configuration. On every screen the top bar and overview strip answer whether the receiver is connected, locked to a `FIXED` solution, holding sufficient accuracy, and receiving fresh RTCM corrections before asking the user to edit a single setting. Light mode is the primary scheme because high-reflectance cool-tinted paper (`surface`, `#f9f9ff`) holds contrast outdoors; dark mode (`#111318`) is a first-class companion for night-time field surveys and lab benches. Visual assets are strictly functional vector telemetry — polar skyplots, C/N₀ signal bars, ENU scatter plots, and geofence polygons — with zero photography, gradients, or external network requests, staying inside the ESP32 `98,304 B` zopfli single-file budget and Safari 12 CSS baseline.

- **Main color scheme:** Light
- **Design framework:** Material Design 3
- **Iconography:** Inline Lucide SVG geometry (`1.8px` stroke, `currentColor`, Material Symbols Rounded visual grammar; zero external icon font requests)
- **Image style:** Technical vector telemetry only — SVG skyplots, C/N₀ signal bars, ENU scatter plots, and geofence polygons; no photography, gradients, or decorative illustrations

## Colors

The 49-role Material 3 Tonal Spot palette is generated deterministically from the Google Blue seed (`#1a73e8`), yielding a cool, authoritative slate-blue interactive system that stays calm next to dense numeric readouts. Interactive chrome belongs exclusively to the seed-derived blue and slate families, while receiver health states use harmonized semantic status tokens so engineers never confuse a primary button with an active `FIXED` lock.

- **Instrument cobalt** (`primary`, `#435e91` in light / `#adc7ff` in dark) carries the single highest-emphasis action per view, active tab indicators, checked switches, focus rings, progress fills, and links. Its container pair (`primaryContainer` `#d8e2ff` with `onPrimaryContainer` `#2a4678` in light; `#2a4678` with `#d8e2ff` in dark) highlights active link cards, override tags, and selected tab counts. Primary tone 40 (`#435e91`) delivers `6.46:1` on `surfaceContainerLowest` (`#ffffff`); dark tone 80 (`#adc7ff`) delivers `10.96:1` on dark `surface` (`#111318`).
- **Steel slate** (`secondary`, `#565e71` in light / `#bfc6dc` in dark) and its container (`secondaryContainer`, `#dbe2f9` with `onSecondaryContainer` `#3f4759` in light; `#3f4759` with `#dbe2f9` in dark) anchor navigation selection pills (desktop Navigation Drawer and mobile Navigation Bar), selected segmented buttons, and filled tonal supporting actions.
- **Muted plum** (`tertiary`, `#715574` in light / `#debcdf` in dark; container `#fbd7fc` / `#583e5b`) is reserved strictly for secondary non-action accents and constellation/chart differentiation when blue and slate are already occupied. Never use `tertiary` on routine action buttons.
- **Alert crimson** (`error`, `#ba1a1a` in light / `#ffb4ab` in dark; `errorContainer` `#ffdad6` / `#93000a`, `onErrorContainer` `#93000a` / `#ffdad6`) signals `NO FIX`, offline/fault states, unsupported hardware links, validation errors, and destructive confirmations (`Factory Reset`, `Delete`, `Rollback`).
- **Cool porcelain** (`surface`, `#f9f9ff`) grounds the light-mode workspace, stepping cleanly to pure white (`surfaceContainerLowest`, `#ffffff`) for primary cards, `#f3f3fa` (`surfaceContainerLow`) for the Navigation Drawer and mobile Navigation Bar, and `#ededf4` (`surfaceContainer`) for toolbars, table headers, and save bars. In dark mode (`opposite_scheme`) the stack inverts to deep slate (`surface` `#111318`, drawer `surfaceContainerLow` `#1a1b20`, cards `surfaceContainer` `#1e1f25`, elevated sheets `surfaceContainerHigh` `#282a2f`, and `outlineVariant` `#44474f`), eliminating the jarring light-mode black sidebar from earlier V2 builds.

**GNSS Engineering Semantic Extensions** (defined solely in `src/styles/tokens.css`, verified by `npm run check:contrast` at ≥ `4.5:1` for text and ≥ `3.0:1` for graphics across Light, Dark, and System Dark):

- **Fixed / Online / Streaming / Applied (Success)**: `#146c2e` ink on `#c4eed0` container (`onSuccess` `#ffffff`, `onSuccessContainer` `#072711`) in light mode; `#6dd58c` ink on `#0f5223` container (`onSuccess` `#0a3818`, `onSuccessContainer` `#c4eed0`) in dark mode.
- **Float / DGPS / Sync Notice (Info)**: `#00639b` ink on `#cee5ff` container in light mode; `#7fcfff` ink on `#004a77` container in dark mode.
- **Single / Connecting / GGA Held / Unsaved (Warning)**: `#8a5000` ink on `#ffdfb8` container in light mode; `#ffb951` ink on `#5c3900` container in dark mode.
- **Constellations (Skyplot & C/N₀)**: GPS `#1a5fb4` / `#7ab4ff`, BeiDou `#b3264e` / `#f48fb1`, GLONASS `#146c2e` / `#6dd58c`, Galileo `#9a5b00` / `#ffb951`, QZSS `#6741a8` / `#c7a4ff`, NavIC/SBAS/Other `#54636e` / `#a7b4be`.

## Typography

Two sans-serif roles divide structural headers from dense instrument data, implemented with an offline system stack (`"Google Sans", "Roboto", system-ui, -apple-system, "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif`) so zero web-font requests occur over the ESP32 SoftAP. **Google Sans** sets page titles (`headline-small`, `21px`), key KPI numerals (`headline-medium`, `25px`), and card/dialog headers (`title-medium`, `15px` weight `500`), keeping headings crisp and calm at medium weight rather than heavy bold.

**Roboto** carries operational copy and form controls: `body-large` (`15px`) and `body-medium` (`13px`) handle form fields, descriptions, and dense readout rows, while `label-large` (`13px`, weight `500`) governs buttons, navigation destinations, tabs, and field labels, and `label-medium` (`11px`, weight `500`) handles badges, telemetry chips, table headers, and uppercase navigation section overlines (`letter-spacing: 0.06em`). Every live number — satellite counts, HACC, rates, coordinates, uptime, heap KB, and table periods — must apply `font-variant-numeric: tabular-nums` to prevent horizontal jitter during 1 Hz updates. Hardware identifiers (serial numbers, Bluetooth names, IP addresses, NMEA/RTCM tags, mountpoints, and SHA-256 digests) use the system monospace stack (`"Roboto Mono", ui-monospace, SFMono-Regular, Menlo, Consolas, monospace`).

## Layout

The application adapts across three window classes without changing destination order or dropping essential actions: a single-column mobile layout (`< 640px`) with a sticky bottom Navigation Bar (`4` primary destinations + `More` bottom sheet), a persistent `240px` left Navigation Drawer (`≥ 768px`) alongside a fluid workspace capped at `1320px`, and expanded multi-column engineering views (`≥ 1024px`) using balanced 2-column grids (`.pb-two`) and `2fr / 1fr` configuration-plus-live-telemetry splits (`.pb-split`).

Spacing strictly follows the five named steps: `spacing.xs` (`4px`) for tight inline gaps and mark offsets, `spacing.sm` (`8px`) for readout row padding and compact control spacing, `spacing.md` (`16px`) as the standard card inner padding and grid gap, `spacing.lg` (`24px`) for desktop workspace gutters and dialog padding, and `spacing.xl` (`48px`) for major vertical breaks. To serve engineering density without harming touch ergonomics, desktop controls compact to `36px` height (`34px` inside table cells and toolbars) while mobile (`< 640px`) enforces `44px` minimum touch targets and automatically reflows data tables into labeled vertical cards. All CSS must remain Safari 12 compatible: use `margin` instead of `gap` inside `display: flex`, avoid `color-mix()`, `:has()`, `@container`, `inset`, `aspect-ratio`, and CSS nesting, and pair every standalone `:focus-visible` rule with a separate `:focus` fallback.

## Elevation & Depth

Hierarchy is established through **tonal surface layering**, not drop shadows. In light mode the workspace canvas sits on `surface` (`#f9f9ff`), the persistent Navigation Drawer and mobile Navigation Bar sit on `surfaceContainerLow` (`#f3f3fa`), grouped settings cards and the Overview Solution Strip lift cleanly to `surfaceContainerLowest` (`#ffffff`) framed by a hairline `1px` `outlineVariant` (`#c4c6d0`), and embedded toolbars, table headers, and form save bars step into `surfaceContainer` (`#ededf4`). Hover states and nested summary tiles step to `surfaceContainerHigh` (`#e8e7ee`) without lifting cards vertically.

In dark mode the tonal ladder preserves identical semantic separation: `surface` (`#111318`) forms the canvas, `surfaceContainerLow` (`#1a1b20`) anchors the Navigation Drawer, `surfaceContainer` (`#1e1f25`) carries cards, `surfaceContainerHigh` (`#282a2f`) elevates modals, dialogs, and bottom sheets, and `surfaceContainerHighest` (`#33353a`) carries switch tracks and tooltips. Box shadows (`shadow` `#000000` at subtle multi-stop opacity) are restricted strictly to floating overlays that cross scrolling content — confirmation dialogs, bottom drawers, snackbars/toasts, and tooltips.

## Shapes

The shape system uses deliberate contrast between **press targets**, **write targets**, and **containers** rather than turning every surface into a pill. Primary, tonal, outlined, text, and icon buttons take `rounded.full` (`9999px`), as do Navigation Drawer / Navigation Bar active indicators and Switch tracks, making interactive triggers unmistakable at a glance.

Inputs, selects, file inputs, alert banners, and status/telemetry chips use `rounded.sm` (`8px`; `rounded.xs` `4px` for checkboxes, progress tracks, and tooltips) so write-targets and inline metadata sit flush inside dense forms and tables without colliding visually with pill buttons. Resting cards use `rounded.md` (`12px`) to `rounded.lg` (`16px` for primary grouped panels and the unified Overview Solution Strip), while modal confirmation dialogs and mobile bottom sheets take `rounded.xl` (`24px`).

## Components

Components follow M3 semantic behavior first and styling second, reusing the native DOM factory layer (`src/ui/components/`) with zero third-party UI libraries. Every screen permits at most one filled `button-primary` for its primary commit action (such as `Save` or `Save to flash`); supporting actions use filled tonal `button-secondary` (`secondaryContainer`), medium-emphasis outlined buttons (`outline` border), or borderless `button-text` (`Cancel`, `Discard`, `Refresh`), while destructive actions (`Factory Reset`, `Rollback`, `Delete`) use `error` styling and require a confirmation dialog whose initial focus lands on `Cancel`.

Immediate settings (such as GNSS constellation toggles and GGA gate enable) use the MD3 Switch (`44px × 26px` compact track, `outline` border with small handle when off, `primary` fill with enlarged `onPrimary` handle when on, dashed pending outline during in-flight WS ACK) without a redundant Save button. Transactional multi-field forms (4G APN, NTRIP caster, MQTT, geofence vertices) group outlined inputs (`outline` `1px` resting, `primary` `2px` focused, `error` `2px` invalid) above a dedicated `surfaceContainer` Save Bar that reports dirty counts and the 5-state `SaveState` outcome. Navigation uses `secondaryContainer` pills in the left drawer and behind active mobile bottom-bar icons, Primary Tabs (`NMEA` / `RTCM` / `GGA Gate`) use a `3px` rounded `primary` active bar with tonal count chips, every status badge pairs its tonal container with a redundant geometric mark (`check`, `ring`, `square`, `diamond`, `dash`), and the standalone `main/web/ui/login.html` shares the exact same `#1a73e8` M3 light/dark tokens and `rounded.xl` card framing.

## Do's and Don'ts

- Do reserve filled `button-primary` (`#435e91` light / `#adc7ff` dark) for at most one primary commit action per card or page header; use tonal (`secondaryContainer`), outlined, or text buttons for peer actions.
- Don't style chips, status badges, or inputs as full `rounded.full` pills when they sit beside buttons — keep chips and inputs at `rounded.sm` (`8px`) or `rounded.xs` (`4px`) so buttons and active nav pills remain distinct.
- Do use tonal surface changes (`surface`, `surfaceContainerLowest`, `surfaceContainerLow`, `surfaceContainer`) and `outlineVariant` hairlines for resting cards; don't add drop shadows to resting cards or animate card elevation on hover.
- Don't communicate `FIXED`, `FLOAT`, `SINGLE`, `NO FIX`, online/offline, or pending states by color alone — always pair color with text and a distinct geometric mark or icon.
- Do keep interactive chrome in the `#1a73e8`-derived `primary`/`secondary` roles and reserve green (`#146c2e` / `#6dd58c`) exclusively for confirmed healthy receiver telemetry (`FIXED`, `online`, `running`, `streaming`, `applied`).
- Don't wrap every individual readout row or list item in its own card; use hairline-divided definition lists (`.readouts`) and dense tables inside meaningful grouped cards.
- Do place all hex/rgba color definitions exclusively inside `src/styles/tokens.css` (and self-contained `login.html`) and verify every Light, Dark, and System Dark pair with `npm run check:contrast` (≥ `4.5:1` text, ≥ `3.0:1` controls/constellations).
- Don't use Safari 12-incompatible CSS (`color-mix()`, `:has()`, `@container`, `inset`, `aspect-ratio`, CSS nesting, flex `gap`), external font/icon URLs, or runtime npm dependencies — keep the zopfli single-file bundle strictly under `98,304 B`.
- Do keep `core/`, `services/`, `schema/`, WebSocket protocol v1 frames, device `caps` guards, and FM-01…FM-88 business logic untouched during UI refactoring.
- Don't break reduced-motion or keyboard accessibility: honor `prefers-reduced-motion: reduce`, provide a separate `:focus` fallback alongside every `:focus-visible` rule, and move focus to `<h1>` on route transitions.
