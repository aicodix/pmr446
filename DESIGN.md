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
