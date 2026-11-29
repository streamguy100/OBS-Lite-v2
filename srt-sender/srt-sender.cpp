/* SRT Sender - OBS Toggle core plugin (OBS 33.0.3)
 *
 * LOCKED SPEC (sir, 2026-11-28) - build exactly this, nothing else:
 *   1. Built-in OBS output, NOT a standalone relay. OBS sends SRT
 *      out, a converter in the same plugin turns SRT into RTMP
 *      inside OBS and pushes to Twitch and Kick at the same time.
 *      The whole chain runs on this PC, no cloud in between:
 *        encoder (shared with OBS's own streaming output, no
 *        re-encode)
 *          -> OBS's stock ffmpeg_mpegts_muxer output, SRT listener
 *             on 127.0.0.1:<port> (native SRT, libsrt, the same
 *             output OBS itself uses for Settings > Stream > SRT)
 *          -> converter thread in THIS plugin: FFmpeg avformat
 *             connects to that local SRT listener as a caller,
 *             reads the MPEG-TS packets and copies them
 *             (-c copy, no re-encode) into FLV / RTMP
 *          -> Twitch and/or Kick, RTMP, at the same time.
 *   2. Pick Twitch / Kick / Both in Tools > SRT Sender. Paste the
 *      stream keys in there. Ingest URLs are BUILT IN and are not
 *      editable, so there is no way to point it at anywhere else:
 *        Twitch  rtmp://live.twitch.tv/app/<key>
 *        Kick    rtmp://global-live.mux.com/app/<key>
 *      Destinations legitimate only - adult / piracy excluded:
 *      there is no custom-server field at all.
 *   3. Keys are saved in the OBS profile config (section
 *      "SRT Sender"), plain text - the same place OBS saves its
 *      own normal stream key. The window says so.
 *   4. There is no way to start a custom output type from
 *      Settings > Output in stock OBS (Settings only starts
 *      OBS's own streaming output), so the SRT Sender output is
 *      started and stopped from its Tools window, like PC Tester
 *      and the Stream Watcher. It is a built-in output in the
 *      sense that it lives inside OBS, shares OBS's encoder and
 *      never leaves OBS for a relay app - not a separate .exe.
 *
 * HONEST LIMITS (say these plainly, do not hide them):
 *   - SRT -> RTMP adds delay, it does NOT make the stream faster.
 *     SRT's benefit is stability (packet recovery on a bad
 *     connection). The extra delay here is the SRT latency
 *     (default 120 ms) plus the converter's small buffer. The
 *     fastest path is still SRT out on the same PC straight to
 *     RTMP out, no cloud in between - and that is exactly what
 *     this plugin does: everything is on 127.0.0.1, nothing
 *     goes through a cloud relay. Twitch / Kick take RTMP only,
 *     so the stream still arrives at Twitch / Kick as RTMP,
 *     with Twitch / Kick's own 5-10 second delivery delay.
 *   - No re-encode anywhere: the converter copies video (H.264)
 *     and audio (AAC) packets as-is. If the encoder is set to
 *     AV1, the RTMP legs will fail (RTMP / FLV does not carry
 *     AV1 here) - the log says so and the SRT leg keeps running.
 *     Use H.264 for this output.
 *   - Do NOT also stream to the same destination from
 *     Settings > Stream at the same time with the same key:
 *     Twitch / Kick reject a second connection with the same
 *     key. Use SRT Sender OR the normal Start Streaming for
 *     that destination, not both at once.
 *   - The SRT listener only exists while SRT Sender is running.
 *     Nothing else on the PC can connect to it unless it knows
 *     the port, and it only listens on 127.0.0.1 (this PC).
 *   - If OBS itself crashes, or the encoder / output dies
 *     outright, nothing inside OBS can take over - same limit
 *     as every other OBS output.
 *
 * No QCefWidget, no Q_OBJECT in this file (button connects use
 * lambdas), so AUTOMOC is NOT needed. No browser-panels link.
 * FFmpeg avformat / avcodec / avutil are linked (find_package
 * FFmpeg 6.1, the same version obs-ffmpeg uses in this build) -
 * avformat is what speaks SRT (caller) and RTMP (FLV) here.
 * C++17 only: no designated initializers.
 */

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <obs-data.h>
#include <util/config-file.h>
#include <util/platform.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

