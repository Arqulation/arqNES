/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"

#include <math.h>
#include <string.h>

// The 2A03's sound: its channels, frame counter and registers, the controller ports it reads, the mix, and
// the way from its levels to samples.
//
// Its cycles alternate between gets and puts. In a get's first half the units look at their state, and in
// the next put's first half they act on what they saw; the CPU's access comes in a cycle's second half.
// apuCycle() runs after a cycle's access: it ends that cycle and goes through the first half of the next,
// so an access finds the APU as the hardware's would be. A get is a cycle where apu.cycles is odd.

static const uint8_t lengthTable[32] = {
	10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14,
	12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30,
};

static const uint8_t dutyTable[4][8] = {
	{ 0, 0, 0, 0, 0, 0, 0, 1 },
	{ 0, 0, 0, 0, 0, 0, 1, 1 },
	{ 0, 0, 0, 0, 1, 1, 1, 1 },
	{ 1, 1, 1, 1, 1, 1, 0, 0 },
};

static const uint8_t triangleTable[32] = {
	15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
	0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
};

static const uint16_t noiseNtsc[16] = { 4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068 };
static const uint16_t noisePal[16] = { 4, 8, 14, 30, 60, 88, 118, 148, 188, 236, 354, 472, 708, 944, 1890, 3778 };

static int32_t pulseMix[31];
static int32_t tndMix[203];

static void buildMixer(void) {
	if (pulseMix[1] != 0) {
		return;
	}
	for (int i = 1; i < 31; i++) {
		pulseMix[i] = (int32_t) (40000.0f * 95.52f / (8128.0f / i + 100.0f));
	}
	for (int i = 1; i < 203; i++) {
		tndMix[i] = (int32_t) (40000.0f * 163.67f / (24329.0f / i + 100.0f));
	}
}

static uint8_t* lengthCounter(struct Apu* apu, int channel) {
	switch (channel) {
	case 0:
		return &apu->pulse[0].lengthCounter;
	case 1:
		return &apu->pulse[1].lengthCounter;
	case 2:
		return &apu->triangle.lengthCounter;
	default:
		return &apu->noise.lengthCounter;
	}
}

static bool channelEnabled(struct Apu* apu, int channel) {
	switch (channel) {
	case 0:
		return apu->pulse[0].enabled;
	case 1:
		return apu->pulse[1].enabled;
	case 2:
		return apu->triangle.enabled;
	default:
		return apu->noise.enabled;
	}
}

static void clockEnvelope(bool* start, uint8_t* divider, uint8_t* decay, uint8_t period, bool loop) {
	if (*start) {
		*start = false;
		*decay = 15;
		*divider = period;
	} else if (*divider == 0) {
		*divider = period;
		if (*decay) {
			(*decay)--;
		} else if (loop) {
			*decay = 15;
		}
	} else {
		(*divider)--;
	}
}

static uint16_t sweepTarget(const struct Pulse* p) {
	uint16_t change = p->timerPeriod >> p->sweepShift;
	if (p->sweepNegate) {
		return p->timerPeriod - change - (p->second ? 0 : 1);
	}
	return p->timerPeriod + change;
}

static bool pulseMuted(const struct Pulse* p) {
	return p->timerPeriod < 8 || (!p->sweepNegate && sweepTarget(p) > 0x7FF);
}

static void quarterFrame(struct Apu* apu) {
	apu->mixDirty = true;
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		clockEnvelope(&p->envelopeStart, &p->envelopeDivider, &p->envelopeDecay, p->volume, p->lengthHalt);
	}
	struct Noise* n = &apu->noise;
	clockEnvelope(&n->envelopeStart, &n->envelopeDivider, &n->envelopeDecay, n->volume, n->lengthHalt);
	struct Triangle* t = &apu->triangle;
	if (t->linearReloadFlag) {
		t->linearCounter = t->linearReload;
	} else if (t->linearCounter) {
		t->linearCounter--;
	}
	if (!t->control) {
		t->linearReloadFlag = false;
	}
}

static void sweeps(struct Apu* apu) {
	apu->mixDirty = true;
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		if (p->sweepCounter == 0 && p->sweepEnabled && p->sweepShift && !pulseMuted(p)) {
			p->timerPeriod = sweepTarget(p);
		}
		if (p->sweepCounter == 0 || p->sweepReload) {
			p->sweepCounter = p->sweepPeriod;
			p->sweepReload = false;
		} else {
			p->sweepCounter--;
		}
	}
}

// The pulses' and the noise's timers, clocked every other APU cycle
static void clockPulsesAndNoise(struct Apu* apu) {
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		if (p->timer == 0) {
			p->timer = p->timerPeriod;
			p->dutyStep = (p->dutyStep - 1) & 7;
			apu->mixDirty = true;
		} else {
			p->timer--;
		}
	}
	struct Noise* n = &apu->noise;
	if (n->timer == 0) {
		n->timer = n->timerPeriod;
		uint16_t feedback = (n->shift ^ (n->shift >> (n->mode ? 6 : 1))) & 1;
		n->shift = (n->shift >> 1) | (feedback << 14);
		apu->mixDirty = true;
	} else {
		n->timer--;
	}
}

// The triangle's, clocked every APU cycle
static void clockTriangle(struct Apu* apu) {
	struct Triangle* t = &apu->triangle;
	if (t->timer == 0) {
		t->timer = t->timerPeriod;
		if (t->lengthCounter && t->linearCounter && t->timerPeriod >= 2) {
			t->step = (t->step + 1) & 31;
			apu->mixDirty = true;
		}
	} else {
		t->timer--;
	}
}

// Each cart voice's gain per side, and whether any isn't 1 (the mix then goes voice by voice)
static float voiceGains[VOICES][2];
static bool voicesCustom;

void apuSetVoiceGains(const float gains[VOICES][2], bool custom) {
	memcpy(voiceGains, gains, sizeof(voiceGains));
	voicesCustom = custom;
}

// The cart's sound for each side: voice by voice when the frontend sets them apart
static void cartSides(struct NES* nes, float out[2]) {
	const struct Board* b = nes->board;
	// A board with audioSum adds its sound, voices and all, after the mix
	if (b->audioSum) {
		out[0] = out[1] = 0;
		return;
	}
	if (voicesCustom && b->voices) {
		uint8_t ids[VOICES_MOST];
		int levels[VOICES_MOST];
		int n = b->voices(nes, ids, levels);
		out[0] = out[1] = 0;
		for (int i = 0; i < n; i++) {
			out[0] += levels[i] * voiceGains[ids[i]][0];
			out[1] += levels[i] * voiceGains[ids[i]][1];
		}
		return;
	}
	out[0] = out[1] = b->audio ? (float) b->audio(nes) : 0;
}

// A board's sound kept apart from the mix (Board.audioSum): runs of APU cycles at one level, oldest
// first, with each side's for the frontend's mix (by voice when it sets them apart). first is the APU
// cycle the oldest run's remaining cycles start on, end the one after the newest's.
enum { CART_RUNS = 1 << 15 };
static struct {
	struct {
		int32_t level;
		uint32_t cycles;
		float left, right;
	} runs[CART_RUNS];
	uint32_t head, count;
	uint64_t first, end;
} cartLevels;

