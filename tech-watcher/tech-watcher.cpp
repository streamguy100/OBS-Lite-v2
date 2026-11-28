/* Technical Difficulties Watcher - OBS Toggle core plugin (OBS 33.0.3)
 *
 * LOCKED SPEC (sir, 2026-11-28) - build exactly this, nothing else:
 *   1. Separate from the canvas, its own thing. It is a source type
 *      "technical_difficulties" ("Technical Difficulties" in Add
 *      Source) PLUS a Tools > Technical Difficulties Watcher window.
 *      Add the source ONCE, as the top layer of the scene. When the
 *      stats are OK it draws NOTHING (fully transparent) - the
 *      stream goes out exactly as before. When the stats go bad it
 *      takes over the picture that goes out through whatever output
 *      is in use (RTMP to Twitch/Kick, recording, WHIP - it is in
 *      the video pipeline, not tied to one output), so viewers stop
 *      seeing OBS tripping out.
 *   2. Watches OBS stats live, once a second: dropped frames on the
 *      streaming output (and the recording output, if recording),
 *      OBS CPU, total PC CPU, and the streaming bitrate (from the
 *      bytes the streaming output actually sent). BAD when any of:
 *        - dropped frames over 2% of frames in that second, or 15+
 *          dropped frames in one second
 *        - OBS CPU over 40%
 *        - total PC CPU over 85%
 *        - streaming bitrate under 800 kbps while streaming
 *      (bitrate crashing). BAD 3 seconds in a row (3 bad samples)
 *      turns the Technical screen ON, so one buffering blip never
 *      false-triggers it. 10 good seconds in a row turns it OFF
 *      again, so it never flaps on and off.
 *   3. While the Technical screen is ON:
 *        - the real stream / canvas is STILL playing, small, 25%
 *          (480x270) in the BOTTOM LEFT. It is not a second render:
 *          the Technical screen is drawn over the whole frame
 *          EXCEPT that corner, which is left transparent, so the
 *          scene underneath shows through there.
 *        - TOP LEFT is a viewer stats panel showing how close to
 *          back to full stream we are: "BACK TO FULL STREAM xx%"
 *          with a progress bar, plus dropped frames, OBS CPU, PC
 *          CPU and bitrate, and a FIXING... status line.
 *   4. Editable in Settings: the Technical screen's look is edited
 *      in the source properties - title text, message text, and
 *      background / accent / text colours (hex, e.g. #FF2D78).
 *      UNTOUCHABLE: the viewer stats panel (top left) and the mini
 *      canvas (bottom left 25%) have NO properties at all - fixed
 *      position, fixed size, fixed content. Nothing in the
 *      properties or the Tools window can move, resize, recolour
 *      or hide them.
 *   5. Tools window (Tools > Technical Difficulties Watcher):
 *      live status (OK / TECHNICAL ON / IDLE - not live), live
 *      stats, an Enable checkbox (default on), a "Test technical
 *      screen (5s)" button that forces the screen on for 5 seconds
 *      so sir can preview it, and a "Turn off now" button. Closing
 *      the window only hides it - the watcher keeps running as
 *      long as the source is in a scene.
 *
 * HONEST LIMITS (say these plainly, do not hide them):
 *   - It takes over the PICTURE going out, not the RTMP connection.
 *     In OBS there is no way for a plugin to inject a second, separate
 *     feed into an already-running RTMP stream - everything out goes
 *     through the scene being output. So the Watcher is a source in
 *     that scene: when stats are bad it draws the Technical screen
 *     over the picture. It works with any output (RTMP, recording,
 *     WHIP) for exactly that reason, and it works on Twitch and Kick
 *     at the same time if both are streaming from this OBS.
 *   - If OBS itself crashes, or the encoder / output dies outright,
 *     nothing inside OBS can take over - the Watcher only covers
 *     degraded stats (drops, high CPU, bitrate crash) while OBS is
 *     still running and outputting.
 *   - The watcher only runs while the Technical Difficulties source
 *     is in an active scene (its video_tick drives the 1-second
 *     sampling). If the source is not in any scene, the Tools window
 *     says so and the Test button does nothing - same guard as
 *     Overlay Stuff's controls.
 *   - Total PC CPU is Windows GetSystemTimes() (like PC Tester).
 *     On any other platform it falls back to the OBS CPU number and
 *     the Tools window says so.
 *   - Bitrate is measured from bytes actually sent, so at the very
 *     start of a stream it ramps up - the 3-second BAD debounce
 *     covers that ramp.
 *
 * No QCefWidget, no Q_OBJECT in this file (button connects use
 * lambdas), so AUTOMOC is NOT needed. No browser-panels link.
 * C++17 only: no designated initializers - obs_source_info is
 * filled field-by-field.
 */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QWidget>
