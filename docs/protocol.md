# How the tile works (MOST side)

Everything here was found by **RRudkinp** (Sq00ky/Supra-iDrive6-Android-Auto, issue #55). This file only writes down
what aa-tile does with it, plus what we saw on a MINI F60.

## The device

The NBT EVO HMI already has a native main-menu entry for Baidu CarLife. It appears when a MOST device with the key
**0x2471** (FBlock **0x24**, instance **0x71**) shows up, and the HMI talks to it through its CarLife proxy
(`CPxyAuxiliaryInput`). aa-tile registers that device itself, so the HMI shows its own CarLife tile (and the CarLife
source in Media/Radio). The tile keeps the unit's own text and icon for that slot: changing those means editing
head-unit files, which this project does not do.

## Messages

| Step | Who | What |
|---|---|---|
| register | aa-tile -> DSYSMOSTServer | request `0x0` registerDevices: `<client u32> 1 <0x2471 u16>` |
| subscribe | iDrive -> 0x2471 | `Set` fkt `0x001`, 5 bytes: `01 <ctrl address BE> <fkt BE>` |
| AppState | 0x2471 -> iDrive | `Status` (op `0xC`) fkt **`0xCF1`**, 1 byte: **0 = tile shown, 1 = hidden** |
| DeviceInfo2 (5.1) | 0x2471 -> iDrive | `Status` fkt **`0xCC8`** with one device record, only when the phone's name is known, before AppState "shown" (see below) |
| other properties | 0x2471 -> iDrive | standard error (op `0xF`, fkt `0x001`): `20 10 <fkt BE>` |
| press | iDrive -> 0x2471 | `Set` fkt **`0xCE8`**, 1 byte: 0 = main-menu tile, other = Media/Radio entry |
| on press | aa-tile -> nbt-aad | UDP `"show"` to `127.0.0.1:52790` (nbt-aad's control port) |
| exit | aa-tile -> DSYSMOSTServer | AppState 1 (hidden), then request `0x4` unregisterDevices |

All messages are sent from the DSI callback thread, as in RRudkinp's patch.

## Modes

* `follow` (default): the tile is shown while `/dev/shmem/nbt-aad-state` starts with `connected`
  (nbt-aad writes `<idle|connecting|connected> <pid> [overlay]` there), hidden otherwise.
* `always`: shown as long as aa-tile runs (for testing).

## What the iDrive subscribes to

On a MINI F60 (`NBTevo_Y21432J`, nbt-aad 1.9.20) the iDrive (MOST address 0x2022) subscribed to these 29 functions of
FB 0x24 inst 0x71:

```
0x120 0x136 0x200 0x431 0x434 0x450 0x4ab 0xc1d 0xc8e 0xc8f 0xc94 0xc99 0xc9b 0xc9c 0xc9d
0xc9e 0xca0 0xca6 0xcc6 0xcc8 0xce1 0xcf0 0xcf1 0xcf4 0xcf5 0xcf6 0xcf7 0xcf9 0xcfa
```

aa-tile answers 0xCF1 (and, since 5.1, 0xCC8 when it knows the phone's name) and sends the standard error for the
others, so the iDrive keeps re-subscribing (about 230 subscriptions in 120 s with build 5). It is harmless.

## DeviceInfo2 (0xCC8), since 5.1

Read from the HMI's own parser and its CarLife code (`HmiMain3D`, `NBTevo_Y21432J`: `CAuxIn_DeviceInfo2`,
`CDevCarGadgetCarLife`, `CHmiProjectedModesPadController`).

Status payload:

```
u8  position x      0 = the whole list follows
u8  position y      must be 0
then up to 10 records:
u8  device number
u8  status          1, 2 or 5 = "CarLife available", 2 = "CarLife active"
u8  class
u8  type            0x12 = CarLife (the CarLife code ignores other types)
str name            at most 30 characters
str serial          at most 50 characters
```

A string is one encoding byte (`0x00` UTF-16, `0x02` UTF-8), the text and a zero terminator.

What aa-tile sends: one record, device number 1, **status 0**, class 0, type 0x12, the phone's name as UTF-8, an
empty serial. With status 0 the HMI's "CarLife available" and "CarLife active" flags stay false, exactly as when the
function answers with the error, so nothing else in the HMI changes.

Where the HMI shows the name: the main-menu tile is the "projected modes" pad (`hmiprojectedmodesid6lpad.pba`,
`CHmiProjectedModesPadController`), with three fields: the logo, `Phone_Text` and `Phone_battery_Icon`. When the pad
switches to CarLife it reads `Phone_Text` from the name of the first type 0x12 record (`CDevCarGadgetCarLife`,
`getDeviceInfo2Status`), **once**. So the name must reach the HMI before the tile is shown: aa-tile holds back
AppState "shown" until the DeviceInfo2 Status has gone out, for at most 5 s. The first 5.1 build sent the name after
showing the tile: the iDrive accepted it (three runs on a MINI F60) and nothing appeared. The new order is not run in
a car yet. The battery icon of that pad comes from the phone state service, not from this device.

Where the name comes from: nbt-aad logs `ServiceRequest from the phone: '<name>' <address> service ...` when the
phone asks for the connection. When Android Auto connects, aa-tile looks for the last such line in nbt-aad's log
(the RAM log `/dev/shmem/nbt-aad.log`, or `<stick>/nbt-aad.log` when "Save logs to USB" is on) and keeps the last
name it found. No name yet: 0xCC8 gets the error as before, and the Status is sent as soon as a name is known.
Limits: a session opened by the car has no such line, and with nbt-aad's logging turned off there is no name.