void cartLevelsStart(struct NES* nes, int cycles) {
	// These cycles' APU cycle numbers: the APU's count and the board's run together
	uint64_t const start = nes->apu.cycles + (uint64_t) nes->apuPending - (uint64_t) cycles + 1;
	if (!cartLevels.count || cartLevels.end != start) {
		cartLevels.head = cartLevels.count = 0;
		cartLevels.first = cartLevels.end = start;
	}
}

void cartLevelsPut(struct NES* nes, int32_t level, int cycles) {
	if (cycles <= 0) {
		return;
	}
	float left = (float) level, right = (float) level;
	const struct Board* b = nes->board;
	if (voicesCustom && b->voices) {
		uint8_t ids[VOICES_MOST];
		int levels[VOICES_MOST];
		int n = b->voices(nes, ids, levels);
		left = right = 0;
		for (int i = 0; i < n; i++) {
			left += levels[i] * voiceGains[ids[i]][0];
			right += levels[i] * voiceGains[ids[i]][1];
		}
	}
	cartLevels.end += (uint64_t) cycles;
	if (cartLevels.count) {
		uint32_t const last = cartLevels.head + cartLevels.count - 1;
		if (cartLevels.runs[last].level == level && cartLevels.runs[last].left == left && cartLevels.runs[last].right == right) {
			cartLevels.runs[last].cycles += (uint32_t) cycles;
			return;
		}
	}
	if (cartLevels.head + cartLevels.count == CART_RUNS) {
		memmove(cartLevels.runs, cartLevels.runs + cartLevels.head, cartLevels.count * sizeof(cartLevels.runs[0]));
		cartLevels.head = 0;
		if (cartLevels.count == CART_RUNS) {
			// Nothing has taken them for longer than a frame: the oldest goes
			cartLevels.first += cartLevels.runs[0].cycles;
			memmove(cartLevels.runs, cartLevels.runs + 1, (CART_RUNS - 1) * sizeof(cartLevels.runs[0]));
			cartLevels.count--;
		}
	}
	uint32_t const at = cartLevels.head + cartLevels.count++;
	cartLevels.runs[at].level = level;
	cartLevels.runs[at].cycles = (uint32_t) cycles;
	cartLevels.runs[at].left = left;
	cartLevels.runs[at].right = right;
}

int32_t cartLevelsSum(uint64_t first, uint64_t last, float sides[2]) {
	int32_t sum = 0;
	float left = 0, right = 0;
	while (cartLevels.count && cartLevels.first <= last) {
		uint32_t const h = cartLevels.head;
		// The cycles before first are passed over; those up to last are taken
		uint64_t take = cartLevels.runs[h].cycles;
		if (cartLevels.first < first) {
			uint64_t const skip = first - cartLevels.first;
			take = skip < take ? skip : take;
		} else {
			uint64_t const room = last - cartLevels.first + 1;
			take = room < take ? room : take;
			sum += cartLevels.runs[h].level * (int32_t) take;
			left += cartLevels.runs[h].left * (float) take;
			right += cartLevels.runs[h].right * (float) take;
		}
		cartLevels.first += take;
		cartLevels.runs[h].cycles -= (uint32_t) take;
		if (!cartLevels.runs[h].cycles) {
			cartLevels.head++;
			cartLevels.count--;
		}
	}
	if (!cartLevels.count) {
		cartLevels.head = 0;
	}
	sides[0] = left;
	sides[1] = right;
	return sum;
}

// The frontend's mix: each channel scaled before the console's mixing curves, per side
static int mixSide(const struct Mixer* m, int side, const int* levels, float cart) {
	const float (*g)[2] = m->gain;
	float pulse = levels[0] * g[MIX_PULSE1][side] + levels[1] * g[MIX_PULSE2][side];
	float tnd = 3 * levels[2] * g[MIX_TRIANGLE][side] + 2 * levels[3] * g[MIX_NOISE][side] + levels[4] * g[MIX_DMC][side];
	float value = (pulse > 0 ? 40000.0f * 95.52f / (8128.0f / pulse + 100.0f) : 0) +
		(tnd > 0 ? 40000.0f * 163.67f / (24329.0f / tnd + 100.0f) : 0) + cart * g[MIX_CART][side];
	return (int) lrintf(value);
}

static void channelLevels(const struct Apu* apu, int levels[5]) {
	for (int i = 0; i < 2; i++) {
		const struct Pulse* p = &apu->pulse[i];
		levels[i] = p->lengthCounter && !pulseMuted(p) && dutyTable[p->duty][p->dutyStep] ? (p->constant ? p->volume : p->envelopeDecay) : 0;
	}
	levels[2] = triangleTable[apu->triangle.step];
	levels[3] = apu->noise.lengthCounter && !(apu->noise.shift & 1) ? (apu->noise.constant ? apu->noise.volume : apu->noise.envelopeDecay) : 0;
	levels[4] = apu->dmc.output;
}

static int mix(struct NES* nes) {
	struct Apu* apu = &nes->apu;
	int pulse = 0;
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		if (p->lengthCounter && !pulseMuted(p) && dutyTable[p->duty][p->dutyStep]) {
			pulse += p->constant ? p->volume : p->envelopeDecay;
		}
	}
	int triangle = triangleTable[apu->triangle.step];
	int noise = 0;
	if (apu->noise.lengthCounter && !(apu->noise.shift & 1)) {
		noise = apu->noise.constant ? apu->noise.volume : apu->noise.envelopeDecay;
	}
	int value = pulseMix[pulse] + tndMix[3 * triangle + 2 * noise + apu->dmc.output];
	if (nes->board->audio) {
		value += nes->board->audio(nes);
	}
	return value;
}

__attribute__((noinline, cold)) static int mixStereo(struct NES* nes, int* right) {
	int levels[5];
	channelLevels(&nes->apu, levels);
	float cart[2];
	cartSides(nes, cart);
	*right = mixSide(&nes->mixer, 1, levels, cart[1]);
	return mixSide(&nes->mixer, 0, levels, cart[0]);
}

// A loaded state's first samples (apuSettleAudio): while hpPrev reads FILTER_SETTLE they're held here,
// unfiltered, until settleFilters() starts the filters on their mean. One hold does for the process:
// apuFlushAudio() settles what its flush held before it returns, so a VS. DualSystem's two boards
// never hold at once.
enum { FILTER_SETTLE = INT32_MIN, SETTLE_MAX = 4096 };
static struct {
	uint32_t count;
	int32_t levels[SETTLE_MAX][2];
} settle;

// The console's output filters (NESdev wiki, APU Mixer), as one-pole filters at the output rate: the
// NES's first-order high-pass at 90 Hz and low-pass at 14 kHz, or the Famicom's high-pass at 37 Hz
// alone (what its RF modulator does after that varies). They run in 1/256ths of a level, so a decay
// rounds down to nothing: no leftover offset where the sound sits still.
enum { FILTER_FRAC = 8, COEF_ONE = 1 << 16 };
static struct {
	int rate, console;
	int32_t hp, lp;
} coef;

