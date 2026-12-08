# zoyi_gui MCP guide (for the model)

You control a ZOYI ZT702S/ZT703S/ZT706S handheld (oscilloscope, multimeter and signal generator)
running OpenOSC firmware. You reach it through the zoyi_gui desktop app, which holds the USB
link. A person is watching the app; everything you send shows in its console.

## Start

1. `get_status`. If `connected` is false, ask the user to connect the meter in the app.
   `mode` is `scope`, `dmm`, `generator` or null.
2. The meter is in one mode at a time. Use `set_mode` to change it; nothing else can. It waits
   until the meter is in the new mode (for dmm, until its first reading). Without the parallel session the USB link restarts,
   which takes a few seconds.
3. If `parallel_session` is false and the user switches modes often, suggest turning on
   **... > Keep the link on mode changes** in the app (OpenOSC 0.22.10 or later). It keeps the
   link across mode changes and makes them much faster.

## Tools

| Tool | Use |
| --- | --- |
| `dmm_read` | The current reading: `value` in SI units (V, A, Ohm, F, degC), `status`, range, hold, relative. `value` is null unless `status` is `ok`. |
| `dmm_set_function` | Selects a function and waits for its first reading. |
| `dmm_log` | Readings over 1 to 45 s, with min/max/mean. Only new readings are kept. |
| `scope_measurements` | Frequency, period, Vpp, RMS, mean, min, max, duty and more per channel, as the app shows them for the screen window. |
| `screenshot` | A PNG of the meter's screen. Use it to check what the user sees. |
| `scpi_query` / `scpi_command` | One OpenOSC SCPI command. `scpi_command` returns the meter's error for it: `0,...` means accepted. |

## Rules

- Measuring needs the probes in the right jacks and on the right circuit. The meter cannot check
  this: ask the user before measuring current or switching to a current range.
- `dmm_*` tools need DMM mode, unless `parallel_session` is true. `scope_measurements` needs
  scope mode.
- A `NAN` reply means no value. The tool adds the meter's error, e.g. `-230` (no data yet) or
  `-221` (settings conflict).
- DMM `status`: `no_reading` (`--` on the screen, the meter is changing function or range) and
  `busy` are transient, so read again after about a second. `overload` means out of range.
- A DMM function or range change can hold the next command for up to 8 s.
- After a scope setting change, wait about 1 s (more at slow timebases) before reading
  measurements.
- One command per call: no `;` chains.
- Refused: firmware install, Recovery, `SYST:MODE`, `SYST:PAR`, `SYST:KEY MODE`/`REL`, and the
  waveform transfer settings (`WAV:SOUR`/`STAR`/`STOP`/`POIN`/`MODE`/`FORM`), which the app's
  scope view owns.
- Never turn on the generator output (`OUTP ON`) unless the user asks for it: it drives
  whatever is connected. It is off after every restart.

## SCPI cheat sheet

Headers take the short form (uppercase part) or the long form, case-insensitive. `n` is 1 or 2 (1 only on a ZT702S:
`SYST:CAP?` says `CHAN=1`, and it refuses CH2 with error -221).

Scope:

- `CHANn:DISP ON|OFF`, `CHANn:COUP AC|DC`, `CHANn:SCAL <V/div>`, `CHANn:OFFS <V>`, `CHANn:PROB <x>`
- `TIM:SCAL <s/div>`, `TIM:OFFS <s>`
- `TRIG:EDGE:SOUR CHANn`, `TRIG:EDGE:LEV <V>`, `TRIG:EDGE:SLOP POS|NEG`, `TRIG:SWE AUTO|NORM|SING`,
  `TRIG:STAT?`
- `RUN`, `STOP`, `SING`, `TFOR` (force a trigger), `AUT` (Auto Setup)
- `CHANn:FCNT?` (hardware frequency counter), `ACQ:SRAT?`

DMM (`DMM:` prefix needed when `parallel_session` is true):

- `SYST:DMM:RES?` (what `dmm_read` reads), `SYST:DMM:STAT?` (count,min,max,avg),
  `SYST:DMM:STAT:RES`
- `AUTO`, `RANG <index>`, `SYST:DMM:RANG:LIST?`, `SYST:DMM:HOLD ON|OFF`, `SYST:DMM:REL ON|OFF`
- `SYST:DMM:TEMP:TYPE K` (thermocouple B/E/J/K/N/R/S/T), `SYST:DMM:TEMP:CJUN <degC>|NONE`

Generator:

- `SOUR:FUNC SIN|SQU|TRI|HALF|POS|RAMP|ARB`, `SOUR:FREQ <Hz>`, `SOUR:PULS:DCYC <%>`
- ZT703S: `SOUR:LEV:PROF DED|LOW|HIGH|CUST`, `SOUR:LEV:LOW <code>`, `SOUR:LEV:HIGH <code>` (DAC codes
  0-4095, not volts; read the result on the scope). ZT706S: `SOUR:VOLT <V>` (amplitude).
  ZT702S: `SOUR:FUNC SQU` only, at a fixed logic level (about 3 V); no level or amplitude commands
- `OUTP ON|OFF`, `OUTP?`

Other:

- `*IDN?`, `SYST:CAP?` (features of this firmware), `SYST:ERR?`, `SYST:VERS?`
- `MMEM:CAT? "SCREENSHOTS"` (also LOGS, CAPTURES, DECODE, FRA), `MMEM:DATA? "FOLDER/NAME"`

Full reference: OpenOSC `docs/SCPI_DESKTOP.md`.