#include <QTimer>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QGroupBox>
#include <QCloseEvent>
#include <QImage>
#include <QPainter>
#include <QFont>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("tech-watcher", "en-US")

namespace {

const int TECH_WIDTH = 1920;
const int TECH_HEIGHT = 1080;
/* Mini canvas: 25% of the frame, bottom left. UNTOUCHABLE - fixed. */
const int MINI_W = 480;
const int MINI_H = 270;
const int MINI_X = 0;
const int MINI_Y = TECH_HEIGHT - MINI_H;
/* Viewer stats panel: top left. UNTOUCHABLE - fixed. */
const int STATS_X = 48;
const int STATS_Y = 48;
const int STATS_W = 560;
const int STATS_H = 310;

const int BAD_DEBOUNCE = 3;   /* bad seconds in a row before ON */
const int GOOD_TO_RECOVER = 10; /* good seconds in a row before OFF */
const double DROP_RATE_LIMIT = 0.02; /* dropped / total frames in 1s */
const int DROP_COUNT_LIMIT = 15;     /* dropped frames in 1s */
const double OBS_CPU_LIMIT = 40.0;   /* OBS CPU % - "high CPU" */
const double PC_CPU_LIMIT = 85.0;    /* total PC CPU % */
const int BITRATE_FLOOR_KBPS = 800;  /* streaming bitrate crashing */

using Clock = std::chrono::steady_clock;

struct LiveStats {
	bool live = false; /* streaming or recording active */
	bool streaming = false;
	bool recording = false;
	int droppedDelta = 0;
	double dropRate = 0.0;
	double obsCpu = 0.0;
	double pcCpu = 0.0;
	int bitrateKbps = 0;
	bool pcFallback = false; /* true when total-PC CPU unavailable */
};

struct SharedState {
	std::mutex mutex;
	bool enabled = true;
	bool techOn = false;
	int badStreak = 0;
	int goodStreak = 0;
	LiveStats last;
	Clock::time_point testUntil; /* Test button: force ON until then */
	bool testActive = false;
	Clock::time_point lastEval;
	bool hasLastEval = false;
	/* Previous output counters, for per-second deltas. */
	int prevStreamDropped = 0;
	int prevStreamTotal = 0;
	uint64_t prevStreamBytes = 0;
	int prevRecDropped = 0;
	int prevRecTotal = 0;
	bool hasPrev = false;
	void *prevIdle = nullptr;
	void *prevTotal = nullptr;
	bool pcFallbackLogged = false;
};

static SharedState g_state;
static os_cpu_usage_info_t *g_cpuInfo = nullptr;

double secondsSince(Clock::time_point t)
{
	return std::chrono::duration<double>(Clock::now() - t).count();
}

/* Total PC CPU, Windows GetSystemTimes - same as PC Tester. */
double totalPcCpuSample(void *&prevIdle, void *&prevTotal)
{
#ifdef _WIN32
	FILETIME idleF, kernelF, userF;
	if (!GetSystemTimes(&idleF, &kernelF, &userF))
		return -1.0;
	auto toU64 = [](const FILETIME &f) {
		ULARGE_INTEGER u;
		u.LowPart = f.dwLowDateTime;
		u.HighPart = f.dwHighDateTime;
		return u.QuadPart;
	};
	uint64_t idle = toU64(idleF);
	uint64_t total = toU64(kernelF) + toU64(userF);
	if (!prevIdle) {
		prevIdle = (void *)(uintptr_t)idle;
		prevTotal = (void *)(uintptr_t)total;
		return -1.0;
	}
	uint64_t idleDelta = idle - (uint64_t)(uintptr_t)prevIdle;
	uint64_t totalDelta = total - (uint64_t)(uintptr_t)prevTotal;
	prevIdle = (void *)(uintptr_t)idle;
	prevTotal = (void *)(uintptr_t)total;
	if (totalDelta == 0)
		return 0.0;
	return 100.0 * (1.0 - (double)idleDelta / (double)totalDelta);
#else
	(void)prevIdle;
	(void)prevTotal;
	return -1.0;
#endif
}

struct TechEnumCtx {
	bool found = false;
};

static bool enumTechSource(void *param, obs_source_t *source)
{
	TechEnumCtx *ctx = (TechEnumCtx *)param;
	const char *id = obs_source_get_id(source);
	if (id && strcmp(id, "technical_difficulties") == 0) {
		ctx->found = true;
		return false;
	}
	return true;
}

bool hasTechSource()
{
	TechEnumCtx ctx;
	obs_enum_sources(enumTechSource, &ctx);
	return ctx.found;
}

/* One 1-second sample + BAD/OK state machine. Called from the
 * source's video_tick, at most once per second (guarded by
 * lastEval, so two sources in two scenes do not double-sample). */
void evaluateOnce()
{
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		if (g_state.hasLastEval &&
		    secondsSince(g_state.lastEval) < 1.0)
			return;
		g_state.lastEval = Clock::now();
		g_state.hasLastEval = true;
	}