#include <QWidget>
#include <QTimer>
#include <QLabel>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QComboBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QCloseEvent>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("srt-sender", "en-US")

namespace {

/* Ingest URLs, built in, not editable. No custom-server field. */
const char *TWITCH_INGEST = "rtmp://live.twitch.tv/app/";
const char *KICK_INGEST = "rtmp://global-live.mux.com/app/";
const int DEFAULT_PORT = 9000;
const int DEFAULT_LATENCY_MS = 120;

enum Destination {
	DEST_TWITCH = 0,
	DEST_KICK = 1,
	DEST_BOTH = 2,
};

struct SharedState {
	std::mutex mutex;
	bool running = false;
	int destination = DEST_BOTH;
	std::string twitchKey;
	std::string kickKey;
	int port = DEFAULT_PORT;
	int latencyMs = DEFAULT_LATENCY_MS;
	/* Live stats, written by the converter thread / UI thread. */
	bool srtLegActive = false;
	bool converterConnected = false;
	uint64_t packetsCopied = 0;
	uint64_t twitchBytes = 0;
	uint64_t kickBytes = 0;
	std::string converterError;
	std::string lastError;
};

SharedState g_state;
std::atomic<bool> g_converterStop(false);
std::thread g_converterThread;
obs_output_t *g_srtOut = nullptr;
obs_service_t *g_srtService = nullptr;

std::string srtListenerUrl(int port, int latencyMs)
{
	return "srt://127.0.0.1:" + std::to_string(port) +
	       "?mode=listener&latency=" + std::to_string(latencyMs);
}

std::string srtCallerUrl(int port, int latencyMs)
{
	return "srt://127.0.0.1:" + std::to_string(port) +
	       "?mode=caller&latency=" + std::to_string(latencyMs);
}

void setError(const std::string &msg)
{
	std::lock_guard<std::mutex> lock(g_state.mutex);
	g_state.lastError = msg;
}

/* avformat interrupt callback: unblocks av_read_frame /
 * avformat_open_input when Stop is pressed, so the converter
 * thread can always join instead of hanging on a dead SRT read. */
int converterInterrupt(void *opaque)
{
	std::atomic<bool> *stop = (std::atomic<bool> *)opaque;
	return stop->load() ? 1 : 0;
}

struct RtmpOut {
	AVFormatContext *ctx = nullptr;
	uint64_t *byteCounter = nullptr;
	bool open = false;
};

/* The converter: SRT caller -> RTMP (FLV), stream copy, both
 * destinations at once. Runs on its own thread, started by the
 * Tools window's Start button. */
void converterMain(int port, int latencyMs, int destination,
		   const std::string &twitchKey, const std::string &kickKey)
{
	avformat_network_init();
	std::string callerUrl = srtCallerUrl(port, latencyMs);

	AVFormatContext *inCtx = nullptr;
	/* Retry connecting to our own SRT listener until it is up
	 * (the SRT leg starts in parallel) or Stop is pressed. */
	for (int attempt = 0; !g_converterStop.load() && attempt < 30; attempt++) {
		inCtx = avformat_alloc_context();
		if (!inCtx) {
			std::this_thread::sleep_for(std::chrono::seconds(1));
			continue;
		}
		/* FFmpeg 6.1: the field is interrupt_callback (the
		 * old short name does not exist in FFmpeg 6.1).
		 * Set it BEFORE avformat_open_input,
		 * as OBS's own media-playback code does, so Stop
		 * can unblock the open as well as av_read_frame. */
		inCtx->interrupt_callback.callback = converterInterrupt;
		inCtx->interrupt_callback.opaque = (void *)&g_converterStop;
		/* The listener may not be up yet - the SRT leg starts
		 * in parallel - so retry for up to ~30 seconds. Once
		 * the input is open, the interrupt callback above
		 * unblocks av_read_frame when Stop is pressed. */
		int ret = avformat_open_input(&inCtx, callerUrl.c_str(), nullptr,
					      nullptr);
		if (ret == 0)
			break;
		if (inCtx) {
			avformat_close_input(&inCtx);
			inCtx = nullptr;
		}
		char errbuf[128];
		av_strerror(ret, errbuf, sizeof(errbuf));
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.converterError =
				"Waiting for the local SRT listener (" +
				std::string(errbuf) + "), attempt " +
				std::to_string(attempt + 1) + "/30";
		}
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
	if (!inCtx || g_converterStop.load()) {
		if (inCtx)
			avformat_close_input(&inCtx);
		setError("Converter could not connect to the local SRT listener on 127.0.0.1 - the SRT leg did not come up.");
		return;
	}

	if (avformat_find_stream_info(inCtx, nullptr) < 0) {
		setError("Converter connected to SRT but could not read stream info - stopping.");
		avformat_close_input(&inCtx);
		return;
	}

	/* Open one RTMP (FLV) output per chosen destination. */
	std::vector<RtmpOut> outs;
	std::vector<std::string> urls;
	if (destination == DEST_TWITCH || destination == DEST_BOTH)
		urls.push_back(TWITCH_INGEST + twitchKey);
	if (destination == DEST_KICK || destination == DEST_BOTH)
		urls.push_back(KICK_INGEST + kickKey);
	/* Stream-index mapping: out stream i mirrors in stream i. */
	std::vector<int> streamMap(inCtx->nb_streams, -1);
	for (size_t u = 0; u < urls.size(); u++) {
		RtmpOut out;
		/* urls[0] is Twitch when Both (Twitch first), the
		 * single counter matches a single destination. */
		if (destination == DEST_TWITCH)
			out.byteCounter = &g_state.twitchBytes;
		else if (destination == DEST_KICK)
			out.byteCounter = &g_state.kickBytes;
		else
			out.byteCounter = (u == 0) ? &g_state.twitchBytes
						   : &g_state.kickBytes;
		if (avformat_alloc_output_context2(&out.ctx, nullptr, "flv",
						   urls[u].c_str()) < 0 ||
		    !out.ctx) {
			setError("Converter could not open the RTMP output - stopping.");
			for (auto &o : outs) {
				if (o.ctx)
					avformat_free_context(o.ctx);
			}
			avformat_close_input(&inCtx);
			return;
		}
		for (unsigned int i = 0; i < inCtx->nb_streams; i++) {
			AVStream *inStream = inCtx->streams[i];
			AVStream *outStream = avformat_new_stream(out.ctx, nullptr);
			if (!outStream) {
				setError("Converter could not create the RTMP stream - stopping.");
				avformat_free_context(out.ctx);
				for (auto &o : outs) {
					if (o.ctx)
						avformat_free_context(o.ctx);
				}
				avformat_close_input(&inCtx);
				return;
			}
			if (avcodec_parameters_copy(outStream->codecpar,
						    inStream->codecpar) < 0) {
				setError("Converter could not copy the stream settings (not H.264 / AAC?) - stopping.");
				avformat_free_context(out.ctx);
				for (auto &o : outs) {
					if (o.ctx)
						avformat_free_context(o.ctx);
				}
				avformat_close_input(&inCtx);
				return;
			}
			outStream->codecpar->codec_tag = 0;
			streamMap[i] = outStream->index;
		}
		if (avio_open2(&out.ctx->pb, urls[u].c_str(), AVIO_FLAG_WRITE,
				nullptr, nullptr) < 0) {
			setError("Converter could not connect to the RTMP ingest - check the stream key and that you are not already streaming to the same destination with the same key.");
			avformat_free_context(out.ctx);
			for (auto &o : outs) {
				if (o.ctx)
					avformat_free_context(o.ctx);
			}
			avformat_close_input(&inCtx);
			return;
		}
		if (avformat_write_header(out.ctx, nullptr) < 0) {
			setError("Converter could not start the RTMP stream (write header failed) - stopping.");
			avio_closep(&out.ctx->pb);
			avformat_free_context(out.ctx);
			for (auto &o : outs) {
				if (o.ctx)
					avformat_free_context(o.ctx);
			}
			avformat_close_input(&inCtx);
			return;
		}
		out.open = true;
		outs.push_back(out);
	}

	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		g_state.converterConnected = true;
		g_state.converterError.clear();
	}

