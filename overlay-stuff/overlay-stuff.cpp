/* Overlay Stuff - GTA 6 OBS kit, ONE single-file plugin (OBS 33.0.3)
 *
 * LOCKED SPEC (sir, 2026-11-28) - build exactly this, nothing else:
 *   1. One plugin, one DLL. Source type id "overlay_stuff", name
 *      "Overlay Stuff" in the Add Source dropdown. Sub-dropdown
 *      property for every overlay type: Jason, Lucia, Stars,
 *      Countdown, Timer. Renders whichever sub-type is selected,
 *      fullscreen 1920x1080, transparent background.
 *   2. Tools menu pop-out control window "Overlay Stuff Controls"
 *      (same proven pattern as Stream Shower's Tools > Stream
 *      Watcher: Tools menu item added on
 *      OBS_FRONTEND_EVENT_FINISHED_LOADING, separate top-level
 *      window, NOT a dock). Usable even when no Overlay Stuff
 *      source is in any scene.
 *   3. Controls: Jason button, Lucia button, Stars 0-6 buttons,
 *      Countdown Hr/Min/Sec inputs + Start (max 60/60/60; Hr=60
 *      locks Min and Sec at 0), Timer Start/Stop/Reset (count-up).
 *      If the matching Overlay Stuff source is NOT in any scene,
 *      buttons are still clickable but do nothing (no crash, no
 *      error) - every trigger is guarded by hasOverlaySource().
 *   4. Animations, rendered by the Overlay Stuff source:
 *        Jason / Lucia: pfp IMAGE flies from bottom-right,
 *        getting bigger, to centre, stays 3 seconds, shrinks
 *        back to bottom-right and disappears. The name is
 *        already built into the pfp image - NO separate name
 *        text is drawn under it.
 *        Stars: click N (0-6): all 6 stars pop up centre for
 *        exactly 1 second, only N filled, rest outlined.
 *        Countdown: counts down HH:MM:SS centre until 0, shows
 *        00:00:00 briefly, hides.
 *        Timer: counts up from 00:00:00 while running.
 *   5. Streamlabs alerts are NOT in this plugin - CSS only,
 *      separate, deferred. No alerts, replay buffer, chat
 *      commands, LUTs, health / armor / cash / location, or
 *      lower thirds in here.
 *   6. Countdown music (2026-11-28): a music file picker in the
 *      Tools > Overlay Stuff Controls pop-out. The picked file
 *      (MP3, WAV, OGG, FLAC, M4A, AAC) plays while the countdown
 *      runs and stops when the countdown ends or is stopped.
 *      Playback is OBS's own ffmpeg_source as a private source,
 *      looped, attached as an active child of the Overlay Stuff
 *      source - no Qt Multimedia, no new dependency. No new
 *      countdown types, no change to the 60/60/60 rule, no change
 *      to stars / Jason / Lucia.
 *
 * Pfps: APPROVED IMAGE FILES, embedded in plugin/data/
 * (jason.png / lucia.png, approved by sir 2026-11-28, generated
 * with the image generator - Jason blue/orange, Lucia pink/
 * purple). Loaded at runtime with obs_module_file() and drawn
 * with QPainter::drawImage. The names "Jason" / "Lucia" are
 * already built into the images, so NO name text is drawn
 * under the portrait. No poster image is used.
 *
 * Rendering: the source builds a 1920x1080 QImage (transparent)
 * for the current frame and uploads it to a dynamic gs texture,
 * then draws it with obs_source_draw(). All animation timing is
 * computed from std::chrono::steady_clock in video_render, so no
 * frame is missed if video_tick is skipped. No child source, so
 * obs_source_add_active_child is NOT needed here. No QCefWidget,
 * so AUTOMOC is NOT needed (no Q_OBJECT in this file; button
 * connects use lambdas, Qt's own moc covers QPushButton etc.).
 *
 * C++17 only (OBS builds C++ plugins at C++17): no designated
 * initializers - obs_source_info is filled field-by-field.
 */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>

#include <QWidget>
#include <QTimer>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QLineEdit>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QGroupBox>
#include <QCloseEvent>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QFont>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("overlay-stuff", "en-US")

