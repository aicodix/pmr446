/*
Checks the channels, the squelch and the audio of pmr446.wasm with made up signals

Copyright 2026 Ahmet Inan <inan@aicodix.de>
*/

import fs from "node:fs";
import os from "node:os";
import { Worker, isMainThread, parentPort, workerData } from "node:worker_threads";

const rate = 2400000, spacing = 12500, count = 16;
const wasm = new WebAssembly.Module(fs.readFileSync(new URL("./pmr446.wasm", import.meta.url)));

const results = [];
function check(name, good, got) {
	results.push([!!good, name + ": " + got]);
}

	// the same noise every time
let seed = 1;
function random() {
	seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
	return (seed + 0.5) / 4294967296;
}
const gauss = Float32Array.from({ length: 1 << 20 }, () => Math.sqrt(-2 * Math.log(random())) * Math.cos(2 * Math.PI * random()));

const dB = x => 10 * Math.log10(x);

	// a tone in the samples: its power, and that of all the rest, a sine of amplitude one being one
function fit(samples, hz, orate) {
	const turn = i => 2 * Math.PI * hz * i / orate, hann = i => 1 - Math.cos(2 * Math.PI * (i + 0.5) / samples.length);
	let re = 0, im = 0, sum = 0, squares = 0, rest = 0;
	samples.forEach((s, i) => {
		re += hann(i) * s * Math.cos(turn(i));
		im += hann(i) * s * Math.sin(turn(i));
		sum += hann(i);
	});
	re *= 2 / sum;
	im *= 2 / sum;
	samples.forEach((s, i) => {
		rest += (hann(i) * (s - re * Math.cos(turn(i)) - im * Math.sin(turn(i)))) ** 2;
		squares += hann(i) ** 2;
	});
	return { power: re * re + im * im, rest: 2 * rest / squares };
}
const tone = (samples, hz, orate) => fit(samples, hz, orate).power;
function sinad(samples, hz, orate = 48000) {
	const f = fit(samples, hz, orate);
	return dB(f.power / f.rest);
}
const power = samples => 2 * samples.reduce((a, s) => a + s * s, 0) / samples.length;

	// phases count turns in 32 bits, and their upper 16 look up the cosine
const table = Float32Array.from({ length: 65536 }, (_, i) => Math.cos(2 * Math.PI * i / 65536));
const turns_dcs = dev => dev / rate * 4294967296;
const turns = hz => Math.round(hz / rate * 4294967296) | 0;

