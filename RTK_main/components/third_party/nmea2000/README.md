# ttlappalainen/NMEA2000 (Vendored Core Subset)

- **Upstream**: https://github.com/ttlappalainen/NMEA2000
- **Version**: `4.25.1`
- **Commit**: `eecaea54bbbac0641d88d565f31ac9b9675cb0dd` (`Use double distance-log values and deprecate raw counters (#497)`)
- **License**: MIT (see [LICENSE](LICENSE))
- **Authorization**: Authorized by user on 2026-12-25 (ADR-0032).
- **Memory model**: Allocates internal device/message/handler buffers once during `Open()` and initial setup; steady-state `ParseMessages()` and `SendMsg()` perform zero heap allocations. Built without Arduino (`ESP_PLATFORM` uses `esp_timer_get_time()`; host uses `CLOCK_MONOTONIC`).

## Included Files (Core Subset)

All files are copied verbatim from upstream `src/`:

- `NMEA2000.h`, `NMEA2000.cpp` — Core protocol stack, address claiming, product/config info, heartbeat, fast-packet transport.
- `N2kMsg.h`, `N2kMsg.cpp` — Message container and typed field encoders/decoders.
- `N2kMessages.h`, `N2kMessages.cpp` — Standard PGN helpers (GNSS position, COG/SOG, DOP, satellites in view, system time, heading, attitude).
- `N2kGroupFunction.h`, `N2kGroupFunction.cpp`, `N2kGroupFunctionDefaultHandlers.h`, `N2kGroupFunctionDefaultHandlers.cpp` — ISO/NMEA 2000 group function handlers.
- `N2kStream.h`, `N2kStream.cpp`, `N2kTimer.h`, `N2kTimer.cpp` — Stream/timer abstractions.
- `N2kCANMsg.h`, `N2kDef.h`, `N2kTypes.h`, `NMEA2000StdTypes.h`, `NMEA2000_CompilerDefns.h` — Shared definitions and types.

## Omitted Files

Per ADR-0032, unused optional modules are excluded: `N2kDeviceList.*`, `Seasmart.*`, `ActisenseReader.*`, `N2kMaretron.*`, `N2kCZone.*`, `RingBuffer.*`, `NMEA2000_CAN.h`, `N2kMessagesEnumToStr.h`.