namespace {

const int OVERLAY_WIDTH = 1920;
const int OVERLAY_HEIGHT = 1080;
/* Character fly: 0.6s in, 3.0s hold in the middle, 0.6s out. */
const double FLY_IN_SEC = 0.6;
const double HOLD_SEC = 3.0;
const double FLY_OUT_SEC = 0.6;
const double STARS_SEC = 1.0; /* stars pop-up lasts exactly 1 second */
const double COUNTDOWN_DONE_SEC = 2.0; /* 00:00:00 shown this long */

enum OverlayType { TYPE_JASON = 0, TYPE_LUCIA = 1, TYPE_STARS = 2, TYPE_COUNTDOWN = 3, TYPE_TIMER = 4 };

using Clock = std::chrono::steady_clock;

struct FlyAnim {
	bool active = false;
	Clock::time_point start;
};

struct SharedState {
	std::mutex mutex;
	FlyAnim jason;
	FlyAnim lucia;
	FlyAnim stars;
	int starsFilled = 0; /* 0-6 */
	/* Countdown */
	bool countdownRunning = false;
	Clock::time_point countdownEnd;
	int countdownTotalSec = 0;
	Clock::time_point countdownDoneAt; /* when it hit 0 */
	bool countdownDone = false;
	/* Timer (count-up) */
	bool timerRunning = false;
	Clock::time_point timerStart;
	double timerAccumSec = 0.0; /* kept when stopped */
	/* Countdown music: path picked in the Controls pop-out,
	 * persisted in the global OBS config. Empty = no music. */
	QString countdownMusicPath;
};

static SharedState g_state;

double secondsSince(Clock::time_point t)
{
	return std::chrono::duration<double>(Clock::now() - t).count();
}

/* Guard (spec 3): is there an Overlay Stuff source anywhere in
 * OBS right now? Buttons stay clickable either way, but a trigger
 * does nothing when there is no source to render it. */
struct OverlayEnumCtx {
	bool found = false;
};

static bool enumOverlaySource(void *param, obs_source_t *source)
{
	OverlayEnumCtx *ctx = (OverlayEnumCtx *)param;
	const char *id = obs_source_get_id(source);
	if (id && strcmp(id, "overlay_stuff") == 0) {
		ctx->found = true;
		return false; /* stop enumerating */
	}
	return true;
}

bool hasOverlaySource()
{
	OverlayEnumCtx ctx;
	obs_enum_sources(enumOverlaySource, &ctx);
	return ctx.found;
}

void triggerFly(FlyAnim &anim)
{
	if (!hasOverlaySource())
		return; /* no source in any scene: clickable, does nothing */
	std::lock_guard<std::mutex> lock(g_state.mutex);
	anim.active = true;
	anim.start = Clock::now();
}

void triggerStars(int n)
{
	if (!hasOverlaySource())
		return;
	std::lock_guard<std::mutex> lock(g_state.mutex);
	g_state.starsFilled = std::max(0, std::min(6, n));
	g_state.stars.active = true;
	g_state.stars.start = Clock::now();
}

void triggerCountdown(int totalSec)
{
	if (!hasOverlaySource())
		return;
	std::lock_guard<std::mutex> lock(g_state.mutex);
	g_state.countdownTotalSec = totalSec;
	g_state.countdownRunning = true;
	g_state.countdownDone = false;
	g_state.countdownEnd = Clock::now() + std::chrono::seconds(totalSec);
}

/* ------------------------------------------------------------------ */
/* Countdown music: OBS's own ffmpeg_source as a private source,    */
/* attached as an active child of the first Overlay Stuff source in  */
/* a scene (same active-child pattern Stream Shower uses for its     */
/* browser child). Looped, so it keeps playing for long countdowns.  */
/* No Qt Multimedia, no new dependency: OBS's FFmpeg decodes the     */
/* file (MP3, WAV, OGG, FLAC, M4A, AAC...).                          */
/*                                                                   */
/* All music start/stop runs on the UI thread only (Controls window  */
/* button handlers and its 100ms refresh timer) - never from the     */
/* graphics thread's video_tick.                                     */
/* ------------------------------------------------------------------ */

static obs_source_t *g_musicSource = nullptr;
static obs_source_t *g_musicParent = nullptr; /* addref'd */
static std::mutex g_musicMutex;

struct FirstOverlayCtx {
	obs_source_t *found = nullptr;
};

static bool enumFirstOverlaySource(void *param, obs_source_t *source)
{
	FirstOverlayCtx *ctx = (FirstOverlayCtx *)param;
	const char *id = obs_source_get_id(source);
	if (id && strcmp(id, "overlay_stuff") == 0) {
		ctx->found = obs_source_get_ref(source);
		return false; /* stop enumerating */
	}
	return true;
}

obs_source_t *findFirstOverlaySource()
{
	FirstOverlayCtx ctx;
	obs_enum_sources(enumFirstOverlaySource, &ctx);
	return ctx.found; /* addref'd, or nullptr */
}

void stopCountdownMusic()
{
	std::lock_guard<std::mutex> lock(g_musicMutex);
	if (g_musicSource) {
		if (g_musicParent)
			obs_source_remove_active_child(g_musicParent, g_musicSource);
		obs_source_release(g_musicSource);
		g_musicSource = nullptr;
	}
	if (g_musicParent) {
		obs_source_release(g_musicParent);
		g_musicParent = nullptr;
	}
}

bool countdownMusicPlaying()
{
	std::lock_guard<std::mutex> lock(g_musicMutex);
	return g_musicSource != nullptr;
}

void startCountdownMusic()
{
	QString path;
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		path = g_state.countdownMusicPath;
	}
	if (path.isEmpty())
		return; /* no music picked: countdown runs silent */
	stopCountdownMusic();
	obs_source_t *parent = findFirstOverlaySource();
	if (!parent)
		return; /* no source in any scene: nothing to attach to */
	obs_data_t *msettings = obs_data_create();
	obs_data_set_bool(msettings, "is_local_file", true);
	obs_data_set_string(msettings, "local_file", path.toUtf8());
	obs_data_set_bool(msettings, "looping", true);
	obs_data_set_bool(msettings, "restart_on_activate", true);
	obs_data_set_bool(msettings, "close_when_inactive", false);
	obs_data_set_bool(msettings, "clear_on_media_end", false);
	obs_data_set_bool(msettings, "hw_decode", false);
	obs_source_t *music = obs_source_create_private(
		"ffmpeg_source", "Overlay Stuff Countdown Music", msettings);
	obs_data_release(msettings);
	if (!music) {
		blog(LOG_ERROR, "Overlay Stuff: could not create countdown music source");
		obs_source_release(parent);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_musicMutex);
		g_musicSource = music;
		g_musicParent = parent; /* already addref'd */
		obs_source_add_active_child(parent, music);
	}
	blog(LOG_INFO, "Overlay Stuff: countdown music playing");
}

