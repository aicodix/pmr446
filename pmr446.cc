/*
Every channel of PMR446 at once, from an RTL-SDR dongle, in WebAssembly

Copyright 2019 Ahmet Inan <inan@aicodix.de>
*/

#include "quirks.hh"
#include "atan2.hh"
#include "complex.hh"
#include "pmr446.hh"
#include "log2.hh"
#include "fft.hh"
#include "fmd.hh"
#include "window.hh"
#include "filter.hh"
#include "movext.hh"

typedef DSP::Complex<float> cmplx;

static const int SAMPLES = 32768;
static const int BINS = 1024;
static const int INPUT = 32768;
unsigned char buffer[2 * INPUT];
cmplx samples[SAMPLES];
float dB_rf[BINS];

// PMR446: 16 channels of 12.5 kHz from 446.0 to 446.2 MHz, the first one in the
// middle of its 12.5 kHz at 446.00625 MHz
static const int CHANNELS = 16, CHANNEL_SPACING = 12500;

// The channelizer: every channel goes from the dongle's rate to a 64th of it,
// 37.5 kHz, by fast convolution: one FFT over the block and OVERLAP samples
// before it, the same for all of them, of which each takes only the bins around
// it, times the filter, and a short FFT back. So the filter can be long, with a
// linear phase, which the distortion of FM needs, and steep against the channels
// beside it, and one more channel costs next to nothing.
static const int DECIMATE = 64;
static const int OVERLAP = INPUT / 4;
static const int FRONT_BINS = INPUT + OVERLAP;
static const int CHANNEL_BINS = FRONT_BINS / DECIMATE;
static const int CHANNEL = INPUT / DECIMATE;
DSP::FastFourierTransform<FRONT_BINS, cmplx, -1> front_fwd;
DSP::FastFourierTransform<CHANNEL_BINS, cmplx, 1> front_bwd;
// the end of the block before, then this block
cmplx front_hist[FRONT_BINS];
cmplx channel_freq[CHANNEL_BINS], channel_time[CHANNEL_BINS];

// The RF spectrum comes from the same FFT: each pixel is the mean power behind a
// filter of its own, which by Parseval is the power of the bins, weighted by the
// filter's response, without going back to time. The bins alone would see the
// block as going around in a circle, and the jump from its end to its start
// leaks everywhere. So the block has to fade in and out over the overlaps, and
// as the powers of the fades of two blocks add up to one, every sample counts
// the same. The channels need the bins without the fades, so they are done after
// the FFT: a product in time is a convolution in frequency, and as the fades are
// smooth, FADE_REACH bins to each side are enough for 80 dB.
static const int PIXEL_BINS = FRONT_BINS / BINS;
static_assert(PIXEL_BINS * BINS == FRONT_BINS, "a pixel must be a whole number of bins");
static const int FADE_REACH = 8;
float fade_freq[FADE_REACH + 1];
// Hann times a sinc with its cutoff half a pixel away: 6 dB down at the border
// to the next pixel, 60 dB at its middle and 80 dB half a pixel further
static const int PIXEL_TAPS = 8 * BINS, PIXEL_REACH = 3 * PIXEL_BINS / 2;
float pixel_weight[2 * PIXEL_REACH + 1];
// the power of the bins, from the lowest frequency to the highest, and with
// room at both ends for what goes around, as the bins themselves
float bin_power[FRONT_BINS + 2 * PIXEL_REACH];
cmplx front_ring[FRONT_BINS + 2 * FADE_REACH];
cmplx *const front_freq = front_ring + FADE_REACH;

bool show_rainbow = true;
int draw_color = 0;
int cur_irate = 0;
// after the channelizer, where the demodulators run
int cur_srate = 0;
int cur_opos = 0;

template <typename TYPE, int WIDTH, int HEIGHT>
struct Image {
	static const int width = WIDTH;
	static const int height = HEIGHT;
	static const int length = WIDTH * HEIGHT;
	TYPE pixels[length];
	static TYPE overwrite(int, int, TYPE, TYPE c)
	{
		return c;
	}
	template <typename OP>
	void set(int x, int y, TYPE c, OP op)
	{
		if (0 <= x && x < width && 0 <= y && y < height)
			pixels[width * y + x] = op(x, y, pixels[width * y + x], c);
	}
	void set(int x, int y, TYPE c)
	{
		if (0 <= x && x < width && 0 <= y && y < height)
			pixels[width * y + x] = c;
	}
	template <typename OP>
	void fill(TYPE c, OP op)
	{
		for (int y = 0; y < height; ++y)
			for (int x = 0; x < width; ++x)
				pixels[width * y + x] = op(x, y, pixels[width * y + x], c);
	}
	void fill(TYPE c)
	{
		for (int i = 0; i < length; ++i)
			pixels[i] = c;
	}
	template <typename OP>
	void vline(int x, TYPE c, OP op)
	{
		if (0 <= x && x < width)
			for (int i = 0; i < height; ++i)
				set(x, i, c, op);
	}
	void vline(int x, TYPE c)
	{
		if (0 <= x && x < width)
			for (int i = 0; i < height; ++i)
				set(x, i, c);
	}
	template <typename OP>
	void hline(int y, TYPE c, OP op)
	{
		if (0 <= y && y < height)
			for (int i = 0; i < width; ++i)
				set(i, y, c, op);
	}
	void hline(int y, TYPE c)
	{
		if (0 <= y && y < height)
			for (int i = 0; i < width; ++i)
				set(i, y, c);
	}
	// only made for abs(x0-x1) <= 1
	template <typename OP>
	void vline(int x0, int y0, int x1, int y1, TYPE c, OP op)
	{
		int a0 = min(y0, (y0 + y1) / 2);
		int a1 = max(y0, (y0 + y1) / 2);
		for (int y = a0; y <= a1; ++y)
			set(x0, y, c, op);
		int b0 = min((y0 + y1) / 2, y1);
		int b1 = max((y0 + y1) / 2, y1);
		for (int y = b0; y <= b1; ++y)
			set(x1, y, c, op);
	}
	void vline(int x0, int y0, int x1, int y1, TYPE c)
	{
		vline(x0, y0, x1, y1, c, overwrite);
	}
	// only made for abs(y0-y1) <= 1
	template <typename OP>
	void hline(int x0, int y0, int x1, int y1, TYPE c, OP op)
	{
		int a0 = min(x0, (x0 + x1) / 2);
		int a1 = max(x0, (x0 + x1) / 2);
		for (int x = a0; x <= a1; ++x)
			set(x, y0, c, op);
		int b0 = min((x0 + x1) / 2, x1);
		int b1 = max((x0 + x1) / 2, x1);
		for (int x = b0; x <= b1; ++x)
			set(x, y1, c, op);
	}
	void hline(int x0, int y0, int x1, int y1, TYPE c)
	{
		hline(x0, y0, x1, y1, c, overwrite);
	}
	template <typename OP>
	void low_angle(int x0, int y0, int x1, int y1, TYPE c, OP op)
	{
		int dx = x1 - x0;
		int dy = y1 - y0;
		int yi = 1;
		if (dy < 0) {
			yi = -1;
			dy = -dy;
		}
		int D = 2 * dy - dx;
		int y = y0;
		for (int x = x0; x <= x1; ++x) {
			set(x, y, c, op);
			if (D > 0) {
				y += yi;
				D -= 2 * dx;
			}
			D += 2 * dy;
		}
	}
	template <typename OP>
	void high_angle(int x0, int y0, int x1, int y1, TYPE c, OP op)
	{
		int dx = x1 - x0;
		int dy = y1 - y0;
		int xi = 1;
		if (dx < 0) {
			xi = -1;
			dx = -dx;
		}
		int D = 2 * dx - dy;
		int x = x0;
		for (int y = y0; y <= y1; ++y) {
			set(x, y, c, op);
			if (D > 0) {
				x += xi;
				D -= 2 * dy;
			}
			D += 2 * dx;
		}
	}
	template <typename OP>
	void line(int x0, int y0, int x1, int y1, TYPE c, OP op)
	{
		if (abs(y0 - y1) < abs(x0 - x1)) {
			if (x0 < x1)
				low_angle(x0, y0, x1, y1, c, op);
			else
				low_angle(x1, y1, x0, y0, c, op);
		} else {
			if (y0 < y1)
				high_angle(x0, y0, x1, y1, c, op);
			else
				high_angle(x1, y1, x0, y0, c, op);
		}
	}
	void line(int x0, int y0, int x1, int y1, TYPE c)
	{
		line(x0, y0, x1, y1, c, overwrite);
	}
};