	bool streaming = obs_frontend_streaming_active();
	bool recording = obs_frontend_recording_active();
	bool live = streaming || recording;

	LiveStats s;
	s.live = live;
	s.streaming = streaming;
	s.recording = recording;

	/* OBS CPU (same number OBS shows in Stats). */
	if (g_cpuInfo) {
		double u = os_cpu_usage_info_query(g_cpuInfo);
		if (u >= 0.0)
			s.obsCpu = u;
	}
	/* Total PC CPU. */
	double pc = -1.0;
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		pc = totalPcCpuSample(g_state.prevIdle, g_state.prevTotal);
	}
	if (pc < 0.0) {
		s.pcCpu = s.obsCpu;
		s.pcFallback = true;
	} else {
		s.pcCpu = pc;
	}

	/* Dropped frames + bitrate, per second, from the outputs. */
	int streamDropped = 0, streamTotal = 0, recDropped = 0, recTotal = 0;
	uint64_t streamBytes = 0;
	obs_output_t *str = obs_frontend_get_streaming_output();
	if (str) {
		streamDropped = obs_output_get_frames_dropped(str);
		streamTotal = obs_output_get_total_frames(str);
		streamBytes = obs_output_get_total_bytes(str);
	}
	obs_output_t *rec = obs_frontend_get_recording_output();
	if (rec) {
		recDropped = obs_output_get_frames_dropped(rec);
		recTotal = obs_output_get_total_frames(rec);
	}
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		if (!g_state.hasPrev) {
			g_state.prevStreamDropped = streamDropped;
			g_state.prevStreamTotal = streamTotal;
			g_state.prevStreamBytes = streamBytes;
			g_state.prevRecDropped = recDropped;
			g_state.prevRecTotal = recTotal;
			g_state.hasPrev = true;
		} else {
			int dDrop = (streamDropped - g_state.prevStreamDropped) +
				    (recDropped - g_state.prevRecDropped);
			int dTotal = (streamTotal - g_state.prevStreamTotal) +
				     (recTotal - g_state.prevRecTotal);
			if (dDrop < 0)
				dDrop = 0;
			if (dTotal < 0)
				dTotal = 0;
			s.droppedDelta = dDrop;
			s.dropRate = dTotal > 0 ? (double)dDrop / (double)dTotal : 0.0;
			if (streaming) {
				uint64_t dBytes = streamBytes >= g_state.prevStreamBytes
							  ? streamBytes - g_state.prevStreamBytes
							  : 0;
				/* bytes per second -> kbps */
				s.bitrateKbps = (int)(dBytes * 8 / 1000);
			}
			g_state.prevStreamDropped = streamDropped;
			g_state.prevStreamTotal = streamTotal;
			g_state.prevStreamBytes = streamBytes;
			g_state.prevRecDropped = recDropped;
			g_state.prevRecTotal = recTotal;
		}
	}

	/* Test mode: force the screen on, whatever the stats say. */
	bool testOn = false;
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		testOn = g_state.testActive && Clock::now() < g_state.testUntil;
		if (g_state.testActive && !testOn) {
			g_state.testActive = false;
			g_state.goodStreak = 0;
			g_state.badStreak = 0;
		}
	}

	std::lock_guard<std::mutex> lock(g_state.mutex);
	g_state.last = s;
	if (!g_state.enabled || !live) {
		/* Not live, or watcher off: never ON, reset streaks. */
		if (!testOn) {
			g_state.techOn = false;
			g_state.badStreak = 0;
			g_state.goodStreak = 0;
		}
		return;
	}
	if (testOn) {
		g_state.techOn = true;
		return;
	}
	bool bad = s.dropRate > DROP_RATE_LIMIT ||
		   s.droppedDelta >= DROP_COUNT_LIMIT ||
		   s.obsCpu > OBS_CPU_LIMIT || s.pcCpu > PC_CPU_LIMIT ||
		   (streaming && s.bitrateKbps < BITRATE_FLOOR_KBPS);
	if (bad) {
		g_state.badStreak++;
		g_state.goodStreak = 0;
		if (g_state.badStreak >= BAD_DEBOUNCE && !g_state.techOn) {
			g_state.techOn = true;
			blog(LOG_WARNING,
			     "[Tech Watcher] Stats bad %d seconds in a row "
			     "(dropped %d, OBS CPU %.1f%%, PC CPU %.1f%%, "
			     "bitrate %d kbps) - Technical Difficulties ON",
			     g_state.badStreak, s.droppedDelta, s.obsCpu,
			     s.pcCpu, s.bitrateKbps);
		}
	} else {
		g_state.goodStreak++;
		g_state.badStreak = 0;
		if (g_state.techOn && g_state.goodStreak >= GOOD_TO_RECOVER) {
			g_state.techOn = false;
			g_state.goodStreak = 0;
			blog(LOG_INFO,
			     "[Tech Watcher] Stats good %d seconds in a row - "
			     "Technical Difficulties OFF, back to full stream",
			     GOOD_TO_RECOVER);
		}
	}
}