static inline void filterCoefs(int rate, int console) {
	if (coef.rate != rate || coef.console != console) {
		double const pi = 3.14159265358979323846;
		bool const famicom = console == CONSOLE_SOUND_FAMICOM;
		coef.hp = (int32_t) lrint(exp(-2.0 * pi * (famicom ? 37.0 : 90.0) / rate) * COEF_ONE);
		coef.lp = famicom ? COEF_ONE : (int32_t) lrint((1.0 - exp(-2.0 * pi * 14000.0 / rate)) * COEF_ONE);
		coef.rate = rate;
		coef.console = console;
	}
}

// hpPrev is the last input level; hpOut and lpOut are in 1/256ths
static inline int16_t filter(int32_t* hpPrev, int32_t* hpOut, int32_t* lpOut, int32_t in) {
	int32_t const step = (in - *hpPrev) * (1 << FILTER_FRAC);
	*hpOut = (int32_t) (((int64_t) (*hpOut + step) * coef.hp) >> 16);
	*hpPrev = in;
	*lpOut += (int32_t) (((int64_t) (*hpOut - *lpOut) * coef.lp) >> 16);
	int32_t s = (*lpOut + (1 << (FILTER_FRAC - 1))) >> FILTER_FRAC;
	return (int16_t) (s > 32767 ? 32767 : s < -32768 ? -32768 : s);
}

static void settleSample(struct NES* nes, int32_t left, int32_t right, bool stereo);

static inline void emitSample(struct NES* nes, int32_t left, int32_t right, bool stereo) {
	if (nes->hpPrev == FILTER_SETTLE) {
		settleSample(nes, left, right, stereo);
	} else if (nes->audioCount + 2 <= nes->audioCapacity) {
		filterCoefs(nes->sampleRate, nes->consoleSound);
		int16_t l = filter(&nes->hpPrev, &nes->hpOut, &nes->lpOut, left);
		struct Mixer* m = &nes->mixer;
		nes->audioOut[nes->audioCount++] = l;
		nes->audioOut[nes->audioCount++] = stereo ? filter(&m->hpPrev, &m->hpOut, &m->lpOut, right) : l;
	}
}

static inline int clockRateOf(const struct NES* nes) {
	return nes->region == REGION_NTSC ? 1789773 : (nes->region == REGION_PAL ? 1662607 : 1773448);
}

// Samples for the APU cycles since the last flush: each is the average level over the cycles since
// the one before, ending on the cycle that crosses its time. The right side only with the
// frontend's mixer; otherwise it's the left.
static inline void flush(struct NES* nes, bool stereo) {
	uint64_t end = nes->apu.cycles;
	uint64_t cycle = nes->audioCycle;
	int32_t level = nes->audioLevel, right = nes->mixer.levelRight;
	int rate = clockRateOf(nes);
	uint32_t change = 0;
	while (cycle < end) {
		int64_t need = (rate - nes->audioPhase + nes->sampleRate - 1) / nes->sampleRate;
		if (need < 1) {
			need = 1;
		}
		uint64_t stop = cycle + need < end ? cycle + need : end;
		// Sum the level over cycles cycle+1 .. stop
		uint64_t at = cycle;
		while (change < nes->audioChangeCount && nes->audioChanges[change].cycle <= stop) {
			uint64_t c = nes->audioChanges[change].cycle;
			nes->audioAccum += level * (int32_t) (c - 1 - at);
			if (stereo) {
				nes->mixer.accumRight += right * (int32_t) (c - 1 - at);
				right = nes->audioChanges[change].right;
			}
			at = c - 1;
			level = nes->audioChanges[change].level;
			change++;
		}
		nes->audioAccum += level * (int32_t) (stop - at);
		if (stereo) {
			nes->mixer.accumRight += right * (int32_t) (stop - at);
		}
		// A board's sound kept apart from the mix (Board.audioSum), added in as the APU would have
		if (nes->board->audioSum) {
			float sides[2];
			int32_t sum = nes->board->audioSum(nes, cycle + 1, stop, sides);
			if (stereo) {
				nes->audioAccum += (int32_t) lrintf(sides[0] * nes->mixer.gain[MIX_CART][0]);
				nes->mixer.accumRight += (int32_t) lrintf(sides[1] * nes->mixer.gain[MIX_CART][1]);
			} else {
				nes->audioAccum += sum;
			}
		}
		nes->audioAccumCount += stop - cycle;
		nes->audioPhase += (int64_t) nes->sampleRate * (int64_t) (stop - cycle);
		cycle = stop;
		if (nes->audioPhase >= rate) {
			nes->audioPhase -= rate;
			emitSample(nes, nes->audioAccum / nes->audioAccumCount, stereo ? nes->mixer.accumRight / nes->audioAccumCount : 0, stereo);
			nes->audioAccum = 0;
			nes->mixer.accumRight = 0;
			nes->audioAccumCount = 0;
		}
	}
	nes->audioCycle = end;
	nes->audioLevel = level;
	nes->mixer.levelRight = stereo ? right : level;
	nes->audioChangeCount = 0;
}

// The filters as if the sound had sat at the mean of the levels held, then those samples through them.
// The first level alone is a point on the wave, not its middle: for a sound with no DC (a wavetable,
// FM) the output would step by up to the wave's height.
static void settleFilters(struct NES* nes, bool stereo) {
	uint32_t const n = settle.count;
	int64_t left = 0, right = 0;
	for (uint32_t i = 0; i < n; i++) {
		left += settle.levels[i][0];
		right += settle.levels[i][1];
	}
	nes->hpPrev = (int32_t) (left / n);
	nes->mixer.hpPrev = stereo ? (int32_t) (right / n) : nes->hpPrev;
	// The low-pass already where the first sample takes the high-pass
	nes->lpOut = (settle.levels[0][0] - nes->hpPrev) * (1 << FILTER_FRAC);
	nes->mixer.lpOut = stereo ? (settle.levels[0][1] - nes->mixer.hpPrev) * (1 << FILTER_FRAC) : nes->lpOut;
	settle.count = 0;
	for (uint32_t i = 0; i < n; i++) {
		emitSample(nes, settle.levels[i][0], settle.levels[i][1], stereo);
	}
}

// A sample while the filters wait: held, or once the hold is full, the filters settle and it follows
__attribute__((noinline, cold)) static void settleSample(struct NES* nes, int32_t left, int32_t right, bool stereo) {
	if (settle.count < SETTLE_MAX) {
		settle.levels[settle.count][0] = left;
		settle.levels[settle.count++][1] = right;
	} else {
		settleFilters(nes, stereo);
		emitSample(nes, left, right, stereo);
	}
}

void apuFlushAudio(struct NES* nes) {
	// The board's sound up to now, past the cycles flushed
	if (nes->board->audioSum) {
		nesBoardSync(nes);
	}
	if (nes->mixer.custom) {
		flush(nes, true);
	} else {
		flush(nes, false);
	}
	if (settle.count) {
		settleFilters(nes, nes->mixer.custom);
	}
}