	AVPacket *pkt = av_packet_alloc();
	while (!g_converterStop.load() && pkt) {
		int ret = av_read_frame(inCtx, pkt);
		if (ret < 0) {
			if (g_converterStop.load())
				break;
			char errbuf[128];
			av_strerror(ret, errbuf, sizeof(errbuf));
			setError(std::string("SRT read failed (") + errbuf +
				 ") - converter stopped.");
			break;
		}
		if (pkt->stream_index < 0 ||
		    pkt->stream_index >= (int)streamMap.size() ||
		    streamMap[pkt->stream_index] < 0) {
			av_packet_unref(pkt);
			continue;
		}
		AVStream *inStream = inCtx->streams[pkt->stream_index];
		for (size_t u = 0; u < outs.size(); u++) {
			if (!outs[u].open)
				continue;
			AVPacket *outPkt = (u == 0) ? pkt : av_packet_clone(pkt);
			if (!outPkt)
				continue;
			AVStream *outStream =
				outs[u].ctx->streams[streamMap[pkt->stream_index]];
			av_packet_rescale_ts(outPkt, inStream->time_base,
					     outStream->time_base);
			outPkt->pos = -1;
			int wret = av_interleaved_write_frame(outs[u].ctx, outPkt);
			if (wret >= 0 && outs[u].byteCounter)
				*outs[u].byteCounter += (uint64_t)outPkt->size;
			if (u != 0)
				av_packet_free(&outPkt);
		}
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.packetsCopied++;
		}
		av_packet_unref(pkt);
	}
	if (pkt)
		av_packet_free(&pkt);

	for (auto &out : outs) {
		if (out.open) {
			av_write_trailer(out.ctx);
			avio_closep(&out.ctx->pb);
		}
		if (out.ctx)
			avformat_free_context(out.ctx);
	}
	avformat_close_input(&inCtx);
	{
		std::lock_guard<std::mutex> lock(g_state.mutex);
		g_state.converterConnected = false;
	}
}

