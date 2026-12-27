# The signal path

How [pmr446.cc](pmr446.cc) gets from the samples of the dongle to the audio of 16
channels and the pictures, and why the numbers are what they are.

```
dongle, 2.4 MHz, 8 bit I/Q, blocks of 32768
  |
FFT of 40960, a hop of 32768
  |-- power of the bins --> RF spectrum, the band, waterfalls
  '-- 16 times, the bins around a channel --> inverse FFT of 640
        |
      37.5 kHz: demodulator, squelch, three blocks of delay
        |        |
        |     below 300 Hz, 1172 Hz: CTCSS and DCS
        |
      added up, left and right
        |
FFT of 3000, a hop of 750 --> voice filter, de-emphasis --> inverse FFT of 3840 or 3528
        |
sound card, 48 or 44.1 kHz
```

## The channelizer

A product in frequency is a convolution in time, but one that goes around in a
circle. So the blocks overlap, and what the circle spoiled is thrown away
(overlap-save). As only the bins that pass are taken, a short inverse FFT comes
out at a lower rate right away: filter, mixer and decimator in one. The long FFT
is done once, and a channel costs only its short one.

A polyphase filter bank wants the channels on a grid that divides the rate, and
all of the 2.4 MHz comes out. Here a channel can be anywhere, which the correction
of the crystal needs, and the same FFT gives the pictures.

| | |
|---|---|
| FFT | 40960, 58.6 Hz per bin |
| hop | 32768, one block from the dongle, 13.7 ms |
| overlap | 8192, 3.4 ms |
| inverse FFT | 640, a 64th, so 37.5 kHz |
| filter | 8191 taps, flat to 5.5 kHz, 80 dB down at 7 kHz |

FM with 2.5 kHz of deviation and voice up to 3 kHz needs 5.5 kHz to each side, and
the channel beside it begins at 7 kHz. The filter needs all of the overlap for that.

A channel is taken from the closest bin, up to 29 Hz off, which is only a small DC
after the demodulator. A shift by one bin turns by 8/10 per hop, so `turn` counts
tenths of a turn, and the oscillator goes on without a jump.

### DC

The DC of the dongle is a carrier to the squelch, and less than one step of the
ADC opens a channel, or two when it is on their border. All of it is in one bin,
so it is taken out there, as a mean over about 16 blocks. Not the bin of each block
as it is: the stations leak a little into it, with another phase every block, and
taking that out would leave a carrier for the channel beside a strong one.

The DC also changes, and not by the tuner. With the gain low, for a radio nearby,
the noise is only an eighth of a step of the 8 bits, so nearly all samples are one of
two values, and their mean is not where the middle is. A strong station covers all
the values, and the mean is right. In a recording of an R820T at 14.4 dB, the middle
was at 127.40 all the time, but the mean at 127.20 without the station. The mean over
16 blocks takes 0.2 s to follow, and so a closed channel does not open as long as
half of its carrier or more is what is left in the bin of the DC.

### The noise around the DC

The E4000 mixes right down to zero, and there is the flicker noise of its mixer and
of all that comes after. In recordings at 446.1 MHz, an E4000 at 42 dB of gain and an
R820T at 49.6 dB, the noise is over that at 400 kHz by:

| | 2 kHz | 5 kHz | 10 kHz | 40 kHz | 100 kHz | 200 kHz |
|---|---|---|---|---|---|---|
| E4000 | 6.4 dB | 4.0 dB | 3.2 dB | 2.2 dB | 1.6 dB | 1.1 dB |
| R820T | 0.9 dB | 0.8 dB | 1.0 dB | 0.8 dB | 0.6 dB | 0.3 dB |

With the E4000 it goes on up to 12 dB at 300 Hz, and below 100 Hz the DC cancellation of
the RTL2832U takes it out. This is noise and no line, so unlike the DC, nothing can be
subtracted. With the dongle in the middle of
the band, a carrier in channels 8 and 9 has 3.2 dB less over the noise than in 5 and
12. Moving the edge of the filter 1 kHz away from the DC gives back only 1.4 dB, and
a loud voice 1 kHz off looks 8 dB worse to the squelch.

So an E4000 starts 500 kHz below the middle of the band, where all channels are within
0.4 dB. Farther out the noise falls faster, 1.8 dB below that at 400 kHz by 800 kHz and
6.4 dB by 1 MHz, but that looks like the filter of the tuner, which takes the stations
down as well.

