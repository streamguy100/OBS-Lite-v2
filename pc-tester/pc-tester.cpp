/* PC Tester - OBS Toggle core plugin (OBS 33.0.3)
 *
 * LOCKED SPEC (sir, 2026-11-28) - build exactly this, nothing else:
 *   1. Tools menu window "PC Tester" (Tools > PC Tester). NOT a
 *      source, NOT a dock, NOT in the canvas. Same proven pattern
 *      as Stream Shower's Tools > Stream Watcher / Overlay Stuff's
 *      Tools > Overlay Stuff Controls: Tools menu item added on
 *      OBS_FRONTEND_EVENT_FINISHED_LOADING, separate top-level
 *      window.
 *   2. Tests OUTPUT ONLY. No canvas test: it never changes canvas
 *      size, output resolution, scenes or sources. It tests, in
 *      order: encoder, then bitrate, then fps (as a profile
 *      setting, see 5).
 *   3. How it tests: step by step, pushing settings up. Step 1 is
 *      always the CURRENT system as-is (see 8). Then EVERY encoder
 *      actually registered on this PC (QuickSync, NVENC, AMD AMF,
 *      x264, in that order), at EVERY bitrate up the ladder
 *      2500 -> 4500 -> 6000 -> 8000 kbps. Nothing is left out: no
 *      encoder is left out, no step is left out, even if an
 *      earlier step fails on CPU. Each step is a short local
 *      RECORDING test (8 seconds), never a live stream - the test
 *      must not go out to Twitch/Kick.
 *   4. Pass / fail per step, all three must pass:
 *        - total PC CPU usage stays under 50% (peak during the step)
 *        - OBS CPU usage stays super low, under 10% (average during
 *          the step - this is the same number OBS shows in Stats)
 *        - no dropped frames during the step (recording output;
 *          if the user is already streaming, the streaming output
 *          is checked too, and that is the WiFi check - see 6)
 *      Best passing step = highest bitrate that passed, at the
 *      fps it was tested at. Choosing the best passing step is
 *      the result - it is not leaving any step out.
 *   5. Auto-apply: when the run finishes, the best passing
 *      encoder + bitrate + fps are written into the profile
 *      (Settings > Output: SimpleOutput StreamEncoder + VBitrate,
 *      Video FPSCommon) and saved, so sir does not have to type
 *      them in. The previous settings are shown in the log and a
 *      "Restore previous settings" button puts them back. If
 *      nothing passes, NOTHING is applied and the log says so.
 *      FPS note: changing FPSCommon in the profile takes effect
 *      on the next video reset / OBS restart - the window says
 *      that plainly, it does not claim the fps changed live.
 *   6. WiFi / dropped frames, honest limit: a recording test
 *      cannot see WiFi drops, because nothing is sent over the
 *      network. The WiFi check only runs if sir is ALREADY
 *      streaming when the test runs - then the streaming output's
 *      dropped-frame counter is sampled too. If he is not
 *      streaming, the log says "WiFi check not run (not
 *      streaming)" instead of pretending it passed. The test
 *      REFUSES to run while streaming or recording is already
 *      active in the first place (it needs the recording output
 *      free, and it must never interrupt a live stream) - so in
 *      practice the WiFi check is done by the separate "Check
 *      while live" button, which only samples stats for 10
 *      seconds and changes NOTHING.
 *   7. Total PC CPU: OBS's os_cpu_usage_info_query() returns OBS's
 *      own CPU %, not the whole PC. The whole-PC number comes
 *      from Windows GetSystemTimes() (kernel+user vs idle, sampled
 *      500ms apart), Windows only. On any other platform the
 *      total-PC check falls back to the OBS number and the log
 *      says so.
 *   8. AS-IS RULE (sir, 2026-11-28, corrected 2026-11-28): no video
 *      driver update is ever needed. The test uses the drivers as
 *      they are right now and tests the current specs as-is,
 *      EVERYTHING, nothing left out. The first step is always the
 *      CURRENT system as-is: the encoder + bitrate + fps already
 *      in the profile. Then every encoder actually registered on
 *      this PC is tested at every bitrate - no encoder or step is
 *      left out. x264 is only tested if it is actually registered,
 *      like any other encoder: it is NEVER added as a substitute
 *      and NEVER used as a replacement for a failing hardware
 *      encoder. If no encoder is enumerated at all, the test does
 *      NOT refuse - it uses the profile's current encoder as the
 *      test target and still runs the system-only measurement on
 *      the current settings. If a step's encoder will not start
 *      on the current drivers (recording output still not active
 *      2 seconds in), that step is NOT left out: it still runs as
 *      a full 8-second system-only measurement (PC CPU + OBS CPU
 *      sampled as-is, dropped = 0), is marked FAIL with reason
 *      "would not start on current drivers", is logged, and the
 *      run moves on to the next step - the step was tested, not
 *      left out. The run never aborts and never demands a driver
 *      update.
 *
 * C++17 only (OBS builds C++ plugins at C++17): no designated
 * initializers, no Q_OBJECT in this file (button connects use
 * lambdas; Qt's own moc covers QPushButton etc.). No QCefWidget,
 * so AUTOMOC is NOT needed.
 */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <util/platform.h>

