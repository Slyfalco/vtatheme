/* Music for effects (step 4): the theme's BGM as SceShell plays it, analysed on the Vita.
 *
 * SceShell decodes the theme music itself and plays it on a SceAudio BGM port (open type 1,
 * 2048 samples a buffer, 48 kHz stereo: probe v07a). Its SceAudio imports are hooked: the audio
 * thread only copies each buffer (mono) into a ring and notes when it went out. ~60 times a
 * second a music thread (cores 1-2; 0.12a measured ~0.65 ms a pass, too much for SceShell's
 * thread) takes the 1024 samples playing right now, runs an FFT and
 * gives 16 bars (40 Hz - 16 kHz, log spaced), level / bass / mid / treble and a beat pulse, all
 * 0..1 and smoothed like a visualizer (fast rise, steady fall). Gain follows the song's own peak
 * (quiet songs still move). Nothing is precomputed by the app; the song clock (samples played
 * since the port opened) is kept for timelines later.
 */
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/audioout.h>
#include <taihen.h>

#include "vta.h"
#include "vmath.h"

#define LIB_SCEAUDIO       0x438BB957
#define NID_OUT_OUTPUT     0x02DB3F5F
#define NID_OUT_OPEN       0x5BC341E4
#define NID_OUT_RELEASE    0x69E2E6B5
#define NID_OUT_SET_CONFIG 0xB8BA0D07

#define RING   8192 /* mono samples (~0.17 s at 48 kHz; 4 BGM buffers of 2048) */
#define FFT_N  1024
#define FFT_LOG 10

/* ---------------------------------------------------------------- audio thread side */

static short ring[RING];
static volatile unsigned ring_total;   /* samples written since boot */
static volatile unsigned submit_us;    /* when the last buffer went out */
static volatile unsigned seq;          /* odd while the two above change */
static volatile int bgm_port = -1, bgm_len = 2048, bgm_freq = 48000, bgm_mode = 1;
static volatile unsigned open_total;   /* ring_total when the port opened (song clock 0) */
static volatile int opens, releases, guessed;

static tai_hook_ref_t out_ref, open_ref, release_ref, config_ref;
static SceUID hooks[4] = {-1, -1, -1, -1};

static int open_patched(int type, int len, int freq, int mode) {
	int r = TAI_CONTINUE(int, open_ref, type, len, freq, mode);
	if (r >= 0 && type == SCE_AUDIO_OUT_PORT_TYPE_BGM) {
		bgm_len = len > 0 ? len : 2048;
		bgm_freq = freq > 0 ? freq : 48000;
		bgm_mode = mode;
		open_total = ring_total;
		bgm_port = r;
		opens++;
	}
	return r;
}

static int release_patched(int port) {
	if (port == bgm_port) {
		bgm_port = -1;
		releases++;
	}
	return TAI_CONTINUE(int, release_ref, port);
}

static int config_patched(int port, int len, int freq, int mode) {
	int r = TAI_CONTINUE(int, config_ref, port, len, freq, mode);
	if (r >= 0 && port == bgm_port) {
		if (len > 0)
			bgm_len = len;
		if (freq > 0)
			bgm_freq = freq;
		if (mode >= 0)
			bgm_mode = mode;
	}
	return r;
}

static int output_patched(int port, const void *buf) {
	if (bgm_port < 0 && (port >> 8) == 1) {
		/* opened before the hooks went in: a BGM port id (0x1xx); its settings asked once */
		int len = sceAudioOutGetConfig(port, SCE_AUDIO_OUT_CONFIG_TYPE_LEN);
		int freq = sceAudioOutGetConfig(port, SCE_AUDIO_OUT_CONFIG_TYPE_FREQ);
		int mode = sceAudioOutGetConfig(port, SCE_AUDIO_OUT_CONFIG_TYPE_MODE);
		bgm_len = len > 0 && len <= 8192 ? len : 2048;
		bgm_freq = freq > 0 ? freq : 48000;
		bgm_mode = mode >= 0 ? mode : 1;
		open_total = ring_total;
		bgm_port = port;
		guessed++;
	}
	if (port == bgm_port && bgm_len <= RING / 4) {
		int n = bgm_len;
		unsigned at = ring_total;
		const short *s = (const short *)buf;
		if (!buf) {
			for (int i = 0; i < n; i++)
				ring[(at + i) & (RING - 1)] = 0;
		} else if (bgm_mode == SCE_AUDIO_OUT_MODE_MONO) {
			for (int i = 0; i < n; i++)
				ring[(at + i) & (RING - 1)] = s[i];
		} else {
			for (int i = 0; i < n; i++)
				ring[(at + i) & (RING - 1)] = (short)((s[2 * i] + s[2 * i + 1]) >> 1);
		}
		seq++;
		__sync_synchronize();
		ring_total = at + n;
		submit_us = sceKernelGetProcessTimeLow();
		__sync_synchronize();
		seq++;
	}
	return TAI_CONTINUE(int, out_ref, port, buf);
}

