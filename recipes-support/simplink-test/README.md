# simplink-test

Diagnostic for LG Simplink over HDMI-CEC: does a completed Simplink handshake
make an LG TV forward the number keys (User Control Pressed `0x20`-`0x29`)?

It claims one logical address, becomes the exclusive passthrough follower (so
the kernel sends no automatic Feature Abort and leaves every reply to it),
answers the LG vendor handshake as libCEC's `SLCommandHandler` does and logs
every frame with a timestamp. The LG protocol is not public: the vendor replies
are libCEC's reverse-engineered behaviour and are logged as such.

## Run

```sh
systemctl stop kodi                  # Kodi holds /dev/cec0
fuser -v /dev/cec0                   # must list nothing
echo 2 > /sys/module/cec/parameters/debug   # optional: kernel CEC log in dmesg
simplink-test 2>&1 | tee /tmp/simplink.log
```

Ctrl+C prints a summary (frames, keys, whether numbers arrived) and clears the
logical address. Restart Kodi afterwards: `systemctl start kodi`.

Defaults: Record device, CEC 1.4, LG vendor id `0x00e091`, OSD name `Kodi`,
libCEC master Simplink behaviour. Variants for A/B runs:

| Option | Purpose |
|---|---|
| `--sl 6.0.2` | libCEC 6.0.2 behaviour (the libCEC in this image) instead of master |
| `--type playback` / `tuner` | other device types |
| `--cec-version 1.3a` / `2.0` | other CEC versions |
| `--vendor-id none` | do not claim the LG vendor id |
| `--activate` | become active source as soon as the address is held |
| `--no-simplink` | abort vendor commands (previous behaviour, baseline) |
| `--no-passthrough` | let the kernel answer version, PA, vendor id, OSD name |
| `--tx-gap MS` | pause after each completed transmit (default 50, `0` = back-to-back) |

## Back-to-back transmits fail on RK3528

On the ROCK 2F a frame sent right after another frame from the board fails
with `ERROR|MAX_RETRIES` within a few ms, while frames sent after something
was received go through. The CEC core uses the "next transfer" signal free
time for the second frame, which dw-hdmi-cec maps to `CEC_CTRL_IMMED`. The
first test lost the Simplink `ACK init` (`89 02 05`) this way, right after the
power status report. The program therefore sends one frame at a time with a
pause (`--tx-gap`); if frames still fail, the driver needs fixing.

## What to test and send back

1. TV on, on the board's HDMI input; start the program; wait for `Simplink
   initialised`.
2. Press OK, up, down, then 0-9, channel up/down.
3. Switch the TV to another input and back, without standby.
4. TV standby, then on again: check whether the logical address is lost and
   recovered (`STATE`, `CONF` lines).

Send the whole log, plus `dmesg | grep -i cec` if the kernel debug was on.
Number keys show up as `*** NUMBER n RECEIVED ***`; LG proprietary keys may
show up as `VENDOR REMOTE BUTTON`.

## Host test without a TV

`test/fakecec.c` fakes `/dev/cec0` and replays an LG handshake taken from a real
log, plus a number key, an unknown opcode and (with `FAKE_LOSS=1`) a lost
logical address:

```sh
gcc -std=gnu11 -Wall -Wextra -o simplink-test files/simplink-test.c
gcc -shared -fPIC -o fakecec.so test/fakecec.c -ldl
LD_PRELOAD=./fakecec.so ./simplink-test -d /dev/fakecec   # Ctrl+C after a few seconds
```