bool techIsOn()
{
	std::lock_guard<std::mutex> lock(g_state.mutex);
	if (g_state.testActive && Clock::now() < g_state.testUntil)
		return true;
	return g_state.techOn;
}

int recoveryPercent()
{
	std::lock_guard<std::mutex> lock(g_state.mutex);
	if (!g_state.techOn)
		return 100;
	return std::min(100, g_state.goodStreak * 100 / GOOD_TO_RECOVER);
}

/* Hex colour "#RRGGBB" -> QColor. Colours are hex text in the
 * source properties on purpose: no byte-order guessing with
 * OBS colour ints, the same hex sir already uses in the
 * Streamlabs CSS. */
QColor parseHex(const std::string &hex, const QColor &fallback)
{
	std::string h = hex;
	if (!h.empty() && h[0] == '#')
		h = h.substr(1);
	if (h.size() != 6)
		return fallback;
	for (char c : h) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
		      (c >= 'A' && c <= 'F')))
			return fallback;
	}
	int r = (int)std::strtol(h.substr(0, 2).c_str(), nullptr, 16);
	int g = (int)std::strtol(h.substr(2, 2).c_str(), nullptr, 16);
	int b = (int)std::strtol(h.substr(4, 2).c_str(), nullptr, 16);
	return QColor(r, g, b);
}

} // namespace

namespace {

/* ------------------------------------------------------------------ */
/* Technical Difficulties source                                     */
/* ------------------------------------------------------------------ */

struct TechStyle {
	std::string title = "TECHNICAL DIFFICULTIES";
	std::string message = "We're fixing the stream - back soon.";
	QColor bg = QColor(11, 11, 18);
	QColor accent = QColor(255, 45, 120);
	QColor text = QColor(255, 255, 255);
	int version = 0; /* bumped on every update, part of frameKey */
};

struct TechData {
	obs_source_t *source = nullptr;
	TechStyle style;
	gs_texture_t *tex = nullptr;
	QString lastKey;
	double tickAccum = 0.0;
};

QString frameKey(const TechData *d)
{
	bool on = techIsOn();
	if (!on)
		return QString("off");
	LiveStats s;
	int recovery = recoveryPercent();
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		s = g_state.last;
	}
	/* Quantised to 1 second: stats only change once a second. */
	return QString("on:%1:%2:%3:%4:%5:%6")
		.arg(d->style.version)
		.arg(recovery)
		.arg(s.droppedDelta)
		.arg((int)s.obsCpu)
		.arg((int)s.pcCpu)
		.arg(s.bitrateKbps);
}

