/*
Radio worker: owns the dongle, the WebAssembly module and the canvases

Copyright 2019 Ahmet Inan <inan@aicodix.de>
*/

	// load the files the page fingerprinted, not older ones from the cache
const version = location.search;

importScripts("e4000.js" + version, "r820t.js" + version, "rtl2832u.js" + version);

const sample_rate = 2400000;
const transfers = 10;
const filters = [
	{ vendorId: 0x0bda, productId: 0x2832 },
	{ vendorId: 0x0bda, productId: 0x2838 },
];

var wasm, input, audio;
var rtl, device;
var connected = false;
var session = 0;
var info_count = 0;
var gains = [];
	// a recording of the raw samples, as rtl_sdr writes them: 8-bit I and Q
var recording;

function post(type, value) {
	postMessage({type: type, value: value});
}

function update_status(e) {
	console.log(String(e));
	post("status", String(e));
}

function handle_error(e) {
	console.error(String(e));
	post("status", String(e));
}

	// revalidate, as an old cached module would not match this worker
const ready = WebAssembly.instantiateStreaming(fetch("pmr446.wasm" + version, {cache: "no-cache"}))
	.then(obj => {
		wasm = obj.instance.exports;
		if (typeof wasm.output_count != "function")
			throw "Old pmr446.wasm, please rebuild it";
		wasm.__wasm_call_ctors();
		wasm._start();
		wasm.change_irate(sample_rate);
		input = new Uint8Array(wasm.memory.buffer, wasm.input_pointer(), 2 * wasm.input_length());
	});

function init(value) {
	audio = value.port;
	wasm.change_orate(value.rate);
	const draws = [
		image(value.scope, wasm.scope_pointer(), wasm.scope_width(), wasm.scope_height()),
		image(value.spectrum, wasm.spectrum_pointer(), wasm.spectrum_width(), wasm.spectrum_height()),
		image(value.spectrogram, wasm.spectrogram_pointer(), wasm.spectrogram_width(), wasm.spectrogram_height()),
		image(value.band, wasm.band_pointer(), wasm.band_width(), wasm.band_height()),
		image(value.bandgram, wasm.bandgram_pointer(), wasm.bandgram_width(), wasm.bandgram_height())
	];
	const frame = self.requestAnimationFrame ?
		f => self.requestAnimationFrame(f) : f => setTimeout(f, 16);
	const animate = () => {
		draws.forEach(draw => draw());
		frame(animate);
	};
	frame(animate);
}

function image(canvas, pointer, width, height) {
	canvas.width = 32 + width;
	canvas.height = 32 + height;
	const ctx = canvas.getContext("2d");
	const rgba = new Uint8ClampedArray(wasm.memory.buffer, pointer, 4 * width * height);
	const img = new ImageData(rgba, width, height);
	return () => ctx.putImageData(img, 16, 16);
}

// keep several transfers in flight, so the dongle always has a buffer to fill
function feed(id) {
	rtl.readSamples(input.length / 2).then(buf => {
		if (id != session)
			return;
		try {
			input.set(new Uint8Array(buf, 0, Math.min(buf.byteLength, input.length)));
			if (recording)
				record();
			if (agc)
				measure();
			shift_block();
			wasm.process_input();
			send_audio();
			if (++info_count >= 4) {
				info_count = 0;
				post_channels();
			}
		} catch (e) {
			handle_error(e);
		}
		feed(id);
	}, () => {
		if (id == session)
			setTimeout(() => feed(id), 20);
	});
}

	// what the module knows of each channel, 18 times a second
function post_channels() {
	const values = wasm.channel_values();
	const all = new Float32Array(wasm.memory.buffer, wasm.channel_pointer(), wasm.channel_count() * values);
	post("channels", Array.from({length: wasm.channel_count()}, (_, i) => {
		const [open, heard, snr, level, off] = all.subarray(i * values);
		return { open: !!open, heard: !!heard, snr: snr, level: level, off: off };
	}));
}

function send_audio() {
	const count = wasm.output_count();
	if (!count)
		return;
	const out = new Float32Array(wasm.memory.buffer, wasm.output_pointer(), 2 * count).slice();
	wasm.consumed_output(count);
	if (audio)
		audio.postMessage(out, [out.buffer]);
}