void stopCountdown()
{
	if (!hasOverlaySource()) {
		stopCountdownMusic();
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		g_state.countdownRunning = false;
		g_state.countdownDone = false;
		g_state.countdownTotalSec = 0;
	}
	stopCountdownMusic();
}

void loadCountdownMusicPath()
{
	config_t *cfg = obs_frontend_get_global_config();
	if (!cfg)
		return;
	const char *path = config_get_string(cfg, "OverlayStuff", "CountdownMusic");
	if (path && *path) {
		std::lock_guard<std::mutex> lock(g_state.mutex);
		g_state.countdownMusicPath = QString(path);
	}
}

void saveCountdownMusicPath(const QString &path)
{
	config_t *cfg = obs_frontend_get_global_config();
	if (!cfg)
		return;
	config_set_string(cfg, "OverlayStuff", "CountdownMusic", path.toUtf8());
	config_save(cfg);
}

/* ------------------------------------------------------------------ */
/* Star drawing (vector star path — stars are drawn, pfps are images)  */
/* ------------------------------------------------------------------ */

void drawStarPath(QPainter &p, double cx, double cy, double rOuter, double rInner)
{
	QPainterPath path;
	for (int i = 0; i < 10; i++) {
		double r = (i % 2 == 0) ? rOuter : rInner;
		double a = -3.141592653589793 / 2.0 + i * 3.141592653589793 / 5.0;
		double x = cx + r * std::cos(a);
		double y = cy + r * std::sin(a);
		if (i == 0)
			path.moveTo(x, y);
		else
			path.lineTo(x, y);
	}
	path.closeSubpath();
	p.drawPath(path);
}

/* Approved pfp images (plugin/data/jason.png / lucia.png).
 * Loaded once via obs_module_file() and cached. The names are
 * already built into the images - no text is drawn with them. */
QImage loadPortraitImage(bool isLucia)
{
	static QImage jasonImg;
	static QImage luciaImg;
	static bool jasonTried = false;
	static bool luciaTried = false;
	QImage &cached = isLucia ? luciaImg : jasonImg;
	bool &tried = isLucia ? luciaTried : jasonTried;
	if (tried)
		return cached;
	tried = true;
	char *path = obs_module_file(isLucia ? "lucia.png" : "jason.png");
	if (!path) {
		blog(LOG_ERROR, "Overlay Stuff: could not find pfp data file");
		return cached;
	}
	if (!cached.load(path))
		blog(LOG_ERROR, "Overlay Stuff: could not load pfp image %s", path);
	bfree(path);
	return cached;
}

/* ------------------------------------------------------------------ */
/* Frame builder: returns an empty QImage when nothing should show    */
/* ------------------------------------------------------------------ */

QString formatHMS(int totalSec)
{
	if (totalSec < 0)
		totalSec = 0;
	int h = totalSec / 3600;
	int m = (totalSec % 3600) / 60;
	int s = totalSec % 60;
	return QString("%1:%2:%3")
		.arg(h, 2, 10, QChar('0'))
		.arg(m, 2, 10, QChar('0'))
		.arg(s, 2, 10, QChar('0'));
}

double easeInOut(double t)
{
	if (t < 0.0)
		t = 0.0;
	if (t > 1.0)
		t = 1.0;
	return t * t * (3.0 - 2.0 * t);
}

/* Fly position/scale for a character: bottom-right (small) ->
 * centre (full) -> bottom-right (small). Returns false when the
 * animation is over. */
