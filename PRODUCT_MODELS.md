# 1200M / 1500M APP Build Configuration

One codebase, based on `merge_master_bc-1200m`. The 1500M branch is a source
of model-specific pin mappings and parameter values, not control-flow changes.

## Keil Targets

Open `code/xh_keil/template.uvprojx` and select the required model and protocol:

| Target | Define | Output directory under `code/xh_keil` |
| --- | --- | --- |
| WG-BC1200M-NBOOT-APP | BC_PRODUCT_MODEL=1200 | output/debug/1200m/nboot |
| WG-BC1200M-BOOT-APP-RV | BC_PRODUCT_MODEL=1200 | output/debug/1200m/rv |
| WG-BC1200M-BOOT-APP-CM | BC_PRODUCT_MODEL=1200 | output/debug/1200m/cm |
| WG-BC1500M-NBOOT-APP | BC_PRODUCT_MODEL=1500 | output/debug/1500m/nboot |
| WG-BC1500M-BOOT-APP-RV | BC_PRODUCT_MODEL=1500 | output/debug/1500m/rv |
| WG-BC1500M-BOOT-APP-CM | BC_PRODUCT_MODEL=1500 | output/debug/1500m/cm |

NBOOT retains the original no-BOOT memory layout. RV and CM retain their
original IAP memory layouts, protocol defines and source inclusion rules.
The default selected target remains the 1200M RV target. Each target emits
its own model-labelled HEX, BIN, AXF, MAP and build log; do not mix models.

## Configuration Boundary

`code/user/L3/product_config.h` is the model configuration entry point.
An absent or unsupported `BC_PRODUCT_MODEL` causes a compile error.

| Item | 1200M | 1500M |
| --- | --- | --- |
| APP product name / CAN OTA metadata | WG-BC1200M | WG-BC1500M |
| Control inductance | 5.8 uH | 3.3 uH |
| Control capacitance | 4 x 680 uF | 12 x 470 uF |
| Inductor-current loop cutoff | 2500 Hz | 2000 Hz |
| Inductor-current PI design angle | 70 degrees | 45 degrees |
| Output-voltage loop cutoff | 250 Hz | 350 Hz |
| LG / LR | PC13 / PF2 | PC8 / PC9 |
| LED2 / LED3 | absent | PC6 / PC7, active-low |
| CHG / DSG | PC14 / PC15 | absent, interface is a no-op |
| Default LED_ON_OFF | 1 | 1 |
| Battery profile power | 1200 W | 1500 W |
| Battery profile maximum current | 80 A | 100 A |
| Battery default current, 12/16/24/36/48 V | 80/65/40/27/20 A | 100/80/50/35/25 A |
| Basic-mode maximum current / power | 85 A / 3000 W | 125 A / 6000 W |
| MPPT default current / power | 80 A / 2000 W | 100 A / 2500 W |
| MPPT maximum current / power | 85 A / 2500 W | 100 A / 3000 W |

`LED_ON_OFF` remains an independent build override: `1` selects the existing
LED behavior, `0` selects the existing MOS behavior. Product selection only
supplies its default and pin map. Do not assume PC8/PC9 are always LED outputs.

The original mode tables still own the profiles. Their differing constants
reference the model configuration; parameter validation and MPPT initialization
use the same selected limits. Common 1200M protection defaults, charging logic,
sleep behavior, parallel control, PWM control algorithms and PWM per-file options
are retained. The board-specific PWM pin-mux correction is recorded below.
Historical 1500M control, EEPROM migration and protection logic are not merged.
Only the five control/plant parameters above now follow the historical 1500M
node fe8a4e1. ADC conversion and control initialization flow are unchanged.

## EEPROM And BOOT

- EEPROM first-use and APP-default restore paths select the model-specific name
  and default input power. Existing saved profiles and calibration are retained.
- EEPROM layout, addresses, validity rules and normal load/write flow do not change.
- Model selection does not convert saved profiles or calibration. EEPROM layout
  and load/write policy remain unchanged; production must use matching firmware.
- Runtime manufacturer ProductName is refreshed by data_com_read_mode using the
  selected model, even when EEPROM initially loads a different name. Correcting
  APP name readback needs no manual name write or EEPROM erase.
- BOOT source is unchanged. An IAP APP must be paired with the matching model
  BOOT; this change does not relax host/BOOT upgrade model checks.

## Verification

Offline verification for this change lives in the workspace under
`tmp/product_models_20260905/verify-models.ps1` and `verification.log`.
It checks original per-file/linker options, 1200M preprocessed-code equivalence,
84 original profile values per model, conditional GPIO membership, independent
LED_ON_OFF overrides and invalid-model rejection. The three 1200M BIN outputs
are byte-identical to the pre-change baseline.