static const int SCOPE_WIDTH = 256;
static const int SCOPE_HEIGHT = 256;
Image<int, SCOPE_WIDTH, SCOPE_HEIGHT> scope;

static const int SPECTRUM_WIDTH = BINS;
static const int SPECTRUM_HEIGHT = SPECTRUM_WIDTH / 4;
Image<int, SPECTRUM_WIDTH, SPECTRUM_HEIGHT> spectrum;

static const int SPECTROGRAM_WIDTH = SPECTRUM_WIDTH;
static const int SPECTROGRAM_HEIGHT = SPECTRUM_HEIGHT;
Image<int, SPECTROGRAM_WIDTH, SPECTROGRAM_HEIGHT> spectrogram;

// the band, 240 kHz of it: the 16 channels and 20 kHz to each side, four bins of
// 58.6 Hz a pixel, and its waterfall, a line of which is the mean of four blocks,
// so it goes back 14 seconds
static const int BAND_WIDTH = SPECTRUM_WIDTH;
static const int BAND_HEIGHT = SPECTRUM_HEIGHT;
Image<int, BAND_WIDTH, BAND_HEIGHT> band;
Image<int, BAND_WIDTH, BAND_HEIGHT> bandgram;
static const int BAND_PIXEL = 4, BAND_LINE = 4;
static const int BAND_BINS = BAND_WIDTH * BAND_PIXEL;
float band_pwr[BAND_WIDTH], band_sum[BAND_WIDTH];
int band_lines;

// fixed scales, the top set by a slider, in dB of a full scale tone at the ADC
static const int RF_SPAN = 80, BAND_SPAN = 80;
int rf_top = 0, band_top = 0;

// like robusto: the min and max of each bin over the last HOLD updates,
// at about 73 updates per second with 2.4 MHz about 1.75 seconds
static const int HOLD = 128;
typedef DSP::MovMinMax<float, HOLD> Hold;
Hold rf_hold[BINS], band_hold[BAND_WIDTH];
// tuner can take longer to settle, more so after a big step, and one block of
// the old spectrum would stay in the max for all of HOLD. So the holds start
// over and wait HOLD_SETTLE blocks, about 0.7 seconds, before they show
// again: while moving, only the current spectrum, as it comes.
static const int HOLD_SETTLE = 52;
int hold_wait;
float dB_low[BINS], dB_high[BINS], band_dB[BAND_WIDTH], band_low[BAND_WIDTH], band_high[BAND_WIDTH];

// a line through the dB values from dB_max at the top to dB_min at the bottom
template <typename IMAGE>
// nothing where dB is below -999, as beside a moved RF spectrum
void curve(IMAGE &image, const float *dB, float dB_min, float dB_max, int color)
{
	float scale = (image.height-1) / (dB_min-dB_max);
	for (int x = 0, j0 = 0; x < image.width; ++x) {
		int j1 = min(max(int(nearbyint(scale * (dB[x]-dB_max))), 0), image.height-1);
		if (x && dB[x] >= -999.f && dB[x-1] >= -999.f)
			image.vline(x-1, j0, x, j1, color);
		j0 = j1;
	}
}

int rgba(float r, float g, float b, float a)
{
	r = min(max(r, 0.f), 1.f);
	g = min(max(g, 0.f), 1.f);
	b = min(max(b, 0.f), 1.f);
	a = min(max(a, 0.f), 1.f);
	r = sqrt(r);
	g = sqrt(g);
	b = sqrt(b);
	//a = sqrt(a);
	int R = nearbyint(255.f * r);
	int G = nearbyint(255.f * g);
	int B = nearbyint(255.f * b);
	int A = nearbyint(255.f * a);
	return (A << 24) | (B << 16) | (G << 8) | (R << 0);
}

int alpha(float a)
{
	a = min(max(a, 0.f), 1.f);
	int A = nearbyint(255.f * a);
	return A << 24;
}

int rainbow(float v)
{
	v = min(max(v, 0.f), 1.f);
	float r = 4.f * v - 2.f;
	float g = 1.f - 4.f * abs(v - .5f);
	float b = 2.f - 4.f * v;
	float a = 4.f * v;
	return rgba(r, g, b, a);
}

// one line more at the top of a waterfall
template <typename IMAGE>
void waterfall(IMAGE &image, const float *dB, float dB_min, float dB_max)
{
	for (int j = image.height-1; j; --j)
		for (int i = 0; i < image.width; ++i)
			image.pixels[image.width*j+i] = image.pixels[image.width*(j-1)+i];
	for (int i = 0; i < image.width; ++i) {
		float v = (dB[i]-dB_min) / (dB_max-dB_min);
		if (dB[i] < -999.f)
			image.pixels[i] = 0;
		else if (show_rainbow)
			image.pixels[i] = rainbow(v);
		else
			image.pixels[i] = alpha(v) | draw_color;
	}
}

float decibel(float);
void setup_spectrum();

void _start()
{
	for (int i = 0; i < BINS; ++i) {
		spectrogram.vline(i, rainbow((float)i/BINS));
		bandgram.vline(i, rainbow((float)i/BINS));
	}
	setup_spectrum();
}

cmplx convert(unsigned char *inp)
{
	float real(inp[0]), imag(inp[1]),
		bias(127.5), scale(0.0078125);
	return scale * cmplx(real - bias, imag - bias);
}

// The band need not be where the dongle is tuned: the channelizer takes the
// channels from where they are, while the RF spectrum shows the dongle's 2.4 MHz
// around its centre, with the band as a rectangle and a line at its middle.
int shift_hz;

// the middle of the band hz above the dongle's centre, or below for a negative hz
void set_shift(int hz)
{
	shift_hz = hz;
}

// While the dongle moves, the blocks in flight still come from where it was,
// for about 0.14 s: the RF spectrum, the waterfall and the rectangle are
// drawn view_hz farther up already, where it is going, so they follow the
// mouse at once, with nothing where the old blocks have no spectrum.
// The rectangle is drawn from what the worker set last, marker_hz from the
// dongle's centre where it is going, not from the shift of the blocks now,
// so it stays put while the dongle moves along.
int view_hz, marker_hz;

void moved();

// the holds start over whenever the picture moves, and stay where it stays
void set_view(int view, int marker)
{
	if (view != view_hz)
		moved();
	view_hz = view;
	marker_hz = marker;
}

// When the blocks from where the dongle went arrive depends on the USB stack,
// so it is seen in the RF spectrum: after a move by hz, a block looks like the
// last one before it moved by hz. The worker announces each move as it is made, with
// the band's shift from there, and the first block that shows it, or a
// few moves at once, takes their shift and moves the picture back, before the
// demodulators. A move too small to tell stays until the worker gives up and
// applies it with apply_moves.
static const int MOVES = 64;
int move_hz[MOVES], move_shift[MOVES], moves, moves_seen;
float dB_last[BINS];
bool have_last;

void expect_move(int hz, int shift)
{
	if (moves < MOVES) {
		move_hz[moves] = hz;
		move_shift[moves] = shift;
		++moves;
	}
}

// the band changed by hz while moves are on their way
void move_band(int hz)
{
	for (int i = 0; i < moves; ++i)
		move_shift[i] += hz;
}

void apply_moves(int count)
{
	count = min(count, moves);
	if (count <= 0)
		return;
	for (int i = 0; i < count; ++i)
		view_hz -= move_hz[i];
	set_shift(move_shift[count - 1]);
	moved();
	for (int i = count; i < moves; ++i) {
		move_hz[i - count] = move_hz[i];
		move_shift[i - count] = move_shift[i];
	}
	moves -= count;
	moves_seen += count;
	have_last = false;
}