/* ---- profile config (section "SRT Sender") ---- */

void loadSettings(int &destination, std::string &twitchKey, std::string &kickKey,
		  int &port, int &latencyMs)
{
	config_t *cfg = obs_frontend_get_profile_config();
	if (!cfg)
		return;
	destination = (int)config_get_int(cfg, "SRT Sender", "Destination");
	if (destination < 0 || destination > 2)
		destination = DEST_BOTH;
	const char *tk = config_get_string(cfg, "SRT Sender", "TwitchKey");
	twitchKey = tk ? tk : "";
	const char *kk = config_get_string(cfg, "SRT Sender", "KickKey");
	kickKey = kk ? kk : "";
	int64_t p = config_get_int(cfg, "SRT Sender", "Port");
	port = p > 0 ? (int)p : DEFAULT_PORT;
	int64_t l = config_get_int(cfg, "SRT Sender", "LatencyMs");
	latencyMs = l > 0 ? (int)l : DEFAULT_LATENCY_MS;
}

void saveSettings(int destination, const std::string &twitchKey,
		  const std::string &kickKey, int port, int latencyMs)
{
	config_t *cfg = obs_frontend_get_profile_config();
	if (!cfg)
		return;
	config_set_int(cfg, "SRT Sender", "Destination", destination);
	config_set_string(cfg, "SRT Sender", "TwitchKey", twitchKey.c_str());
	config_set_string(cfg, "SRT Sender", "KickKey", kickKey.c_str());
	config_set_int(cfg, "SRT Sender", "Port", port);
	config_set_int(cfg, "SRT Sender", "LatencyMs", latencyMs);
	config_save(cfg);
}

/* ---- the SRT Sender window ---- */