bool flyTransform(const FlyAnim &anim, double &outX, double &outY, double &outScale)
{
	if (!anim.active)
		return false;
	double t = secondsSince(anim.start);
	double total = FLY_IN_SEC + HOLD_SEC + FLY_OUT_SEC;
	if (t >= total)
		return false;
	const double startX = 1560.0, startY = 820.0, startScale = 0.35;
	const double centreX = 960.0, centreY = 540.0, centreScale = 1.0;
	if (t < FLY_IN_SEC) {
		double k = easeInOut(t / FLY_IN_SEC);
		outX = startX + (centreX - startX) * k;
		outY = startY + (centreY - startY) * k;
		outScale = startScale + (centreScale - startScale) * k;
	} else if (t < FLY_IN_SEC + HOLD_SEC) {
		outX = centreX;
		outY = centreY;
		outScale = centreScale;
	} else {
		double k = easeInOut((t - FLY_IN_SEC - HOLD_SEC) / FLY_OUT_SEC);
		outX = centreX + (startX - centreX) * k;
		outY = centreY + (startY - centreY) * k;
		outScale = centreScale + (startScale - centreScale) * k;
	}
	return true;
}

void drawCentredText(QPainter &p, const QString &text, const QRectF &rect, int pixelSize,
		     const QColor &colour, bool bold = true)
{
	QFont font("Arial", pixelSize, bold ? QFont::Bold : QFont::Normal);
	p.setFont(font);
	p.setPen(colour);
	p.drawText(rect, Qt::AlignCenter, text);
}

QImage buildFrame(int type)
{
	/* Snapshot the shared state under one lock, then draw unlocked. */
	FlyAnim jason, lucia, stars;
	int starsFilled = 0;
	bool cdRunning = false, cdDone = false;
	int cdRemaining = 0;
	Clock::time_point cdDoneAt;
	bool timerRunning = false;
	double timerSec = 0.0;
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		jason = g_state.jason;
		lucia = g_state.lucia;
		stars = g_state.stars;
		starsFilled = g_state.starsFilled;
		cdRunning = g_state.countdownRunning;
		cdDone = g_state.countdownDone;
		cdDoneAt = g_state.countdownDoneAt;
		if (cdRunning) {
			double left = std::chrono::duration<double>(g_state.countdownEnd - Clock::now()).count();
			cdRemaining = (int)std::ceil(left);
			if (cdRemaining <= 0) {
				/* Handled by the caller through the state
				 * below; here just clamp for display. */
				cdRemaining = 0;
			}
		}
		timerRunning = g_state.timerRunning;
		timerSec = g_state.timerAccumSec;
		if (timerRunning)
			timerSec += secondsSince(g_state.timerStart);
	}

	QImage img(OVERLAY_WIDTH, OVERLAY_HEIGHT, QImage::Format_ARGB32);
	img.fill(QColor(0, 0, 0, 0));
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing, true);

	if (type == TYPE_JASON || type == TYPE_LUCIA) {
		bool isLucia = (type == TYPE_LUCIA);
		FlyAnim anim = isLucia ? lucia : jason;
		double x = 0, y = 0, scale = 1;
		if (!flyTransform(anim, x, y, scale))
			return QImage(); /* nothing to show */
		QImage pfp = loadPortraitImage(isLucia);
		if (pfp.isNull())
			return QImage(); /* pfp image missing: draw nothing */
		p.save();
		p.translate(x, y);
		p.scale(scale, scale);
		/* Pfp image, 420px across at full scale. The name is
		 * already built into the image - no text is drawn. */
		p.drawImage(QRectF(-210, -210, 420, 420), pfp);
		p.restore();
		return img;
	}

	if (type == TYPE_STARS) {
		if (!stars.active)
			return QImage();
		if (secondsSince(stars.start) >= STARS_SEC)
			return QImage(); /* exactly 1 second, then gone */
		double cx0 = 960.0 - 5 * 110.0 / 2.0 - 45.0;
		for (int i = 0; i < 6; i++) {
			double cx = cx0 + i * 110.0 + 45.0;
			double cy = 540.0;
			bool filled = i < starsFilled;
			p.setPen(QPen(QColor(255, 215, 0), 6));
			p.setBrush(filled ? QColor(255, 215, 0) : QColor(0, 0, 0, 0));
			drawStarPath(p, cx, cy, 48, 20);
		}
		return img;
	}

	if (type == TYPE_COUNTDOWN) {
		if (!cdRunning && !cdDone)
			return QImage();
		if (cdDone && secondsSince(cdDoneAt) >= COUNTDOWN_DONE_SEC)
			return QImage();
		int show = cdDone ? 0 : cdRemaining;
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 160));
		p.drawRoundedRect(QRectF(660, 440, 600, 200), 24, 24);
		drawCentredText(p, formatHMS(show), QRectF(660, 440, 600, 200), 110,
				QColor(255, 255, 255));
		return img;
	}

	if (type == TYPE_TIMER) {
		if (!timerRunning && timerSec <= 0.0)
			return QImage();
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 160));
		p.drawRoundedRect(QRectF(660, 440, 600, 200), 24, 24);
		drawCentredText(p, formatHMS((int)timerSec), QRectF(660, 440, 600, 200), 110,
				QColor(255, 255, 255));
		return img;
	}

	return QImage();
}

} // namespace