// how many moves the module took since the last call
int moves_arrived()
{
	int count = moves_seen;
	moves_seen = 0;
	return count;
}

// the mean difference of this block against the last, moved by bins
float spectrum_difference(int bins)
{
	float sum = 0.f;
	int count = 0;
	for (int b = BINS / 16; b < BINS - BINS / 16; ++b) {
		int c = b + bins;
		if (c >= BINS / 16 && c < BINS - BINS / 16) {
			sum += abs(dB_rf[b] - dB_last[c]);
			++count;
		}
	}
	return count > BINS / 4 ? sum / count : 1e9f;
}

void detect_moves()
{
	if (moves && have_last) {
		float still = spectrum_difference(0);
		int best = 0, total = 0;
		float best_difference = still;
		for (int k = 1; k <= moves; ++k) {
			total += move_hz[k - 1];
			int bins = int(nearbyint(float(total) * BINS / cur_irate));
				// too small to tell from staying
			if (abs(bins) < 3)
				continue;
			float difference = spectrum_difference(bins);
			if (difference < best_difference) {
				best_difference = difference;
				best = k;
			}
		}
		if (best && best_difference < 0.8f * still)
			apply_moves(best);
	}
		// while waiting for a move the last block from before it is kept, as
		// the move can come in the middle of a block, which looks like neither
	if (moves && have_last)
		return;
	for (int b = 0; b < BINS; ++b)
		dB_last[b] = dB_rf[b];
	have_last = true;
}

// The filter of a channel: flat to 5.5 kHz, as FM with 2.5 kHz of deviation and
// voice up to 3 kHz needs, and 80 dB down at 7 kHz, where the channel beside it
// begins. So steep, it needs all of the overlap. Symmetric around zero, so its
// spectrum is real, and the same for every channel.
static const int IF_PASS = 5500, IF_STOP = 7000, IF_TAPS = OVERLAP - 1;
static_assert(IF_TAPS / 2 <= OVERLAP / 2, "the filter must fit in the overlap");
static const int IF_EDGE = 128;
static_assert(IF_EDGE < CHANNEL_BINS / 2, "the filter must fit in the short FFT");
float channel_response[2 * IF_EDGE + 1];

// only while setting up
cmplx *front_time()
{
	static cmplx time[FRONT_BINS];
	return time;
}

void channel_filter()
{
	DSP::Kaiser<float> window(2.5f);
	DSP::LowPass2<float> sinc((IF_PASS + IF_STOP) / 20, cur_irate / 10);
	for (int i = 0; i < FRONT_BINS; ++i)
		front_time()[i] = cmplx(0.f, 0.f);
	float sum = 0.f;
	for (int i = 0; i < IF_TAPS; ++i)
		sum += window(i, IF_TAPS) * sinc(i, IF_TAPS);
	for (int i = 0; i < IF_TAPS; ++i)
		front_time()[(i - IF_TAPS / 2 + FRONT_BINS) % FRONT_BINS] =
			cmplx(window(i, IF_TAPS) * sinc(i, IF_TAPS) / (sum * FRONT_BINS), 0.f);
	front_fwd(front_freq, front_time());
	for (int i = -IF_EDGE; i <= IF_EDGE; ++i)
		channel_response[IF_EDGE + i] = front_freq[(i + FRONT_BINS) % FRONT_BINS].real();
}

// the channel around the given bin, turned by tenths of a turn
const cmplx *channel_take(int bin, int tenths)
{
	cmplx turn(DSP::UnitCircle<float>::cos(tenths, 10), DSP::UnitCircle<float>::sin(tenths, 10));
	for (int i = 0; i < CHANNEL_BINS; ++i)
		channel_freq[i] = cmplx(0.f, 0.f);
	for (int i = -IF_EDGE; i <= IF_EDGE; ++i)
		channel_freq[(i + CHANNEL_BINS) % CHANNEL_BINS] = channel_response[IF_EDGE + i] *
			(turn * front_freq[(bin + i + 2 * FRONT_BINS) % FRONT_BINS]);
	front_bwd(channel_time, channel_freq);
		// half of the overlap before and half after are for the filter
	return channel_time + OVERLAP / 2 / DECIMATE;
}

void setup_spectrum()
{
	cmplx *time = front_time();
		// the fades, symmetric around the middle, so their spectrum is real
	for (int i = 0; i < FRONT_BINS; ++i) {
		int k = min(min(i, FRONT_BINS - i), OVERLAP);
		float s = DSP::UnitCircle<float>::sin(k, 4 * OVERLAP);
		// a quarter of a turn at most, in small steps
		int n = nearbyint(s * s * (1 << 24));
		time[i] = cmplx(DSP::UnitCircle<float>::sin(n, 1 << 26) / FRONT_BINS, 0.f);
	}
	front_fwd(front_freq, time);
	for (int i = 0; i <= FADE_REACH; ++i)
		fade_freq[i] = front_freq[i].real();
		// the filter of a pixel
	DSP::Hann<float> hann;
	DSP::LowPass2<float> sinc(1, 2 * BINS);
	float sum = 0.f;
	for (int i = 0; i < PIXEL_TAPS; ++i)
		sum += hann(i, PIXEL_TAPS) * sinc(i, PIXEL_TAPS);
	for (int i = 0; i < FRONT_BINS; ++i)
		time[i] = cmplx(i < PIXEL_TAPS ? hann(i, PIXEL_TAPS) * sinc(i, PIXEL_TAPS) / sum : 0.f, 0.f);
	front_fwd(front_freq, time);
		// scaled, so a tone of amplitude one gives a pixel of power one: the
		// power of the fades adds up to INPUT samples
	for (int i = -PIXEL_REACH; i <= PIXEL_REACH; ++i)
		pixel_weight[PIXEL_REACH + i] = norm(front_freq[abs(i)]) / (float(FRONT_BINS) * INPUT);
}

void measure_spectrum()
{
	for (int i = 0; i < FADE_REACH; ++i) {
		front_ring[i] = front_ring[FRONT_BINS + i];
		front_ring[FRONT_BINS + FADE_REACH + i] = front_freq[i];
	}
	float *power = bin_power + PIXEL_REACH;
	for (int i = 0; i < FRONT_BINS; ++i) {
		const cmplx *bin = front_freq + (i + FRONT_BINS / 2) % FRONT_BINS;
		cmplx sum = fade_freq[0] * bin[0];
		for (int k = 1; k <= FADE_REACH; ++k)
			sum += fade_freq[k] * (bin[-k] + bin[k]);
		power[i] = norm(sum);
	}
	for (int i = 0; i < PIXEL_REACH; ++i) {
		bin_power[i] = bin_power[FRONT_BINS + i];
		power[FRONT_BINS + i] = power[i];
	}
	for (int b = 0; b < BINS; ++b) {
		float sum = 0.f;
		for (int i = 0; i <= 2 * PIXEL_REACH; ++i)
			sum += pixel_weight[i] * bin_power[PIXEL_BINS * b + i];
		dB_rf[b] = decibel(sum + 1e-30f);
	}
}

// Each channel has its own demodulator and squelch, which run all the time,
// whether someone listens or not.
//
// The squelch looks at the carrier: FM has a constant envelope and noise has not,
// so from the mean of the power and of its square come the power of the carrier
// and that of the noise in the channel, without knowing the level of either,
// whatever is said, and the same for digital voice. A strong station nearby that
// raises the noise in the other channels does not open them.
//
// It takes OPEN_BLOCKS good blocks in a row to open and CLOSE_BLOCKS bad ones to
// close, 13.7 ms each. The audio waits for DELAY blocks, so when it opens, nothing
// of the beginning is lost, and when it closes, the noise after the end was never
// played, as those blocks are taken back.
//
// The last sidebands of a strong station reach over the edge of the channels beside
// it, and a single one of them is as constant as a carrier. But it is much weaker
// than the station and off towards it, and that together does not open a channel.
static const int OPEN_BLOCKS = 2, CLOSE_BLOCKS = 3, DELAY = 3;
static_assert(CLOSE_BLOCKS <= DELAY && OPEN_BLOCKS <= DELAY, "too late to take the blocks back");
static const int DEVIATION = 2500;

