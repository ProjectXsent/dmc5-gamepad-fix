# DMC5 Gamepad Fix
An `xinput1_3.dll` proxy for Devil May Cry 5. 

## Build (Visual Studio, x64)
Put the SDL3 source in `ThirdParty/SDL3`, then:

    cmake -S . -B build -A x64
    cmake --build build --config Release

## Install
Copy `build/Release/xinput1_3.dll` and `dmc5_sdl.ini` next to `DevilMayCry5.exe`.
In Steam, set this game's controller setting to "Disable Steam Input".
`gamecontrollerdb.txt` in the same folder is loaded if present.

## Uninstall
Delete `xinput1_3.dll`, `dmc5_sdl.ini` and `dmc5_sdl.log`.

## How non-Xbox pads are detected
DMC5 only polls XInput after it finds an XInput device: for each DirectInput
controller it asks WMI for a device ID containing `IG_` with the same VID/PID.
While the game examines a controller that SDL handles, the proxy answers that
query with a matching ID. Only the EXE's import table is patched.