// The sound output as a run that had been going would have it, for a state whose own this run didn't
// save (states leave it out, see state.c): the levels the state's APU is at, the sample phase where
// its cycles put it, and the filters settled on the first frame's sound, the cart's sound and all, so
// the first samples are the sound and not the filters' step from the run's level or from zero.
void apuSettleAudio(struct NES* nes) {
	int right = 0;
	int32_t const level = nes->apu.stereo ? mixStereo(nes, &right) : mix(nes);
	nes->apu.lastMix = nes->audioLevel = level;
	nes->mixer.lastRight = nes->mixer.levelRight = nes->apu.stereo ? right : level;
	nes->audioAccum = nes->mixer.accumRight = nes->audioAccumCount = 0;
	nes->audioPhase = (int64_t) ((uint64_t) nes->sampleRate * nes->audioCycle % (uint64_t) clockRateOf(nes));
	nes->hpPrev = nes->mixer.hpPrev = FILTER_SETTLE;
	nes->hpOut = nes->lpOut = nes->mixer.hpOut = nes->mixer.lpOut = 0;
	settle.count = 0;
}

static inline void levelChange(struct NES* nes, int32_t level, int32_t right) {
	if (nes->audioChangeCount == sizeof(nes->audioChanges) / sizeof(nes->audioChanges[0])) {
		// Full: flush the cycles before this one
		nes->apu.cycles--;
		apuFlushAudio(nes);
		nes->apu.cycles++;
	}
	nes->audioChanges[nes->audioChangeCount].cycle = nes->apu.cycles;
	nes->audioChanges[nes->audioChangeCount].level = level;
	nes->audioChanges[nes->audioChangeCount].right = right;
	nes->audioChangeCount++;
}

// The end of an APU cycle: the mix's level from this cycle on, if it can have changed
static inline void takeMix(struct NES* nes) {
	struct Apu* apu = &nes->apu;
	if (apu->mixDirty || nes->board->audio) {
		apu->mixDirty = false;
		if (!apu->stereo) {
			int32_t level = mix(nes);
			if (level != apu->lastMix) {
				apu->lastMix = level;
				levelChange(nes, level, level);
			}
		} else {
			int right;
			int32_t level = mixStereo(nes, &right);
			if (level != apu->lastMix || right != nes->mixer.lastRight) {
				apu->lastMix = level;
				nes->mixer.lastRight = right;
				levelChange(nes, level, right);
			}
		}
	}
}

// Channels whose timers can wrap without the mix changing
static inline bool pulseSilent(const struct Pulse* p) {
	return !p->lengthCounter || pulseMuted(p) || !(p->constant ? p->volume : p->envelopeDecay);
}

static inline bool noiseSilent(const struct Noise* n) {
	return !n->lengthCounter || !(n->constant ? n->volume : n->envelopeDecay);
}

static inline bool triangleFrozen(const struct Apu* apu) {
	const struct Triangle* t = &apu->triangle;
	return !t->lengthCounter || !t->linearCounter || t->timerPeriod < 2;
}

// A timer counting n clocks: how many times it reloads on the way
static inline int timerAdvance(uint16_t* timer, uint16_t period, int n) {
	if (n <= *timer) {
		*timer -= n;
		return 0;
	}
	int rest = n - *timer - 1;
	*timer = period - rest % (period + 1);
	return 1 + rest / (period + 1);
}

// What a write to $4000-$400F sets in the pulses, the triangle and the noise at once: all but the length
// counters' part of it (lengthHalt, the triangle's control, and the loads)
static void writeChannel(struct NES* nes, uint16_t address, uint8_t value) {
	struct Apu* apu = &nes->apu;
	apu->mixDirty = true;
	switch (address) {
	case 0x4000:
	case 0x4004: {
		struct Pulse* p = &apu->pulse[(address >> 2) & 1];
		p->duty = value >> 6;
		p->constant = value & 0x10;
		p->volume = value & 15;
		break;
	}
	case 0x4001:
	case 0x4005: {
		struct Pulse* p = &apu->pulse[(address >> 2) & 1];
		p->sweepEnabled = value & 0x80;
		p->sweepPeriod = (value >> 4) & 7;
		p->sweepNegate = value & 8;
		p->sweepShift = value & 7;
		p->sweepReload = true;
		break;
	}
	case 0x4002:
	case 0x4006: {
		struct Pulse* p = &apu->pulse[(address >> 2) & 1];
		p->timerPeriod = (p->timerPeriod & 0x700) | value;
		break;
	}
	case 0x4003:
	case 0x4007: {
		struct Pulse* p = &apu->pulse[(address >> 2) & 1];
		p->timerPeriod = (p->timerPeriod & 0xFF) | ((value & 7) << 8);
		p->dutyStep = 0;
		p->envelopeStart = true;
		break;
	}
	case 0x4008:
		apu->triangle.linearReload = value & 0x7F;
		break;
	case 0x400A:
		apu->triangle.timerPeriod = (apu->triangle.timerPeriod & 0x700) | value;
		break;
	case 0x400B:
		apu->triangle.timerPeriod = (apu->triangle.timerPeriod & 0xFF) | ((value & 7) << 8);
		apu->triangle.linearReloadFlag = true;
		break;
	case 0x400C:
		apu->noise.constant = value & 0x10;
		apu->noise.volume = value & 15;
		break;
	case 0x400E:
		apu->noise.mode = value & 0x80;
		apu->noise.timerPeriod = (nes->region == REGION_NTSC ? noiseNtsc : noisePal)[value & 15] / 2 - 1;
		break;
	case 0x400F:
		apu->noise.envelopeStart = true;
		break;
	}
}

// The DMC's periods in CPU cycles
static const uint16_t dmcNtsc[16] = { 428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54 };
static const uint16_t dmcPal[16] = { 398, 354, 316, 298, 276, 236, 210, 198, 176, 148, 132, 118, 98, 78, 66, 50 };

// Where the frame counter's sequence has its steps, in pairs of CPU cycles (NESdev Wiki, APU Frame
// Counter). The fourth is the 4-step sequence's last, the fifth the 5-step one's.
static const uint16_t frameSteps[2][5] = {
	{ 3728, 7456, 11185, 14914, 18640 },
	{ 4156, 8313, 12469, 16626, 20782 },
};

// An IRQ flag set at a cycle's start: the CPU sees it on its line at that cycle's end
static void raiseIrq(struct Apu* apu, int source) {
	if (source == IRQ_DMC || apu->frame.written) {
		apu->irqDue |= source;
	}
}

static void lowerIrq(struct NES* nes, int source) {
	nes->apu.irqDue &= ~source;
	nesSetIrq(nes, source, false);
}

// A half frame for one length counter. A write in the get just before comes after the counter was
// looked at: the old halt bit counts, and a load is lost unless the counter was at 0 (blargg's
// len_halt_timing and len_reload_timing).
static void clockLength(struct Apu* apu, int channel, uint8_t* counter, bool halt) {
	uint8_t seen = *counter;
	if (apu->lengthChannel == channel + 1) {
		seen = apu->lengthBefore;
		halt = apu->haltBefore;
	}
	if (seen) {
		*counter = halt ? seen : seen - 1;
	}
}