// Under the voice, a radio can send a tone, CTCSS, or a code, DCS, so that others
// open only for that one. Here every open channel looks for them, in what is left
// of its audio below 300 Hz, at a 32nd of the rate: 16 samples a block.
//
// It takes TONE_WINDOW blocks to tell, 273 ms, the same answer SURE_BLOCKS times,
// and after TONE_DELAY blocks without one there is none. So a channel with a filter
// for the tone plays that much later, and nothing of the beginning is lost.
static const int TONE_DECIMATE = 32, TONE_BLOCK = CHANNEL / TONE_DECIMATE;
static const int TONE_WINDOW = 20, TONE_SAMPLES = TONE_WINDOW * TONE_BLOCK;
static const int TONE_DELAY = 32, BLOCKS = TONE_DELAY + 1;
// flat enough up to 240 Hz, and it takes two blocks before the one now
static const int TONE_TAPS = 1025, TONE_CUTOFF = 290;
// a voice can hum like a tone for a moment, but not without wavering, so the
// frequency must stay within STEADY Hz, and changing the answer takes longer
static const int SURE_BLOCKS = 5, CHANGE_BLOCKS = 20;
static constexpr float STEADY = 0.2f;
// how long to remember the answer without a tone or without a carrier, 0.5 s
static const int LOST_BLOCKS = 36;
static_assert(TONE_WINDOW / 2 + CHANGE_BLOCKS < TONE_DELAY, "too late to change it");
static_assert(TONE_WINDOW + SURE_BLOCKS < TONE_DELAY, "too late to know the tone");
// tenths of a Hz for CTCSS, DCS_BASE and the code for DCS
static const int TONE_UNKNOWN = -1, TONE_NONE = 0, DCS_BASE = 10000;
enum { TONE_ANY, TONE_ONLY, TONE_NOT };

// 25 dB weaker, and off by the full deviation
static constexpr float STRAY_POWER = 316.f, STRAY_OFFSET = 1.f;
struct Channel
{
	DSP::FMD3<cmplx> demod;
	// where the oscillator is at the first sample a block gives, in tenths of a turn
	int turn;
	bool open;
	int good, bad;
	// the last blocks, the oldest is the next to play
	float audio[BLOCKS][CHANNEL];
	float mean[BLOCKS], offsets[BLOCKS];
	bool voice[BLOCKS];
	// the audio below the voice, and the tone in each block as known by now
	float low[TONE_WINDOW][TONE_BLOCK];
	int low_pos;
	int tone[BLOCKS];
	// the answer now, the one that may follow it, how often in a row it came,
	// and for how many blocks none came
	int tone_now, tone_next, tone_sure, tone_lost;
	// the frequency it began with, zero for DCS
	float tone_hz;
	// whether it is from before the channel closed the last time
	bool tone_old;
	// blocks since the channel opened or closed
	int since;
	// which tone to listen to, and the delay for it
	int filter, wanted, delay;
	// how far the carrier is off, as part of the deviation: a running mean at first
	float offset;
	int count;
	// the same as the block played before had it
	float bias;
	// from zero, silent, to FADE
	int gain;
	// of the block now
	float power_now, carrier_now, noise_now, error;
	// what is left of the DC in there, and for how many blocks it kept it closed
	float dc_now;
	int dc_blocks;
	// smoothed, for the page
	float power, carrier, offset_hz;
	// where this channel sits between left and right
	float left, right;
};
Channel channels[CHANNELS];
int block_pos;
// the carrier over the noise at which the squelch opens and closes, zero is always open
float squelch_open, squelch_close;
unsigned channels_on = 0xffff;
// all the open channels together, or only one of them until it closes
bool mix_all = true;
bool spread = true;
int held = -1;
static const int FADE = CHANNEL / 2;
// for the page: open, heard, dB of the carrier over the noise, dB of a full
// scale tone, Hz the carrier is off, and the tone
static const int VALUES = 6;
float channel_info[CHANNELS][VALUES];

// Voice from 300 Hz to 3 kHz, the subtones of CTCSS up to 254 Hz 60 dB down, and the
// de-emphasis, for all the channels at once, as they are added up before: left as
// the real part and right as the imaginary one, which a real filter keeps apart.
// The hop is 20 ms, a whole number of samples for the sound card, and the inverse
// FFT gives its rate right away.
static const int AUDIO_BINS = 3000, AUDIO_HOP = AUDIO_BINS / 4;
static const int AUDIO_OVERLAP = AUDIO_BINS - AUDIO_HOP;
static const int AUDIO_TAPS = 2049;
static const int AUDIO_LOW = 285, AUDIO_HIGH = 3100;
// bins of 12.5 Hz, up to 3250 Hz
static const int AUDIO_EDGE = 260;
DSP::FastFourierTransform<AUDIO_BINS, cmplx, -1> audio_fwd;
DSP::FastFourierTransform<3840, cmplx, 1> audio_bwd48;
DSP::FastFourierTransform<3528, cmplx, 1> audio_bwd44;
cmplx audio_time[AUDIO_BINS], audio_freq[AUDIO_BINS];
cmplx audio_in[3840], audio_out[3840];
cmplx audio_response[2 * AUDIO_EDGE + 1];
int audio_pos = AUDIO_OVERLAP;
int audio_size = 3840;
// a tone of 1 kHz at full deviation
static constexpr float AUDIO_GAIN = 0.5f;

void audio_filter()
{
	DSP::Kaiser<float> window(1.8f);
	DSP::LowPass2<float> low(AUDIO_LOW, cur_srate), high(AUDIO_HIGH, cur_srate);
	float sum_low = 0.f, sum_high = 0.f;
	for (int i = 0; i < AUDIO_TAPS; ++i) {
		sum_low += window(i, AUDIO_TAPS) * low(i, AUDIO_TAPS);
		sum_high += window(i, AUDIO_TAPS) * high(i, AUDIO_TAPS);
	}
	for (int i = 0; i < AUDIO_TAPS; ++i)
		audio_time[(i - AUDIO_TAPS / 2 + AUDIO_BINS) % AUDIO_BINS] =
			cmplx(window(i, AUDIO_TAPS) * (high(i, AUDIO_TAPS) / sum_high - low(i, AUDIO_TAPS) / sum_low) / AUDIO_BINS, 0.f);
	audio_fwd(audio_freq, audio_time);
	for (int i = 0; i < AUDIO_BINS; ++i)
		audio_time[i] = cmplx(0.f, 0.f);
		// the radios raise the treble by 6 dB per octave over all of the voice,
		// so an RC with its knee below that takes it back
	const float knee = 200.f;
	float norm = AUDIO_GAIN * sqrt(1.f + (1000.f / knee) * (1000.f / knee));
	for (int i = -AUDIO_EDGE; i <= AUDIO_EDGE; ++i) {
		float x = float(i) * cur_srate / AUDIO_BINS / knee;
		audio_response[AUDIO_EDGE + i] = (norm * audio_freq[abs(i)].real() / (1.f + x * x)) * cmplx(1.f, -x);
	}
}

void produce_audio()
{
	audio_fwd(audio_freq, audio_time);
	for (int i = AUDIO_EDGE; i < audio_size - AUDIO_EDGE; ++i)
		audio_in[i] = cmplx(0.f, 0.f);
	for (int i = -AUDIO_EDGE; i <= AUDIO_EDGE; ++i)
		audio_in[(i + audio_size) % audio_size] = audio_response[AUDIO_EDGE + i] * audio_freq[(i + AUDIO_BINS) % AUDIO_BINS];
	if (audio_size == 3528)
		audio_bwd44(audio_out, audio_in);
	else
		audio_bwd48(audio_out, audio_in);
		// half of the overlap before and half after are for the filter
	for (int i = audio_size * 3 / 8; i < audio_size * 5 / 8; ++i) {
		samples[cur_opos] = audio_out[i];
		cur_opos = min(cur_opos+1, SAMPLES-1);
	}
}

float decibel(float power)
{
	// 10*l(2)/l(10)
	return 3.010299956639812f * DSP::log2(power);
}