/*
Runs seconds of signals through a fresh module, each
{ channel: 1 to 16, level: dBFS, off: Hz, tones: [[Hz, deviation], ..], dcs: [word, deviation], hum: [Hz, part], from: s, to: s }
with noise: dBFS over all of the 2.4 MHz, dc: part of full scale, and each(module, block) before each block.
*/
function run({ seconds, signals = [], noise = -40, dc = 0, shift = 437500, orate = 48000, setup = () => {}, each = () => {} }) {
	const m = new WebAssembly.Instance(wasm).exports;
	m.__wasm_call_ctors();
	m._start();
	m.change_irate(rate);
	m.change_orate(orate);
	m.set_shift(shift);
	setup(m);
	const input = new Uint8Array(m.memory.buffer, m.input_pointer(), 2 * m.input_length());
	const length = m.input_length(), blocks = Math.ceil(seconds * rate / length);
	const sigma = Math.sqrt(0.5) * 10 ** (noise / 20);
	const list = signals.map(s => ({ ...s, amp: 10 ** (s.level / 20), phase: 0, pitch: 0,
		step: turns(shift + (s.channel - (count + 1) / 2) * spacing + (s.off || 0)),
		tones: s.tones.map(([f, dev]) => ({ step: turns(f), phase: 0, dev: turns(dev) })) }));
	const left = [], right = [], infos = [];
	let time = 0;
	for (let b = 0; b < blocks; ++b) {
		each(m, b);
		const re = new Float64Array(length), im = new Float64Array(length);
		for (const s of list) {
			const from = (s.from || 0) * rate - b * length, to = (s.to || Infinity) * rate - b * length;
			for (let i = 0; i < length; ++i) {
				let step = s.step;
				if (s.hum) {
					s.pitch = (s.pitch + turns(s.hum[0] * (1 + s.hum[1] * Math.sin(10 * Math.PI * (b * length + i) / rate)))) | 0;
					step += turns(400) * table[s.pitch >>> 16];
				}
				if (s.dcs)
					step += (s.dcs[0] >>> Math.floor((b * length + i) / rate * 134.4) % 23 & 1 ? 1 : -1) * turns_dcs(s.dcs[1]);
				for (const t of s.tones) {
					step += t.dev * table[t.phase >>> 16];
					t.phase = (t.phase + t.step) | 0;
				}
				s.phase = (s.phase + step) | 0;
				if (i >= from && i < to) {
					re[i] += s.amp * table[s.phase >>> 16];
					im[i] += s.amp * table[(s.phase >>> 16) + 49152 & 65535];
				}
			}
		}
		let n = Math.floor(random() * gauss.length);
		for (let i = 0; i < length; ++i, n += 2) {
			input[2 * i] = Math.min(Math.max(Math.round(127.5 + 128 * (dc + re[i] + sigma * gauss[n % gauss.length])), 0), 255);
			input[2 * i + 1] = Math.min(Math.max(Math.round(127.5 + 128 * (dc + im[i] + sigma * gauss[(n + 1) % gauss.length])), 0), 255);
		}
		const start = performance.now();
		m.process_input();
		time += performance.now() - start;
		const out = new Float32Array(m.memory.buffer, m.output_pointer(), 2 * m.output_count());
		for (let i = 0; i < out.length; i += 2) {
			left.push(out[i]);
			right.push(out[i + 1]);
		}
		m.consumed_output(m.output_count());
		const info = new Float32Array(m.memory.buffer, m.channel_pointer(), count * m.channel_values());
		infos.push(Array.from({ length: count }, (_, c) => {
			const [open, heard, snr, level, off, tone] = info.subarray(c * m.channel_values());
			return { open, heard, snr, level, off, tone };
		}));
	}
	const cut = (samples, from, to) => samples.slice(Math.round(from * orate), Math.round(to * orate));
	return { left: (a, b) => cut(left, a, b), right: (a, b) => cut(right, a, b), infos, blocks, time, samples: left.length };
}

const only = channel => m => { m.change_spread(0); m.change_channels(1 << (channel - 1)); };
const opened = (r, c) => r.infos.filter(i => i[c - 1].open).length;

	// each checks something of its own, and they can run at once
const parts = [];