function connect(manual) {
	if (connected)
		return;
	if (!navigator.usb) {
		handle_error("WebUSB not available in workers");
		return;
	}
	return navigator.usb.getDevices()
		.then(devices => {
			device = devices.find(d => filters.some(f =>
				d.vendorId == f.vendorId && d.productId == f.productId));
			if (device == undefined) {
				if (manual)
					handle_error("Device not found");
				return;
			}
			rtl = new RTL2832U(device);
			return rtl.powerUp()
				.then(update_status)
				.then(() => rtl.setSampleRate(sample_rate))
				.then(actual => console.log("rate: " + actual))
				.then(() => rtl.resetBuffer())
				.then(() => {
					connected = true;
					post("connected", true);
					move_dongle(near_band(to_dongle(dongle_start)));
					gains = rtl.getGains();
					agc_index = gains.length >> 1;
					post("gains", gains);
					const id = ++session;
					for (let i = 0; i < transfers; ++i)
						feed(id);
				});
		})
		.catch(handle_error);
}

function stop(text) {
	connected = false;
	++session;
	dongle_next = gain_next = undefined;
	dongle_freq = module_band = dongle_target = data_dongle = dongle_desired = null;
	clearTimeout(follow_timer);
	follow_timer = null;
	shifts_pending = [];
	recording = undefined;
	post("connected", false);
	update_status(text);
}

function disconnect() {
	if (!connected)
		return;
	stop("Disconnected");
	return rtl.shutDown().catch(handle_error);
}

if (navigator.usb) {
	navigator.usb.addEventListener("disconnect", e => {
		if (connected && e.device === device)
			stop("Dongle unplugged");
	});
}

// The band stays, PMR446 around its middle, and only the dongle moves: the module
// takes the channels from where they are in the dongle's 2.4 MHz. So the dongle can
// be anywhere near, as long as all of the band is in there, best with the band
// neither in its middle, where there is a spike of DC, nor at the edges.
const BAND = 446100000;

// The crystal of the dongle is off by some parts per million, and at 446 MHz
// 28 ppm are a whole channel. All the frequencies in here are as the dongle counts
// them, where the band is a little beside where it really is, and only the
// messages from and to the page have the true ones.
var ppm = 0;
var band_freq = BAND;
const to_dongle = freq => freq / (1 + ppm * 1e-6);
const from_dongle = freq => freq * (1 + ppm * 1e-6);

function band_fit() {
	return sample_rate / 2 - wasm.band_reach();
}

	// the closest to it with all of the band in there
function near_band(dongle) {
	return Math.round(Math.min(Math.max(dongle, band_freq - band_fit()), band_freq + band_fit()));
}

var freq_busy = false;
var dongle_next;
var dongle_freq = null;
	// where to go when connecting, the true frequency
var dongle_start = 445600000;

// typed: there at once, however small the move
function tune_dongle(freq) {
	dongle_start = freq;
	if (!connected)
		return;
	dongle_desired = null;
	move_dongle(near_band(to_dongle(freq)));
}

// The dongle as dragged, and no farther than the band fits. The picture moves
// what it has with the mouse at once, and the dongle follows every FOLLOW ms
// while it is MIN_MOVE or more from where the mouse wants it, as clearly as the
// module sees in the RF spectrum when the blocks from there arrive, and in
// between they stay put. Nearer it stays, and the picture shows its spectrum
// moved by the rest. So nothing jumps while moving: the new spectrum comes when
// it is there.
const FOLLOW = 250, MIN_MOVE = 15000;
var dongle_desired = null, follow_timer = null;

function drag_dongle(freq) {
	dongle_start = freq;
	if (!connected)
		return;
	dongle_desired = near_band(to_dongle(freq));
	post_dongle();
	if (follow_timer == null)
		follow();
}

function follow() {
	follow_timer = null;
	if (dongle_desired == null || !connected)
		return;
	const going = dongle_next != undefined ? dongle_next : dongle_target != null ? dongle_target : dongle_freq;
	if (Math.abs(dongle_desired - going) < MIN_MOVE)
		return;
	move_dongle(dongle_desired);
	follow_timer = setTimeout(follow, FOLLOW);
}

	// where the picture is: where the mouse wants the dongle, or where it is going
function shown_dongle() {
	return dongle_desired != null ? dongle_desired : dongle_target != null ? dongle_target : dongle_freq;
}

function post_dongle() {
	post("dongle", { freq: from_dongle(shown_dongle()),
		tuner: dongle_freq != null ? from_dongle(dongle_freq) : null, fit: band_fit() });
	update_view();
}

// where the dongle is going, and where the blocks the module has now come
// from: it draws the RF spectrum moved by the difference, so it follows at
// once, until the blocks from there arrive
var dongle_target = null, data_dongle = null;

function update_view() {
	const dongle = shown_dongle();
	wasm.set_view(dongle != null && data_dongle != null ? Math.round(dongle - data_dongle) : 0,
		dongle != null ? Math.round(band_freq - dongle) : 0);
}

// another correction: the band is somewhere else for the dongle, which stays,
// unless the band does not fit there any more
function set_ppm(value) {
	ppm = value;
	band_freq = BAND / (1 + ppm * 1e-6);
	if (!connected || shown_dongle() == null)
		return;
	const dongle = near_band(shown_dongle());
	if (Math.abs(dongle - shown_dongle()) > 1) {
		dongle_desired = null;
		move_dongle(dongle);
	} else if (!freq_busy) {
		set_band();
	}
}