static void halfFrame(struct Apu* apu) {
	sweeps(apu);
	clockLength(apu, 0, &apu->pulse[0].lengthCounter, apu->pulse[0].lengthHalt);
	clockLength(apu, 1, &apu->pulse[1].lengthCounter, apu->pulse[1].lengthHalt);
	clockLength(apu, 2, &apu->triangle.lengthCounter, apu->triangle.control);
	clockLength(apu, 3, &apu->noise.lengthCounter, apu->noise.lengthHalt);
}

static void clockFrameCounter(struct NES* nes, bool put) {
	struct Apu* apu = &nes->apu;
	struct FrameCounter* f = &apu->frame;
	const uint16_t* steps = frameSteps[nes->region != REGION_NTSC];
	int32_t const last = 2 * steps[3];
	// The flag's set input is on for the last step's two cycles, and still as the sequence starts over
	bool const setting = f->clock == last - 1 || f->clock == last || f->clock == last + 1;
	f->clock++;
	if (!put && f->clock == 2 * (steps[f->fiveStepSeen ? 4 : 3] + 1)) {
		f->clock = 0;
	}
	if (setting && !f->fiveStep && !f->inhibit) {
		f->flag = true;
		raiseIrq(apu, IRQ_FRAME);
	}
	bool quarter = false, half = false;
	if (put) {
		int32_t const step = f->clock >> 1;
		half = step == steps[1] || step == (f->fiveStepSeen ? steps[4] : steps[3]);
		quarter = half || step == steps[0] || step == steps[2];
	} else {
		f->fiveStepSeen = f->fiveStep;
		// $4015 is shown the set input itself, which the inhibit bit doesn't hold back
		f->flagSeen = f->flag || (f->clock == last && !f->fiveStep);
	}
	if (f->restart && --f->restart == 0) {
		quarter |= f->fiveStep;
		half |= f->fiveStep;
		f->clock = -1;
	}
	if (quarter) {
		quarterFrame(apu);
	}
	if (half) {
		halfFrame(apu);
	}
}

static void loadSample(struct Dmc* d) {
	d->address = 0xC000 | d->startRegister << 6;
	d->bytesLeft = d->lengthRegister * 16 + 1;
}

// The cycle after a sample byte's DMA: the byte is counted, and after the last the sample starts over or ends
static void countSampleByte(struct Apu* apu) {
	struct Dmc* d = &apu->dmc;
	d->fetched = false;
	if (d->bytesLeft > 1) {
		d->bytesLeft--;
		d->address = (d->address + 1) | 0x8000;
		return;
	}
	loadSample(d);
	if (!d->loop) {
		d->active = false;
		if (d->irqEnabled) {
			d->irqFlag = true;
			raiseIrq(apu, IRQ_DMC);
		}
	}
}

// One step up or down by the shifter's next bit, if it leaves the level within 0-127
static void stepLevel(struct Apu* apu) {
	struct Dmc* d = &apu->dmc;
	uint8_t const from = d->levelWritten ? d->levelBefore : d->output;
	uint8_t to = from;
	if (d->shifter & 1) {
		to = from <= 125 ? from + 2 : from;
	} else {
		to = from >= 2 ? from - 2 : from;
	}
	if (to != from) {
		// The counter is bits 1-6: a $4011 write just before is lost there, but not in bit 0
		d->output = d->levelWritten ? (to & 0x7E) | (d->output & 1) : to;
		apu->mixDirty = true;
	}
}

static int dmcTimerPeriod(const struct NES* nes) {
	return (nes->region == REGION_NTSC ? dmcNtsc : dmcPal)[nes->apu.dmc.rate] / 2 - 1;
}

int nesDmcPeriod(const struct NES* nes) {
	return 2 * (dmcTimerPeriod(nes) + 1);
}

static void dmcOutputClock(struct Apu* apu) {
	struct Dmc* d = &apu->dmc;
	if (!d->silent) {
		stepLevel(apu);
	}
	d->bitCount = (d->bitCount + 1) & 7;
	if (d->bitCount) {
		d->shifter >>= 1;
	} else {
		// Every 8 clocks, a byte if there's one. One the DMA read in the cycle before is in time (an
		// RP2A03G of 1990 or later)
		d->silent = !d->full;
		if (d->full) {
			d->shifter = d->buffer;
			d->full = false;
		}
	}
}

static void clockDmcTimer(struct NES* nes) {
	struct Dmc* d = &nes->apu.dmc;
	if (d->timer) {
		d->timer--;
	} else {
		d->timer = dmcTimerPeriod(nes);
		dmcOutputClock(&nes->apu);
	}
}

// The controllers' and other devices' state taken while the strobe is high
static void loadPorts(struct NES* nes) {
	for (int i = 0; i < 2; i++) {
		nes->apu.port[i].report = inputReport(nes, i);
		nes->apu.port[i].shiftOwed = false;
	}
	inputLatch(nes);
}

void apuCycle(struct NES* nes) {
	struct Apu* apu = &nes->apu;
	struct Dmc* d = &apu->dmc;
	// The cycle the CPU has just made its access in ends
	if (apu->irqDue) {
		nesSetIrq(nes, apu->irqDue, true);
		apu->irqDue = 0;
	}
	// The next one's first half
	apu->cycles++;
	bool const put = !(apu->cycles & 1);
	if (d->fetched) {
		countSampleByte(apu);
	}
	if (put) {
		if (d->startDue) {
			d->startDue = false;
			loadSample(d);
		}
		clockDmcTimer(nes);
		clockPulsesAndNoise(apu);
		if (apu->strobe != apu->strobeWritten) {
			apu->strobe = apu->strobeWritten;
			loadPorts(nes);
		}
	} else {
		d->reading = d->activeSeen;
		d->startDue = d->active && !d->activeSeen;
		d->activeSeen = d->active;
		if (apu->enablesWritten) {
			apu->enablesWritten = false;
			for (int i = 0; i < 4; i++) {
				apu->lengthClears |= !channelEnabled(apu, i) << i;
			}
		}
	}
	clockTriangle(apu);
	clockFrameCounter(nes, put);
	if (put && apu->lengthClears) {
		for (int i = 0; i < 4; i++) {
			if (apu->lengthClears & (1 << i)) {
				*lengthCounter(apu, i) = 0;
			}
		}
		apu->lengthClears = 0;
		apu->mixDirty = true;
	}
	apu->lengthChannel = 0;
	d->levelWritten = false;
	takeMix(nes);
}

// Cycles from here in which the frame counter does nothing but count, once no write to it waits
static int frameCounterFree(const struct NES* nes) {
	const struct FrameCounter* f = &nes->apu.frame;
	const uint16_t* steps = frameSteps[nes->region != REGION_NTSC];
	for (int i = 0; i < 3; i++) {
		if (f->clock <= 2 * steps[i]) {
			return 2 * steps[i] - f->clock;
		}
	}
	// The 5-step sequence's last step comes in a put, the 4-step one's flag in the get before
	int const last = f->fiveStep ? 2 * steps[4] : 2 * steps[3] - 1;
	return f->clock < last ? last - f->clock : 0;
}

