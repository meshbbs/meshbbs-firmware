# What a repeater did, hour by hour

A repeater on a mast has no internet. So it writes down a few numbers for each hour. When an
admin's app connects, it fetches the hours, uploads them, and only then tells the repeater to
delete them.

- **Numbers only.** No names, no keys and no texts of anybody.
- **For admins only.** Everybody else gets no answer, like from a firmware that doesn't know this.
- **With or without the board.** A build has it if `HOURS_KEPT` is set. It takes 38 bytes of memory
  for each hour, 27 KB for 30 days.

## How long

The newest 30 days are in memory. The flash gets the new ones twice a day, and before a restart by
command or an update. After a restart, at least the last 9 days are still there. A power cut also
loses what came since it was saved, 12 hours at most.

Why not every hour: each time erases some of the seven pages of the nRF52's small file system, and
a page is made for 10,000 times. Twice a day, the busiest page lasts about 7 years, every hour only
one. Simulated for a year with the real file system, also with an app that deletes every day.

## Questions

Sent like those to the board (see `docs/SYNC.md` in meshbbs-nano): MeshCore's request packet
(`PAYLOAD_TYPE_REQ`), from an app with `CMD_SEND_BINARY_REQ`, to the repeater itself after a login as
admin. The first byte is `0x42`, the second one says what is asked. Numbers have the lowest byte
first. Packets are filled up with zeros.

| | Question | Answer |
|---|---|---|
| 32 | **Hours**: from hour `u16` | 32, size of a record `u8`, how many hours follow after these `u16`, then up to 4 records, the oldest first |
| 33 | **Forget**: up to and including hour `u16` | 33, how many hours are left `u16` |
| 34 | **Prove**: a code, 16 bytes | 34, signature, 64 bytes |

- If the question came by flood, there are at most 2 records in an answer.
- Always use the size of a record from the answer. Later versions may add fields at the end.
- Nothing there, or nothing that new: an answer without records.
- The hour that is still running isn't sent. After a restart, without the time, the newest one
  isn't either, because it might be that one.
- Forget only deletes what is there at that moment. Whatever the number was, later hours stay. After a power
  cut, deleted hours can come back, also one that was saved half finished before a restart. So
  whoever collects them has to take the same hour twice. The one with more minutes counts, and if
  they have the same, the later one.

A day is 912 bytes in 6 answers. At SF8 / 62.5 kHz in direct reach that is 7 to 11 seconds on the
air, questions included (calculated).

## A record

38 bytes. Counters stop at their highest value.

| Byte | |
|---|---|
| 0 | hour `u16`: whole hours since 2026-01-01 00:00 UTC |
| 2 | minutes that it ran `u8` |
| 3 | restarts `u8` |
| 4 | battery, lowest and highest, `u16` each, in mV. 0 is unknown |
| 8 | temperature of the chip, lowest and highest, `i8` each, in °C. -128 is unknown |
| 10 | noise floor, average, `u8`: 95 is -95 dBm. 0 is unknown |
| 11 | airtime sent and received, `u16` each, in seconds. Sent is with the board |
| 15 | packets received by flood and direct, `u16` each |
| 19 | packets sent by flood and direct, `u16` each, with those of the board |
| 23 | receive errors `u16` |
| 25 | duplicates `u16` |
| 27 | neighbours `u8`: other repeaters that it heard directly in this hour |
| 28 | repeaters and clients, `u8` each: different ones that sent an advert in the last 24 hours |
| 30 | adverts, channel messages and private messages, `u16` each |
| 36 | posts on the board `u16`, 0 without a board |

- **Repeaters and clients** are for 24 hours, because most send an advert only once or twice a day.
  Adding them up makes no sense. They start at 0 after a restart, and stop at 200 together.
- **Neighbours** are told apart by the first byte of their key, because that is what a packet says
  about who passed it on. Two with the same one count once. If the repeater was restarted within the
  hour, it is the larger number of before and after that.
- **Adverts and messages** count once, however often they are repeated, and not those that the
  repeater or its board sent. It can't read the private ones. Commands to repeaters and boards look the same.
- **There is no meter for energy,** only the battery and the time of sending.
- **Hours can be missing:** when it was off, or its clock wasn't right yet. If the clock was ahead and
  is set back, the hours after that are deleted, and the hour of the correction can have a bit of both.
  It has to stay like that for a minute first, because a clock can also be wrong for a moment.

## Prove

Shows that whoever has the code is an admin of this repeater, for example to register it on a
website. The repeater signs 64 bytes with its own key (Ed25519):

1. the 15 characters `MeshBBS owner 1` and a zero
2. its public key, 32 bytes
3. the code, 16 bytes

An advert begins with the public key, so nobody can have one signed in this way. The website should
make each code by chance, take it once, and only for a few minutes. An app should only pass on codes
from the website that it belongs to.
