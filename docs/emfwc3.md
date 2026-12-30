# EM-FWC3 USB motion control (historical)

> Improve no longer includes this device, its control UI, or the SDK packaging step. The notes below describe the retired implementation.

VaporView controls an LBTEK EM-FWC3 through a USB virtual COM port on the
computer running the ground application. This session is independent of the
Direct/FPGA sensor path and Local/Remote acquisition source. It does not use
FPGA or SkyCore forwarding, and acquisition connect/disconnect does not open
or close the motion controller.

## Runtime SDK

The implementation uses the C ABI from the manufacturer's EM-FWC3 development
package V1.0.1, `controllibrary.h`, `devices/emfwc3/emfwc3.h`, and the supplied
DLL interface reference V1.0. Vendor DLLs are external dependencies, not Git
artifacts. On Windows x64, configure with:

```powershell
cmake --preset windows-msvc2022-x64-release -DVAPORVIEW_EMFWC3_SDK_DIR="<SDK>/LBTEK_EM-FWC3_C++sdk/libs/x64"
cmake --build build/Release --config Release --target VaporView
```

Run these commands in the VS/MSVC Developer environment. The configured
directory must contain `LB_Control_Library_x64.dll`, `lubonCore.dll`, and
`libusb-1.0.dll`. CMake stages them in `build/Release/emfwc3` and installs them
in `bin/emfwc3`. Without the optional SDK, the rest of the application still
builds and runs; attempting a motion connection reports the loader error.
The runtime environment variable `VAPORVIEW_EMFWC3_SDK_DIR` can override the
default application-relative `emfwc3` directory. Other platforms retain the
card but require an appropriate manufacturer runtime before connection.

## Operation

1. Open **Device configuration → Motion control · EM-FWC3**.
2. Select the actual COM port. Port numbers may change between computers or
   USB sockets; CH340 identifies the bridge, not uniquely the attached product.
3. The fitted motor is fixed to CEM-FPM (the manufacturer's SDK spelling),
   and the UI operates channel 1. There is no model selector, model-confirmation
   checkbox or channel selector; legacy saved motor types are ignored.
4. Connect. Success requires initialization, serial open, motor-type setup,
   three finite position responses, and a speed response. Connection never
   homes, moves, changes speed, clears the origin, or writes EEPROM.
5. Operate channel 1 directly in the same card or from the home motion card.
   Both the home and configuration cards share one USB session and synchronize
   the selected COM port. The home card header provides the serial selector and
   one animated icon-only connect/disconnect button and the USB connection
   status. Current angle, a compact target-angle editor, positioning, home,
   stop and device settings share one row. Relative steps and continuous
   directions are available in device configuration.
   The home device overview also includes EM-FWC3 and shares its connection
   action and status with the motion card. Refresh and
   speed/EEPROM settings remain in device configuration. The internal
   three-channel routing and per-channel target/step state are retained, with
   channels 1–3 mapping to SDK indices 0–2; both channel selectors stay hidden.

Each channel provides absolute positioning, relative steps, homing, continuous
motion, and stop. Continuous-direction buttons are always visible; the old
checkbox only expanded the UI and was not a device requirement. Homing and
continuous motion retain their action-confirmation dialogs.

UI Test Mode also covers the motor controller. It supplies a simulated USB
connection, angle and speed, and supports positioning, relative steps, homing,
continuous motion, stop, and connection actions without calling the vendor SDK.
Failure and stalled-data scenarios affect simulated feedback. Leaving the mode
restores the original port, angle editors and speed editor and clears the
simulated connection; simulated operations never write motor EEPROM.
The stop controls remain available while another command is pending. Calls
are serialized on a dedicated worker thread; a stop waits for the in-flight
SDK call to return. **Stop all** attempts all three channels even if a previous
stop fails; it is a software command, not a hardware emergency stop.

Speed and EEPROM position saving are device-wide operations because these
SDK functions do not accept a motor index. Saving requires confirmation and
is never automatic. Verify speed units, permitted speed, and mechanical
travel against the actual fitted hardware; numeric input bounds are not
mechanical limit protection. No XYZ/attitude meaning is assigned to channels.

Position readback is polled every 500 ms, subject to SDK response time. On the
EM-FWC3, reading any channel's position interrupts continuous motion, including
motion on another channel (verified with the V1.0.1 SDK). During
continuous motion, all angle polling pauses and both control panels display
"Reading paused" instead of stale angles. Stop the motion before issuing other
commands; stop, stop-all and disconnect remain available. Successful stopping
resumes angle polling. With polling paused, connection-loss detection also
waits until reading resumes. A
command returning zero means it was sent successfully, not that the mechanism
has arrived. The supplied EM-FWC3 API has no separate motion-complete/limit/
alarm query; the UI reports angles without inventing hardware status. Invalid
or nonfinite readings display as unavailable. Three failed polling cycles
close the session and invalidate all readings. No automatic reconnect or
automatic re-homing occurs.

Disconnect, application shutdown, and connection-loss cleanup attempt to stop
channels commanded to move by this session, then close the device and release
the SDK. Read-only connections send no stop command on close. UI test mode
cannot start while a real motion session is open or connecting. Its motion
controls use an in-memory session while the write barrier blocks real commands.
Port choices use the
normal settings write barrier; tests isolate settings with the shared sandbox.

## Verification

`emfwc3_session_test` loads an isolated C-ABI test DLL to exercise channel
routing, relative/absolute commands, speed readback, explicit EEPROM writes,
SDK errors, invalid inputs, nonfinite feedback, failed handshakes, lost-device
cleanup, and stopping owned movement on shutdown.

`emfwc3_ui_test` uses that same isolated SDK to verify the fixed CEM-FPM model,
hidden channel selectors, startup without motion, operation from the real main window,
independence from Direct/FPGA switching, internal channel routing and retained inputs,
command routing, the UI test barrier, and compact card layout at 100%/130%
font scales in light/dark themes.

These automated tests do not access physical hardware. Actual mechanism
movement and physical travel limits require a separate operator-controlled
bench check.

For an explicit read-only bench check using the production session, run:

```powershell
build/Release/emfwc3_session_test.exe --hardware-readonly "<absolute SDK directory>" <COM port> CEM-FPM
```

This opt-in mode initializes the SDK, opens the port, sets the confirmed motor
types, reads all three angles and the common speed, then disconnects and
releases the SDK. It never issues a move, home, stop, speed change, or EEPROM
write. Ordinary CTest runs use the isolated test DLL instead.