// Nothing a write, a DMA or a step of the frame counter has left for the coming cycles to do: only the
// timers and the frame counter's own count go on
static bool apuSettled(const struct Apu* apu) {
	const struct Dmc* d = &apu->dmc;
	const struct FrameCounter* f = &apu->frame;
	return !(apu->mixDirty | apu->irqDue | apu->lengthChannel | apu->enablesWritten | apu->lengthClears |
		(apu->strobe ^ apu->strobeWritten) | d->fetched | d->startDue | d->levelWritten | (d->active ^ d->activeSeen) |
		(d->activeSeen ^ d->reading) | f->restart | (f->fiveStep ^ f->fiveStepSeen) | (f->flag ^ f->flagSeen));
}

// How many shifts of the noise's register until its bit 0, the output, changes; 8 if none of the next 8
// does it. Those bits are in the register already.
static inline int noiseRun(uint16_t shift) {
	return __builtin_ctz((shift ^ (0 - (shift & 1u))) | 1 << 8);
}

// Up to 8 shifts at once: each new bit's two sources are in the register from the start
static inline uint16_t noiseShifted(const struct Noise* n, int count) {
	unsigned const in = n->shift ^ (n->shift >> (n->mode ? 6 : 1));
	return n->shift >> count | (in & ((1u << count) - 1)) << (15 - count);
}

// Steps of a pulse until its duty cycle's level changes
static inline int dutyRun(const struct Pulse* p) {
	const uint8_t* duty = dutyTable[p->duty];
	int m = 1;
	while (m < 8 && duty[(p->dutyStep - m) & 7] == duty[p->dutyStep]) {
		m++;
	}
	return m;
}

// The timers through n APU cycles in which nothing else happens (apuSettled(), frameCounterFree()), from one
// change of a level to the next. Cycles are counted from 1 here, and each timer's value is as of the
// cycle in its "at"; "next" is where its unit changes the mix next.
static void runTimers(struct NES* nes, int n) {
	enum { NEVER = INT32_MAX };
	struct Apu* apu = &nes->apu;
	struct Triangle* t = &apu->triangle;
	struct Noise* noise = &apu->noise;
	struct Dmc* d = &apu->dmc;
	uint64_t const start = apu->cycles;
	// The last put, this cycle or the one before: all timers but the triangle's count in puts
	int const lastPut = start & 1 ? -1 : 0;
	int pulseAt[2], pulseNext[2], pulseRun[2] = { 0, 0 }, pulseVolume[2], pulseLevel[2];
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		pulseAt[i] = lastPut;
		pulseNext[i] = NEVER;
		pulseVolume[i] = pulseLevel[i] = 0;
		if (!pulseSilent(p)) {
			pulseVolume[i] = p->constant ? p->volume : p->envelopeDecay;
			pulseLevel[i] = dutyTable[p->duty][p->dutyStep] ? pulseVolume[i] : 0;
			pulseRun[i] = dutyRun(p);
			pulseNext[i] = lastPut + 2 * (p->timer + 1 + (pulseRun[i] - 1) * (p->timerPeriod + 1));
		}
	}
	bool const noiseOff = noiseSilent(noise);
	int const noiseVolume = noiseOff ? 0 : noise->constant ? noise->volume : noise->envelopeDecay;
	int const noisePeriod = noise->timerPeriod + 1;
	int noiseAt = lastPut, noiseSteps = noiseRun(noise->shift);
	int noiseNext = noiseOff ? NEVER : lastPut + 2 * (noise->timer + 1 + (noiseSteps - 1) * noisePeriod);
	int triangleAt = 0;
	int triangleNext = triangleFrozen(apu) ? NEVER : t->timer + 1;
	int const dmcPeriod = dmcTimerPeriod(nes);
	int dmcAt = lastPut;
	int dmcNext = d->silent && !d->full ? NEVER : lastPut + 2 * (d->timer + 1);
	for (;;) {
		int now = pulseNext[0] < pulseNext[1] ? pulseNext[0] : pulseNext[1];
		now = noiseNext < now ? noiseNext : now;
		now = triangleNext < now ? triangleNext : now;
		now = dmcNext < now ? dmcNext : now;
		if (now > n) {
			break;
		}
		for (int i = 0; i < 2; i++) {
			if (pulseNext[i] == now) {
				struct Pulse* p = &apu->pulse[i];
				p->dutyStep = (p->dutyStep - pulseRun[i]) & 7;
				p->timer = p->timerPeriod;
				pulseAt[i] = now;
				pulseLevel[i] = pulseVolume[i] - pulseLevel[i];
				pulseRun[i] = dutyRun(p);
				pulseNext[i] = now + 2 * pulseRun[i] * (p->timerPeriod + 1);
			}
		}
		if (noiseNext == now) {
			noise->shift = noiseShifted(noise, noiseSteps);
			noise->timer = noise->timerPeriod;
			noiseAt = now;
			noiseSteps = noiseRun(noise->shift);
			noiseNext = now + 2 * noiseSteps * noisePeriod;
		}
		if (triangleNext == now) {
			t->step = (t->step + 1) & 31;
			t->timer = t->timerPeriod;
			triangleAt = now;
			triangleNext = now + t->timerPeriod + 1;
		}
		if (dmcNext == now) {
			dmcOutputClock(apu);
			d->timer = dmcPeriod;
			dmcAt = now;
			dmcNext = d->silent && !d->full ? NEVER : now + 2 * (dmcPeriod + 1);
		}
		// takeMix(), from the levels at hand
		apu->mixDirty = false;
		nes->apuPending -= (int) (start + (uint64_t) now - apu->cycles);
		apu->cycles = start + (uint64_t) now;
		if (__builtin_expect(apu->stereo, 0)) {
			apu->mixDirty = true;
			takeMix(nes);
			continue;
		}
		int const level = pulseMix[pulseLevel[0] + pulseLevel[1]] +
			tndMix[3 * triangleTable[t->step] + (noise->shift & 1 ? 0 : 2 * noiseVolume) + d->output];
		if (level != apu->lastMix) {
			apu->lastMix = level;
			levelChange(nes, level, level);
		}
	}
	nes->apuPending -= (int) (start + (uint64_t) n - apu->cycles);
	apu->cycles = start + (uint64_t) n;
	apu->frame.clock += n;
	// What's left of each timer's way, with reloads that changed nothing to hear
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		p->dutyStep = (p->dutyStep - timerAdvance(&p->timer, p->timerPeriod, (n - pulseAt[i]) / 2)) & 7;
	}
	for (int shifts = timerAdvance(&noise->timer, noise->timerPeriod, (n - noiseAt) / 2); shifts > 0; shifts -= 8) {
		noise->shift = noiseShifted(noise, shifts < 8 ? shifts : 8);
	}
	timerAdvance(&t->timer, t->timerPeriod, n - triangleAt);
	int const clocks = timerAdvance(&d->timer, dmcPeriod, (n - dmcAt) / 2);
	if (clocks) {
		// Nothing to play: the bits go round and the shifter runs empty, but for the clock that would load it
		int const shifts = clocks - (d->bitCount + clocks) / 8;
		d->shifter = shifts < 8 ? d->shifter >> shifts : 0;
		d->bitCount = (d->bitCount + clocks) & 7;
	}
}