namespace {

/* ------------------------------------------------------------------ */
/* Overlay Stuff source                                              */
/* ------------------------------------------------------------------ */

struct OverlayData {
	obs_source_t *source = nullptr;
	int type = TYPE_JASON;
	gs_texture_t *tex = nullptr;
	QString lastKey; /* rebuild the texture only when this changes */
};

QString frameKey(int type)
{
	/* Quantise so the texture is rebuilt only when the picture
	 * actually changes: 1/30s for the fly/star animations,
	 * 1s for countdown / timer text. */
	FlyAnim jason, lucia, stars;
	bool cdRunning = false, cdDone = false;
	bool timerRunning = false;
	double timerSec = 0.0;
	int cdRemaining = 0;
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		jason = g_state.jason;
		lucia = g_state.lucia;
		stars = g_state.stars;
		cdRunning = g_state.countdownRunning;
		cdDone = g_state.countdownDone;
		if (cdRunning) {
			double left = std::chrono::duration<double>(g_state.countdownEnd - Clock::now()).count();
			cdRemaining = (int)std::ceil(left);
			if (cdRemaining <= 0)
				cdRemaining = 0;
		}
		timerRunning = g_state.timerRunning;
		timerSec = g_state.timerAccumSec;
		if (timerRunning)
			timerSec += secondsSince(g_state.timerStart);
	}
	if (type == TYPE_JASON || type == TYPE_LUCIA) {
		FlyAnim anim = (type == TYPE_LUCIA) ? lucia : jason;
		if (!anim.active)
			return QString("none");
		int tick = (int)(secondsSince(anim.start) * 30.0);
		return QString("fly:%1").arg(tick);
	}
	if (type == TYPE_STARS) {
		if (!stars.active)
			return QString("none");
		int tick = (int)(secondsSince(stars.start) * 30.0);
		return QString("stars:%1").arg(tick);
	}
	if (type == TYPE_COUNTDOWN) {
		if (!cdRunning && !cdDone)
			return QString("none");
		return QString("cd:%1:%2").arg(cdDone ? 1 : 0).arg(cdRemaining);
	}
	if (type == TYPE_TIMER) {
		if (!timerRunning && timerSec <= 0.0)
			return QString("none");
		return QString("timer:%1").arg((int)timerSec);
	}
	return QString("none");
}

void overlay_tick_state()
{
	/* Countdown expiry: flip to "done" once, so the source shows
	 * 00:00:00 for COUNTDOWN_DONE_SEC and then hides. Runs from
	 * video_tick (UI-safe, graphics thread in OBS) and is guarded
	 * so it only fires once per countdown. */
	std::lock_guard<std::mutex> lock(g_state.mutex);
	if (g_state.countdownRunning &&
	    Clock::now() >= g_state.countdownEnd) {
		g_state.countdownRunning = false;
		g_state.countdownDone = true;
		g_state.countdownDoneAt = Clock::now();
	}
	/* Expire finished fly / star animations so they stop drawing. */
	double total = FLY_IN_SEC + HOLD_SEC + FLY_OUT_SEC;
	if (g_state.jason.active && secondsSince(g_state.jason.start) >= total)
		g_state.jason.active = false;
	if (g_state.lucia.active && secondsSince(g_state.lucia.start) >= total)
		g_state.lucia.active = false;
	if (g_state.stars.active && secondsSince(g_state.stars.start) >= STARS_SEC)
		g_state.stars.active = false;
}

static const char *overlay_get_name(void *)
{
	return "Overlay Stuff";
}

static void *overlay_create(obs_data_t *settings, obs_source_t *source)
{
	OverlayData *d = new OverlayData();
	d->source = source;
	const char *t = obs_data_get_string(settings, "overlay_type");
	d->type = t ? atoi(t) : TYPE_JASON;
	if (d->type < TYPE_JASON || d->type > TYPE_TIMER)
		d->type = TYPE_JASON;
	return d;
}

static void overlay_destroy(void *data)
{
	OverlayData *d = (OverlayData *)data;
	if (d->tex)
		gs_texture_destroy(d->tex);
	delete d;
}

static uint32_t overlay_get_width(void *)
{
	return OVERLAY_WIDTH;
}

static uint32_t overlay_get_height(void *)
{
	return OVERLAY_HEIGHT;
}

static void overlay_update(void *data, obs_data_t *settings)
{
	OverlayData *d = (OverlayData *)data;
	const char *t = obs_data_get_string(settings, "overlay_type");
	int type = t ? atoi(t) : TYPE_JASON;
	if (type < TYPE_JASON || type > TYPE_TIMER)
		type = TYPE_JASON;
	if (type != d->type) {
		d->type = type;
		d->lastKey.clear();
	}
}