// the nearest bin to a channel, and how far that is from it
int channel_bin(int c, float *error)
{
	const float spacing = float(cur_irate) / FRONT_BINS;
	float hz = shift_hz + (2 * c - CHANNELS + 1) * (CHANNEL_SPACING / 2);
	int bin = nearbyint(hz / spacing);
	*error = bin * spacing - hz;
	return bin;
}

void channel_block(int c)
{
	Channel &ch = channels[c];
	int bin = channel_bin(c, &ch.error);
		// so the oscillator goes on from block to block, also when the shift
		// changes: a tenth of a turn per bin over half of the overlap, where
		// the output starts, and eight over the block, the other way around
	int tenths = ((bin - ch.turn) % 10 + 10) % 10;
	ch.turn = ((ch.turn + 8 * bin) % 10 + 10) % 10;
	const cmplx *iq = channel_take(bin, tenths);
	float *audio = ch.audio[block_pos];
	float power = 0.f, square = 0.f, mean = 0.f;
	for (int i = 0; i < CHANNEL; ++i) {
		float p = norm(iq[i]);
		power += p;
		square += p * p;
		audio[i] = ch.demod(iq[i]);
		mean += audio[i];
	}
	power /= CHANNEL;
	square /= CHANNEL;
	mean /= CHANNEL;
	ch.mean[block_pos] = mean;
	ch.power_now = power;
	ch.carrier_now = min(sqrt(max(2.f * power * power - square, 0.f)), power);
		// no better than 60 dB, and never zero
	ch.noise_now = max(power - ch.carrier_now, 1e-6f * power) + 1e-20f;
	ch.dc_now = abs(bin) <= IF_EDGE ? norm(channel_response[IF_EDGE - bin] * front_freq[0]) : 0.f;
	ch.power = DSP::lerp(ch.power, power, 0.3f);
	ch.carrier = DSP::lerp(ch.carrier, ch.carrier_now, 0.3f);
}

// The DC changes when a strong station comes or goes while the gain is low: the
// noise alone is less than a step of the ADC then, and rounding it moves its mean.
// Until the mean of remove_dc() is there, the rest of it is not a station.
static const int DC_BLOCKS = 24;

bool channel_dc(Channel &ch)
{
	bool dc = 2.f * ch.dc_now > ch.carrier_now;
	ch.dc_blocks = dc ? min(ch.dc_blocks + 1, DC_BLOCKS + 1) : 0;
	return dc && ch.dc_blocks <= DC_BLOCKS;
}

bool channel_stray(int c)
{
	const Channel &ch = channels[c];
	float limit = STRAY_POWER * ch.power_now, mean = ch.mean[block_pos];
	return (c > 0 && channels[c - 1].power_now > limit && mean < -STRAY_OFFSET) ||
		(c < CHANNELS - 1 && channels[c + 1].power_now > limit && mean > STRAY_OFFSET);
}

void channel_squelch(int c)
{
	Channel &ch = channels[c];
	bool was_open = ch.open;
	float mean = ch.mean[block_pos];
	float carrier = squelch_open > 0.f && channel_stray(c) ? 0.f : ch.carrier_now, noise = ch.noise_now;
	ch.voice[block_pos] = ch.open;
	if (ch.open) {
		ch.bad = carrier < squelch_close * noise ? ch.bad + 1 : 0;
		if (ch.bad >= CLOSE_BLOCKS) {
			ch.open = false;
			ch.good = 0;
			for (int i = 0; i < CLOSE_BLOCKS; ++i)
				ch.voice[(block_pos + BLOCKS - i) % BLOCKS] = false;
		} else if (!ch.bad) {
			ch.count = min(ch.count + 1, 40);
			ch.offset = DSP::lerp(ch.offset, mean, 1.f / ch.count);
		}
	} else {
		if (squelch_open > 0.f && channel_dc(ch))
			carrier = 0.f;
		ch.good = carrier >= squelch_open * noise ? ch.good + 1 : 0;
		if (ch.good >= OPEN_BLOCKS) {
			ch.open = true;
			ch.bad = 0;
			ch.count = OPEN_BLOCKS;
			ch.offset = 0.f;
			for (int i = 0; i < OPEN_BLOCKS; ++i) {
				ch.voice[(block_pos + BLOCKS - i) % BLOCKS] = true;
				ch.offset += ch.mean[(block_pos + BLOCKS - i) % BLOCKS] / OPEN_BLOCKS;
			}
		}
	}
	if (ch.open)
		ch.offset_hz = DEVIATION * ch.offset + ch.error;
	ch.offsets[block_pos] = ch.offset;
	if (ch.open != was_open)
		ch.since = ch.open ? OPEN_BLOCKS : 0;
	else if (ch.since < 1000)
		++ch.since;
}

float tone_filter[TONE_TAPS];
float tone_window[TONE_SAMPLES];
// 1.14 Hz per bin, by padding with zeros
static const int TONE_BINS = 1024;
DSP::FastFourierTransform<TONE_BINS, cmplx, -1> tone_fwd;
cmplx tone_time[TONE_BINS], tone_freq[TONE_BINS];
float tone_rate;
// from the peak of a tone to its amplitude, and from there to all of its power
float tone_scale, tone_shape;

static const int CTCSS_TONES = 50, DCS_CODES = 104;
const short ctcss_tones[CTCSS_TONES] = {
	670, 693, 719, 744, 770, 797, 825, 854, 885, 915,
	948, 974, 1000, 1035, 1072, 1109, 1148, 1188, 1230, 1273,
	1318, 1365, 1413, 1462, 1514, 1567, 1598, 1622, 1655, 1679,
	1713, 1738, 1773, 1799, 1835, 1862, 1899, 1928, 1966, 1995,
	2035, 2065, 2107, 2181, 2257, 2291, 2336, 2418, 2503, 2541
};
const short dcs_codes[DCS_CODES] = {
	023, 025, 026, 031, 032, 036, 043, 047, 051, 053, 054, 065, 071,
	072, 073, 074, 0114, 0115, 0116, 0122, 0125, 0131, 0132, 0134, 0143, 0145,
	0152, 0155, 0156, 0162, 0165, 0172, 0174, 0205, 0212, 0223, 0225, 0226, 0243,
	0244, 0245, 0246, 0251, 0252, 0255, 0261, 0263, 0265, 0266, 0271, 0274, 0306,
	0311, 0315, 0325, 0331, 0332, 0343, 0346, 0351, 0356, 0364, 0365, 0371, 0411,
	0412, 0413, 0423, 0431, 0432, 0445, 0446, 0452, 0454, 0455, 0462, 0464, 0465,
	0466, 0503, 0506, 0516, 0523, 0526, 0532, 0546, 0565, 0606, 0612, 0624, 0627,
	0631, 0632, 0654, 0662, 0664, 0703, 0712, 0723, 0731, 0732, 0734, 0743, 0754
};
int dcs_words[DCS_CODES];
int tone_list[CTCSS_TONES + DCS_CODES];

// nine bits of code, the three of the marker, and eleven of the Golay code after
// them, the lowest bit goes out first
static const int DCS_BITS = 23, DCS_MARKER = 0x800, DCS_POLY = 0xae3;
static constexpr float DCS_RATE = 134.4f;
// what fits the window, with room for one bit to find where they begin
static const int DCS_SEEN = 35;

int dcs_word(int code)
{
	int data = code | DCS_MARKER, rest = 0;
	for (int i = 0; i < DCS_BITS; ++i) {
		rest = rest << 1 | (i < 12 ? data >> i & 1 : 0);
		if (rest & 0x800)
			rest ^= DCS_POLY;
	}
	int word = data;
	for (int i = 0; i < 11; ++i)
		word |= (rest >> (10 - i) & 1) << (12 + i);
	return word;
}