void apuRun(struct NES* nes, int cycles) {
	struct Apu* apu = &nes->apu;
	// A board that sounds by itself is mixed in on every cycle
	bool const mixAlways = nes->board->audio != NULL;
	while (cycles > 0) {
		int free = 0;
		if (cycles > 3 && !mixAlways && apuSettled(apu)) {
			free = frameCounterFree(nes);
			free = free < cycles ? free : cycles;
		}
		if (free > 3) {
			runTimers(nes, free);
			cycles -= free;
		} else {
			nes->apuPending--;
			apuCycle(nes);
			cycles--;
		}
	}
}

// What the CPU could tell: its IRQ line, and a DMA that waits for its next read
int apuQuietCycles(struct NES* nes) {
	const struct Apu* apu = &nes->apu;
	const struct Dmc* d = &apu->dmc;
	const struct FrameCounter* f = &apu->frame;
	// While the DMC's reader is being switched, a byte is counted or the ports' strobe moves, cycle by cycle
	if (nes->board->audio || (nes->dma.spriteAsked | apu->irqDue | d->fetched | d->startDue | (d->active ^ d->activeSeen) |
		(d->activeSeen ^ d->reading) | (apu->strobe ^ apu->strobeWritten))) {
		return 0;
	}
	int quiet = 1 << 16;
	if (!f->fiveStep && !f->inhibit && f->written && !(nes->cpu.irqLine & IRQ_FRAME)) {
		// The flag goes up with the last step's get, and is on the line a cycle later
		int const last = 2 * frameSteps[nes->region != REGION_NTSC][3];
		quiet = f->clock < last ? last - f->clock : 0;
	}
	if (d->reading) {
		// The buffer is free again, and the reader wants a byte, once the shifter has gone through its eight bits
		int take = 0;
		if (d->full) {
			take = 2 * (d->timer + (7 - d->bitCount) * (dmcTimerPeriod(nes) + 1)) + !(apu->cycles & 1);
		}
		quiet = take < quiet ? take : quiet;
	}
	return quiet;
}

// $4015. The status goes to the reader on the chip's internal bus alone; bit 5 is what that bus held.
static uint8_t readStatus(struct NES* nes) {
	struct Apu* apu = &nes->apu;
	uint8_t value = nes->cpu.internalBus & 0x20;
	for (int i = 0; i < 4; i++) {
		value |= (*lengthCounter(apu, i) != 0) << i;
	}
	value |= apu->dmc.active << 4 | apu->frame.flagSeen << 6 | apu->dmc.irqFlag << 7;
	apu->frame.flag = false;
	lowerIrq(nes, IRQ_FRAME);
	return value;
}

// $4016 and $4017. The console clocks a controller when the port's select line goes back up, so reads in
// cycles in a row see one bit and shift once (NESdev Wiki, DMA: the NES-001).
static uint8_t readPort(struct NES* nes, int index) {
	struct Apu* apu = &nes->apu;
	struct Port* port = &apu->port[index];
	uint64_t const cycle = nes->cpu.cycles;
	bool const sameRun = port->shiftOwed && cycle - port->readCycle <= 1;
	port->readCycle = cycle;
	if (sameRun) {
		return port->bits;
	}
	if (apu->strobe) {
		loadPorts(nes);
	} else if (port->shiftOwed) {
		port->report = port->report << 1 | !nes->input.padsEndLow;
	}
	uint8_t const device = nes->input.device[index];
	bool const serial = device == DEVICE_PAD || (device == DEVICE_ZAPPER && nes->cart.vs);
	port->bits = (serial ? port->report >> 31 : 0) | inputBits(nes, index);
	port->shiftOwed = true;
	return port->bits;
}

uint8_t apuBusRead(struct NES* nes, uint8_t value, uint16_t address, bool driven) {
	struct Cpu* cpu = &nes->cpu;
	// The chip looks for its registers' page in the 6502's own address, and for which register in the
	// low bits on the bus, so a DMA can read one while the CPU is halted at another (NESdev Wiki, DMA)
	int const reg = address & 0x1F;
	if (__builtin_expect((cpu->addressBus & 0xFFE0) != 0x4000 || reg < 0x15 || reg > 0x17, 1)) {
		cpu->openBus = cpu->internalBus = value;
		return value;
	}
	nesApuSync(nes);
	if (reg == 0x15) {
		cpu->openBus = value;
		cpu->internalBus = value = readStatus(nes);
	} else {
		uint8_t const bits = readPort(nes, reg - 0x16);
		if (nes->cart.vs) {
			value = bits;
		} else {
			// Over what memory puts there too, if a DMA reads both
			value = (value & 0xE0) | bits;
		}
		cpu->openBus = cpu->internalBus = value;
	}
	nes->apuQuiet = apuQuietCycles(nes);
	return value;
}

// The length counters' part of a write: what they and their halt bits were is kept for a half frame that
// has looked at them already
static void writeLength(struct Apu* apu, int channel, bool* halt, bool load, uint8_t value) {
	uint8_t* counter = lengthCounter(apu, channel);
	if (apu->cycles & 1) {
		apu->lengthChannel = channel + 1;
		apu->lengthBefore = *counter;
		apu->haltBefore = *halt;
	}
	if (!load) {
		*halt = value & (channel == 2 ? 0x80 : 0x20);
	} else if (channelEnabled(apu, channel)) {
		*counter = lengthTable[value >> 3];
	}
}

void apuWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct Apu* apu = &nes->apu;
	struct Dmc* d = &apu->dmc;
	bool const get = apu->cycles & 1;
	if (address < 0x4010) {
		writeChannel(nes, address, value);
	}
	switch (address) {
	case 0x4000:
	case 0x4004:
	case 0x4003:
	case 0x4007: {
		int const i = (address >> 2) & 1;
		writeLength(apu, i, &apu->pulse[i].lengthHalt, address & 3, value);
		break;
	}
	case 0x4008:
	case 0x400B:
		writeLength(apu, 2, &apu->triangle.control, address & 3, value);
		break;
	case 0x400C:
	case 0x400F:
		writeLength(apu, 3, &apu->noise.lengthHalt, address & 3, value);
		break;
	case 0x4010:
		d->irqEnabled = value & 0x80;
		d->loop = value & 0x40;
		d->rate = value & 15;
		if (!d->irqEnabled) {
			d->irqFlag = false;
			lowerIrq(nes, IRQ_DMC);
		}
		break;
	case 0x4011:
		d->levelBefore = d->output;
		d->levelWritten = get;
		d->output = value & 0x7F;
		apu->mixDirty = true;
		break;
	case 0x4012:
		d->startRegister = value;
		break;
	case 0x4013:
		d->lengthRegister = value;
		break;
	case 0x4014:
		nes->dma.spriteAsked = true;
		nes->dma.spritePage = value;
		break;
	case 0x4015:
		apu->pulse[0].enabled = value & 1;
		apu->pulse[1].enabled = value & 2;
		apu->triangle.enabled = value & 4;
		apu->noise.enabled = value & 8;
		apu->enablesWritten = true;
		d->active = value & 0x10;
		d->irqFlag = false;
		lowerIrq(nes, IRQ_DMC);
		break;
	case 0x4016:
		apu->strobeWritten = value & 1;
		inputWrite(nes, value);
		break;
	case 0x4017:
		apu->frame.fiveStep = value & 0x80;
		apu->frame.inhibit = value & 0x40;
		if (!apu->frame.written) {
			apu->frame.written = true;
			if (apu->frame.flag && !apu->frame.inhibit) {
				// The flag has been up without its IRQ, and stays: the line follows it from here on
				raiseIrq(apu, IRQ_FRAME);
			}
		}
		// The sequence restarts at the second put from here
		apu->frame.restart = get ? 3 : 2;
		if (apu->frame.inhibit) {
			apu->frame.flag = false;
			lowerIrq(nes, IRQ_FRAME);
		}
		break;
	}
}

// Power-on or a reset: the sample stops and the units restart. What $4010, $4012 and $4013 hold stays over
// a reset, and so does the level's bit 0.
static void resetDmc(struct Dmc* d, bool hard) {
	struct Dmc const old = *d;
	memset(d, 0, sizeof(*d));
	if (!hard) {
		d->irqEnabled = old.irqEnabled;
		d->loop = old.loop;
		d->rate = old.rate;
		d->startRegister = old.startRegister;
		d->lengthRegister = old.lengthRegister;
		d->output = old.output & 1;
	}
	d->address = 0x8000;
	d->silent = true;
	// The timer's shift register starts from 0, which takes it 512 puts to come round
	d->timer = 511;
}

// The sequence starts over as if the mode kept from before had been written to $4017 about ten cycles before
// the program's first instruction (blargg's 4017_timing), so that it begins on the first get
static void resetFrameCounter(struct Apu* apu, bool hard) {
	struct FrameCounter* f = &apu->frame;
	if (hard) {
		f->fiveStep = f->inhibit = f->written = false;
	}
	f->clock = !hard && (apu->cycles & 1) ? 0 : -1;
	f->restart = 0;
	f->fiveStepSeen = f->fiveStep;
	f->flag = f->flagSeen = false;
}

// What the reset line clears in the channels (Quietust's trace of it through the 2A03, NESdev Wiki,
// Talk:CPU power up state): their enables and everything that counts. What the program wrote stays, so
// the triangle's length counter is still halted if it was (blargg's len_ctrs_enabled).
static void resetChannels(struct Apu* apu) {
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		p->enabled = false;
		p->lengthCounter = 0;
		p->timer = 0;
		p->dutyStep = 0;
		p->sweepCounter = 0;
		p->sweepReload = false;
		p->envelopeStart = false;
		p->envelopeDivider = p->envelopeDecay = 0;
	}
	struct Triangle* t = &apu->triangle;
	t->enabled = false;
	t->lengthCounter = 0;
	t->linearCounter = 0;
	t->linearReloadFlag = false;
	t->timer = 0;
	t->step = 0;
	struct Noise* n = &apu->noise;
	n->enabled = false;
	n->lengthCounter = 0;
	n->timer = 0;
	n->envelopeStart = false;
	n->envelopeDivider = n->envelopeDecay = 0;
}

void apuReset(struct NES* nes, bool hard) {
	struct Apu* apu = &nes->apu;
	buildMixer();
	if (hard) {
		memset(&apu->pulse, 0, sizeof(apu->pulse));
		memset(&apu->triangle, 0, sizeof(apu->triangle));
		memset(&apu->noise, 0, sizeof(apu->noise));
		apu->pulse[1].second = true;
		apu->noise.shift = 1;
	} else {
		resetChannels(apu);
	}
	apu->noise.timerPeriod = noiseNtsc[0] / 2 - 1;
	apu->mixDirty = true;
	resetDmc(&apu->dmc, hard);
	resetFrameCounter(apu, hard);
	memset(apu->port, 0, sizeof(apu->port));
	apu->strobeWritten = apu->strobe = false;
	apu->irqDue = 0;
	apu->lengthChannel = apu->lengthBefore = 0;
	apu->haltBefore = false;
	apu->enablesWritten = false;
	apu->lengthClears = 0;
	nes->apuQuiet = 0;
	nesSetIrq(nes, IRQ_FRAME | IRQ_DMC, false);
}

void apuChecked(struct NES* nes) {
	struct Apu* apu = &nes->apu;
	for (int i = 0; i < 2; i++) {
		struct Pulse* p = &apu->pulse[i];
		p->duty &= 3;
		p->dutyStep &= 7;
		p->volume &= 15;
		p->envelopeDivider &= 15;
		p->envelopeDecay &= 15;
		p->sweepPeriod &= 7;
		p->sweepShift &= 7;
		p->sweepCounter &= 7;
		p->timerPeriod &= 0x7FF;
		p->timer &= 0x7FF;
	}
	struct Triangle* t = &apu->triangle;
	t->linearReload &= 127;
	t->linearCounter &= 127;
	t->timerPeriod &= 0x7FF;
	t->timer &= 0x7FF;
	t->step &= 31;
	struct Noise* n = &apu->noise;
	n->volume &= 15;
	n->envelopeDivider &= 15;
	n->envelopeDecay &= 15;
	n->timerPeriod &= 0x7FF;
	n->timer &= 0x7FF;
	n->shift &= 0x7FFF;
	struct Dmc* d = &apu->dmc;
	d->output &= 127;
	d->levelBefore &= 127;
	d->rate &= 15;
	d->address |= 0x8000;
	d->bytesLeft = d->bytesLeft <= 4081 ? d->bytesLeft : 4081;
	d->bitCount &= 7;
	d->timer &= 511;
	apu->irqDue &= IRQ_FRAME | IRQ_DMC;
	apu->lengthChannel = apu->lengthChannel <= 4 ? apu->lengthChannel : 0;
	apu->lengthClears &= 15;
	// The frame counter waits for its sequence's end, which it would never meet from past it or on the
	// wrong half of the APU's clock. A restart falls in a put, and the clock is odd there.
	struct FrameCounter* f = &apu->frame;
	f->restart &= 3;
	if (f->restart) {
		f->restart ^= (apu->cycles + f->restart) & 1;
	}
	if (!f->restart) {
		f->fiveStepSeen = f->fiveStep;
	}
	int32_t const length = 2 * (frameSteps[nes->region != REGION_NTSC][f->restart || f->fiveStep ? 4 : 3] + 1);
	if (f->clock < -1 || f->clock >= length || !((f->clock ^ apu->cycles) & 1)) {
		f->clock = apu->cycles & 1 ? 0 : -1;
	}
}