static void overlay_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "overlay_type", "0");
}

static void overlay_video_tick(void *data, float)
{
	(void)data;
	overlay_tick_state();
}

static void overlay_video_render(void *data, gs_effect_t *)
{
	OverlayData *d = (OverlayData *)data;
	QString key = frameKey(d->type);
	if (key == "none") {
		d->lastKey = key;
		return; /* transparent - draw nothing */
	}
	if (key != d->lastKey) {
		QImage img = buildFrame(d->type);
		if (img.isNull()) {
			d->lastKey = key;
			return;
		}
		if (!d->tex) {
			d->tex = gs_texture_create(OVERLAY_WIDTH, OVERLAY_HEIGHT, GS_BGRA, 1,
						   nullptr, GS_DYNAMIC);
		}
		if (d->tex) {
			/* QImage Format_ARGB32 is BGRA byte order on
			 * little-endian, matching GS_BGRA. */
			gs_texture_set_image(d->tex, img.constBits(),
					     (uint32_t)img.bytesPerLine(), false);
		}
		d->lastKey = key;
	}
	if (d->tex)
		obs_source_draw(d->tex, 0, 0, OVERLAY_WIDTH, OVERLAY_HEIGHT, false);
}

/* Enumerate the countdown music source as an active child, so OBS
 * core propagates show / hide / activate / deactivate from the
 * Overlay Stuff source to it (same pattern as Stream Shower's
 * browser child). Without this, add_active_child only covers the
 * show state at create time. */
static void overlay_enum_active_sources(void *data, obs_source_enum_proc_t enum_callback, void *param)
{
	OverlayData *d = (OverlayData *)data;
	if (!d || !d->source)
		return;
	std::lock_guard<std::mutex> lock(g_musicMutex);
	if (g_musicSource && g_musicParent && d->source == g_musicParent)
		enum_callback(d->source, g_musicSource, param);
}

void openControlsWindow();

static bool openControlsClicked(obs_properties_t *, obs_property_t *, void *)
{
	openControlsWindow();
	return true;
}

static obs_properties_t *overlay_get_properties(void *data)
{
	(void)data;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *info = obs_properties_add_text(
		props, "info",
		"Overlay Stuff - GTA 6 kit. Pick which overlay this source shows, "
		"then control it from Tools > Overlay Stuff Controls. "
		"If a source is not in any scene, its buttons in the control window "
		"are still clickable but do nothing.",
		OBS_TEXT_INFO);
	(void)info;
	obs_property_t *type = obs_properties_add_list(
		props, "overlay_type", "Overlay type", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(type, "Jason", "0");
	obs_property_list_add_string(type, "Lucia", "1");
	obs_property_list_add_string(type, "Stars", "2");
	obs_property_list_add_string(type, "Countdown", "3");
	obs_property_list_add_string(type, "Timer", "4");
	obs_properties_add_button2(props, "open_controls", "Open Overlay Stuff Controls",
				   openControlsClicked, data);
	return props;
}

} // namespace