void tone_tables()
{
	tone_rate = float(cur_srate) / TONE_DECIMATE;
	DSP::Kaiser<float> kaiser(1.3f);
	DSP::LowPass2<float> low(TONE_CUTOFF, cur_srate);
	float sum = 0.f, square = 0.f;
	for (int i = 0; i < TONE_TAPS; ++i)
		sum += tone_filter[i] = kaiser(i, TONE_TAPS) * low(i, TONE_TAPS);
	for (int i = 0; i < TONE_TAPS; ++i)
		tone_filter[i] /= sum;
	sum = 0.f;
	for (int i = 0; i < TONE_SAMPLES; ++i) {
		float w = 1.f - DSP::UnitCircle<float>::cos(2 * i + 1, 2 * TONE_SAMPLES);
		tone_window[i] = w;
		sum += w;
		square += w * w;
	}
	tone_scale = 2.f / sum;
	tone_shape = TONE_BINS * square / (sum * sum);
	for (int i = 0; i < CTCSS_TONES; ++i)
		tone_list[i] = ctcss_tones[i];
	for (int i = 0; i < DCS_CODES; ++i) {
		dcs_words[i] = dcs_word(dcs_codes[i]);
		tone_list[CTCSS_TONES + i] = DCS_BASE + dcs_codes[i];
	}
}

// a block of the audio below the voice
void tone_block(int c)
{
	static float audio[3 * CHANNEL];
	Channel &ch = channels[c];
	for (int k = 0; k < 3; ++k)
		for (int i = 0; i < CHANNEL; ++i)
			audio[k * CHANNEL + i] = ch.audio[(block_pos + BLOCKS - 2 + k) % BLOCKS][i];
	ch.low_pos = (ch.low_pos + 1) % TONE_WINDOW;
	for (int i = 0; i < TONE_BLOCK; ++i) {
		const float *in = audio + 3 * CHANNEL - TONE_TAPS - (TONE_BLOCK - 1 - i) * TONE_DECIMATE;
		float sum = 0.f;
		for (int k = 0; k < TONE_TAPS; ++k)
			sum += tone_filter[k] * in[k];
		ch.low[ch.low_pos][i] = sum;
	}
}

// CTCSS is one steady line, on one of the frequencies, with nearly all of the power
// there is below the voice
int find_ctcss(const float *low, float *found)
{
	static constexpr float SHARE = 0.6f, DEV_MIN = 80.f, OFF_MAX = 1.2f;
	float sum = 0.f;
	for (int i = 0; i < TONE_SAMPLES; ++i)
		sum += tone_window[i] * low[i];
	float mean = 0.5f * tone_scale * sum;
	for (int i = 0; i < TONE_SAMPLES; ++i)
		tone_time[i] = cmplx(tone_window[i] * (low[i] - mean), 0.f);
	for (int i = TONE_SAMPLES; i < TONE_BINS; ++i)
		tone_time[i] = cmplx(0.f, 0.f);
	tone_fwd(tone_freq, tone_time);
	const float spacing = tone_rate / TONE_BINS;
	const int first = 45.f / spacing, last = 265.f / spacing;
	int peak = first + 1;
	float all = 0.f;
	for (int i = first; i <= last; ++i) {
		float p = norm(tone_freq[i]);
		all += p;
		if (i > first && i < last && p > norm(tone_freq[peak]))
			peak = i;
	}
	float top = norm(tone_freq[peak]);
	if (top * tone_shape < SHARE * all || sqrt(top) * tone_scale * DEVIATION < DEV_MIN)
		return TONE_NONE;
	float a = decibel(norm(tone_freq[peak - 1]) + 1e-30f), b = decibel(top), d = decibel(norm(tone_freq[peak + 1]) + 1e-30f);
	float hz = spacing * (peak + 0.5f * (a - d) / min(a - 2.f * b + d, -1e-6f));
	*found = hz;
	for (int i = 0; i < CTCSS_TONES; ++i)
		if (abs(hz - 0.1f * ctcss_tones[i]) < OFF_MAX && abs(hz - 0.1f * ctcss_tones[i]) <=
				min(i > 0 ? abs(hz - 0.1f * ctcss_tones[i - 1]) : 1e9f,
				i < CTCSS_TONES - 1 ? abs(hz - 0.1f * ctcss_tones[i + 1]) : 1e9f))
			return ctcss_tones[i];
	return TONE_NONE;
}

int bits_set(int x)
{
	int n = 0;
	for (; x; x &= x - 1)
		++n;
	return n;
}

// DCS is the same 23 bits over and over, so they can begin anywhere. All shifts of
// a word are words of the Golay code too, seven bits or more from any other, and
// so are the inverted ones: each is another of the codes the right way up.
int find_dcs(const float *low)
{
	static constexpr float LIKE = 0.8f, DEV_MIN = 80.f;
	static float sums[TONE_SAMPLES + 1];
	for (int i = 0; i < TONE_SAMPLES; ++i)
		sums[i + 1] = sums[i] + low[i];
	const float length = tone_rate / DCS_RATE;
	auto upto = [](float x) {
		int i = x;
		return DSP::lerp(sums[i], sums[min(i + 1, TONE_SAMPLES)], x - i);
	};
		// the mean of each bit, from where the bits differ the most
	float bits[DCS_SEEN], best = -1.f, mean = 0.f;
	for (int begin = 0; begin + DCS_SEEN * length <= TONE_SAMPLES; ++begin) {
		float now[DCS_SEEN], sum = 0.f, square = 0.f;
		for (int i = 0; i < DCS_SEEN; ++i) {
			now[i] = (upto(begin + (i + 1) * length) - upto(begin + i * length)) / length;
			sum += now[i];
			square += now[i] * now[i];
		}
		float spread = square / DCS_SEEN - (sum / DCS_SEEN) * (sum / DCS_SEEN);
		if (spread > best) {
			best = spread;
			mean = sum / DCS_SEEN;
			for (int i = 0; i < DCS_SEEN; ++i)
				bits[i] = now[i];
		}
	}
	if (sqrt(max(best, 0.f)) * DEVIATION < DEV_MIN)
		return TONE_NONE;
		// those seen twice count together
	float folded[DCS_BITS];
	for (int i = 0; i < DCS_BITS; ++i)
		folded[i] = i + DCS_BITS < DCS_SEEN ? 0.5f * (bits[i] + bits[i + DCS_BITS]) : bits[i];
		// the carrier can be off and a word has not as many ones as zeros, so
		// the threshold is in the middle between the means of both
	float middle = mean;
	int word = 0;
	for (int k = 0; k < 4; ++k) {
		float one = 0.f, zero = 0.f;
		word = 0;
		for (int i = 0; i < DCS_BITS; ++i) {
			if (folded[i] > middle) {
				word |= 1 << i;
				one += folded[i];
			} else {
				zero += folded[i];
			}
		}
		int ones = bits_set(word);
		if (!ones || ones == DCS_BITS)
			return TONE_NONE;
		middle = 0.5f * (one / ones + zero / (DCS_BITS - ones));
	}
	for (int turn = 0; turn < DCS_BITS; ++turn) {
		int turned = (word >> turn | word << (DCS_BITS - turn)) & ((1 << DCS_BITS) - 1);
		for (int c = 0; c < DCS_CODES; ++c) {
			if (bits_set(turned ^ dcs_words[c]) > 2)
				continue;
				// how much all that was seen looks like it
			float with = 0.f;
			int ones = 0;
			for (int i = 0; i < DCS_SEEN; ++i) {
				if (dcs_words[c] >> ((i + DCS_BITS - turn) % DCS_BITS) & 1) {
					with += bits[i] - mean;
					++ones;
				}
			}
			float like = with / sqrt(best * ones * (DCS_SEEN - ones));
			return like > LIKE ? DCS_BASE + dcs_codes[c] : TONE_NONE;
		}
	}
	return TONE_NONE;
}

// the answer for the last blocks, too
void know_tone(Channel &ch, int tone, int blocks)
{
	ch.tone_now = tone;
	ch.tone_lost = 0;
	ch.tone_old = false;
	for (int i = 0; i < min(blocks, BLOCKS); ++i)
		ch.tone[(block_pos + BLOCKS - i) % BLOCKS] = tone;
}