All six full rebuilds on 2026-09-05 passed with 0 errors and 0 warnings.
At the initial model split (1500M LED_ON_OFF=0), compressed load-region
headroom was 2476/7108 bytes for 1200M RV/CM and
2500/7060 bytes for 1500M RV/CM. Earlier 384/5048 and 404/5000 figures
incorrectly subtracted the uncompressed MAP Size instead of COMPRESSED.
Detailed sizes and SHA256 values
are recorded in `tmp/product_models_20260905/build-results.json` at workspace root.

An isolated full rebuild of commit `ce5ff5c` (the user-selected original
1200M node) produced the same 104020-byte RV BIN and SHA256 as the current
1200M RV target. Compiler/assembler/linker settings and all 103 original
source-file entries/options match, apart from the model define and output
names/directories. PWM source and the IAP scatter file are byte-identical.
HEX checksum/address verification confirms occupied range 0x5000..0x1E653,
leaving 2476 bytes below 0x1F000. An isolated linker-only test passes with
load-region maximum 104020 and fails at 104016, confirming that compression
is accounted for when enforcing the load-region limit. Evidence is under
`tmp/space_ce5ff5c_20260905/`; no production linker settings were changed.

Latest user-approved change (2026-09-05): the 1500M default is now
LED_ON_OFF=1, matching the 1200M default. Explicit LED_ON_OFF=0/1 overrides
still work. This changes only one source byte; pins and parameter defaults
are unchanged. Fresh 1500M RV/CM/NBOOT rebuilds pass with 0 errors/warnings.
For that default-only build, 1500M used/free Flash bytes: RV 104008/2488, CM 99380/7116,
NBOOT 103988/27084. The 1200M RV BIN remains unchanged.
Latest results: `tmp/led_1500m_1_20260905/build-results.json`.

## Final Pin Ownership Correction

The default-only build above is superseded by `20260905_*_LED_GPIO_FIX`.
The 1200M PWM port initializer also selected FUNC14 on PC6-PC9 and enabled
HRPWM6 PC8/PC9 routing; this overrode the 1500M LED/MOS GPIO configuration.
Those six calls now compile only for BC_PRODUCT_MODEL=1200, independently
of LED_ON_OFF. Both startup and low-power restoration use this initializer.

| Pins | 1200M | 1500M |
| --- | --- | --- |
| PC6 / PC7 | original HRPWM FUNC14 | LED2 / LED3 GPIO |
| PC8 / PC9 | original HRPWM6 routing | LED/MOS GPIO |
| PC13 / PF2 | original LG / LR GPIO | not used by this LED mapping |
| PB12-PB15, PA8-PA11 | original eight main PWM outputs | same eight main PWM outputs |

Only the product include and port-init guards were added to bsp_pwm.c.
All other source bytes, dead-time/duty behavior and per-file build options
remain unchanged. Rebuilt 1200M RV BIN still matches the user-confirmed
104020-byte image exactly. 1500M RV/CM/NBOOT builds pass with 0 errors/warnings.
Final 1500M used/free Flash: RV 103948/2548, CM 99320/7176, NBOOT 103928/27144.
Evidence and delivery paths: `tmp/led_pinmux_20260905/build-results.json`.

The earlier EEPROM-only explanation of manufacturer readback was incomplete.
EEPROM P00 initially populates ProductName, but data_com_read_mode overwrites
it periodically. Two hardcoded '2' assignments in data_com.c were missed during
the model split, causing the 1500M APP to report WG-BC1200M after an upgrade.

## Manufacturer Name Correction

Both assignments now use BC_PRODUCT_NAME_DIGIT from product_config.h. The APP
reports WG-BC1500M for 1500M and WG-BC1200M for 1200M, without a manual name write
or EEPROM erase. Only one include and two constants in data_com.c changed;
original GBK encoding and all other bytes are preserved. EEPROM layout/load/write,
device address, serial-number handling and parameter limits are unchanged.

Host-C tests run the real periodic function for 100 refreshes with each old name
under each model. Before: 1500M becomes 1200M. After: each model reports its own
name and retains the device address. Evidence: tmp/product_name_20260905.

New 20260905_*_LED_GPIO_NAME_FIX deliveries include the pin and name fixes and
supersede LED_GPIO_FIX. 1500M RV/CM/NBOOT builds pass with 0 errors/warnings;
used/free Flash remains 103948/2548, 99320/7176 and 103928/27144 bytes.
Paths, hashes and build logs: tmp/product_name_20260905/build-results.json.
Final artifact checks: all three 1500M HEX images match their BINs with valid
checksums. Each BIN differs from LED_GPIO_FIX by only one model-constant byte.
The 1200M RV BIN remains byte-identical to the user's morning image (SHA256
93CDFA9C349775962AA24762C9D7711CD51F525D5BEF6EEF073A5C166790531A).
Evidence: tmp/product_name_20260905/artifact-verification.log.
Hardware manufacturer readback and lamp/output/sleep-wake checks remain pending.