namespace {

/* ------------------------------------------------------------------ */
/* Overlay Stuff Controls pop-out window (Tools > Overlay Stuff      */
/* Controls). Same proven pattern as Stream Shower's Stream Watcher:  */
/* separate top-level window, NOT a dock, created once at module     */
/* load and kept hidden; closing it only hides it.                   */
/* ------------------------------------------------------------------ */

class OverlayControlsWindow : public QWidget {
	/* No Q_OBJECT on purpose: connects use lambdas, so no moc step
	 * is needed. */
	QSpinBox *hrSpin = nullptr;
	QSpinBox *minSpin = nullptr;
	QSpinBox *secSpin = nullptr;
	QLabel *countdownLabel = nullptr;
	QLabel *timerLabel = nullptr;
	QLineEdit *musicPathEdit = nullptr;
	QLabel *musicStatusLabel = nullptr;
	QTimer *refreshTimer = nullptr;

public:
	OverlayControlsWindow(QWidget *parent = nullptr) : QWidget(parent)
	{
		setWindowTitle("Overlay Stuff Controls");
		setWindowFlags(Qt::Window);
		resize(420, 640);
		QVBoxLayout *layout = new QVBoxLayout(this);
		layout->setContentsMargins(10, 10, 10, 10);

		/* --- Character buttons --- */
		QGroupBox *charBox = new QGroupBox("Character", this);
		QHBoxLayout *charRow = new QHBoxLayout(charBox);
		QPushButton *jasonBtn = new QPushButton("Jason", this);
		QPushButton *luciaBtn = new QPushButton("Lucia", this);
		charRow->addWidget(jasonBtn);
		charRow->addWidget(luciaBtn);
		layout->addWidget(charBox);
		connect(jasonBtn, &QPushButton::clicked, this, []() {
			triggerFly(g_state.jason);
		});
		connect(luciaBtn, &QPushButton::clicked, this, []() {
			triggerFly(g_state.lucia);
		});

		/* --- Stars 0-6 --- */
		QGroupBox *starsBox = new QGroupBox("Stars (0-6)", this);
		QHBoxLayout *starsRow = new QHBoxLayout(starsBox);
		for (int n = 0; n <= 6; n++) {
			QPushButton *b = new QPushButton(QString::number(n), this);
			starsRow->addWidget(b);
			connect(b, &QPushButton::clicked, this, [n]() { triggerStars(n); });
		}
		layout->addWidget(starsBox);

		/* --- Countdown --- */
		QGroupBox *cdBox = new QGroupBox("Countdown", this);
		QVBoxLayout *cdLayout = new QVBoxLayout(cdBox);
		QHBoxLayout *cdRow = new QHBoxLayout();
		hrSpin = new QSpinBox(this);
		hrSpin->setRange(0, 60);
		hrSpin->setPrefix("Hr ");
		minSpin = new QSpinBox(this);
		minSpin->setRange(0, 60);
		minSpin->setPrefix("Min ");
		secSpin = new QSpinBox(this);
		secSpin->setRange(0, 60);
		secSpin->setPrefix("Sec ");
		cdRow->addWidget(hrSpin);
		cdRow->addWidget(minSpin);
		cdRow->addWidget(secSpin);
		cdLayout->addLayout(cdRow);
		/* Locked rule: Hr = 60 locks Min and Sec at 0. */
		connect(hrSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
			[this](int v) {
				if (v >= 60) {
					minSpin->setValue(0);
					secSpin->setValue(0);
					minSpin->setEnabled(false);
					secSpin->setEnabled(false);
				} else {
					minSpin->setEnabled(true);
					secSpin->setEnabled(true);
				}
			});
		QPushButton *cdStart = new QPushButton("Start Countdown", this);
		QPushButton *cdStop = new QPushButton("Stop Countdown", this);
		QHBoxLayout *cdBtnRow = new QHBoxLayout();
		cdBtnRow->addWidget(cdStart);
		cdBtnRow->addWidget(cdStop);
		cdLayout->addLayout(cdBtnRow);
		countdownLabel = new QLabel("00:00:00", this);
		countdownLabel->setAlignment(Qt::AlignCenter);
		cdLayout->addWidget(countdownLabel);
		/* Countdown music: pick a file, it plays while the
		 * countdown runs and stops when it ends or is stopped.
		 * Looped, so it keeps playing for long countdowns. */
		QLabel *musicTitle = new QLabel("Countdown music", this);
		cdLayout->addWidget(musicTitle);
		QHBoxLayout *musicRow = new QHBoxLayout();
		musicPathEdit = new QLineEdit(this);
		musicPathEdit->setReadOnly(true);
		musicPathEdit->setPlaceholderText("No music picked");
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			musicPathEdit->setText(g_state.countdownMusicPath);
		}
		QPushButton *musicPick = new QPushButton("Pick music...", this);
		musicRow->addWidget(musicPathEdit);
		musicRow->addWidget(musicPick);
		cdLayout->addLayout(musicRow);
		musicStatusLabel = new QLabel("", this);
		musicStatusLabel->setWordWrap(true);
		cdLayout->addWidget(musicStatusLabel);
		layout->addWidget(cdBox);
		connect(cdStart, &QPushButton::clicked, this, [this]() {
			int total = hrSpin->value() * 3600 + minSpin->value() * 60 +
				    secSpin->value();
			if (total <= 0)
				return;
			triggerCountdown(total);
			startCountdownMusic();
		});
		connect(cdStop, &QPushButton::clicked, this, []() { stopCountdown(); });
		connect(musicPick, &QPushButton::clicked, this, [this]() {
			QString file = QFileDialog::getOpenFileName(
				this, "Pick countdown music", QString(),
				"Music (*.mp3 *.wav *.ogg *.flac *.m4a *.aac *.wma);;All files (*.*)");
			if (file.isEmpty())
				return;
			{
				std::lock_guard<std::mutex> lock(g_state.mutex);
				g_state.countdownMusicPath = file;
			}
			saveCountdownMusicPath(file);
			musicPathEdit->setText(file);
			/* If music is already playing for a running
			 * countdown, switch to the new file straight away. */
			if (countdownMusicPlaying())
				startCountdownMusic();
		});