void channel_tone(int c)
{
	Channel &ch = channels[c];
	tone_block(c);
	if (!ch.open) {
		if (ch.since >= LOST_BLOCKS)
			ch.tone_now = TONE_UNKNOWN;
		ch.tone[block_pos] = ch.tone_now;
		ch.tone_sure = ch.tone_lost = 0;
		ch.tone_old = true;
		return;
	}
	ch.tone[block_pos] = ch.tone_now;
		// the filter still has some of the noise before
	if (ch.since <= TONE_WINDOW)
		return;
	static float low[TONE_SAMPLES];
	for (int k = 0; k < TONE_WINDOW; ++k)
		for (int i = 0; i < TONE_BLOCK; ++i)
			low[k * TONE_BLOCK + i] = ch.low[(ch.low_pos + 1 + k) % TONE_WINDOW][i];
	float hz = 0.f;
	int found = find_ctcss(low, &hz);
	if (found == TONE_NONE) {
		hz = 0.f;
		found = find_dcs(low);
	}
	if (found == TONE_NONE) {
		ch.tone_sure = max(ch.tone_sure - 1, 0);
			// at the latest now, the first block is about to play
		if (ch.since >= TONE_DELAY && ch.tone_old)
			know_tone(ch, TONE_NONE, TONE_DELAY);
		else if (++ch.tone_lost >= LOST_BLOCKS)
			know_tone(ch, TONE_NONE, 1);
		return;
	}
	if (!ch.tone_sure || found != ch.tone_next || abs(hz - ch.tone_hz) > STEADY) {
		ch.tone_sure = 0;
		ch.tone_next = found;
		ch.tone_hz = hz;
	}
	++ch.tone_sure;
	if (found == ch.tone_now)
		ch.tone_lost = 0;
	if (ch.since <= TONE_DELAY) {
		if (ch.tone_sure >= SURE_BLOCKS)
			know_tone(ch, found, ch.since);
	} else if (found != ch.tone_now && ch.tone_sure >= CHANGE_BLOCKS) {
			// someone else on top: from about the middle of the window
		know_tone(ch, found, TONE_WINDOW / 2 + CHANGE_BLOCKS);
	}
}

bool tone_passes(const Channel &ch, int tone)
{
	return ch.filter == TONE_ANY || (ch.filter == TONE_ONLY) == (tone == ch.wanted);
}

void mix_channels()
{
	static cmplx mixed[CHANNEL];
	for (int i = 0; i < CHANNEL; ++i)
		mixed[i] = cmplx(0.f, 0.f);
		// a block to play or after it, those with a filter are later
	auto played = [](const Channel &ch, int after) { return (block_pos + BLOCKS - ch.delay + after) % BLOCKS; };
	auto passes = [](const Channel &ch, int block) { return ch.voice[block] && tone_passes(ch, ch.tone[block]); };
	auto wanted = [&](int c) {
		const Channel &ch = channels[c];
		return passes(ch, played(ch, 0)) && (channels_on >> c & 1);
	};
	if (mix_all) {
		held = -1;
	} else if (held < 0 || !wanted(held)) {
			// the next one after the last, so a busy one doesn't keep the others out
		int last = held < 0 ? CHANNELS - 1 : held;
		held = -1;
		for (int i = 1; i <= CHANNELS && held < 0; ++i)
			if (wanted((last + i) % CHANNELS))
				held = (last + i) % CHANNELS;
	}
	for (int c = 0; c < CHANNELS; ++c) {
		Channel &ch = channels[c];
			// another delay only while silent
		int delay = ch.filter == TONE_ANY ? DELAY : TONE_DELAY;
		if (!ch.gain)
			ch.delay = delay;
		int now = played(ch, 0);
		bool play = wanted(c) && (mix_all || c == held);
		bool goes_on = play && ch.delay == delay && passes(ch, played(ch, 1));
		channel_info[c][1] = play;
		if (!play && !ch.gain)
			continue;
			// as it was known DELAY blocks later
		float offset = ch.offsets[played(ch, DELAY)];
			// the DC of a carrier that is off would thump when fading
		if (!ch.gain)
			ch.bias = offset;
		float step = (offset - ch.bias) / CHANNEL;
		cmplx pan = spread ? cmplx(ch.left, ch.right) : cmplx(DSP::Const<float>::InvSqrtTwo(), DSP::Const<float>::InvSqrtTwo());
		for (int i = 0; i < CHANNEL; ++i) {
			bool on = i < CHANNEL - FADE ? play : goes_on;
			ch.gain = min(max(ch.gain + (on ? 1 : -1), 0), FADE);
			float x = float(ch.gain) / FADE;
			ch.bias += step;
			mixed[i] += (x * x * (3.f - 2.f * x) * (ch.audio[now][i] - ch.bias)) * pan;
		}
	}
	for (int i = 0; i < CHANNEL; ++i) {
		audio_time[audio_pos] = mixed[i];
		if (++audio_pos >= AUDIO_BINS) {
			produce_audio();
			for (int k = 0; k < AUDIO_OVERLAP; ++k)
				audio_time[k] = audio_time[AUDIO_HOP + k];
			audio_pos = AUDIO_OVERLAP;
		}
	}
}

void produce_output()
{
	block_pos = (block_pos + 1) % BLOCKS;
	for (int c = 0; c < CHANNELS; ++c)
		channel_block(c);
	for (int c = 0; c < CHANNELS; ++c)
		channel_squelch(c);
	for (int c = 0; c < CHANNELS; ++c)
		channel_tone(c);
	mix_channels();
	for (int c = 0; c < CHANNELS; ++c) {
		const Channel &ch = channels[c];
		channel_info[c][0] = ch.open;
		channel_info[c][2] = decibel(ch.carrier + 1e-20f) - decibel(max(ch.power - ch.carrier, 0.f) + 1e-20f);
		channel_info[c][3] = decibel(ch.power + 1e-20f);
		channel_info[c][4] = ch.offset_hz;
		channel_info[c][5] = ch.tone_now;
	}
}

// the band from the bins of the RF spectrum, scaled so a tone of amplitude one
// gives a power of one, smoothed over about 40 ms
void measure_band()
{
	const float scale = 1.f / (float(FRONT_BINS) * INPUT);
	int first = FRONT_BINS / 2 + int(nearbyint(float(shift_hz) * (float(FRONT_BINS) / cur_irate))) - BAND_BINS / 2;
	bool line = ++band_lines >= BAND_LINE;
	for (int x = 0; x < BAND_WIDTH; ++x) {
		float sum = 0.f;
		for (int i = 0; i < BAND_PIXEL; ++i) {
			int k = first + BAND_PIXEL * x + i;
			if (k >= 0 && k < FRONT_BINS)
				sum += bin_power[PIXEL_REACH + k];
		}
		sum *= scale;
		band_pwr[x] = DSP::lerp(band_pwr[x], sum, 0.25f);
		band_sum[x] += sum / BAND_LINE;
		if (line) {
			band_dB[x] = decibel(band_sum[x] + 1e-30f);
			band_sum[x] = 0.f;
		}
	}
	if (line) {
		band_lines = 0;
		waterfall(bandgram, band_dB, band_top - BAND_SPAN, band_top);
	}
}

void draw_band()
{
	float dB_max = band_top, dB_min = band_top - BAND_SPAN;
	band.fill(draw_color);
		// the borders of the channels, and the open ones shaded, the heard ones darker
	auto border = [](int c) {
		return BAND_WIDTH / 2 + int(nearbyint((c - CHANNELS / 2) * CHANNEL_SPACING * (float(FRONT_BINS) / BAND_PIXEL / cur_irate)));
	};

	for (int c = 0; c < CHANNELS; ++c)
		if (channels[c].open)
			for (int x = border(c); x < border(c + 1); ++x)
				band.vline(x, channel_info[c][1] > 0.f ? 0x607f7f7f : 0x207f7f7f);
	for (int c = 0; c <= CHANNELS; ++c)
		band.vline(border(c), 0xff7f7f7f);
	for (int x = 0; x < BAND_WIDTH; ++x) {
		band_dB[x] = decibel(band_pwr[x] + 1e-30f);
		if (hold_wait <= 0) {
			band_hold[x](band_dB[x]);
			band_low[x] = band_hold[x].minimum();
			band_high[x] = band_hold[x].maximum();
		}
	}
	if (hold_wait <= 0) {
		curve(band, band_low, dB_min, dB_max, 0x80000000 | draw_color);
		curve(band, band_high, dB_min, dB_max, 0x80000000 | draw_color);
	}
	curve(band, band_dB, dB_min, dB_max, 0xff000000 | draw_color);
}