parts.push(() => {
	const r = run({ seconds: 10, setup: m => m.change_squelch(3) });
	check("noise alone opens nothing, at 3 dB", r.infos.every(i => i.every(c => !c.open)), "");
	check("and is silent", power(r.left(0, 10)) == 0, power(r.left(0, 10)));
	check("faster than the dongle", r.time < 5000, (r.time / 100).toFixed(1) + "% of a core");
	check("as many samples as the time", Math.abs(r.samples - r.blocks * 32768 / rate * 48000) < 1000, r.samples);
});
for (const orate of [48000, 44100]) parts.push(() => {
	const r = run({ seconds: 2, orate, noise: -60, setup: only(4), signals: [
		{ channel: 4, level: -20, tones: [[1000, 1500], [250.3, 350]] }] });
	const a = r.left(0.5, 1.9), t = tone(a, 1000, orate);
	check(orate + ": 1 kHz comes out", Math.abs(dB(t) - dB((0.6 * 0.5 / 2 ** 0.5) ** 2)) < 0.3, dB(t).toFixed(2) + " dB");
	check(orate + ": clean", sinad(a, 1000, orate) > 40, sinad(a, 1000, orate).toFixed(1) + " dB SINAD");
	check(orate + ": without CTCSS", dB(tone(a, 250.3, orate) / t) < -40, dB(tone(a, 250.3, orate) / t).toFixed(1) + " dB");
});
parts.push(() => {
		// flat after the de-emphasis, for a radio with 6 dB per octave
	const levels = [400, 1000, 2000, 2900].map(f => {
		const a = run({ seconds: 1.2, noise: -60, setup: only(9), signals: [{ channel: 9, level: -20, tones: [[f, 0.7 * f]] }] }).left(0.4, 1.1);
		return dB(tone(a, f, 48000));
	});
	check("flat from 400 Hz to 2.9 kHz", Math.max(...levels) - Math.min(...levels) < 1.5, levels.map(l => l.toFixed(1)).join(", "));
});
parts.push(() => {
		// a weak one between two strong ones
	const signals = [
		{ channel: 7, level: -9, tones: [[700, 1500]] },
		{ channel: 8, level: -49, tones: [[1000, 1500]] },
		{ channel: 9, level: -9, tones: [[1700, 1500]] }];
	const r = run({ seconds: 2, noise: -60, setup: only(8), signals });
	const a = r.left(0.5, 1.9), t = tone(a, 1000, 48000);
	check("40 dB below both neighbours", sinad(a, 1000) > 15, sinad(a, 1000).toFixed(1) + " dB SINAD, neighbours at " +
		dB(tone(a, 700, 48000) / t).toFixed(1) + " and " + dB(tone(a, 1700, 48000) / t).toFixed(1) + " dB");
	const q = run({ seconds: 2, noise: -60, signals: [
		{ ...signals[0], tones: [[700, 2500]] }, { ...signals[2], tones: [[1700, 2500]] }] });
	check("strong ones do not open the others", [...Array(16).keys()].every(c => (opened(q, c + 1) > 0) == (c == 6 || c == 8)),
		[...Array(16).keys()].map(c => opened(q, c + 1)).join(" "));
});
parts.push(() => {
		// all of them at once, each with its own tone
	const signals = Array.from({ length: 16 }, (_, c) => ({ channel: c + 1, level: -28, tones: [[500 + 100 * c, 1500]] }));
	let worst = 1e9, stray = -1e9;
	for (const c of [1, 6, 11, 16]) {
		const a = run({ seconds: 1.4, noise: -50, setup: only(c), signals }).left(0.4, 1.3);
		const t = tone(a, 400 + 100 * c, 48000);
		worst = Math.min(worst, sinad(a, 400 + 100 * c));
		for (let k = 1; k <= 16; ++k)
			if (k != c)
				stray = Math.max(stray, dB(tone(a, 400 + 100 * k, 48000) / t));
	}
	check("all 16 at once, each clean", worst > 25 && stray < -35, worst.toFixed(1) + " dB SINAD, others at " + stray.toFixed(1) + " dB");
	const r = run({ seconds: 1.4, noise: -50, signals });
	const l = r.left(0.4, 1.3), q = r.right(0.4, 1.3);
	check("mixed, channel 1 left and 16 right", dB(tone(l, 500, 48000) / tone(q, 500, 48000)) > 15 && dB(tone(q, 2000, 48000) / tone(l, 2000, 48000)) > 15,
		dB(tone(l, 500, 48000) / tone(q, 500, 48000)).toFixed(1) + " and " + dB(tone(q, 2000, 48000) / tone(l, 2000, 48000)).toFixed(1) + " dB");
	check("all open", r.infos.at(-1).every(c => c.open && c.heard), "");
});
parts.push(() => {
		// weak, and gone after a second: the audio before, between and after
	const r = run({ seconds: 2.5, noise: -20, setup: only(12), signals: [
		{ channel: 12, level: -32, off: 900, tones: [[1000, 1500]], from: 0.5, to: 1.5 }] });
	const off = r.infos[Math.floor(1.4 * rate / 32768)][11];
	check("the carrier over the noise", Math.abs(off.snr - (-32 + 20 + dB(rate / 12500))) < 1.5, off.snr.toFixed(1) + " dB");
	check("how far the carrier is off", Math.abs(off.off - 900) < 60, off.off.toFixed(0) + " Hz");
	const peak = a => Math.max(...a.map(Math.abs));
	const body = peak(r.left(0.8, 1.4));
		// loud within the first tenth of a second, and nothing louder than the voice at the end
	check("silent before", peak(r.left(0, 0.5)) < 1e-3, peak(r.left(0, 0.5)).toExponential(1));
	check("no noise at the end", peak(r.left(1.4, 2.4)) < 1.2 * body, (peak(r.left(1.4, 2.4)) / body).toFixed(2) + " of the voice");
	check("silent after", peak(r.left(1.75, 2.4)) < 1e-3, peak(r.left(1.75, 2.4)).toExponential(1));
	const loud = r.left(0, 2.5).map((s, i) => [Math.abs(s), i / 48000]).filter(([s]) => s > 0.5 * body);
	check("all of the second is there", loud.at(-1)[1] - loud[0][1] > 0.96, (loud.at(-1)[1] - loud[0][1]).toFixed(3) + " s, from " + loud[0][1].toFixed(3));
});
parts.push(() => {
		// one at a time: the first stays until it ends, then the other one
	const r = run({ seconds: 2, noise: -50, setup: m => m.change_mix(0), signals: [
		{ channel: 5, level: -30, tones: [[1000, 1500]], from: 0.2, to: 1 },
		{ channel: 2, level: -20, tones: [[1500, 1500]], from: 0.5 }] });
	const at = t => r.infos[Math.floor(t * rate / 32768)].flatMap((c, i) => c.heard ? [i + 1] : []).join();
	check("one at a time", at(0.8) == "5" && at(1.5) == "2", at(0.8) + ", then " + at(1.5));
});
parts.push(() => {
		// the correction changes while listening: the channel goes on
	const r = run({ seconds: 1.5, noise: -50, setup: only(3), signals: [{ channel: 3, level: -20, tones: [[1000, 1500]] }],
		each: (m, b) => m.set_shift(437500 + (b % 20 < 10 ? 0 : 500)) });
	const a = r.left(0.4, 1.4);
	check("no drop when the bins change", sinad(a, 1000) > 20, sinad(a, 1000).toFixed(1) + " dB SINAD");
});
parts.push(() => {
		// the dongle in the middle of the band, its DC on the border of channels 8 and 9
	const r = run({ seconds: 2, noise: -40, dc: 0.05, shift: 0 });
	check("DC between channels 8 and 9 opens neither", r.infos.every(i => i.every(c => !c.open)),
		[8, 9].map(c => opened(r, c)).join(" and ") + " blocks of " + r.blocks);
		// the gain so low that the noise is an eighth of a step, and a strong one comes and goes:
		// rounding alone moves the DC by 0.2 steps, as measured with a dongle
	const s = run({ seconds: 2.5, noise: -57.3, dc: -0.102 / 128, shift: 0, signals: [
		{ channel: 6, level: -6, off: -430, tones: [[1000, 1500]], from: 0.8, to: 1.7 }] });
	check("nor when the DC changes with a strong one", opened(s, 6) > 60 && [...Array(16).keys()].every(c => c == 5 || !opened(s, c + 1)),
		[...Array(16).keys()].map(c => opened(s, c + 1)).join(" "));
	const q = run({ seconds: 2, noise: -50, dc: 0.05, shift: 0, setup: only(9), signals: [
		{ channel: 8, level: -10, tones: [[700, 1500]] },
		{ channel: 9, level: -40, tones: [[1000, 1500]] }] });
	const a = q.left(0.5, 1.9);
	check("and is not heard in 9, 30 dB below 8", sinad(a, 1000) > 20, sinad(a, 1000).toFixed(1) + " dB SINAD");
});