		/* --- Timer (count-up) --- */
		QGroupBox *timerBox = new QGroupBox("Timer", this);
		QVBoxLayout *timerLayout = new QVBoxLayout(timerBox);
		QHBoxLayout *timerRow = new QHBoxLayout();
		QPushButton *tStart = new QPushButton("Start", this);
		QPushButton *tStop = new QPushButton("Stop", this);
		QPushButton *tReset = new QPushButton("Reset", this);
		timerRow->addWidget(tStart);
		timerRow->addWidget(tStop);
		timerRow->addWidget(tReset);
		timerLayout->addLayout(timerRow);
		timerLabel = new QLabel("00:00:00", this);
		timerLabel->setAlignment(Qt::AlignCenter);
		timerLayout->addWidget(timerLabel);
		layout->addWidget(timerBox);
		connect(tStart, &QPushButton::clicked, this, []() {
			if (!hasOverlaySource())
				return;
			std::lock_guard<std::mutex> lock(g_state.mutex);
			if (!g_state.timerRunning) {
				g_state.timerRunning = true;
				g_state.timerStart = Clock::now();
			}
		});
		connect(tStop, &QPushButton::clicked, this, []() {
			if (!hasOverlaySource())
				return;
			std::lock_guard<std::mutex> lock(g_state.mutex);
			if (g_state.timerRunning) {
				g_state.timerAccumSec += secondsSince(g_state.timerStart);
				g_state.timerRunning = false;
			}
		});
		connect(tReset, &QPushButton::clicked, this, []() {
			if (!hasOverlaySource())
				return;
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.timerRunning = false;
			g_state.timerAccumSec = 0.0;
		});

		QLabel *note = new QLabel(
			"If an Overlay Stuff source is not in any scene, these buttons "
			"are still clickable but do nothing.",
			this);
		note->setWordWrap(true);
		layout->addWidget(note);
		layout->addStretch(1);

		refreshTimer = new QTimer(this);
		refreshTimer->setInterval(100);
		connect(refreshTimer, &QTimer::timeout, this, [this]() { refreshLabels(); });
		refreshTimer->start();
		refreshLabels();
	}

protected:
	void closeEvent(QCloseEvent *event) override
	{
		event->ignore();
		hide();
	}

private:
	void refreshLabels()
	{
		bool shouldStopMusic = false;
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			if (g_state.countdownRunning) {
				double left = std::chrono::duration<double>(g_state.countdownEnd - Clock::now())
						      .count();
				countdownLabel->setText(formatHMS((int)std::ceil(std::max(0.0, left))));
			} else if (g_state.countdownDone) {
				countdownLabel->setText("00:00:00");
				/* Countdown just ended: stop the music.
				 * (Called from the UI-thread refresh timer,
				 * never from the graphics thread.) */
				shouldStopMusic = true;
			} else {
				countdownLabel->setText(formatHMS(g_state.countdownTotalSec));
			}
			double t = g_state.timerAccumSec;
			if (g_state.timerRunning)
				t += secondsSince(g_state.timerStart);
			timerLabel->setText(formatHMS((int)t));
		}
		if (shouldStopMusic)
			stopCountdownMusic();
		bool playing = countdownMusicPlaying();
		musicStatusLabel->setText(playing ? "Music: playing"
						  : "Music: stopped");
	}
};

static QWidget *controlsWindow = nullptr;

void openControlsWindow()
{
	if (!controlsWindow)
		controlsWindow = new OverlayControlsWindow();
	controlsWindow->show();
	controlsWindow->raise();
	controlsWindow->activateWindow();
}

static bool toolsMenuAdded = false;

static void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event != OBS_FRONTEND_EVENT_FINISHED_LOADING || toolsMenuAdded)
		return;
	toolsMenuAdded = true;
	obs_frontend_add_tools_menu_item("Overlay Stuff Controls",
					 [](void *) { openControlsWindow(); }, nullptr);
}

} // namespace

bool obs_module_load(void)
{
	/* Field-by-field init (C++17: no designated initializers). */
	static struct obs_source_info info;
	memset(&info, 0, sizeof(info));
	info.id = "overlay_stuff";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = overlay_get_name;
	info.create = overlay_create;
	info.destroy = overlay_destroy;
	info.get_width = overlay_get_width;
	info.get_height = overlay_get_height;
	info.get_defaults = overlay_get_defaults;
	info.get_properties = overlay_get_properties;
	info.update = overlay_update;
	info.video_tick = overlay_video_tick;
	info.video_render = overlay_video_render;
	info.enum_active_sources = overlay_enum_active_sources;
	info.icon_type = OBS_ICON_TYPE_CUSTOM;
	obs_register_source(&info);

	/* Pop-out controls window, created now and kept HIDDEN (same
	 * pattern as Stream Shower's Watcher). Open from Tools >
	 * Overlay Stuff Controls, or the button in the source
	 * properties. */
	loadCountdownMusicPath();
	controlsWindow = new OverlayControlsWindow();
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	blog(LOG_INFO, "Overlay Stuff loaded (source + Controls window, Tools > Overlay Stuff Controls)");
	return true;
}

void obs_module_unload(void)
{
	stopCountdownMusic();
	controlsWindow = nullptr;
}