/* ---------------------------------------------------------------- analysis (main thread) */

static float re[FFT_N], im[FFT_N], tw_c[FFT_N / 2], tw_s[FFT_N / 2], win[FFT_N];
static short bit_rev[FFT_N];
static int bar_lo[MUSIC_BARS], bar_hi[MUSIC_BARS], bar_freq_x[MUSIC_BARS];
static int ready;
static vta_music M, M_pub;  /* M: the music thread's; M_pub: what effects read */
static volatile int wanted, quit;
static volatile unsigned last_read; /* when SceShell's thread last used the music (process time) */
static SceUID music_thread = -1;
static float peak_db = -60.0f, bass_avg, bass_prev, all_avg, all_prev;
static unsigned last_beat_us, last_peak_us;

static float log2_(float x) {
	union {
		float f;
		unsigned u;
	} v = {x};
	float e = (float)((int)((v.u >> 23) & 255) - 127);
	v.u = (v.u & 0x7FFFFF) | 0x3F800000;
	float m = v.f;
	return e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
}

static void init_tables(void) {
	/* twiddles by rotation, in double: cos/sin(2 pi / N) from their series */
	double x = 6.283185307179586 / FFT_N, x2 = x * x;
	double c1 = 1 - x2 / 2 + x2 * x2 / 24 - x2 * x2 * x2 / 720;
	double s1 = x * (1 - x2 / 6 + x2 * x2 / 120 - x2 * x2 * x2 / 5040);
	double c = 1, s = 0;
	for (int k = 0; k < FFT_N / 2; k++) {
		tw_c[k] = (float)c;
		tw_s[k] = (float)s;
		double nc = c * c1 - s * s1;
		s = s * c1 + c * s1;
		c = nc;
	}
	for (int n = 0; n < FFT_N; n++) {
		float cn = n < FFT_N / 2 ? tw_c[n] : -tw_c[n - FFT_N / 2];
		win[n] = (0.5f - 0.5f * cn) / 32768.0f; /* periodic Hann, samples to -1..1 */
		int r = 0;
		for (int b = 0; b < FFT_LOG; b++)
			r |= ((n >> b) & 1) << (FFT_LOG - 1 - b);
		bit_rev[n] = (short)r;
	}
	ready = 1;
}

/* bars: 40 Hz .. 16 kHz, each 1.4542 x the last (400^(1/16)), at least one FFT bin each */
static void init_bars(int freq) {
	float hz_per_bin = (float)freq / FFT_N, f = 40.0f;
	int lo = (int)(f / hz_per_bin + 0.5f);
	lo = lo < 1 ? 1 : lo;
	for (int k = 0; k < MUSIC_BARS; k++) {
		float f2 = f * 1.4542154f;
		int hi = (int)(f2 / hz_per_bin + 0.5f);
		if (hi <= lo)
			hi = lo + 1;
		if (hi > FFT_N / 2)
			hi = FFT_N / 2;
		bar_lo[k] = lo;
		bar_hi[k] = hi;
		bar_freq_x[k] = (int)(f * 1.2059f); /* centre (geometric) */
		lo = hi;
		f = f2;
	}
}

static void fft(void) {
	for (int i = 0; i < FFT_N; i++) {
		int j = bit_rev[i];
		if (j > i) {
			float t = re[i];
			re[i] = re[j];
			re[j] = t;
			t = im[i];
			im[i] = im[j];
			im[j] = t;
		}
	}
	for (int size = 2; size <= FFT_N; size <<= 1) {
		int half = size >> 1, step = FFT_N / size;
		for (int i = 0; i < FFT_N; i += size)
			for (int k = 0; k < half; k++) {
				float wr = tw_c[k * step], wi = -tw_s[k * step];
				int a = i + k, b = a + half;
				float xr = re[b] * wr - im[b] * wi, xi = re[b] * wi + im[b] * wr;
				re[b] = re[a] - xr;
				im[b] = im[a] - xi;
				re[a] += xr;
				im[a] += xi;
			}
	}
}