// The DC of the dongle would open the channel it is in, or both beside the border
// it is on, and less than one step of the ADC is enough. All of it is in one bin,
// so that is where it goes out. A mean over about 16 blocks, a running one at
// first: what the stations leak into that bin has another phase every block and
// must stay, as taking it out would leave a carrier of its own there.
cmplx front_dc;
// the first block begins with an overlap of nothing, so the second starts over
int front_dc_count = -1;

void remove_dc()
{
	front_dc_count = min(front_dc_count + 1, 16);
	front_dc = DSP::lerp(front_dc, front_freq[0], 1.f / max(front_dc_count, 1));
	front_freq[0] -= front_dc;
}

void process_input()
{
	for (int i = 0; i < OVERLAP; ++i)
		front_hist[i] = front_hist[INPUT + i];
	for (int i = 0; i < INPUT; ++i)
		front_hist[OVERLAP + i] = convert(buffer + 2 * i);
	front_fwd(front_freq, front_hist);
	remove_dc();
		// the RF spectrum first, to see whether the dongle moved, before the channels
	measure_spectrum();
	detect_moves();
	produce_output();
	measure_band();
	draw_band();
	scope.fill(draw_color);
	spectrum.fill(draw_color);
	for (int i = 0; i < INPUT; ++i) {
		int real(buffer[2*i+0]), imag(buffer[2*i+1]);
		scope.pixels[scope.width*imag+real] = 0xff000000 | draw_color;
	}
	if (view_hz) {
		int offset = int(nearbyint(float(view_hz) * BINS / cur_irate));
		static float dB_moved[BINS];
		for (int b = 0; b < BINS; ++b)
			dB_moved[b] = b + offset >= 0 && b + offset < BINS ? dB_rf[b + offset] : -1000.f;
		for (int b = 0; b < BINS; ++b)
			dB_rf[b] = dB_moved[b];
	}
	bool settled = hold_wait <= 0;
	for (int b = 0; b < BINS && settled; ++b) {
		rf_hold[b](dB_rf[b]);
		dB_low[b] = rf_hold[b].minimum();
		dB_high[b] = rf_hold[b].maximum();
	}
	if (hold_wait > 0)
		--hold_wait;
	float dB_max = rf_top, dB_min = rf_top - RF_SPAN;
		// the band: its channels faintly, its middle as a line
	int band_bin = BINS/2 + int(nearbyint(float(marker_hz) * BINS / cur_irate));
	int band_half = int(nearbyint(float(CHANNELS / 2 * CHANNEL_SPACING) * BINS / cur_irate));
	for (int b = band_bin - band_half; b <= band_bin + band_half; ++b)
		spectrum.vline(b, 0x207f7f7f);
	spectrum.vline(band_bin, 0xff7f7f7f);
		// min and max dimmed, the current spectrum on top
	if (settled) {
		curve(spectrum, dB_low, dB_min, dB_max, 0x80000000 | draw_color);
		curve(spectrum, dB_high, dB_min, dB_max, 0x80000000 | draw_color);
	}
	curve(spectrum, dB_rf, dB_min, dB_max, 0xff000000 | draw_color);
	waterfall(spectrogram, dB_rf, dB_min, dB_max);
}

// the dongle moved: the holds of the RF spectrum start over, hidden until
// they have enough of the new spectrum, as while sliding
void moved()
{
	hold_wait = HOLD_SETTLE;
	for (Hold &hold: rf_hold)
		hold = Hold();
}

// the band is somewhere else, after another correction of the crystal
void tuned()
{
	moved();
	for (Hold &hold: band_hold)
		hold = Hold();
}

void change_rf_top(int dB)
{
	rf_top = dB;
}

void change_band_top(int dB)
{
	band_top = dB;
}

// how far the picture of the band reaches either side of its middle, in Hz
int band_reach()
{
	return BAND_BINS / 2 * (cur_irate / 100) / (FRONT_BINS / 100);
}

// in dB of the carrier over the noise, zero is always open: it closes 3 dB below
void change_squelch(int dB)
{
	squelch_open = squelch_close = 0.f;
	if (dB <= 0)
		return;
	squelch_open = 1.f;
	for (int i = 0; i < dB; ++i)
		squelch_open *= 1.2589254f;
	squelch_close = 0.5f * squelch_open;
}

// a bit for each channel to listen to
void change_channels(int mask)
{
	channels_on = mask;
}

// 1: all the open channels together, 0: one at a time
void change_mix(int all)
{
	mix_all = all;
}

// 1: the channels from left to right, 0: all in the middle
void change_spread(int on)
{
	spread = on;
}

// 0: whatever the tone, 1: only with this one, 2: all but this one, which is one
// of the list or zero for none
void change_tone(int c, int filter, int tone)
{
	if (c < 0 || c >= CHANNELS)
		return;
	channels[c].filter = filter;
	channels[c].wanted = tone;
}

int tone_count()
{
	return CTCSS_TONES + DCS_CODES;
}

int *tone_pointer()
{
	return tone_list;
}

int channel_count()
{
	return CHANNELS;
}

int channel_values()
{
	return VALUES;
}

float *channel_pointer()
{
	return channel_info[0];
}

void consumed_output(int len)
{
	len = min(len, cur_opos);
	cur_opos -= len;
	for (int i = 0; i < cur_opos; ++i)
		samples[i] = samples[i+len];
}

int output_count()
{
	return cur_opos;
}

void change_irate(int rate)
{
	cur_irate = rate;
	cur_srate = rate / DECIMATE;
	channel_filter();
	audio_filter();
	tone_tables();
	for (int c = 0; c < CHANNELS; ++c) {
		channels[c].delay = DELAY;
		channels[c].tone_now = TONE_UNKNOWN;
		channels[c].demod.bandwidth(2.f * DEVIATION / cur_srate);
			// not all the way to the side, and as loud everywhere
		int n = 1 + 2 * c;
		channels[c].left = DSP::UnitCircle<float>::cos(n, 8 * CHANNELS);
		channels[c].right = DSP::UnitCircle<float>::sin(n, 8 * CHANNELS);
	}
	change_squelch(3);
}

void change_orate(int rate)
{
		// 44.1 or 48 kHz, the page asks for no other
	audio_size = rate == 44100 ? 3528 : 3840;
}

void toggle_rainbow()
{
	show_rainbow = !show_rainbow;
}

void change_color(int color)
{
	draw_color = 0x00ffffff & color;
}

int input_length()
{
	return INPUT;
}

unsigned char *input_pointer()
{
	return buffer;
}

int output_length()
{
	return SAMPLES;
}

float *output_pointer()
{
	return reinterpret_cast<float *>(samples);
}

int scope_length()
{
	return scope.length;
}

int scope_width()
{
	return scope.width;
}

int scope_height()
{
	return scope.height;
}

int *scope_pointer()
{
	return scope.pixels;
}

int spectrum_length()
{
	return spectrum.length;
}

int spectrum_width()
{
	return spectrum.width;
}

int spectrum_height()
{
	return spectrum.height;
}

int *spectrum_pointer()
{
	return spectrum.pixels;
}

int spectrogram_length()
{
	return spectrogram.length;
}

int spectrogram_width()
{
	return spectrogram.width;
}

int spectrogram_height()
{
	return spectrogram.height;
}

int *spectrogram_pointer()
{
	return spectrogram.pixels;
}

int band_length()
{
	return band.length;
}

int band_width()
{
	return band.width;
}

int band_height()
{
	return band.height;
}

int *band_pointer()
{
	return band.pixels;
}

int bandgram_length()
{
	return bandgram.length;
}

int bandgram_width()
{
	return bandgram.width;
}

int bandgram_height()
{
	return bandgram.height;
}

int *bandgram_pointer()
{
	return bandgram.pixels;
}