void drawCentredText(QPainter &p, const QString &text, const QRectF &rect,
		     int pixelSize, const QColor &colour)
{
	QFont font("Arial", pixelSize, QFont::Bold);
	p.setFont(font);
	p.setPen(colour);
	p.drawText(rect, Qt::AlignCenter, text);
}

void drawLeftText(QPainter &p, const QString &text, const QRectF &rect,
		  int pixelSize, const QColor &colour)
{
	QFont font("Arial", pixelSize, QFont::Bold);
	p.setFont(font);
	p.setPen(colour);
	p.drawText(rect, Qt::AlignLeft, text);
}

/* Frame builder. The mini canvas and the stats panel are FIXED -
 * no property, no setting, no code path in this file moves,
 * resizes, recolours or hides them. Only the Technical screen
 * itself (title / message / bg / accent / text) is editable. */
QImage buildFrame(const TechData *d)
{
	LiveStats s;
	int recovery = recoveryPercent();
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		s = g_state.last;
	}
	QImage img(TECH_WIDTH, TECH_HEIGHT, QImage::Format_ARGB32);
	img.fill(QColor(0, 0, 0, 0));
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing, true);

	/* 1. Technical background over the WHOLE frame... */
	p.fillRect(QRectF(0, 0, TECH_WIDTH, TECH_HEIGHT), d->style.bg);
	/* 2. ...except the bottom-left 25% corner, cut back to
	 * transparent so the real stream underneath shows through. */
	p.setCompositionMode(QPainter::CompositionMode_Clear);
	p.fillRect(QRectF(MINI_X, MINI_Y, MINI_W, MINI_H), QColor(0, 0, 0, 0));
	p.setCompositionMode(QPainter::CompositionMode_SourceOver);
	/* Accent border around the mini canvas, so viewers can see
	 * where the live stream is. */
	p.setPen(QPen(d->style.accent, 6));
	p.setBrush(QColor(0, 0, 0, 0));
	p.drawRect(QRectF(MINI_X + 3, MINI_Y + 3, MINI_W - 6, MINI_H - 6));

	/* 3. Centre: title, message, gradient bar. */
	drawCentredText(p, QString::fromStdString(d->style.title),
			QRectF(0, 380, TECH_WIDTH, 110), 72, d->style.text);
	drawCentredText(p, QString::fromStdString(d->style.message),
			QRectF(0, 500, TECH_WIDTH, 60), 36,
			QColor(255, 210, 63));
	/* Gradient bar, drawn as three blocks (pink / orange / blue). */
	p.fillRect(QRectF(660, 600, 200, 10), QColor(255, 45, 120));
	p.fillRect(QRectF(860, 600, 200, 10), QColor(255, 138, 0));
	p.fillRect(QRectF(1060, 600, 200, 10), QColor(0, 194, 255));
	drawCentredText(p, "official_robust_clan", QRectF(0, 640, TECH_WIDTH, 50),
			30, d->style.text);

	/* 4. Viewer stats panel, TOP LEFT - fixed, untouchable. */
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0, 0, 0, 180));
	p.drawRoundedRect(QRectF(STATS_X, STATS_Y, STATS_W, STATS_H), 16, 16);
	p.fillRect(QRectF(STATS_X, STATS_Y, STATS_W, 8), d->style.accent);
	drawLeftText(p, "STREAM STATUS", QRectF(STATS_X + 24, STATS_Y + 24, STATS_W - 48, 40),
		     28, d->style.text);
	QString backLine = QString("BACK TO FULL STREAM - %1%").arg(recovery);
	drawLeftText(p, backLine, QRectF(STATS_X + 24, STATS_Y + 74, STATS_W - 48, 40),
		     30, QColor(0, 229, 255));
	/* Recovery progress bar. */
	p.setBrush(QColor(255, 255, 255, 60));
	p.drawRoundedRect(QRectF(STATS_X + 24, STATS_Y + 122, STATS_W - 48, 22), 6, 6);
	p.setBrush(d->style.accent);
	p.drawRoundedRect(QRectF(STATS_X + 24, STATS_Y + 122,
				 (STATS_W - 48) * recovery / 100, 22),
			  6, 6);
	QString line3 = QString("Dropped frames: %1").arg(s.droppedDelta);
	QString line4 = QString("OBS CPU: %1%   PC CPU: %2%")
				.arg((int)s.obsCpu)
				.arg((int)s.pcCpu);
	QString line5 = s.streaming
				? QString("Bitrate: %1 kbps").arg(s.bitrateKbps)
				: QString("Bitrate: - (not streaming)");
	QString line6 = "Status: FIXING... back soon";
	drawLeftText(p, line3, QRectF(STATS_X + 24, STATS_Y + 162, STATS_W - 48, 34),
		     24, d->style.text);
	drawLeftText(p, line4, QRectF(STATS_X + 24, STATS_Y + 198, STATS_W - 48, 34),
		     24, d->style.text);
	drawLeftText(p, line5, QRectF(STATS_X + 24, STATS_Y + 234, STATS_W - 48, 34),
		     24, d->style.text);
	drawLeftText(p, line6, QRectF(STATS_X + 24, STATS_Y + 268, STATS_W - 48, 34),
		     24, QColor(255, 210, 63));
	return img;
}