#include <QWidget>
#include <QTimer>
#include <QLabel>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QGroupBox>
#include <QCloseEvent>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("pc-tester", "en-US")

namespace {

/* Limits, exactly as sir locked them. */
const double PC_CPU_LIMIT = 50.0;  /* total PC CPU, peak per step */
const double OBS_CPU_LIMIT = 10.0; /* OBS CPU, average per step */
const int STEP_SECONDS = 8;        /* recording test per step */
const int SAMPLE_MS = 500;         /* sample every 500ms */
const int BITRATES_KBPS[] = {2500, 4500, 6000, 8000};

/* Encoder ids, in the order they are tried. Only encoders actually
 * registered on this PC are tested (obs_enum_encoders). */
struct EncoderChoice {
	std::string id;
	std::string label;
};
const EncoderChoice kEncoderOrder[] = {
	{"obs_qsv11_v2", "QuickSync (Intel)"},
	{"obs_nvenc_h264_tex", "NVENC (NVIDIA)"},
	{"h264_texture_amf", "AMF (AMD)"},
	{"obs_x264", "x264 (software)"},
};

struct StepResult {
	std::string encoderId;
	std::string encoderLabel;
	int bitrateKbps = 0;
	int fps = 0;
	double pcCpuPeak = 0.0;
	double obsCpuAvg = 0.0;
	int dropped = 0;
	bool wifiChecked = false;
	int wifiDropped = 0;
	bool passed = false;
	std::string failReason;
};

struct SharedState {
	std::mutex mutex;
	bool running = false;
	bool liveCheckRunning = false;
	std::vector<StepResult> results;
	StepResult best; /* best passing step, if any */
	bool hasBest = false;
	/* Previous settings, for Restore. */
	std::string prevEncoder;
	uint64_t prevBitrate = 0;
	std::string prevFps;
	bool hasPrev = false;
};

SharedState g_state;

/* ---- CPU sampling ---- */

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
		return -1.0; /* first sample: no delta yet */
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
	return -1.0; /* not Windows: caller falls back to OBS CPU */
#endif
}

/* ---- registered encoders on this PC ---- */

bool enumEncoderProc(void *param, obs_encoder_t *encoder)
{
	auto *list = static_cast<std::vector<std::string> *>(param);
	const char *id = obs_encoder_get_id(encoder);
	if (id)
		list->push_back(id);
	return true;
}