// at once, unless the blocks in flight are still from where the dongle was before
function set_band() {
	if (shifts_pending.length) {
		wasm.move_band(Math.round(band_freq - shifts_pending[0].band));
		for (const pending of shifts_pending) {
			pending.shift = band_freq - pending.dongle;
			pending.band = band_freq;
		}
	} else {
		module_shift(band_freq, band_freq - dongle_freq);
	}
	post_dongle();
}

// the blocks in flight may still hold the old frequency: the module sees in
// the RF spectrum which block is from where the dongle went and takes the
// new shift there, and here what goes with it follows, in the order of the
// moves. A move too small to see is taken after as many blocks as are in
// flight, and two more.
var shifts_pending = [];
	// the band the module has, whose picture only starts over for another one,
	// not when only the dongle moved beside it
var module_band = null;

function module_shift(band, shift) {
	wasm.set_shift(Math.round(shift));
	if (band != module_band)
		wasm.tuned();
	module_band = band;
}

function shift_block() {
	for (const pending of shifts_pending)
		--pending.blocks;
	let count = wasm.moves_arrived(), late = 0;
	while (count + late < shifts_pending.length && shifts_pending[count + late].blocks <= 0)
		++late;
	if (late)
		wasm.apply_moves(late), wasm.moves_arrived();
	for (count += late; count > 0; --count) {
		const pending = shifts_pending.shift();
		module_shift(pending.band, pending.shift);
		data_dongle = pending.dongle;
	}
	update_view();
}

function move_dongle(dongle) {
	dongle_target = dongle;
	post_dongle();
	if (freq_busy) {
		dongle_next = dongle;
		return;
	}
	freq_busy = true;
		// announced before tuning, as blocks from there can come before the
		// driver is done, and corrected for the tuner's rounding after
	const from = shifts_pending.length ? shifts_pending[shifts_pending.length - 1].dongle : data_dongle;
	const pending = { dongle: dongle, shift: band_freq - dongle, blocks: transfers + 2, band: band_freq };
	shifts_pending.push(pending);
		// just connected: nothing in flight from elsewhere to wait for
	if (from == null)
		module_shift(band_freq, band_freq - dongle);
	wasm.expect_move(from != null ? Math.round(dongle - from) : 0, Math.round(band_freq - dongle));
	rtl.setCenterFrequency(dongle)
		.then(actual => {
			dongle_freq = actual;
			if (dongle_next == undefined)
				dongle_target = actual;
			pending.dongle = actual;
			pending.shift = pending.band - actual;
				// the blocks in flight count from now, when the tuner is there
			pending.blocks = transfers + 2;
			post_dongle();
		}, handle_error)
		.then(() => {
			freq_busy = false;
			if (dongle_next != undefined) {
				const next = dongle_next;
				dongle_next = undefined;
				move_dongle(next);
			} else if (connected && dongle_freq != null && pending.band != band_freq) {
					// another correction while the dongle moved
				set_band();
			}
		});
}

// The tuner AGC only protects the tuner and nothing watches the ADC,
// so we look for clipped samples and adjust the manual gain ourselves:
// one step down while it clips, one step up only after a long calm,
// and never back to a gain that clipped recently, as the gain table is
// only a guess for the real tuner.
const agc_window = 4;		// blocks per measurement
const agc_limit = 115;		// the highest level allowed after a step up, of 127.5
const agc_share = 1e-3;		// the share of samples that may clip, and that the level ignores
const agc_calm = 5000;		// ms without clipping before a step up
const agc_quick = 1000;		// the same with at least 12 dB of headroom
const agc_memory = 60000;	// ms a gain that clipped stays out of reach
var agc = false;
var agc_index = 0;
var agc_blocks = 0;
var agc_clips = 0;
var agc_peak = 0;
	// the distance of each byte from the middle, and how many samples had it,
	// so the level is the 99.9th percentile and not a single outlier
const agc_distance = Uint8Array.from({length: 256}, (_, v) => Math.abs(2 * v - 255) >> 1);
const agc_histogram = new Uint32Array(128);
var agc_hold = 0;
var agc_clipping = 0;
var agc_calm_since = 0;
var agc_recent = [];	// the peaks of the measurements since the last change, with their time
var agc_clipped = [];

function agc_reset() {
	agc_blocks = agc_clips = agc_peak = agc_clipping = 0;
	agc_histogram.fill(0);
	agc_recent = [];
		// skip the data still in flight with the old gain
	agc_hold = transfers + 2;
	agc_calm_since = performance.now();
}