static const char *tech_get_name(void *)
{
	return "Technical Difficulties";
}

static void *tech_create(obs_data_t *settings, obs_source_t *source)
{
	TechData *d = new TechData();
	d->source = source;
	const char *t = obs_data_get_string(settings, "title");
	if (t && *t)
		d->style.title = t;
	const char *m = obs_data_get_string(settings, "message");
	if (m && *m)
		d->style.message = m;
	const char *bg = obs_data_get_string(settings, "bg_hex");
	if (bg && *bg)
		d->style.bg = parseHex(bg, d->style.bg);
	const char *ac = obs_data_get_string(settings, "accent_hex");
	if (ac && *ac)
		d->style.accent = parseHex(ac, d->style.accent);
	const char *tx = obs_data_get_string(settings, "text_hex");
	if (tx && *tx)
		d->style.text = parseHex(tx, d->style.text);
	return d;
}

static void tech_destroy(void *data)
{
	TechData *d = (TechData *)data;
	if (d->tex)
		gs_texture_destroy(d->tex);
	delete d;
}

static uint32_t tech_get_width(void *)
{
	return TECH_WIDTH;
}

static uint32_t tech_get_height(void *)
{
	return TECH_HEIGHT;
}

static void tech_update(void *data, obs_data_t *settings)
{
	TechData *d = (TechData *)data;
	const char *t = obs_data_get_string(settings, "title");
	if (t && *t)
		d->style.title = t;
	const char *m = obs_data_get_string(settings, "message");
	if (m && *m)
		d->style.message = m;
	const char *bg = obs_data_get_string(settings, "bg_hex");
	if (bg && *bg)
		d->style.bg = parseHex(bg, d->style.bg);
	const char *ac = obs_data_get_string(settings, "accent_hex");
	if (ac && *ac)
		d->style.accent = parseHex(ac, d->style.accent);
	const char *tx = obs_data_get_string(settings, "text_hex");
	if (tx && *tx)
		d->style.text = parseHex(tx, d->style.text);
	d->style.version++;
	d->lastKey.clear();
}

static void tech_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "title", "TECHNICAL DIFFICULTIES");
	obs_data_set_default_string(settings, "message",
				    "We're fixing the stream - back soon.");
	obs_data_set_default_string(settings, "bg_hex", "#0B0B12");
	obs_data_set_default_string(settings, "accent_hex", "#FF2D78");
	obs_data_set_default_string(settings, "text_hex", "#FFFFFF");
}

static void tech_video_tick(void *data, float seconds)
{
	TechData *d = (TechData *)data;
	d->tickAccum += seconds;
	if (d->tickAccum >= 1.0f) {
		d->tickAccum = 0.0f;
		evaluateOnce();
	}
}

static void tech_video_render(void *data, gs_effect_t *)
{
	TechData *d = (TechData *)data;
	QString key = frameKey(d);
	if (key == "off") {
		d->lastKey = key;
		return; /* stats OK: fully transparent, draw nothing */
	}
	if (key != d->lastKey) {
		QImage img = buildFrame(d);
		if (img.isNull()) {
			d->lastKey = key;
			return;
		}
		if (!d->tex) {
			d->tex = gs_texture_create(TECH_WIDTH, TECH_HEIGHT, GS_BGRA, 1,
						   nullptr, GS_DYNAMIC);
		}
		if (d->tex) {
			gs_texture_set_image(d->tex, img.constBits(),
					     (uint32_t)img.bytesPerLine(), false);
		}
		d->lastKey = key;
	}
	if (d->tex)
		obs_source_draw(d->tex, 0, 0, TECH_WIDTH, TECH_HEIGHT, false);
}