// CTCSS and DCS
const DCS = 10000;
	// the words as published, 23 bits, the lowest goes out first
const words = { 0o023: 0x763813, 0o025: 0x6b7815, 0o026: 0x65d816, 0o031: 0x51f819, 0o032: 0x5f581a };
	// something like a voice: a few tones that go up and down in level, with a pause
const voice = [[420, 500], [610, 600], [1130, 500], [1720, 400]];
const tones_seen = (r, c) => [...new Set(r.infos.filter(i => i[c - 1].open).map(i => i[c - 1].tone))].filter(t => t >= 0);
parts.push(() => {
	const m = new WebAssembly.Instance(wasm).exports;
	m.__wasm_call_ctors();
	m._start();
	m.change_irate(rate);
	const list = [...new Int32Array(m.memory.buffer, m.tone_pointer(), m.tone_count())];
	const ctcss = list.filter(t => t < DCS), wrong = [];
	check("50 tones and 104 codes", ctcss.length == 50 && list.length == 154, list.length);
		// all of them, 16 at once
	for (let k = 0; k < ctcss.length; k += 16) {
		const now = ctcss.slice(k, k + 16);
		const r = run({ seconds: 0.8, noise: -50, signals: now.map((t, i) => (
			{ channel: i + 1, level: -28, off: 40 * i - 300, tones: [[t / 10 * (i & 1 ? 1.002 : 0.998), 300], ...voice] })) });
		now.forEach((t, i) => tones_seen(r, i + 1).join() == t || wrong.push(t / 10 + ": " + tones_seen(r, i + 1)));
	}
	check("knows every CTCSS tone, 0.2% off", !wrong.length, wrong.join(", "));
	const r = run({ seconds: 0.8, noise: -50, signals: Object.values(words).flatMap((w, i) => [
		{ channel: 2 * i + 1, level: -28, off: 700, dcs: [w, 300], tones: voice },
		{ channel: 2 * i + 2, level: -28, off: -700, dcs: [w ^ 0x7fffff, 300], tones: voice }]) });
	const seen = Object.keys(words).map((_, i) => tones_seen(r, 2 * i + 1).join()), other = Object.keys(words).map((_, i) => tones_seen(r, 2 * i + 2).join());
	check("knows DCS", seen.join() == Object.keys(words).map(w => DCS + Number(w)).join(), seen.map(t => (t - DCS).toString(8)).join(" "));
	check("and inverted", other.join() == [0o047, 0o244, 0o464, 0o627, 0o051].map(w => DCS + w).join(), other.map(t => (t - DCS).toString(8)).join(" "));
	const q = run({ seconds: 3, noise: -50, signals: [
		{ channel: 1, level: -28, tones: voice },
		{ channel: 2, level: -28, tones: [[3, 40], [140, 200], [280, 200], [420, 200]] },
		{ channel: 3, level: -28, tones: [] },
		{ channel: 4, level: -28, tones: [[134.4, 300]] }] });
	check("knows when there is none", [1, 2, 3, 4].every(c => tones_seen(q, c).join() == "0"), [1, 2, 3, 4].map(c => tones_seen(q, c).join("+")).join(" "));
});
parts.push(() => {
		// two on one channel in turns, with 0.3 s between them: only one of them is heard, and all of it
	const signals = [
		{ channel: 6, level: -30, off: -500, tones: [[88.5, 300], [1000, 1500]], from: 0.3, to: 1.3 },
		{ channel: 6, level: -20, off: 600, tones: [[100, 300], [1600, 1500]], from: 1.6, to: 2.6 }];
	const span = a => { const l = a.flatMap((s, i) => Math.abs(s) > 0.1 ? [i / 48000] : []); return l.length ? l.at(-1) - l[0] : 0; };
	for (const [name, filter, tone, heard] of [["only 88.5 Hz", 1, 885, 0], ["not 88.5 Hz", 2, 885, 1], ["only 100 Hz", 1, 1000, 1], ["not 100 Hz", 2, 1000, 0]]) {
		const r = run({ seconds: 3.4, noise: -45, signals, setup: m => { only(6)(m); m.change_tone(5, filter, tone); } });
		const a = r.left(0, 3.3), cut = heard ? r.left(2.15, 2.9) : r.left(0.85, 1.6);
		const t = sinad(cut, heard ? 1600 : 1000);
		const gone = heard ? r.left(0, 1.9) : r.left(2, 3.3), rest = Math.max(...gone.map(Math.abs));
		check(name, span(a) > 0.96 && span(a) < 1.06 && t > 25 && rest < 1e-3,
			span(a).toFixed(3) + " s of it, " + t.toFixed(1) + " dB SINAD, the other at " + rest.toExponential(1));
	}
	const r = run({ seconds: 1.8, noise: -45, signals: [{ channel: 6, level: -30, tones: [[1000, 1500]], from: 0.3, to: 1.3 }],
		setup: m => { only(6)(m); m.change_tone(5, 1, 0); } });
	check("only without a tone", Math.abs(span(r.left(0, 1.79)) - 1) < 0.06, span(r.left(0, 1.79)).toFixed(3) + " s");
});
parts.push(() => {
		// a stronger one talks over the other for a while, without a gap: the tone changes with who is on top
	const signals = [
		{ channel: 6, level: -30, tones: [[88.5, 300], [1000, 1500]], from: 0.3, to: 4 },
		{ channel: 6, level: -20, off: 300, tones: [[100, 300], [1600, 1500]], from: 1.5, to: 2.7 }];
	const r = run({ seconds: 4.5, noise: -45, signals, setup: m => { only(6)(m); m.change_tone(5, 1, 885); } });
	const loud = (a, b, hz) => dB(tone(r.left(a, b), hz, 48000));
		// 0.44 s of delay for the filter, and 40 ms for the audio
	const first = loud(1, 1.7, 1000), during = loud(2.3, 2.9, 1600), after = loud(3.6, 4.2, 1000);
	check("someone else on top is not heard", first > -20 && during < -60 && after > -20, [first, during, after].map(x => x.toFixed(0)).join(", ") + " dB");
});
// weak ones, right most of the time, and never wrong
for (const [snr, least] of [[5, 0.9], [8, 0.99]]) parts.push(() => {
	const dcs = [0o023, 0o025, 0o026, 0o031], ctcss = [670, 885, 1318, 2503], pick = c => (c >> 1) % 4;
	const right = c => c & 1 ? DCS + dcs[pick(c)] : ctcss[pick(c)];
	const r = run({ seconds: 6, noise: -20, signals: Array.from({ length: 16 }, (_, c) => (
		{ channel: c + 1, level: snr - 20 - dB(rate / 12500), ...(c & 1 ? { dcs: [words[dcs[pick(c)]], 300], tones: voice } :
			{ tones: [[ctcss[pick(c)] / 10, 300], ...voice] }) })) });
	const after = r.infos.slice(40);
	const known = odd => after.reduce((a, i) => a + i.filter((x, c) => (c & 1) == odd && x.tone == right(c)).length, 0) / after.length / 8;
	const wrong = after.reduce((a, i) => a + i.filter((x, c) => x.tone > 0 && x.tone != right(c)).length, 0);
	check("tones " + snr + " dB over the noise", known(0) > least && known(1) > least && !wrong,
		"CTCSS " + (100 * known(0)).toFixed() + "%, DCS " + (100 * known(1)).toFixed() + "%, wrong " + wrong);
});
for (const seconds of [15, 15]) parts.push(() => {
	const r = run({ seconds, setup: m => m.change_squelch(0) });
	check("no tone in noise with the squelch open", r.infos.every(i => i.every(c => c.tone <= 0)), r.infos.flat().filter(c => c.tone > 0).length + " of " + 16 * r.blocks);
});
parts.push(() => {
		// humming, from a radio that lets the lowest of the voice through: the pitch goes up and
		// down by 2% five times a second, as a singer's does
	const signals = Array.from({ length: 16 }, (_, c) => ({ channel: c + 1, level: -28, hum: [90 + 10 * c, 0.02], tones: [[600, 800]] }));
	const r = run({ seconds: 6, noise: -50, signals });
	check("humming is not a tone", r.infos.every(i => i.every(c => c.tone <= 0)), r.infos.flat().filter(c => c.tone > 0).length + " of " + 16 * r.blocks);
});

// the first part measures the time, so it runs alone, and then the others side by side
if (isMainThread) {
	const all = [];
	const work = part => new Promise((resolve, reject) => {
		const worker = new Worker(new URL(import.meta.url), { workerData: part });
		worker.on("message", list => all[part] = list);
		worker.on("error", reject);
		worker.on("exit", resolve);
	});
	let next = 1;
	const more = async () => {
		while (next < parts.length)
			await work(next++);
	};
	await work(0);
	await Promise.all(Array.from({ length: Math.max(os.availableParallelism() - 1, 1) }, more));
	const list = all.flat(), failed = list.filter(([good]) => !good).length;
	for (const [good, text] of list)
		console.log((good ? "ok   " : "FAIL ") + text);
	console.log(list.length - failed + " passed, " + failed + " failed");
	if (failed || Object.keys(all).length != parts.length)
		process.exit(1);
} else {
	seed += workerData;
	parts[workerData]();
	parentPort.postMessage(results);
}