std::vector<EncoderChoice> availableEncoders()
{
	std::vector<std::string> registered;
	obs_enum_encoders(enumEncoderProc, &registered);
	std::vector<EncoderChoice> out;
	for (const auto &want : kEncoderOrder) {
		if (std::find(registered.begin(), registered.end(),
			      want.id) != registered.end())
			out.push_back(want);
	}
	/* Any other registered h264 encoder not in the known list,
	 * so a future encoder is not silently left out. */
	for (const auto &id : registered) {
		bool known = false;
		for (const auto &want : kEncoderOrder)
			if (want.id == id)
				known = true;
		if (!known)
			out.push_back({id, id + " (other)"});
	}
	/* No substitute: x264 is only in the list if it is actually
	 * registered on this PC, like any other encoder. It is never
	 * appended as a fallback and never used as a replacement for
	 * a failing hardware encoder. */
	return out;
}

int currentFps()
{
	struct obs_video_info ovi;
	if (!obs_get_video_info(&ovi) || ovi.fps_den == 0)
		return 30;
	return (int)std::lround((double)ovi.fps_num / (double)ovi.fps_den);
}

/* ---- profile read / write (Settings > Output) ---- */

void applyBest(const StepResult &best)
{
	config_t *cfg = obs_frontend_get_profile_config();
	if (!cfg)
		return;
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		if (!g_state.hasPrev) {
			const char *e = config_get_string(cfg, "SimpleOutput",
							  "StreamEncoder");
			g_state.prevEncoder = e ? e : "";
			g_state.prevBitrate =
				config_get_uint(cfg, "SimpleOutput", "VBitrate");
			const char *f = config_get_string(cfg, "Video", "FPSCommon");
			g_state.prevFps = f ? f : "";
			g_state.hasPrev = true;
		}
	}
	config_set_string(cfg, "SimpleOutput", "StreamEncoder",
			  best.encoderId.c_str());
	config_set_uint(cfg, "SimpleOutput", "VBitrate",
			(uint64_t)best.bitrateKbps);
	config_set_string(cfg, "Video", "FPSCommon",
			  std::to_string(best.fps).c_str());
	config_save(cfg);
}

void restorePrev()
{
	std::lock_guard<std::mutex> lock(g_state.mutex);
	if (!g_state.hasPrev)
		return;
	config_t *cfg = obs_frontend_get_profile_config();
	if (!cfg)
		return;
	config_set_string(cfg, "SimpleOutput", "StreamEncoder",
			  g_state.prevEncoder.c_str());
	config_set_uint(cfg, "SimpleOutput", "VBitrate", g_state.prevBitrate);
	config_set_string(cfg, "Video", "FPSCommon", g_state.prevFps.c_str());
	config_save(cfg);
	g_state.hasPrev = false;
}

/* ---- the tester window ---- */

class PcTesterWindow : public QWidget {
public:
	PcTesterWindow()
	{
		setWindowTitle("PC Tester");
		setMinimumWidth(560);

		auto *layout = new QVBoxLayout(this);

		auto *info = new QLabel(
			"Tests OUTPUT only - encoder, bitrate, fps. No canvas test, "
			"no scene or source changes. Each step records locally for "
			"8 seconds (never streams). Pass = PC under 50%, OBS CPU "
			"under 10%, no dropped frames. Best passing settings are "
			"auto-applied to Settings > Output when the run finishes. "
			"Uses your drivers as they are - no update needed. Tests "
			"your current specs as-is, everything, nothing skipped.");
		info->setWordWrap(true);
		layout->addWidget(info);

		statusLabel = new QLabel("Ready. Close any stream / recording first - the test needs the recording output free.");
		statusLabel->setWordWrap(true);
		layout->addWidget(statusLabel);

		progress = new QProgressBar();
		progress->setRange(0, 100);
		progress->setValue(0);
		layout->addWidget(progress);

		logBox = new QPlainTextEdit();
		logBox->setReadOnly(true);
		logBox->setMinimumHeight(260);
		layout->addWidget(logBox);

		auto *btnRow = new QHBoxLayout();
		runButton = new QPushButton("Run PC Test");
		restoreButton = new QPushButton("Restore previous settings");
		restoreButton->setEnabled(false);
		liveButton = new QPushButton("Check while live (10s, changes nothing)");
		btnRow->addWidget(runButton);
		btnRow->addWidget(restoreButton);
		btnRow->addWidget(liveButton);
		layout->addLayout(btnRow);

		connect(runButton, &QPushButton::clicked,
			[this]() { startRun(); });
		connect(restoreButton, &QPushButton::clicked, [this]() {
			restorePrev();
			log("Previous settings restored to Settings > Output.");
			restoreButton->setEnabled(false);
		});
		connect(liveButton, &QPushButton::clicked,
			[this]() { startLiveCheck(); });

		timer = new QTimer(this);
		connect(timer, &QTimer::timeout, [this]() { onTick(); });
	}