void openWatcherWindow();

static bool openWatcherClicked(obs_properties_t *, obs_property_t *, void *)
{
	openWatcherWindow();
	return true;
}

static obs_properties_t *tech_get_properties(void *data)
{
	(void)data;
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_text(
		props, "info",
		"Technical Difficulties Watcher - add this source once, as the "
		"TOP layer of your scene. While stats are OK it draws nothing. "
		"When stats go bad (dropped frames, high CPU, bitrate crash) "
		"for 3 seconds it takes over the picture going out, until "
		"stats are good for 10 seconds. Your real stream keeps "
		"playing small, 25%, bottom left, and viewers see a stats "
		"panel top left showing how close to back to full stream "
		"you are.",
		OBS_TEXT_INFO);
	obs_properties_add_text(props, "title", "Technical title", OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "message", "Technical message", OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "bg_hex", "Background colour (hex, e.g. #0B0B12)",
				OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "accent_hex", "Accent colour (hex, e.g. #FF2D78)",
				OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "text_hex", "Text colour (hex, e.g. #FFFFFF)",
				OBS_TEXT_DEFAULT);
	obs_properties_add_text(
		props, "untouchable",
		"The viewer stats panel (top left) and the mini stream "
		"(bottom left, 25%) are fixed - they have no settings here "
		"and cannot be moved, resized or hidden.",
		OBS_TEXT_INFO);
	obs_properties_add_button2(props, "open_watcher",
				   "Open Technical Difficulties Watcher",
				   openWatcherClicked, data);
	return props;
}

} // namespace

