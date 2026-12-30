# MeshBBS in MeshCore

MeshCore's own firmware, complete, with a bulletin board inside: rooms and
private mail that wait until people are back in range. No second radio, no
computer, no internet.

**[See it in action](https://meshbbs.org/#try)** · **[Manual](https://meshbbs.org/manual)** · MeshCore's own [README](../README.md)

| | For | Radios |
|---|---|---|
| **MicroBBS** | repeaters | Seeed XIAO nRF52840 with Wio-SX1262, SenseCAP Solar Node P1 and P1 Pro |
| **NanoBBS** | handhelds | Seeed Wio Tracker L1 and L1 Pro |

> **In testing.** It builds, and it works with simulated radios. It has
> not run on a real radio yet. The builds are under
> [Actions](https://github.com/meshbbs/meshbbs-firmware/actions/workflows/board.yml),
> and there is no release until they have. If you try one, please
> [tell us how it went](https://github.com/meshbbs/meshbbs-nano/issues/new?title=It%20works%20on%20...).

## How it fits in

- The board is a second node in the same radio, with its own key and name. The
  MeshCore app shows it as a room like any other: log in and you get what you
  missed, write and all members can read it. `M anna See you at six` is for Anna
  alone. `H` lists the rest.
- The repeater or the handheld works as before, with the board on or off.
- On a handheld the page "BBS" in the radio's menu turns it on. On a repeater,
  send `bbs password <new>` on its admin page or over USB.
- Until you `set guest.password <word>`, any password lets people log in. To read
  or write they need your approval either way.
- `set welcome <text>` greets newcomers in your own words, 100 bytes at most. The
  board adds how to join. On a repeater's own page it is `bbs set welcome <text>`,
  as with all commands for the board.
- `bbs heard` on a repeater lists who it hears directly: ID, coding rate, signal
  to noise ratio, and how long ago.
- It only sends to people who logged in or wrote something in the last half hour,
  and at most 180 seconds in any hour.

## What we changed

`main` is MeshCore, untouched. `bbs` is `main` plus the board, and takes in
MeshCore's changes every day if all tests pass.

- `src/helpers/bbs/`: the board as a guest in the radio
- `variants/meshbbs/`: the versions, and `build.sh`
- `test/bbs/`: people, a repeater and power cuts, simulated
- a few lines between `#ifdef WITH_BBS` in the companion and the repeater

The board itself, in Rust, is in
[meshbbs-nano](https://github.com/meshbbs/meshbbs-nano/tree/nrf52/board).

```sh
git clone -b bbs https://github.com/meshbbs/meshbbs-firmware
git clone -b nrf52 https://github.com/meshbbs/meshbbs-nano
cd meshbbs-firmware
variants/meshbbs/build.sh ../meshbbs-nano/board
```

## Your radio isn't there?

If MeshCore runs on it and it has an nRF52840, it is mostly a few lines in
[`variants/meshbbs/platformio.ini`](../variants/meshbbs/platformio.ini). Pull
requests are welcome.

MeshCore is under the MIT license. The board is under the AGPL 3.0. This is an
independent project and not part of MeshCore.