Hardware closure still requires both board variants: lamp/MOS behavior,
empty-EEPROM initialization, existing-EEPROM retention, factory readback,
communication limits and upgrade model matching. No hardware was flashed here.

## Loop Parameter Correction

The earlier model split omitted five control/plant parameter differences.
product_config.h now selects inductance, capacitance, current-loop cutoff,
current-loop sine/tangent coefficients and voltage-loop cutoff. ctrl_app.h,
buck_boost.c and l_loop.c consume them without runtime model branches.
The precomputed sine/tangent constants retain the existing no-runtime-trig path.

All six fixed 5.8 uH literals in DCM duty/ripple calculation are deliberately
unchanged: fe8a4e1 has the same literals despite its 3.3 uH loop configuration.
Do not replace them as part of this model-parameter restoration.
The limiter Kp=0.35 and Ki=91/CTRL_FREQ, voltage-loop 70-degree angle,
compensation-loop 2 Hz / 60-degree formula, 25 kHz control frequency,
100 kHz base PWM frequency and 100 ns fixed dead-time are unchanged.
Capacitance-dependent gains continue to be calculated by the existing formulas.

ARM preprocessor checks pass for both models: all four relevant 1200M
translation units are unchanged; 1500M differs only in the permitted parameters.
Protected ADC, PWM, startup flow, switching logic, limiter and project files
retain their pre-change hashes. Evidence: tmp/loop_models_20260905/verify.ps1,
verification.log and source-baseline.json. Final delivery records are kept in
build-results.json in that directory; LOOP_MODEL_FIX includes earlier lamp and
manufacturer-name fixes and supersedes LED_GPIO_NAME_FIX.
No board was flashed; real current/voltage loop behavior still needs bench tests.

All six builds completed with 0 errors and 0 warnings. HEX checksums, occupied
addresses and every data byte match their BINs. All three 1200M BINs are
byte-identical to their original baselines. Final used/free Flash bytes:

| Model | RV | CM | NBOOT |
| --- | --- | --- | --- |
| 1200M | 104020 / 2476 | 99388 / 7108 | 103996 / 27076 |
| 1500M | 103928 / 2568 | 99292 / 7204 | 103904 / 27168 |

Compared with LED_GPIO_NAME_FIX, the 1500M images shrink by 20/28/24 bytes.
Final checks: tmp/loop_models_20260905/artifact-verification.log.

## Model-Specific Fan Task

BC_HAS_FAN is selected by product_config.h: 1200M=1, 1500M=0.
The 1500M build excludes fan_drive.c's power-on check, temperature-based
speed task, task registration and the fan-running report contribution in
protect.c. The 1200M preprocessed task and protection code are unchanged.
The original GBK source bytes/comments and line endings are preserved.

This does not remove temperature sampling, overtemperature protection or
thermal current/power derating. The shared PWM source, its compiler options,
timer initialization and initial fan-off driver call are deliberately retained.
PC6-PC9 remain GPIO on 1500M under the earlier model-specific mux correction.

The old-1500M comparison also identified DCM enable policy, basic-mode relative
OVP, MPPT selection priority, AUX qualification, soft-stop ramping, thermal
derating and ACC/RMT filtering differences. The user accepted the current
shared behavior. DC-I/O LED hysteresis and parallel PG handling are additions
to 1500M, not omissions to roll back. CHG/DSG writes already compile out for
1500M. PID arithmetic, open-loop formulas/thresholds and NTC conversion showed
no new substantive differences in the targeted follow-up comparison.

Evidence and final per-target results: tmp/fan_models_20260905.
Deliveries are tagged FAN_MODEL_TRIM and include the prior loop, lamp and
manufacturer-name fixes. Compilation and host checks are not hardware proof;
no board was flashed in this task.

Six builds pass with zero errors/compiler warnings. All HEX/BIN pairs and
compressed MAP sizes match; all three 1200M BINs remain byte-identical.
Linked symbol checks confirm that 1500M has no fan task, getter or registration,
and that protection/thermal derating and the initial fan-off driver remain.

| Model | RV used/free | CM used/free | NBOOT used/free |
| --- | --- | --- | --- |
| 1200M | 104020 / 2476 | 99388 / 7108 | 103996 / 27076 |
| 1500M | 103492 / 3004 | 98860 / 7636 | 103472 / 27600 |

The 1500M savings versus LOOP_MODEL_FIX are 436/432/432 bytes respectively.
Final evidence: artifact-verification.log and linked-verification.log under
tmp/fan_models_20260905. No additional firmware changes were made during
the September 7 build-resumption and verification step.