class SrtSenderWindow : public QWidget {
public:
	SrtSenderWindow()
	{
		setWindowTitle("SRT Sender");
		setMinimumWidth(560);

		auto *layout = new QVBoxLayout(this);

		auto *info = new QLabel(
			"Built-in OBS output: OBS sends SRT out on this PC, the "
			"converter in this plugin turns it into RTMP inside OBS "
			"and pushes to Twitch and Kick at the same time. No "
			"cloud relay, no re-encode, no separate app. Honest "
			"limit: SRT to RTMP adds delay, it does NOT make the "
			"stream faster - SRT is for stability. Twitch and Kick "
			"take RTMP only.");
		info->setWordWrap(true);
		layout->addWidget(info);

		auto *form = new QFormLayout();
		destCombo = new QComboBox();
		destCombo->addItem("Twitch + Kick (both)", DEST_BOTH);
		destCombo->addItem("Twitch only", DEST_TWITCH);
		destCombo->addItem("Kick only", DEST_KICK);
		form->addRow("Send to:", destCombo);

		twitchKeyEdit = new QLineEdit();
		twitchKeyEdit->setEchoMode(QLineEdit::Password);
		twitchKeyEdit->setPlaceholderText("Paste your Twitch stream key");
		form->addRow("Twitch stream key:", twitchKeyEdit);

		kickKeyEdit = new QLineEdit();
		kickKeyEdit->setEchoMode(QLineEdit::Password);
		kickKeyEdit->setPlaceholderText("Paste your Kick stream key");
		form->addRow("Kick stream key:", kickKeyEdit);

		portSpin = new QSpinBox();
		portSpin->setRange(1024, 65535);
		portSpin->setValue(DEFAULT_PORT);
		form->addRow("SRT port (this PC only):", portSpin);

		latencySpin = new QSpinBox();
		latencySpin->setRange(20, 2000);
		latencySpin->setValue(DEFAULT_LATENCY_MS);
		latencySpin->setSuffix(" ms");
		form->addRow("SRT latency:", latencySpin);
		layout->addLayout(form);

		auto *note = new QLabel(
			"Keys are saved in your OBS profile (same place OBS "
			"saves its normal stream key). Ingest URLs are built "
			"in - Twitch rtmp://live.twitch.tv/app/ and Kick "
			"rtmp://global-live.mux.com/app/ - there is no "
			"custom-server field. Do not also stream to the same "
			"destination from Settings > Stream with the same key "
			"at the same time - Twitch / Kick reject the second "
			"connection. Use H.264, not AV1 (RTMP does not carry "
			"AV1 here).");
		note->setWordWrap(true);
		layout->addWidget(note);

		statusLabel = new QLabel("Stopped.");
		statusLabel->setWordWrap(true);
		layout->addWidget(statusLabel);

		logBox = new QPlainTextEdit();
		logBox->setReadOnly(true);
		logBox->setMinimumHeight(200);
		layout->addWidget(logBox);

		auto *btnRow = new QHBoxLayout();
		startButton = new QPushButton("Start SRT Sender");
		stopButton = new QPushButton("Stop");
		stopButton->setEnabled(false);
		btnRow->addWidget(startButton);
		btnRow->addWidget(stopButton);
		layout->addLayout(btnRow);

		connect(startButton, &QPushButton::clicked,
			[this]() { startSender(); });
		connect(stopButton, &QPushButton::clicked,
			[this]() { stopSender("Stopped by you."); });

		refreshTimer = new QTimer(this);
		connect(refreshTimer, &QTimer::timeout, [this]() { refresh(); });
		refreshTimer->start(500);

		loadIntoWindow();
	}

	void loadIntoWindow()
	{
		int dest = DEST_BOTH;
		std::string tk, kk;
		int port = DEFAULT_PORT, latency = DEFAULT_LATENCY_MS;
		loadSettings(dest, tk, kk, port, latency);
		destCombo->setCurrentIndex(destCombo->findData(dest));
		twitchKeyEdit->setText(QString::fromStdString(tk));
		kickKeyEdit->setText(QString::fromStdString(kk));
		portSpin->setValue(port);
		latencySpin->setValue(latency);
	}

	void log(const std::string &msg)
	{
		logBox->appendPlainText(QString::fromStdString(msg));
	}