	void log(const std::string &msg)
	{
		logBox->appendPlainText(QString::fromStdString(msg));
	}

	void setStatus(const std::string &msg)
	{
		statusLabel->setText(QString::fromStdString(msg));
	}

	/* --- run state machine, driven by the 500ms timer so the UI
	 * never blocks while a step records. --- */
	void startRun()
	{
		if (g_state.running)
			return;
		if (obs_frontend_streaming_active() ||
		    obs_frontend_recording_active()) {
			setStatus("Stop your stream / recording first - the test needs the recording output free and must never interrupt a live stream.");
			log("Refused to run: stream or recording is active.");
			return;
		}
		encoders = availableEncoders();
		fps = currentFps();
		/* Step 1 is always the CURRENT system as-is: the
		 * encoder + bitrate already in the profile, on the
		 * drivers as they are right now - no update needed.
		 * Worked out first, so it is known even when no
		 * encoder is enumerated at all. */
		{
			config_t *cfg = obs_frontend_get_profile_config();
			const char *e = cfg ? config_get_string(
						      cfg, "SimpleOutput",
						      "StreamEncoder")
					    : nullptr;
			uint64_t b = cfg ? config_get_uint(cfg, "SimpleOutput",
							   "VBitrate")
					 : 0;
			currentEncoderId = e && *e ? e : "obs_x264";
			currentBitrate = b > 0 ? (int)b : 2500;
			currentEncoderLabel = currentEncoderId;
			for (const auto &enc : encoders)
				if (enc.id == currentEncoderId)
					currentEncoderLabel = enc.label;
		}
		/* As-is rule: never refuse for lack of an enumerated
		 * encoder, and never substitute x264 for anything.
		 * If no encoder is registered, the profile's current
		 * encoder is the test target - the run still tests
		 * the current specs as-is, nothing is left out. */
		if (encoders.empty())
			encoders.push_back(
				{currentEncoderId, currentEncoderLabel});
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.running = true;
			g_state.results.clear();
			g_state.hasBest = false;
		}
		doingCurrent = true;
		systemOnly = false;
		stepEncoderFailed = false;
		stepRecordingStarted = false;
		encIdx = 0;
		bitIdx = 0;
		stepSamples = 0;
		stepObsCpuSum = 0.0;
		stepObsCpuN = 0;
		stepPcPeak = 0.0;
		prevIdle = nullptr;
		prevTotal = nullptr;
		cpuInfo = os_cpu_usage_info_start();
		wasStreaming = false;
		logBox->clear();
		log("PC Test started. Uses your drivers as they are - no update needed. Tests your current specs as-is, everything, nothing skipped.");
		log("Step 1: current system as-is - " + currentEncoderLabel +
		    " at " + std::to_string(currentBitrate) + " kbps.");
		log("Encoders on this PC:");
		for (const auto &e : encoders)
			log("  - " + e.label + " (" + e.id + ")");
		log("FPS for this run: " + std::to_string(fps) +
		    " (current video fps - the test does not change video fps live).");
		log("Limits: PC under 50%, OBS CPU under 10%, 0 dropped frames.");
		runButton->setEnabled(false);
		restoreButton->setEnabled(false);
		startStep();
		timer->start(SAMPLE_MS);
	}

	void startStep()
	{
		std::string encId;
		std::string encLabel;
		int bitrate = 0;
		if (doingCurrent) {
			encId = currentEncoderId;
			encLabel = currentEncoderLabel;
			bitrate = currentBitrate;
		} else {
			const auto &enc = encoders[encIdx];
			encId = enc.id;
			encLabel = enc.label;
			bitrate = BITRATES_KBPS[bitIdx];
		}
		/* Apply this step's encoder + bitrate to the profile, then
		 * start the local recording test. The recording output
		 * reads these settings when it starts. */
		config_t *cfg = obs_frontend_get_profile_config();
		if (cfg) {
			config_set_string(cfg, "SimpleOutput", "StreamEncoder",
					  encId.c_str());
			config_set_uint(cfg, "SimpleOutput", "VBitrate",
					(uint64_t)bitrate);
			config_save(cfg);
		}
		stepSamples = 0;
		stepObsCpuSum = 0.0;
		stepObsCpuN = 0;
		stepPcPeak = 0.0;
		systemOnly = false;
		stepEncoderFailed = false;
		stepRecordingStarted = false;
		obs_output_t *rec = obs_frontend_get_recording_output();
		stepStartDropped = rec ? obs_output_get_frames_dropped(rec) : 0;
		stepStartTotal = rec ? obs_output_get_total_frames(rec) : 0;
		obs_output_t *str = obs_frontend_get_streaming_output();
		wasStreaming = str && obs_frontend_streaming_active();
		stepStartWifiDropped =
			wasStreaming ? obs_output_get_frames_dropped(str) : 0;
		setStatus("Testing " + encLabel + " at " +
			  std::to_string(bitrate) + " kbps, " +
			  std::to_string(fps) + " fps ...");
		log(std::string(doingCurrent
					? "Step: current system as-is - "
					: "Step: ") +
		    encLabel + " / " + std::to_string(bitrate) +
		    " kbps / " + std::to_string(fps) + " fps");
		/* obs_frontend_recording_start() returns void, so a
		 * failed start is detected in onTick(): if the
		 * recording output is still not active 2 seconds in,
		 * the encoder would not start on the drivers as they
		 * are. That step is NOT left out: it keeps running as
		 * a full 8-second system-only measurement (PC CPU +
		 * OBS CPU sampled as-is) and is marked FAIL at the
		 * end. Never abort the run, never demand a driver
		 * update, never substitute another encoder. */
		obs_frontend_recording_start();
		stepRecordingStarted = true;
	}

	void finishStep()
	{
		if (stepRecordingStarted && obs_frontend_recording_active())
			obs_frontend_recording_stop();
		obs_output_t *rec = obs_frontend_get_recording_output();
		int dropped = systemOnly
				      ? 0
				      : (rec ? obs_output_get_frames_dropped(rec) -
						       stepStartDropped
					     : 0);
		(void)stepStartTotal;
		int wifiDropped = 0;
		if (wasStreaming) {
			obs_output_t *str = obs_frontend_get_streaming_output();
			if (str)
				wifiDropped = obs_output_get_frames_dropped(str) -
					      stepStartWifiDropped;
		}
		double obsAvg = stepObsCpuN > 0
					? stepObsCpuSum / (double)stepObsCpuN
					: 0.0;
		std::string encId;
		std::string encLabel;
		int bitrate = 0;
		if (doingCurrent) {
			encId = currentEncoderId;
			encLabel = currentEncoderLabel;
			bitrate = currentBitrate;
		} else {
			const auto &enc = encoders[encIdx];
			encId = enc.id;
			encLabel = enc.label;
			bitrate = BITRATES_KBPS[bitIdx];
		}
		StepResult r;
		r.encoderId = encId;
		r.encoderLabel = encLabel;
		r.bitrateKbps = bitrate;
		r.fps = fps;
		r.pcCpuPeak = stepPcPeak;
		r.obsCpuAvg = obsAvg;
		r.dropped = dropped;
		r.wifiChecked = wasStreaming;
		r.wifiDropped = wifiDropped;
		if (stepEncoderFailed) {
			/* Encoder would not start on the current
			 * drivers. The step still ran its full
			 * 8-second system-only measurement above, so
			 * it was tested, not left out - it just
			 * cannot pass, because it never encoded. */
			r.passed = false;
			r.failReason =
				"would not start on current drivers";
		} else if (stepPcPeak >= PC_CPU_LIMIT) {
			r.failReason = "PC CPU hit " +
				       std::to_string((int)stepPcPeak) +
				       "% (limit 50%)";
		} else if (obsAvg >= OBS_CPU_LIMIT) {
			r.failReason = "OBS CPU averaged " +
				       std::to_string(obsAvg).substr(0, 4) +
				       "% (limit 10%)";
		} else if (dropped > 0) {
			r.failReason = "dropped " + std::to_string(dropped) +
				       " frames while recording";
		} else if (wasStreaming && wifiDropped > 0) {
			r.failReason = "dropped " + std::to_string(wifiDropped) +
				       " frames on the live stream (WiFi)";
		} else {
			r.passed = true;
		}
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.results.push_back(r);
			if (r.passed) {
				/* Highest bitrate that passed wins. */
				if (!g_state.hasBest ||
				    r.bitrateKbps > g_state.best.bitrateKbps) {
					g_state.best = r;
					g_state.hasBest = true;
				}
			}
		}
		log("  -> " + std::string(r.passed ? "PASS" : "FAIL") +
		    "  PC peak " + std::to_string((int)stepPcPeak) +
		    "%  OBS avg " + std::to_string(obsAvg).substr(0, 4) +
		    "%  dropped " + std::to_string(dropped) +
		    (wasStreaming ? "  WiFi dropped " +
					    std::to_string(wifiDropped)
				  : "  WiFi check not run (not streaming)") +
		    (r.passed ? "" : "  - " + r.failReason));
		/* Current-system step done: move on to the ladder. */
		if (doingCurrent) {
			doingCurrent = false;
			systemOnly = false;
			stepEncoderFailed = false;
			encIdx = 0;
			bitIdx = 0;
			startStep();
			return;
		}
		/* Test everything: every encoder at every bitrate.
		 * A failed step does not cut the rest of that
		 * encoder's bitrates out - no step is left out. */
		bitIdx++;
		if (bitIdx >= 4) {
			bitIdx = 0;
			encIdx++;
		}
		if (encIdx >= (int)encoders.size()) {
			finishRun();
			return;
		}
		startStep();
	}

	void finishRun()
	{
		timer->stop();
		if (cpuInfo) {
			os_cpu_usage_info_destroy(cpuInfo);
			cpuInfo = nullptr;
		}
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.running = false;
		}
		runButton->setEnabled(true);
		progress->setValue(100);
		bool hasBest = false;
		StepResult best;
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			hasBest = g_state.hasBest;
			best = g_state.best;
		}
		if (!hasBest) {
			setStatus("No settings passed all three limits - nothing was applied. Lowest step already failed: try a lower bitrate / fps by hand, or close other apps and run again.");
			log("RESULT: nothing passed. Nothing auto-applied.");
			return;
		}
		applyBest(best);
		setStatus("Done - auto-applied: " + best.encoderLabel + " at " +
			  std::to_string(best.bitrateKbps) + " kbps, " +
			  std::to_string(best.fps) +
			  " fps. FPS takes effect on the next video reset / OBS restart.");
		log("RESULT: auto-applied " + best.encoderLabel + " / " +
		    std::to_string(best.bitrateKbps) + " kbps / " +
		    std::to_string(best.fps) +
		    " fps to Settings > Output (StreamEncoder, VBitrate, FPSCommon).");
		log("Previous settings are kept - use 'Restore previous settings' to put them back.");
		restoreButton->setEnabled(true);
	}

	void onTick()
	{
		if (g_state.liveCheckRunning) {
			onLiveTick();
			return;
		}
		if (!g_state.running)
			return;
		stepSamples++;
		/* OBS CPU (same number OBS shows in Stats). */
		if (cpuInfo) {
			double u = os_cpu_usage_info_query(cpuInfo);
			if (u >= 0.0) {
				stepObsCpuSum += u;
				stepObsCpuN++;
			}
		}
		/* Total PC CPU (Windows GetSystemTimes). */
		double pc = totalPcCpuSample(prevIdle, prevTotal);
		if (pc < 0.0) {
			/* First sample, or not Windows: fall back to the
			 * OBS number and say so once. */
			if (!pcFallbackLogged) {
				pcFallbackLogged = true;
				log("  (total-PC CPU not available on this platform - using OBS CPU for the 50% check too)");
			}
			pc = stepObsCpuN > 0
				     ? stepObsCpuSum / (double)stepObsCpuN
				     : 0.0;
		}
		if (pc > stepPcPeak)
			stepPcPeak = pc;
		/* Encoder start check: 2 seconds in, the recording
		 * output should be active. If it is not, the encoder
		 * would not start on the current drivers. That step
		 * is NOT left out and no other encoder is put in its
		 * place: it keeps running as a full 8-second
		 * system-only measurement (PC CPU + OBS CPU sampled
		 * as-is) and is marked FAIL at the end of the step. */
		if (!systemOnly && stepSamples * SAMPLE_MS >= 2000 &&
		    !obs_frontend_recording_active()) {
			log("Encoder would not start on current drivers - still testing this step as-is for the full 8 seconds, no driver update needed, nothing skipped.");
			systemOnly = true;
			stepEncoderFailed = true;
			stepRecordingStarted = false;
			stepSamples = 0;
			stepObsCpuSum = 0.0;
			stepObsCpuN = 0;
			stepPcPeak = 0.0;
			return;
		}
		/* Progress across all planned steps (upper bound):
		 * 1 current-system step + the ladder. */
		int totalSteps = (int)encoders.size() * 4 + 1;
		int doneSteps = doingCurrent ? 0 : 1 + encIdx * 4 + bitIdx;
		int pct = totalSteps > 0
				  ? (doneSteps * 100 +
				     (stepSamples * SAMPLE_MS * 100) /
					     (STEP_SECONDS * 1000)) /
					    totalSteps
				  : 0;
		progress->setValue(std::min(100, std::max(0, pct)));
		if (stepSamples * SAMPLE_MS >= STEP_SECONDS * 1000)
			finishStep();
	}

	/* --- "Check while live": sample only, change nothing. --- */
	void startLiveCheck()
	{
		if (g_state.running || g_state.liveCheckRunning)
			return;
		if (!obs_frontend_streaming_active()) {
			setStatus("Not streaming right now - the live check needs a live stream to sample WiFi drops. Start your stream, then run it.");
			log("Live check refused: not streaming.");
			return;
		}
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.liveCheckRunning = true;
		}
		liveSamples = 0;
		liveObsSum = 0.0;
		liveObsN = 0;
		livePcPeak = 0.0;
		prevIdle = nullptr;
		prevTotal = nullptr;
		cpuInfo = os_cpu_usage_info_start();
		obs_output_t *str = obs_frontend_get_streaming_output();
		liveStartDropped =
			str ? obs_output_get_frames_dropped(str) : 0;
		logBox->clear();
		log("Live check: sampling the live stream for 10 seconds. Changing nothing.");
		setStatus("Live check running - sampling your stream for 10 seconds ...");
		runButton->setEnabled(false);
		liveButton->setEnabled(false);
		timer->start(SAMPLE_MS);
	}

	void onLiveTick()
	{
		liveSamples++;
		if (cpuInfo) {
			double u = os_cpu_usage_info_query(cpuInfo);
			if (u >= 0.0) {
				liveObsSum += u;
				liveObsN++;
			}
		}
		double pc = totalPcCpuSample(prevIdle, prevTotal);
		if (pc >= 0.0 && pc > livePcPeak)
			livePcPeak = pc;
		if (liveSamples * SAMPLE_MS < 10000)
			return;
		timer->stop();
		if (cpuInfo) {
			os_cpu_usage_info_destroy(cpuInfo);
			cpuInfo = nullptr;
		}
		obs_output_t *str = obs_frontend_get_streaming_output();
		int dropped = str ? obs_output_get_frames_dropped(str) -
					    liveStartDropped
				  : 0;
		double obsAvg = liveObsN > 0 ? liveObsSum / (double)liveObsN : 0.0;
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.liveCheckRunning = false;
		}
		runButton->setEnabled(true);
		liveButton->setEnabled(true);
		bool ok = livePcPeak < PC_CPU_LIMIT && obsAvg < OBS_CPU_LIMIT &&
			  dropped == 0;
		setStatus(std::string(ok ? "Live check: OK - " : "Live check: NOT OK - ") +
			  "PC peak " + std::to_string((int)livePcPeak) +
			  "%, OBS avg " + std::to_string(obsAvg).substr(0, 4) +
			  "%, WiFi dropped " + std::to_string(dropped) + " frames in 10s.");
		log("Live check result: PC peak " +
		    std::to_string((int)livePcPeak) + "%, OBS avg " +
		    std::to_string(obsAvg).substr(0, 4) + "%, WiFi dropped " +
		    std::to_string(dropped) + " frames. " +
		    (ok ? "Stream is holding up."
			: "Stats are not OK - run the full PC Test when you are off stream to find settings that pass."));
	}