namespace {

/* ------------------------------------------------------------------ */
/* Technical Difficulties Watcher window (Tools > Technical          */
/* Difficulties Watcher). Same proven pattern as PC Tester /         */
/* Overlay Stuff Controls: separate top-level window, NOT a dock,    */
/* created once at module load and kept hidden; closing it only      */
/* hides it.                                                         */
/* ------------------------------------------------------------------ */

class TechWatcherWindow : public QWidget {
	QLabel *statusLabel = nullptr;
	QLabel *statsLabel = nullptr;
	QCheckBox *enableCheck = nullptr;
	QTimer *refreshTimer = nullptr;

public:
	TechWatcherWindow(QWidget *parent = nullptr) : QWidget(parent)
	{
		setWindowTitle("Technical Difficulties Watcher");
		setWindowFlags(Qt::Window);
		resize(520, 420);
		QVBoxLayout *layout = new QVBoxLayout(this);
		layout->setContentsMargins(10, 10, 10, 10);

		QLabel *info = new QLabel(
			"Watches your OBS stats once a second. If stats go bad "
			"(dropped frames, high CPU, bitrate crash) for 3 seconds, "
			"the Technical Difficulties screen takes over the picture "
			"going out. Your stream keeps playing small, 25%, bottom "
			"left, and viewers see a stats panel top left showing how "
			"close to back to full stream you are. Stats good for 10 "
			"seconds and it goes away. Add the Technical Difficulties "
			"source to your scene (top layer) or this watcher has "
			"nothing to show it through.",
			this);
		info->setWordWrap(true);
		layout->addWidget(info);

		statusLabel = new QLabel("Status: IDLE - not streaming or recording", this);
		statusLabel->setWordWrap(true);
		layout->addWidget(statusLabel);

		statsLabel = new QLabel("-", this);
		statsLabel->setWordWrap(true);
		layout->addWidget(statsLabel);

		enableCheck = new QCheckBox("Watcher enabled", this);
		enableCheck->setChecked(true);
		layout->addWidget(enableCheck);
		connect(enableCheck, &QCheckBox::toggled, this, [](bool on) {
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.enabled = on;
			if (!on) {
				g_state.techOn = false;
				g_state.badStreak = 0;
				g_state.goodStreak = 0;
			}
		});

		auto *btnRow = new QHBoxLayout();
		QPushButton *testBtn = new QPushButton("Test technical screen (5s)", this);
		QPushButton *offBtn = new QPushButton("Turn off now", this);
		btnRow->addWidget(testBtn);
		btnRow->addWidget(offBtn);
		layout->addLayout(btnRow);
		connect(testBtn, &QPushButton::clicked, this, [this]() {
			if (!hasTechSource()) {
				statusLabel->setText(
					"Test does nothing: no Technical Difficulties "
					"source in any scene. Add the source (top "
					"layer) first, then test.");
				return;
			}
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.testActive = true;
			g_state.testUntil = Clock::now() + std::chrono::seconds(5);
			g_state.techOn = true;
		});
		connect(offBtn, &QPushButton::clicked, this, []() {
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.testActive = false;
			g_state.techOn = false;
			g_state.badStreak = 0;
			g_state.goodStreak = 0;
		});

		QLabel *note = new QLabel(
			"Honest limit: this takes over the PICTURE going out, "
			"not the RTMP connection itself. If OBS crashes or the "
			"output dies outright, nothing inside OBS can take over.",
			this);
		note->setWordWrap(true);
		layout->addWidget(note);
		layout->addStretch(1);

		refreshTimer = new QTimer(this);
		refreshTimer->setInterval(500);
		connect(refreshTimer, &QTimer::timeout, this, [this]() { refresh(); });
		refreshTimer->start();
		refresh();
	}

protected:
	void closeEvent(QCloseEvent *event) override
	{
		event->ignore();
		hide();
	}

private:
	void refresh()
	{
		bool on = techIsOn();
		bool enabled = false;
		bool hasSource = hasTechSource();
		LiveStats s;
		int recovery = recoveryPercent();
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			enabled = g_state.enabled;
			s = g_state.last;
		}
		if (!hasSource) {
			statusLabel->setText(
				"Status: NO SOURCE - add the Technical Difficulties "
				"source to a scene (top layer) first.");
		} else if (!enabled) {
			statusLabel->setText("Status: WATCHER OFF");
		} else if (!s.live) {
			statusLabel->setText("Status: IDLE - not streaming or recording");
		} else if (on) {
			statusLabel->setText(
				QString("Status: TECHNICAL ON - back to full stream %1%")
					.arg(recovery));
		} else {
			statusLabel->setText("Status: OK - stream is healthy");
		}
		QString stats = QString("Dropped frames (last sec): %1   OBS CPU: %2%   PC CPU: %3%   Bitrate: %4 kbps")
				.arg(s.droppedDelta)
				.arg((int)s.obsCpu)
				.arg((int)s.pcCpu)
				.arg(s.streaming ? s.bitrateKbps : 0);
		if (s.pcFallback)
			stats = stats + QString("   (total-PC CPU not available here - using OBS CPU)");
		statsLabel->setText(stats);
	}
};

static QWidget *watcherWindow = nullptr;

void openWatcherWindow()
{
	if (!watcherWindow)
		watcherWindow = new TechWatcherWindow();
	watcherWindow->show();
	watcherWindow->raise();
	watcherWindow->activateWindow();
}

static bool toolsMenuAdded = false;

static void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event != OBS_FRONTEND_EVENT_FINISHED_LOADING || toolsMenuAdded)
		return;
	toolsMenuAdded = true;
	obs_frontend_add_tools_menu_item("Technical Difficulties Watcher",
					 [](void *) { openWatcherWindow(); }, nullptr);
}

} // namespace

bool obs_module_load(void)
{
	g_cpuInfo = os_cpu_usage_info_start();

	static struct obs_source_info info;
	memset(&info, 0, sizeof(info));
	info.id = "technical_difficulties";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = tech_get_name;
	info.create = tech_create;
	info.destroy = tech_destroy;
	info.get_width = tech_get_width;
	info.get_height = tech_get_height;
	info.get_defaults = tech_get_defaults;
	info.get_properties = tech_get_properties;
	info.update = tech_update;
	info.video_tick = tech_video_tick;
	info.video_render = tech_video_render;
	info.icon_type = OBS_ICON_TYPE_CUSTOM;
	obs_register_source(&info);

	watcherWindow = new TechWatcherWindow();
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	blog(LOG_INFO,
	     "Technical Difficulties Watcher loaded (source + Tools > Technical Difficulties Watcher)");
	return true;
}

void obs_module_unload(void)
{
	if (g_cpuInfo) {
		os_cpu_usage_info_destroy(g_cpuInfo);
		g_cpuInfo = nullptr;
	}
	watcherWindow = nullptr;
}