An R820T has its middle at an IF of 3.57 MHz, not at zero, and starts in the middle of
the band. There, channels 8 and 9 are as good as the others, within 0.5 dB, and 500 kHz
away would give only 0.5 dB more. Even at 49.6 dB, all of its gain, the noise is only
0.8 steps of the ADC, so weak radios need the gain high.

### Pictures

A pixel of the RF spectrum is the power of 40 bins, weighted by the response of a
filter, and one of the band is the power of four bins. The circle would leak
everywhere, so for the power the block fades in and out over the overlaps, with
fades whose powers add up to one. The channels need the bins without the fades, so
those are done after the FFT, as a short convolution of the bins.

## Squelch

FM has a constant envelope and noise has not. With `C` and `N` the powers of the
carrier and of the noise, the mean of the power is `C + N` and that of its square
is `C² + 4CN + 2N²`, so `C² = 2 mean(p)² - mean(p²)`. That needs neither the level
nor the noise floor, a strong station that raises the noise does not open the
other channels, and what is said makes no difference.

- Two good blocks open a channel. The default is 3 dB, as weak radios need it, and
  noise alone opened none in 135 s, not even at 1 dB.
- Three bad ones in a row, 3 dB lower, close it, so a short fade does not.
- The audio waits three blocks, 41 ms. So the blocks that opened it are played,
  and the three bad ones are not: no burst of noise at the end.
- The last sideband of a strong station beside a channel can be a single line in
  its edge, as constant as a carrier. So a channel 25 dB weaker than the one beside
  it, and off towards it by 2.5 kHz or more, stays closed.

How far a carrier is off is the mean of the demodulator while open. It is taken
out before the audio fades in and out, as it would thump.

## CTCSS and DCS

Under the voice, a radio can send a steady tone, one of 50 from 67 to 254.1 Hz, or
a code: 23 bits over and over, at 134.4 bits per second. Every open channel looks
for both, whether someone filters or not. A lowpass of 1025 taps gives every 32nd
sample, 1172 Hz, and the last 20 blocks of that, 273 ms, are the window.

- CTCSS: Hann and an FFT of 1024, mostly zeros, so 1.14 Hz per bin, and a parabola
  through the peak gives the frequency to a fraction of that. The closest tones are
  2.3 Hz apart. The line must have 60% of all the power from 45 to 265 Hz, at least
  80 Hz of deviation, and be within 1.2 Hz of a tone.
- A hummed note can look like that for a moment, but a voice wavers and a crystal
  does not. So the frequency must stay within 0.2 Hz, five blocks long.
- DCS: the mean of each of 35 bits, beginning where the bits differ the most. Those
  seen twice are added, and the threshold is between the mean of the ones and that
  of the zeros, as the carrier can be off. Nobody says where a word begins, but the
  words are of a cyclic Golay code: every shift of one is seven bits or more from
  any other, so of all the shifts and codes, only one can be two bits away or less.
  Then all of the 35 bits must look like it, with a correlation of 0.8.
- An inverted word is another code of the list: 023 inverted is 047. So there is no
  telling them apart, and only the name that is not inverted is shown.

After 32 blocks, 0.44 s, without an answer there is no tone. A channel with a filter
waits that long with its audio, instead of three blocks, and each block of it has
the tone as known by the time it plays: nothing of the beginning is lost and nothing
of the wrong ones is heard. Once there is an answer, another one must come 20 times
in a row, as when a stronger radio talks over the first, and goes back to where that
began. The answer stays for 0.5 s without a tone or a carrier, for short fades.

Made up signals at 5 dB of carrier over the noise and 300 Hz of deviation: CTCSS
known 98% of the time and DCS 100%, and never a wrong one.

## Audio

All after the demodulators is linear, so the channels are added up first and
filtered once. Left is the real part and right the imaginary one, and a real
filter keeps them apart.

- Flat from 320 Hz to 3 kHz, and 60 dB down at 250 Hz, as CTCSS goes up to 254 Hz.
  That needs 2049 taps, 55 ms, so the overlap is three quarters.
- De-emphasis of 6 dB per octave, an RC with its knee at 200 Hz, below the voice.
- The hop of 20 ms is 960 samples at 48 kHz and 882 at 44.1 kHz. For any other
  rate, the page asks for 48 kHz and the browser converts.

## The crystal

If the crystal is off, the dongle counts all frequencies wrong by the same part.
So the worker counts as the dongle does, with the band a little beside where it
really is, and only the frequencies shown are the true ones. The spacing of the
channels is off by the same part, but that is less than 1 Hz per channel.