function measure() {
	if (agc_hold > 0) {
		--agc_hold;
		return;
	}
	for (let i = 0; i < input.length; ++i)
		++agc_histogram[agc_distance[input[i]]];
	if (++agc_blocks < agc_window)
		return;
	const now = performance.now();
	const samples = agc_blocks * input.length;
		// samples at 0 or 255 have the largest distance
	agc_clips = agc_histogram[127];
		// the 99.9th percentile: the distance that only 0.1% of the samples exceed
	let above = 0, level = 127;
	while (level > 0 && above + agc_histogram[level] <= samples * agc_share)
		above += agc_histogram[level--];
	agc_peak = level + 0.5;
	agc_histogram.fill(0);
		// 0.1% of the samples, as an overloaded ADC clips many more,
		// while a burst of interference clips a few, whatever the gain
	const clipped = agc_clips > samples * agc_share;
	let index = agc_index;
	if (clipped) {
		agc_calm_since = now;
			// twice in a row, so a single burst of interference doesn't count
		if (++agc_clipping >= 2) {
			agc_clipped[index] = now;
			--index;
		}
	} else {
		agc_clipping = 0;
		agc_recent.push([now, agc_peak]);
		while (agc_recent[0][0] < now - agc_calm)
			agc_recent.shift();
		const highest = ms => Math.max(...agc_recent.filter(([t]) => t >= now - ms).map(([, p]) => p));
			// the highest level of the last second, or of the last five
		const quick = highest(agc_quick) < agc_limit / 4;
		const calm = quick ? agc_quick : agc_calm;
		const next = index + 1;
		const peak = highest(calm) * Math.pow(10, (gains[next] - gains[index]) / 20);
			// a gain that clipped recently is out of reach, unless the signal is
			// more than 6 dB weaker since, as then that clipping says nothing
		const blocked = now - agc_clipped[next] < agc_memory && peak >= agc_limit / 2;
		if (next < gains.length && now - agc_calm_since >= calm && !blocked && peak < agc_limit)
			index = next;
	}
	agc_blocks = agc_clips = agc_peak = 0;
	index = Math.min(Math.max(index, 0), gains.length - 1);
	if (index != agc_index) {
		agc_index = index;
		agc_reset();
		set_gain(index);
		post("agc", index);
	}
}

function record_iq(seconds) {
	if (!connected || recording)
		return;
	const blocks = Math.ceil(seconds * sample_rate * 2 / input.length);
	recording = { data: new Uint8Array(blocks * input.length), pos: 0,
		freq: from_dongle(dongle_freq), tuned: dongle_freq, gain: gains[agc_index], changed: false };
}

function record() {
	const r = recording;
	if (r.tuned != dongle_freq)
		r.changed = true;
	if (gains[agc_index] != r.gain)
		r.changed = true;
	r.data.set(input, r.pos);
	r.pos += input.length;
	if (r.pos < r.data.length)
		return;
	recording = undefined;
	postMessage({ type: "iq", value: { data: r.data, freq: r.freq, gain: r.gain, changed: r.changed } }, [r.data.buffer]);
}

// negative index means auto gain
function gain(index) {
	agc = index < 0;
	if (!connected)
		return;
	if (agc) {
		agc_clipped = [];
		agc_reset();
		post("agc", agc_index);
		index = agc_index;
	} else {
		agc_index = index;
	}
	set_gain(index);
}

var gain_busy = false;
var gain_next;

function set_gain(index) {
	if (!connected)
		return;
	if (gain_busy) {
		gain_next = index;
		return;
	}
	gain_busy = true;
	rtl.setManualGain(index)
		.catch(handle_error)
		.then(() => {
			gain_busy = false;
			if (gain_next != undefined) {
				let next = gain_next;
				gain_next = undefined;
				set_gain(next);
			}
		});
}

ready.catch(handle_error);

const handlers = {
	init: init,
	connect: connect,
	disconnect: disconnect,
	dongle: tune_dongle,
	drag: drag_dongle,
	ppm: set_ppm,
	gain: gain,
		// where the automatic gain starts, as found on the last visit
	agc_start: index => { if (index >= 0 && index < gains.length) agc_index = index; },
	record: record_iq,
	squelch: v => wasm.change_squelch(v),
	channels: v => wasm.change_channels(v),
	mix: v => wasm.change_mix(v),
	spread: v => wasm.change_spread(v),
	color: v => wasm.change_color(v),
	rainbow: () => wasm.toggle_rainbow(),
	rf_top: v => wasm.change_rf_top(v),
	band_top: v => wasm.change_band_top(v)
};

onmessage = e => {
	const msg = e.data;
	const handler = handlers[msg.type];
	if (handler)
		ready.then(() => handler(msg.value)).catch(handle_error);
};