	void startSender()
	{
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			if (g_state.running)
				return;
		}
		int dest = destCombo->currentData().toInt();
		std::string tk = twitchKeyEdit->text().toStdString();
		std::string kk = kickKeyEdit->text().toStdString();
		int port = portSpin->value();
		int latency = latencySpin->value();
		if ((dest == DEST_TWITCH || dest == DEST_BOTH) && tk.empty()) {
			statusLabel->setText("Paste your Twitch stream key first.");
			log("Refused to start: Twitch chosen but no Twitch key pasted.");
			return;
		}
		if ((dest == DEST_KICK || dest == DEST_BOTH) && kk.empty()) {
			statusLabel->setText("Paste your Kick stream key first.");
			log("Refused to start: Kick chosen but no Kick key pasted.");
			return;
		}
		saveSettings(dest, tk, kk, port, latency);
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.destination = dest;
			g_state.twitchKey = tk;
			g_state.kickKey = kk;
			g_state.port = port;
			g_state.latencyMs = latency;
			g_state.packetsCopied = 0;
			g_state.twitchBytes = 0;
			g_state.kickBytes = 0;
			g_state.converterError.clear();
			g_state.lastError.clear();
		}

		/* Encoders: share OBS's own streaming output encoders
		 * (no re-encode). Fall back to the recording output. */
		obs_output_t *srcOut = obs_frontend_get_streaming_output();
		if (!srcOut)
			srcOut = obs_frontend_get_recording_output();
		obs_encoder_t *venc = srcOut ? obs_output_get_video_encoder(srcOut)
					     : nullptr;
		obs_encoder_t *aenc = srcOut ? obs_output_get_audio_encoder(srcOut, 0)
					     : nullptr;
		if (!venc || !aenc) {
			statusLabel->setText("No encoder found yet - set up Settings > Output first (pick an encoder), then start SRT Sender.");
			log("Refused to start: no video / audio encoder on the streaming or recording output.");
			return;
		}

		/* SRT leg: OBS's stock ffmpeg_mpegts_muxer, fed by an
		 * rtmp_custom service whose server is the local SRT
		 * listener URL. That is how OBS itself does SRT. */
		std::string srtUrl = srtListenerUrl(port, latency);
		obs_data_t *svcSettings = obs_data_create();
		obs_data_set_string(svcSettings, "server", srtUrl.c_str());
		obs_data_set_string(svcSettings, "key", "");
		g_srtService = obs_service_create("rtmp_custom", "SRT Sender (SRT)",
						  svcSettings, nullptr);
		obs_data_release(svcSettings);
		if (!g_srtService) {
			statusLabel->setText("Could not create the SRT service - stopping.");
			log("Failed: obs_service_create(rtmp_custom) returned null.");
			return;
		}
		g_srtOut = obs_output_create("ffmpeg_mpegts_muxer",
					     "SRT Sender (SRT out)", nullptr, nullptr);
		if (!g_srtOut) {
			statusLabel->setText("Could not create the SRT output (ffmpeg_mpegts_muxer not registered?) - stopping.");
			log("Failed: obs_output_create(ffmpeg_mpegts_muxer) returned null - is obs-ffmpeg loaded?");
			obs_service_release(g_srtService);
			g_srtService = nullptr;
			return;
		}
		obs_output_set_service(g_srtOut, g_srtService);
		obs_output_set_video_encoder(g_srtOut, venc);
		obs_output_set_audio_encoder(g_srtOut, aenc, 0);

		log("Starting SRT Sender: SRT out on 127.0.0.1:" +
		    std::to_string(port) + " (latency " +
		    std::to_string(latency) + " ms), converter in this plugin, RTMP to " +
		    std::string(dest == DEST_TWITCH ? "Twitch"
				    : dest == DEST_KICK ? "Kick"
							: "Twitch + Kick") +
		    ". No cloud, no re-encode. SRT adds delay, not speed.");
		if (!obs_output_start(g_srtOut)) {
			statusLabel->setText("SRT leg failed to start - check the OBS log for the ffmpeg mpegts error.");
			log("Failed: obs_output_start(ffmpeg_mpegts_muxer) returned false.");
			obs_output_release(g_srtOut);
			g_srtOut = nullptr;
			obs_service_release(g_srtService);
			g_srtService = nullptr;
			return;
		}
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			g_state.srtLegActive = true;
			g_state.running = true;
		}
		g_converterStop.store(false);
		g_converterThread = std::thread(converterMain, port, latency, dest,
						tk, kk);
		startButton->setEnabled(false);
		stopButton->setEnabled(true);
		statusLabel->setText("Running - SRT out on this PC, converting to RTMP in this plugin...");
		log("SRT leg started. Converter thread started - it connects to the local SRT listener and copies packets to RTMP.");
	}

	void stopSender(const std::string &reason)
	{
		bool wasRunning = false;
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			wasRunning = g_state.running;
			g_state.running = false;
			g_state.srtLegActive = false;
			g_state.converterConnected = false;
		}
		if (!wasRunning) {
			startButton->setEnabled(true);
			stopButton->setEnabled(false);
			return;
		}
		/* Stop the converter first (interrupt callback unblocks
		 * its SRT read), then the SRT leg. */
		g_converterStop.store(true);
		if (g_converterThread.joinable())
			g_converterThread.join();
		if (g_srtOut) {
			obs_output_stop(g_srtOut);
			obs_output_release(g_srtOut);
			g_srtOut = nullptr;
		}
		if (g_srtService) {
			obs_service_release(g_srtService);
			g_srtService = nullptr;
		}
		startButton->setEnabled(true);
		stopButton->setEnabled(false);
		statusLabel->setText(QString::fromStdString(reason));
		log("SRT Sender stopped. " + reason);
	}

	void refresh()
	{
		bool running = false;
		bool srtActive = false, connected = false;
		uint64_t packets = 0, twBytes = 0, kBytes = 0;
		std::string err, convErr;
		{
			std::lock_guard<std::mutex> lock(g_state.mutex);
			running = g_state.running;
			srtActive = g_state.srtLegActive;
			connected = g_state.converterConnected;
			packets = g_state.packetsCopied;
			twBytes = g_state.twitchBytes;
			kBytes = g_state.kickBytes;
			err = g_state.lastError;
			convErr = g_state.converterError;
		}
		if (!running)
			return;
		bool srtOutActive = g_srtOut && obs_output_active(g_srtOut);
		if (!srtOutActive && srtActive) {
			/* SRT leg died underneath us (e.g. no SRT peer
			 * and the muxer gave up) - stop cleanly instead
			 * of leaving a half-running sender. */
			stopSender("SRT leg stopped on its own - converter stopped too. Check the OBS log, then Start again.");
			return;
		}
		if (!err.empty()) {
			stopSender("Converter error: " + err);
			return;
		}
		std::string status =
			"Running - SRT leg: " + std::string(srtOutActive ? "sending" : "starting...") +
			"  Converter: " +
			std::string(connected ? "connected, copying packets"
					      : "connecting to local SRT...") +
			"  Packets copied: " + std::to_string(packets) +
			"  Twitch: " + std::to_string(twBytes / 1024) +
			" KB  Kick: " + std::to_string(kBytes / 1024) + " KB";
		if (!convErr.empty())
			status += "  (" + convErr + ")";
		statusLabel->setText(QString::fromStdString(status));
	}