static void analyse(float dt) {
	unsigned t0 = sceKernelGetProcessTimeLow();
	unsigned total, at_us, s0;
	int tries = 0;
	do {
		s0 = seq;
		__sync_synchronize();
		total = ring_total;
		at_us = submit_us;
		__sync_synchronize();
	} while ((s0 & 1 || s0 != seq) && ++tries < 8);
	int len = bgm_len, freq = bgm_freq;
	unsigned since = t0 - at_us;
	/* playing: a buffer went out within the last 4 buffers' time */
	int playing = bgm_port >= 0 && total && since < (unsigned)(4000000.0f * len / freq);
	if (playing) {
		static int bars_for = 0;
		if (bars_for != freq) {
			init_bars(freq);
			bars_for = freq;
		}
		/* the buffer sent last waits behind the one playing (Output blocks until a buffer is free) */
		int behind = 2 * len - (int)((float)since * freq / 1000000.0f);
		behind = behind < 0 ? 0 : behind > 2 * len ? 2 * len : behind;
		unsigned end = total - (unsigned)behind;
		for (int n = 0; n < FFT_N; n++) {
			re[n] = (float)ring[(end - FFT_N + n) & (RING - 1)] * win[n];
			im[n] = 0.0f;
		}
		fft();
		float db[MUSIC_BARS], top = -120.0f, bass_p = 0.0f, all_p = 0.0f;
		for (int k = 0; k < MUSIC_BARS; k++) {
			float p = 0.0f;
			for (int b = bar_lo[k]; b < bar_hi[k]; b++)
				p += re[b] * re[b] + im[b] * im[b];
			if (bar_freq_x[k] < 160)
				bass_p += p;
			all_p += p;
			db[k] = 3.0103f * log2_(p * (16.0f / (FFT_N * FFT_N)) + 1e-12f); /* full-scale sine ~0 dB */
			top = db[k] > top ? db[k] : top;
		}
		/* gain from the song's own peak: rises at once, falls only 0.15 dB/s, so a light part of
		 * the song stays lighter than a heavy one instead of being turned up to match it */
		peak_db -= 0.15f * dt;
		peak_db = top > peak_db ? top : peak_db < -50.0f ? -50.0f : peak_db;
		float rise = clamp01(dt * 30.0f), fall = 1.8f * dt;
		for (int k = 0; k < MUSIC_BARS; k++) {
			float v = clamp01((db[k] - (peak_db - 42.0f)) / 42.0f);
			v *= v; /* contrast: quiet bands stay low */
			float c = M.bars[k];
			M.bars[k] = v > c ? c + (v - c) * rise : (c - fall > v ? c - fall : v);
		}
		/* how loud the music is now (0..1, against the song's peak): beats and peaks hit that hard */
		float loud_bass = 0.0f, loud_all = 0.0f;
		int n_bass = 0;
		for (int k = 0; k < MUSIC_BARS; k++) {
			loud_all += M.bars[k];
			if (bar_freq_x[k] < 250)
				loud_bass += M.bars[k], n_bass++;
		}
		loud_all = clamp01(2.0f * loud_all / MUSIC_BARS);
		loud_bass = clamp01(2.0f * (n_bass ? loud_bass / n_bass : 0.0f));
		/* beat: bass power jumping well over its recent average */
		bass_avg += (bass_p - bass_avg) * clamp01(dt * 1.5f);
		if (bass_p > bass_avg * 1.6f && bass_p > bass_prev && t0 - last_beat_us > 280000 && bass_p > 1e-3f) {
			M.beat = loud_bass > M.beat ? loud_bass : M.beat;
			last_beat_us = t0;
		}
		bass_prev = bass_p;
		/* peak: the whole music's power jumping well over its recent average (any loud hit) */
		all_avg += (all_p - all_avg) * clamp01(dt * 2.0f);
		if (all_p > all_avg * 1.5f && all_p > all_prev && t0 - last_peak_us > 150000 && all_p > 1e-3f) {
			M.peak = loud_all > M.peak ? loud_all : M.peak;
			last_peak_us = t0;
		}
		all_prev = all_p;
		int played = (int)(total - (unsigned)behind - open_total);
		M.song_s = played > 0 ? (float)played / (float)freq : 0.0f;
	} else {
		for (int k = 0; k < MUSIC_BARS; k++)
			M.bars[k] = M.bars[k] > 1.8f * dt ? M.bars[k] - 1.8f * dt : 0.0f;
	}
	if (!playing || t0 != last_beat_us)
		M.beat -= M.beat * clamp01(dt * 8.0f);
	if (!playing || t0 != last_peak_us)
		M.peak -= M.peak * clamp01(dt * 10.0f);
	float sum[3] = {0, 0, 0};
	int cnt[3] = {0, 0, 0};
	for (int k = 0; k < MUSIC_BARS; k++) {
		int g = bar_freq_x[k] < 250 ? 0 : bar_freq_x[k] < 2500 ? 1 : 2;
		sum[g] += M.bars[k];
		cnt[g]++;
	}
	M.bass = cnt[0] ? sum[0] / cnt[0] : 0.0f;
	M.mid = cnt[1] ? sum[1] / cnt[1] : 0.0f;
	M.treble = cnt[2] ? sum[2] / cnt[2] : 0.0f;
	M.level = (sum[0] + sum[1] + sum[2]) / MUSIC_BARS;
	M.playing = playing;
	M_pub = M;
}