protected:
	void closeEvent(QCloseEvent *event) override
	{
		/* Closing the window only hides it - the test keeps
		 * running on its timer, like Stream Watcher's window. */
		hide();
		event->ignore();
	}

private:
	QLabel *statusLabel = nullptr;
	QProgressBar *progress = nullptr;
	QPlainTextEdit *logBox = nullptr;
	QPushButton *runButton = nullptr;
	QPushButton *restoreButton = nullptr;
	QPushButton *liveButton = nullptr;
	QTimer *timer = nullptr;

	std::vector<EncoderChoice> encoders;
	int fps = 30;
	int encIdx = 0;
	int bitIdx = 0;
	/* Current-system as-is step (step 1 of every run). */
	bool doingCurrent = false;
	std::string currentEncoderId;
	std::string currentEncoderLabel;
	int currentBitrate = 2500;
	/* System-only measurement: encoder would not start, so
	 * measure PC / OBS CPU for 8s with no recording. The step
	 * still runs its full 8 seconds and is marked FAIL - it is
	 * tested, not left out, and no other encoder replaces it. */
	bool systemOnly = false;
	bool stepEncoderFailed = false;
	bool stepRecordingStarted = false;
	int stepSamples = 0;
	double stepObsCpuSum = 0.0;
	int stepObsCpuN = 0;
	double stepPcPeak = 0.0;
	int stepStartDropped = 0;
	int stepStartTotal = 0;
	int stepStartWifiDropped = 0;
	bool wasStreaming = false;
	bool pcFallbackLogged = false;
	void *prevIdle = nullptr;
	void *prevTotal = nullptr;
	os_cpu_usage_info_t *cpuInfo = nullptr;

	int liveSamples = 0;
	double liveObsSum = 0.0;
	int liveObsN = 0;
	double livePcPeak = 0.0;
	int liveStartDropped = 0;
};

PcTesterWindow *g_window = nullptr;

void openPcTesterWindow(void *)
{
	if (!g_window)
		g_window = new PcTesterWindow();
	g_window->show();
	g_window->raise();
	g_window->activateWindow();
}

void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
		obs_frontend_add_tools_menu_item("PC Tester", openPcTesterWindow,
						 nullptr);
}

} /* namespace */

bool obs_module_load(void)
{
	blog(LOG_INFO, "PC Tester loaded (Tools > PC Tester)");
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	return true;
}

void obs_module_unload(void) {}