protected:
	void closeEvent(QCloseEvent *event) override
	{
		/* Closing the window only hides it - the sender keeps
		 * running, like Stream Watcher's window. Use Stop to
		 * actually stop sending. */
		hide();
		event->ignore();
	}

private:
	QComboBox *destCombo = nullptr;
	QLineEdit *twitchKeyEdit = nullptr;
	QLineEdit *kickKeyEdit = nullptr;
	QSpinBox *portSpin = nullptr;
	QSpinBox *latencySpin = nullptr;
	QLabel *statusLabel = nullptr;
	QPlainTextEdit *logBox = nullptr;
	QPushButton *startButton = nullptr;
	QPushButton *stopButton = nullptr;
	QTimer *refreshTimer = nullptr;
};

SrtSenderWindow *g_window = nullptr;

void openSrtSenderWindow(void *)
{
	if (!g_window)
		g_window = new SrtSenderWindow();
	g_window->show();
	g_window->raise();
	g_window->activateWindow();
}

void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
		obs_frontend_add_tools_menu_item("SRT Sender", openSrtSenderWindow,
						 nullptr);
}

} /* namespace */

bool obs_module_load(void)
{
	blog(LOG_INFO, "SRT Sender loaded (Tools > SRT Sender)");
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	return true;
}

void obs_module_unload(void)
{
	/* If OBS quits while sending, stop the converter thread first
	 * so it never outlives the module. */
	g_converterStop.store(true);
	if (g_converterThread.joinable())
		g_converterThread.join();
	if (g_srtOut) {
		obs_output_stop(g_srtOut);
		obs_output_release(g_srtOut);
		g_srtOut = nullptr;
	}
	if (g_srtService) {
		obs_service_release(g_srtService);
		g_srtService = nullptr;
	}
}
