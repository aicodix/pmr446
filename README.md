# PMR446 Scanner

Hears all 16 channels of PMR446 at once, with an RTL-SDR dongle, in the browser.
Nothing is scanned one after another: a channelizer takes every channel out of
the 2.4 MHz of the dongle, and each has its own NFM demodulator and squelch, so
no call is missed. Based on [webfm](https://github.com/aicodix/webfm).

Supported tuners: Elonics E4000 and Rafael Micro R820T.

## Listening

- Every channel has a card: how far its carrier is above the noise, the squelch
  as a line, and when it was last open. A thick frame is a channel you hear.
- "hear" takes a channel in or out, and "only" leaves just that one.
- With more than one open, they are mixed, spread from channel 1 on the left to
  16 on the right, or one at a time: that one stays until it closes, and the next
  open one follows.
- The squelch is in dB of the carrier over the noise in the channel, so it does
  not depend on the gain. At zero all channels are open.
- The tone (CTCSS) or code (DCS) a radio sends under the voice is on the card, and
  a channel can be set to hear only one of them, or all but one. It is heard 0.4 s
  later then, as it takes that long to know, and so nothing of the beginning is
  lost. Radios with a "privacy code" send one, and often a whole group has the same.
- DCS has two names for the same code: D047I is D023N here. Radios that only have
  numbers count CTCSS from 1 to 38 and DCS from 39: 66 is D172N.

## The gain

It is set by hand. An automatic one, as webfm has, climbs all the way up while the
band is silent, and then a radio nearby overloads the dongle. Higher hears weaker
radios, but a strong one must not clip: the I/Q picture should stay a round cloud
or circle, without flat sides. If one radio opens other channels too, lower the
gain.

## The crystal

At 446 MHz, 28 ppm are a whole channel, and many dongles are off by more. Those
with a TCXO are good to 1 ppm or so and need nothing. For the others, the first
time:

1. Send on a known channel with a radio of your own.
2. Change the ppm until the signal is in that channel in the picture of the band.
3. Click how far off it is, on the card of the channel.

Radios are off by up to 1 kHz themselves, about 2 ppm.

## Where the dongle is

With an R820T, the dongle starts in the middle of the band, at 446.1 MHz, on the
border of channels 8 and 9. Its DC would look like a carrier there and is taken out.
An E4000 is also noisy around its middle, which made channels 8 and 9 deaf by 3 dB,
so it starts 500 kHz below, at 445.6 MHz. If you moved the dongle before, it stays
where you put it, until you reset to defaults. Drag the
RF spectrum or type a frequency to move it, as far as the band is still in there,
up to 1.08 MHz to either side. A strong station can make products in the tuner
that land in a channel, and somewhere else they fall elsewhere. Less gain helps
as well.

## Build

Needs Clang and LLD with the WebAssembly target and the
[aicodix DSP library](https://github.com/aicodix/dsp) in `~/dsp`:

```
git clone https://github.com/aicodix/dsp.git ~/dsp
make
make check
```

Use `make DSP=/path/to/dsp` if the library is somewhere else. `make check` needs
Node.js: it sends made up signals through the module and measures what comes out.

The module is built with `-nostdlib`, so [quirks.hh](quirks.hh) provides the few
functions the library needs. [pmr446.hh](pmr446.hh) shows how functions are
exported to JavaScript.

The page loads the committed `pmr446.wasm`, so commit it again after changing
`pmr446.cc`.

## Version

The footer shows a fingerprint of the files the page runs from, as GitHub
Pages serves the files without a build step. In a checkout:

```
node version.mjs            # the fingerprint of the files as they are here
node version.mjs 3f9a1c2b   # the commits whose files have that fingerprint
```

## Structure

- `index.html`: the controls, nothing else runs on the page itself
- `worker.js`: owns the dongle, the WebAssembly module and the canvases, and
  corrects for the crystal
- `pmr446.cc`: the module: channelizer, demodulators, squelch, audio and the
  pictures. See [DESIGN.md](DESIGN.md) for how and why
- `audio.js`: an audio worklet that plays the samples and follows the clock
  drift between the dongle and the sound card
- `e4000.js`, `r820t.js`, `rtl2832u.js`: tuner and USB drivers
- `version.js`, `blake2s.js`: the fingerprint shown in the footer
- `check_channels.mjs`, `check_version.mjs`: the checks

They only talk through messages, so no `SharedArrayBuffer` and no special
HTTP headers are needed.

## Run

WebUSB needs a browser that supports it, such as Chrome, and a page served
from HTTPS or localhost:

```
python3 -m http.server
```

Open <http://localhost:8000/> and click "Connect". Disconnect before leaving the
page.

## Credits

The tuner and USB drivers were written from scratch in JavaScript. Register
numbers and values were taken from
[osmocom rtl-sdr](https://github.com/osmocom/rtl-sdr), the Linux kernel drivers
and [Google's Radio Receiver](https://github.com/google/radioreceiver).

See [LICENSE](LICENSE) for the license.