static int music_loop(SceSize args, void *argp) {
	(void)args;
	(void)argp;
	unsigned last = sceKernelGetProcessTimeLow();
	while (!quit) {
		/* nobody looked for a quarter second (home screen not drawn: screen off, an app in
		 * front): nothing to work for */
		if (!wanted || sceKernelGetProcessTimeLow() - last_read > 250 * 1000) {
			sceKernelDelayThread(200 * 1000);
			last = sceKernelGetProcessTimeLow();
			continue;
		}
		unsigned now = sceKernelGetProcessTimeLow();
		float dt = (float)(now - last) / 1000000.0f;
		last = now;
		analyse(dt > 0.1f ? 0.1f : dt);
		sceKernelDelayThread(16 * 1000);
	}
	return sceKernelExitDeleteThread(0);
}

/* ---------------------------------------------------------------- the song clock */

static volatile float loop_start_s, loop_end_s;

void music_song_loop(float start, float end) {
	loop_start_s = start;
	loop_end_s = end;
}

float music_song_s(void) {
	unsigned total, at_us, s0;
	int tries = 0;
	do {
		s0 = seq;
		__sync_synchronize();
		total = ring_total;
		at_us = submit_us;
		__sync_synchronize();
	} while ((s0 & 1 || s0 != seq) && ++tries < 8);
	int port = bgm_port, len = bgm_len, freq = bgm_freq;
	if (port < 0 || freq <= 0 || total == open_total)
		return -1.0f;
	/* the buffer sent last waits behind the one playing (as analyse); paused: where it stopped */
	unsigned since = sceKernelGetProcessTimeLow() - at_us;
	int behind = 2 * len - (int)((float)since * freq / 1000000.0f);
	behind = behind < 0 ? 0 : behind > 2 * len ? 2 * len : behind;
	unsigned played = total - open_total;
	played = played > (unsigned)behind ? played - (unsigned)behind : 0;
	/* in samples (exact for hours): past the loop's end it goes round from its start */
	unsigned ls = (unsigned)(loop_start_s * (float)freq), le = (unsigned)(loop_end_s * (float)freq);
	if (le > ls && played >= le)
		played = ls + (played - ls) % (le - ls);
	return (float)played / (float)freq;
}

/* The music now (SceShell's thread): just the last pass's values. */
const vta_music *music_frame(float dt) {
	(void)dt;
	last_read = sceKernelGetProcessTimeLow();
	return &M_pub;
}

/* Only themes with music-driven effects keep the music thread working. */
void music_want(int on) {
	wanted = on && hooks[0] >= 0;
}

float music_band(const vta_music *m, int band) {
	switch (band) {
	case MB_LEVEL: return m->level;
	case MB_BASS: return m->bass;
	case MB_MID: return m->mid;
	case MB_TREBLE: return m->treble;
	case MB_BEAT: return m->beat;
	case MB_PEAK: return m->peak;
	default:
		return band >= MB_BAR0 && band < MB_BAR0 + MUSIC_BARS ? m->bars[band - MB_BAR0] : 0.0f;
	}
}

void music_start(void) {
	if (hooks[0] >= 0)
		return;
	init_tables();
	hooks[1] = taiHookFunctionImport(&open_ref, "SceShell", LIB_SCEAUDIO, NID_OUT_OPEN, open_patched);
	hooks[2] = taiHookFunctionImport(&release_ref, "SceShell", LIB_SCEAUDIO, NID_OUT_RELEASE, release_patched);
	hooks[3] = taiHookFunctionImport(&config_ref, "SceShell", LIB_SCEAUDIO, NID_OUT_SET_CONFIG, config_patched);
	hooks[0] = taiHookFunctionImport(&out_ref, "SceShell", LIB_SCEAUDIO, NID_OUT_OUTPUT, output_patched);
	music_thread = sceKernelCreateThread("vtatheme_music", music_loop, 0x10000100, 0x2000, 0,
	                                     SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
	if (music_thread >= 0 && sceKernelStartThread(music_thread, 0, NULL) < 0)
		music_thread = -1;
}

void music_stop(void) {
	wanted = 0;
	if (music_thread >= 0) {
		quit = 1;
		SceUInt timeout = 500 * 1000;
		sceKernelWaitThreadEnd(music_thread, NULL, &timeout);
		music_thread = -1;
	}
	tai_hook_ref_t *refs[4] = {&out_ref, &open_ref, &release_ref, &config_ref};
	for (int i = 0; i < 4; i++)
		if (hooks[i] >= 0) {
			taiHookRelease(hooks[i], *refs[i]);
			hooks[i] = -1;
		}
}
