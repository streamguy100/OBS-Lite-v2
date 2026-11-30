/* Canvas Chatbox - OBS PS5 Lite
 *
 * A dock panel that sits BESIDE the canvas (in the OBS dock area, never
 * on top of the canvas and never inside the scene). The user types plain
 * words and the panel does it on the current scene/canvas directly:
 * add / remove / move / resize sources, set a colour background, or use
 * an image as a full-canvas background. It now understands plain English:
 * hide/show/lock, duplicate, scenes, align/rotate/flip, filters, volume,
 * stream/recording controls, text styling, shortcuts, undo/repeat, full
 * scene builds and pro presets (big builds show a sketch first and only
 * build on his yes), named layouts, and "load layout" from a written list.
 * "add chat" asks for a Streamlabs / StreamElements chat overlay link and
 * adds it as a browser source. Images with no path pop a file picker first.
 * "clear canvas" asks to confirm once (or say it twice). "remove <name>"
 * matches the exact source name. "place person sitting bottom right" puts
 * a person cutout down posed right: sitting = bottom edge on the seat
 * line, standing = feet on the floor line. The cutout and pose reading
 * are FRIDAY's job beforehand - the plugin never looks at an image.
 *
 * Local only: no network, no external AI service, no background thread,
 * no timer. It only runs when the user hits Enter / Send, so it costs
 * nothing while streaming. Part of the 50% PC budget.
 *
 * Examples it handles:
 *   add my webcam bottom right
 *   add text hello world
 *   add image "C:\Users\ricky\Pictures\overlay.png"
 *   make the game bigger
 *   move the webcam to top left
 *   remove the text
 *   set background to black
 *   use this image as background
 */

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QWidget>
#include <QMainWindow>
#include <QDockWidget>
#include <QTimer>
#include <QMap>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QRegularExpression>
#include <QFileDialog>
#include <QSettings>

#include <algorithm>
#include <ctime>
#include <functional>
#include <memory>
#include <cmath>
#include <string>
#include <vector>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("canvas-chatbox", "en-US")

namespace {

struct Kind {
	const char *key; /* word used to match */
	const char *id; /* obs source id */
	const char *name; /* default source name */
	const char *words; /* extra words that mean this kind */
};

/* Kinds the chatbox knows. Order matters: check webcam before camera etc. */
const Kind KINDS[] = {
	{"webcam", "dshow_input", "Webcam", "webcam cam camera"},
	{"game", "game_capture", "Game Capture", "game"},
	{"display", "monitor_capture", "Display Capture", "display screen monitor"},
	{"window", "window_capture", "Window Capture", "window"},
	{"browser", "browser_source", "Browser", "browser web website"},
	{"chat", "browser_source", "Chat", "chat"},
	{"mic", "wasapi_input_capture", "Mic", "mic microphone"},
	{"audio", "wasapi_input_capture", "Audio", "audio sound"},
	{"text", "text_ft2_source", "Text", "text"},
	{"image", "image_source", "Image", "image picture photo"},
	{"color", "color_source", "Background", "color colour"},
	{"media", "ffmpeg_source", "Media", "media video clip"},
};

const Kind *findKind(const QString &lower)
{
	for (const Kind &k : KINDS) {
		if (lower.contains(k.key))
			return &k;
		QStringList words = QString(k.words).split(' ');
		for (const QString &w : words) {
			if (!w.isEmpty() && lower.contains(w))
				return &k;
		}
	}
	return nullptr;
}

bool canvasSize(uint32_t &cx, uint32_t &cy)
{
	struct obs_video_info ovi = {};
	if (obs_get_video_info(&ovi) && ovi.base_width > 0 && ovi.base_height > 0) {
		cx = ovi.base_width;
		cy = ovi.base_height;
		return true;
	}
	cx = 1280;
	cy = 720;
	return false;
}

uint32_t colorForName(const QString &lower, bool &ok)
{
	ok = true;
	if (lower.contains("black"))
		return 0xFF000000;
	if (lower.contains("white"))
		return 0xFFFFFFFF;
	if (lower.contains("red"))
		return 0xFFFF0000;
	if (lower.contains("green"))
		return 0xFF00FF00;
	if (lower.contains("blue"))
		return 0xFF0000FF;
	if (lower.contains("yellow"))
		return 0xFFFFFF00;
	if (lower.contains("purple"))
		return 0xFF800080;
	if (lower.contains("pink"))
		return 0xFFFFC0CB;
	if (lower.contains("orange"))
		return 0xFFFFA500;
	if (lower.contains("grey") || lower.contains("gray"))
		return 0xFF808080;
	ok = false;
	return 0xFF000000;
}

struct CollectCtx {
	std::vector<obs_sceneitem_t *> items;
};

bool collectCb(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	CollectCtx *ctx = (CollectCtx *)param;
	obs_sceneitem_addref(item);
	ctx->items.push_back(item);
	return true;
}

void releaseItems(std::vector<obs_sceneitem_t *> &items)
{
	for (obs_sceneitem_t *it : items)
		obs_sceneitem_release(it);
	items.clear();
}

QString sourceName(obs_sceneitem_t *item)
{
	obs_source_t *src = obs_sceneitem_get_source(item);
	if (!src)
		return QString();
	const char *name = obs_source_get_name(src);
	return name ? QString::fromUtf8(name) : QString();
}

QString sourceId(obs_sceneitem_t *item)
{
	obs_source_t *src = obs_sceneitem_get_source(item);
	if (!src)
		return QString();
	const char *id = obs_source_get_id(src);
	return id ? QString::fromUtf8(id) : QString();
}

/* Find an item in the current scene by source name (contains) or kind. */
obs_sceneitem_t *findItem(obs_scene_t *scene, const QString &lower)
{
	CollectCtx ctx;
	obs_scene_enum_items(scene, collectCb, &ctx);

	obs_sceneitem_t *found = nullptr;

	/* 1) name match: an item whose name appears in the command */
	for (obs_sceneitem_t *it : ctx.items) {
		QString name = sourceName(it).toLower();
		if (!name.isEmpty() && lower.contains(name)) {
			found = it;
			obs_sceneitem_addref(found);
			break;
		}
	}
	/* 2) kind match */
	if (!found) {
		const Kind *kind = findKind(lower);
		if (kind) {
			for (obs_sceneitem_t *it : ctx.items) {
				if (sourceId(it) == kind->id) {
					found = it;
					obs_sceneitem_addref(found);
					break;
				}
			}
		}
	}
	/* 3) "background" means the item named Background */
	if (!found && lower.contains("background")) {
		for (obs_sceneitem_t *it : ctx.items) {
			if (sourceName(it).toLower() == "background") {
				found = it;
				obs_sceneitem_addref(found);
				break;
			}
		}
	}
	releaseItems(ctx.items);
	return found;
}

void itemSize(obs_sceneitem_t *item, float &w, float &h)
{
	obs_source_t *src = obs_sceneitem_get_source(item);
	struct vec2 scale = {};
	obs_sceneitem_get_scale(item, &scale);
	uint32_t nw = src ? obs_source_get_width(src) : 0;
	uint32_t nh = src ? obs_source_get_height(src) : 0;
	if (nw == 0)
		nw = 640;
	if (nh == 0)
		nh = 360;
	w = (float)nw * (scale.x > 0.0f ? scale.x : 1.0f);
	h = (float)nh * (scale.y > 0.0f ? scale.y : 1.0f);
}

bool positionFor(const QString &lower, uint32_t cw, uint32_t ch, float w, float h,
		 struct vec2 &pos)
{
	if (lower.contains("bottom right")) {
		pos.x = (float)cw - w;
		pos.y = (float)ch - h;
	} else if (lower.contains("bottom left")) {
		pos.x = 0.0f;
		pos.y = (float)ch - h;
	} else if (lower.contains("top right")) {
		pos.x = (float)cw - w;
		pos.y = 0.0f;
	} else if (lower.contains("top left")) {
		pos.x = 0.0f;
		pos.y = 0.0f;
	} else if (lower.contains("bottom center") || lower.contains("bottom centre")) {
		pos.x = ((float)cw - w) / 2.0f;
		pos.y = (float)ch - h;
	} else if (lower.contains("top center") || lower.contains("top centre")) {
		pos.x = ((float)cw - w) / 2.0f;
		pos.y = 0.0f;
	} else if (lower.contains("center") || lower.contains("centre") ||
		   lower.contains("middle")) {
		pos.x = ((float)cw - w) / 2.0f;
		pos.y = ((float)ch - h) / 2.0f;
	} else {
		return false;
	}
	if (pos.x < 0.0f)
		pos.x = 0.0f;
	if (pos.y < 0.0f)
		pos.y = 0.0f;
	return true;
}

QString quotedPath(const QString &text)
{
	QRegularExpression re("\"([^\"]+)\"");
	QRegularExpressionMatch m = re.match(text);
	if (m.hasMatch())
		return m.captured(1);
	/* unquoted file token, e.g. C:\pics\bg.png */
	QRegularExpression re2("(\\S+\\.(png|jpg|jpeg|gif|bmp|webp|mp4|mov))",
			       QRegularExpression::CaseInsensitiveOption);
	QRegularExpressionMatch m2 = re2.match(text);
	if (m2.hasMatch())
		return m2.captured(1);
	return QString();
}

/* --- Free-form command helpers (Canvas Chatbox only) ------------------ */

/* A saved shortcut: one word the user typed -> a full command to run. */
struct ShortcutEntry {
	QString name;
	QString command;
};

/* Parse "12" / "12.5" / "-3" out of text right after a keyword.
 * Returns false when there is no number there. */
bool numberAfter(const QString &lower, const QString &keyword, float &out)
{
	int idx = lower.indexOf(keyword);
	if (idx < 0)
		return false;
	int i = idx + keyword.length();
	while (i < lower.length() && (lower.at(i) == ' ' || lower.at(i) == ':' ||
				       lower.at(i) == '='))
		i++;
	int start = i;
	if (i < lower.length() && (lower.at(i) == '-' || lower.at(i) == '+'))
		i++;
	bool anyDigit = false;
	bool dot = false;
	while (i < lower.length()) {
		QChar c = lower.at(i);
		if (c >= '0' && c <= '9') {
			anyDigit = true;
			i++;
		} else if (c == '.' && !dot) {
			dot = true;
			i++;
		} else {
			break;
		}
	}
	if (!anyDigit)
		return false;
	bool ok = false;
	float v = lower.mid(start, i - start).toFloat(&ok);
	if (!ok)
		return false;
	out = v;
	return true;
}

/* Parse "100, 200" / "100 x 200" / "100 by 200" anywhere in the text. */
bool parseXY(const QString &lower, float &x, float &y)
{
	QRegularExpression re("(\\d+(?:\\.\\d+)?)\\s*(?:,|x|by)\\s*(\\d+(?:\\.\\d+)?)");
	QRegularExpressionMatch m = re.match(lower);
	if (!m.hasMatch())
		return false;
	bool ok1 = false, ok2 = false;
	float vx = m.captured(1).toFloat(&ok1);
	float vy = m.captured(2).toFloat(&ok2);
	if (!ok1 || !ok2)
		return false;
	x = vx;
	y = vy;
	return true;
}

/* Parse "50%" anywhere in the text. */
bool parsePercent(const QString &lower, float &pct)
{
	QRegularExpression re("(\\d+(?:\\.\\d+)?)\\s*%");
	QRegularExpressionMatch m = re.match(lower);
	if (!m.hasMatch())
		return false;
	bool ok = false;
	float v = m.captured(1).toFloat(&ok);
	if (!ok)
		return false;
	pct = v;
	return true;
}

/* All scene names, in order. */
QStringList allSceneNames()
{
	struct obs_frontend_source_list list = {};
	obs_frontend_get_scenes(&list);
	QStringList names;
	for (size_t i = 0; i < list.sources.num; i++) {
		const char *n = obs_source_get_name(list.sources.array[i]);
		if (n)
			names.append(QString::fromUtf8(n));
	}
	obs_frontend_source_list_free(&list);
	return names;
}

/* A scene source by name. Returned with a fresh reference - release it. */
obs_source_t *findSceneSource(const QString &name)
{
	struct obs_frontend_source_list list = {};
	obs_frontend_get_scenes(&list);
	obs_source_t *found = nullptr;
	for (size_t i = 0; i < list.sources.num; i++) {
		const char *n = obs_source_get_name(list.sources.array[i]);
		if (n && QString::fromUtf8(n).compare(name, Qt::CaseInsensitive) == 0) {
			found = obs_source_get_ref(list.sources.array[i]);
			break;
		}
	}
	obs_frontend_source_list_free(&list);
	return found;
}

/* The name of the scene currently open. */
QString currentSceneName()
{
	obs_source_t *sceneSource = obs_frontend_get_current_scene();
	if (!sceneSource)
		return QString();
	const char *n = obs_source_get_name(sceneSource);
	QString name = n ? QString::fromUtf8(n) : QString();
	obs_source_release(sceneSource);
	return name;
}

struct FilterFindCtx {
	QString lower;
	obs_source_t *found = nullptr;
};

void filterFindCb(obs_source_t *, obs_source_t *filter, void *param)
{
	FilterFindCtx *ctx = (FilterFindCtx *)param;
	if (ctx->found)
		return;
	const char *n = obs_source_get_name(filter);
	const char *id = obs_source_get_id(filter);
	QString name = n ? QString::fromUtf8(n).toLower() : QString();
	QString fid = id ? QString::fromUtf8(id).toLower() : QString();
	if ((!name.isEmpty() && ctx->lower.contains(name)) ||
	    (!fid.isEmpty() && ctx->lower.contains(fid)) ||
	    (ctx->lower.contains("lut") && fid == "clut_filter") ||
	    (ctx->lower.contains("chroma") && fid == "chroma_key_filter") ||
	    ((ctx->lower.contains("color correction") ||
	      ctx->lower.contains("colour correction")) &&
	     fid == "color_filter")) {
		ctx->found = filter;
	}
}

/* A filter on a source, matched by name, id or kind word. Not addref'd. */
obs_source_t *findFilter(obs_source_t *src, const QString &lower)
{
	FilterFindCtx ctx;
	ctx.lower = lower;
	obs_source_enum_filters(src, filterFindCb, &ctx);
	return ctx.found;
}

class CanvasChatbox : public QWidget {
	/* No Q_OBJECT on purpose: connects use lambdas, so no moc step is needed. */
	QPlainTextEdit *log = nullptr;
	QLineEdit *input = nullptr;

	/* --- Undo: one entry per change, newest last. --- */
	struct UndoEntry {
		enum Type {
			Add, Remove, Transform, Visibility, Lock, Volume, Mute,
			Background, TextStyle, FilterAdd, FilterRemove,
			SceneCreate, SceneSwitch, SceneRename, SceneDuplicate,
			SourceDuplicate, SourceMoveScene
		} type;
		QString label;
		obs_source_t *source = nullptr; /* owned ref (obs_source_get_ref) */
		QString sceneName; /* scene the item lived in */
		QString targetSceneName;
		QString oldName;
		QString newName;
		struct vec2 pos = {0.0f, 0.0f};
		struct vec2 scale = {1.0f, 1.0f};
		float rot = 0.0f;
		bool visible = true;
		bool locked = false;
		float volume = 1.0f;
		bool muted = false;
		obs_data_t *settings = nullptr; /* owned snapshot */
		QString filterName;
		QString filterId;
		~UndoEntry()
		{
			if (source)
				obs_source_release(source);
			if (settings)
				obs_data_release(settings);
		}
	};
	std::vector<std::unique_ptr<UndoEntry>> undoStack;

	QString lastCommand; /* last mutating command, for "repeat" */
	QMap<QString, QString> shortcuts; /* word -> full command, saved */

	/* Pending clarifying question: the user answers with a number or a name. */
	QString pendingOriginal;
	QString pendingPhrase;
	QStringList pendingOptions;
	bool pendingIsScene = false;

	/* "clear canvas" is destructive: ask once, unless he says it twice. */
	bool pendingClear = false;

	/* Big builds show a sketch first and wait for his yes. */
	bool pendingBuild = false;
	QString pendingBuildText;

	/* "place person" waiting on a pose or a spot answer. */
	QString pendingPersonText;

	/* Fade in/out state: one short timer, stops itself. */
	QTimer *fadeTimer = nullptr;
	obs_source_t *fadeSource = nullptr;
	float fadeFrom = 0.0f;
	float fadeTo = 0.0f;
	int fadeStep = 0;
	float fadeHeldVolume = 1.0f;

public:
	CanvasChatbox(QWidget *parent = nullptr) : QWidget(parent)
	{
		QVBoxLayout *layout = new QVBoxLayout(this);
		layout->setContentsMargins(6, 6, 6, 6);

		QLabel *title = new QLabel("Canvas Chatbox — type what to do, in plain words", this);
		title->setWordWrap(true);
		layout->addWidget(title);

		log = new QPlainTextEdit(this);
		log->setReadOnly(true);
		log->setMaximumBlockCount(200);
		log->setPlaceholderText("Try: add my webcam bottom right");
		layout->addWidget(log, 1);

		QLabel *hint = new QLabel(
			"Examples: add my webcam bottom right · make the game bigger · "
			"hide the webcam · go live · mute the mic · undo · help",
			this);
		hint->setWordWrap(true);
		layout->addWidget(hint);

		QHBoxLayout *row = new QHBoxLayout();
		input = new QLineEdit(this);
		input->setPlaceholderText("Type what to do on the canvas…");
		row->addWidget(input, 1);
		QPushButton *send = new QPushButton("Send", this);
		row->addWidget(send);
		layout->addLayout(row);

		connect(send, &QPushButton::clicked, this, [this]() { onSend(); });
		connect(input, &QLineEdit::returnPressed, this, [this]() { onSend(); });

		fadeTimer = new QTimer(this);
		fadeTimer->setInterval(50);
		connect(fadeTimer, &QTimer::timeout, this, [this]() { onFadeTick(); });

		loadShortcuts();

		reply("Hi — I live beside the canvas. Tell me what to do in plain words, "
		      "like \"add my webcam bottom right\" or \"hide the webcam\". "
		      "I understand lots of ways to say the same thing, and if I'm not "
		      "sure what you mean I'll ask instead of guessing. "
		      "Type \"help\" to see everything I can do, or \"save shortcut intro = ...\" "
		      "to teach me a word of your own.");
	}

	void reply(const QString &text)
	{
		log->appendPlainText(text);
	}

private:
	/* --- Shortcuts: saved in OBS's own settings, so they survive restarts. --- */
	void loadShortcuts()
	{
		QSettings s(QSettings::IniFormat, QSettings::UserScope, "OBS", "CanvasChatbox");
		QStringList keys = s.allKeys();
		for (const QString &k : keys) {
			if (k.startsWith("shortcut/"))
				shortcuts[k.mid(9)] = s.value(k).toString();
		}
	}

	void saveShortcut(const QString &name, const QString &command)
	{
		shortcuts[name] = command;
		QSettings s(QSettings::IniFormat, QSettings::UserScope, "OBS", "CanvasChatbox");
		s.setValue("shortcut/" + name, command);
	}

	void deleteShortcut(const QString &name)
	{
		shortcuts.remove(name);
		QSettings s(QSettings::IniFormat, QSettings::UserScope, "OBS", "CanvasChatbox");
		s.remove("shortcut/" + name);
	}

	void onSend()
	{
		QString text = input->text().trimmed();
		if (text.isEmpty())
			return;
		input->clear();
		log->appendPlainText(QString("> %1").arg(text));

		/* Waiting on a pasted chat box link? */
		if (pendingChat) {
			QString lower = text.toLower().trimmed();
			if (text.contains("http")) {
				pendingChat = false;
				obs_source_t *sceneSource = nullptr;
				obs_scene_t *scene = currentScene(&sceneSource);
				if (!scene) {
					reply("No scene is open right now — open a scene first, then paste the link again.");
					return;
				}
				buildChatFromLink(scene, text, lower);
				obs_source_release(sceneSource);
				return;
			}
			if (lower.contains("streamlabs") || lower.contains("streamelements") ||
			    lower.contains("chat") || lower.contains("link")) {
				/* Still talking about the link - keep waiting for the paste. */
				reply("Paste the link itself and I'll add it straight away.");
				return;
			}
			/* Something else entirely - drop the wait and handle it as a new command. */
			pendingChat = false;
		}

		/* Answering a clarifying question? */
		if (!pendingOptions.isEmpty()) {
			QString lower = text.toLower().trimmed();
			int pick = -1;
			bool ok = false;
			int n = lower.toInt(&ok);
			if (ok && n >= 1 && n <= pendingOptions.size())
				pick = n - 1;
			if (pick < 0) {
				for (int i = 0; i < pendingOptions.size(); i++) {
					if (lower.contains(pendingOptions.at(i).toLower())) {
						pick = i;
						break;
					}
				}
			}
			QString original = pendingOriginal;
			QString phrase = pendingPhrase;
			QStringList options = pendingOptions;
			pendingOptions.clear();
			pendingOriginal.clear();
			pendingPhrase.clear();
			if (pick >= 0) {
				QString chosen = options.at(pick);
				QString again = original;
				int at = again.toLower().indexOf(phrase.toLower());
				if (at >= 0)
					again = again.left(at) + chosen + again.mid(at + phrase.length());
				else
					again = original + " " + chosen;
				log->appendPlainText(QString("(you picked %1)").arg(chosen));
				handleCommand(again);
				return;
			}
			/* Not an answer - treat it as a fresh command. */
		}

		handleCommand(text);
	}

	/* Ask one short question instead of guessing. The next thing the user
	 * types answers it (a number, or the name). */
	void askWhich(const QString &original, const QString &phrase,
		      const QStringList &options, bool isScene, const QString &what)
	{
		pendingOriginal = original;
		pendingPhrase = phrase;
		pendingOptions = options;
		pendingIsScene = isScene;
		QString list;
		for (int i = 0; i < options.size(); i++) {
			if (i > 0)
				list += ", ";
			list += QString("%1) %2").arg(i + 1).arg(options.at(i));
		}
		reply(QString("Which %1? %2 — type the number or the name.")
			      .arg(what, list));
	}

	obs_scene_t *currentScene(obs_source_t **sceneSourceOut)
	{
		obs_source_t *sceneSource = obs_frontend_get_current_scene();
		if (!sceneSource)
			return nullptr;
		*sceneSourceOut = sceneSource;
		return obs_scene_from_source(sceneSource);
	}

	/* --- Target resolution: one item, or ask when several match. --- */
	enum TargetResult { TargetFound, TargetMissing, TargetAsked };

	obs_sceneitem_t *findTarget(obs_scene_t *scene, const QString &original,
				    const QString &lower, TargetResult &result)
	{
		CollectCtx ctx;
		obs_scene_enum_items(scene, collectCb, &ctx);
		std::vector<obs_sceneitem_t *> cands;
		QString phrase;
		auto addCand = [&](obs_sceneitem_t *it) {
			for (obs_sceneitem_t *c : cands) {
				if (c == it)
					return;
			}
			obs_sceneitem_addref(it);
			cands.push_back(it);
		};
		/* 1) full name appears in the command. When several names match
		 * (e.g. "Webcam" and "Webcam 2" in "remove webcam 2"), the
		 * longest - most specific - name wins, so the exact source
		 * he named is the one that goes. */
		int bestLen = 0;
		for (obs_sceneitem_t *it : ctx.items) {
			QString name = sourceName(it).toLower();
			if (!name.isEmpty() && lower.contains(name) && name.length() >= bestLen)
				bestLen = name.length();
		}
		for (obs_sceneitem_t *it : ctx.items) {
			QString name = sourceName(it).toLower();
			if (!name.isEmpty() && lower.contains(name) && name.length() == bestLen) {
				phrase = sourceName(it);
				addCand(it);
			}
		}
		/* 2) kind match (webcam, game, text...) */
		if (cands.empty()) {
			const Kind *kind = findKind(lower);
			if (kind) {
				phrase = kind->key;
				for (obs_sceneitem_t *it : ctx.items) {
					if (sourceId(it) == kind->id)
						addCand(it);
				}
			}
		}
		/* 3) "background" means the item named Background */
		if (cands.empty() && lower.contains("background")) {
			phrase = "Background";
			for (obs_sceneitem_t *it : ctx.items) {
				if (sourceName(it).toLower() == "background")
					addCand(it);
			}
		}
		releaseItems(ctx.items);
		if (cands.empty()) {
			result = TargetMissing;
			return nullptr;
		}
		if (cands.size() == 1) {
			result = TargetFound;
			return cands[0];
		}
		QStringList names;
		for (obs_sceneitem_t *it : cands) {
			names.append(sourceName(it));
			obs_sceneitem_release(it);
		}
		askWhich(original, phrase, names, false, "one");
		result = TargetAsked;
		return nullptr;
	}

	/* A scene by name from the command, or ask when the name is unclear. */
	obs_source_t *findTargetScene(const QString &original, const QString &lower,
				      const QString &afterWord, TargetResult &result)
	{
		QStringList names = allSceneNames();
		/* Name given after the word, e.g. "switch to scene Gaming" */
		QString wanted;
		int idx = lower.indexOf(afterWord);
		if (idx >= 0)
			wanted = original.mid(idx + afterWord.length()).trimmed();
		wanted.remove('"');
		if (!wanted.isEmpty()) {
			obs_source_t *sc = findSceneSource(wanted);
			if (sc) {
				result = TargetFound;
				return sc;
			}
			/* Partial name: "switch to Gaming" when the scene is "Gaming Night" */
			QStringList partial;
			for (const QString &n : names) {
				if (n.toLower().contains(wanted.toLower()))
					partial.append(n);
			}
			if (partial.size() == 1) {
				result = TargetFound;
				return findSceneSource(partial.at(0));
			}
			if (partial.size() > 1) {
				askWhich(original, wanted, partial, true, "scene");
				result = TargetAsked;
				return nullptr;
			}
			result = TargetMissing;
			return nullptr;
		}
		if (names.size() == 1) {
			result = TargetFound;
			return findSceneSource(names.at(0));
		}
		askWhich(original, afterWord, names, true, "scene");
		result = TargetAsked;
		return nullptr;
	}

	void pushUndo(std::unique_ptr<UndoEntry> entry)
	{
		undoStack.push_back(std::move(entry));
		while (undoStack.size() > 50)
			undoStack.erase(undoStack.begin());
	}

	std::unique_ptr<UndoEntry> makeUndo(UndoEntry::Type type, const QString &label)
	{
		auto e = std::make_unique<UndoEntry>();
		e->type = type;
		e->label = label;
		e->sceneName = currentSceneName();
		return e;
	}

	/* Snapshot a source's settings for undo (text style changes). */
	obs_data_t *snapshotSettings(obs_source_t *src)
	{
		obs_data_t *cur = obs_source_get_settings(src);
		if (!cur)
			return nullptr;
		obs_data_t *snap = obs_data_create();
		obs_data_apply(snap, cur);
		obs_data_release(cur);
		return snap;
	}

	void captureTransform(UndoEntry *e, obs_sceneitem_t *item)
	{
		obs_sceneitem_get_pos(item, &e->pos);
		obs_sceneitem_get_scale(item, &e->scale);
		e->rot = obs_sceneitem_get_rot(item);
		e->visible = obs_sceneitem_visible(item);
		e->locked = obs_sceneitem_locked(item);
	}

	void applyTransform(obs_sceneitem_t *item, UndoEntry *e)
	{
		obs_sceneitem_set_pos(item, &e->pos);
		obs_sceneitem_set_scale(item, &e->scale);
		obs_sceneitem_set_rot(item, e->rot);
		obs_sceneitem_set_visible(item, e->visible);
		obs_sceneitem_set_locked(item, e->locked);
	}

	void handleCommand(const QString &text)
	{
		QString lower = text.toLower().trimmed();

		/* Clearing the whole canvas is destructive, so confirm once in
		 * the chatbox itself - unless he says it twice in a row. */
		if (pendingClear) {
			if (lower == "yes" || lower == "yes clear it" ||
			    lower.contains("clear canvas") || lower.contains("clear the scene")) {
				pendingClear = false;
				clearCanvas();
				return;
			}
			pendingClear = false; /* anything else cancels it */
		}
		if (lower.contains("clear canvas") || lower.contains("clear the scene")) {
			pendingClear = true;
			reply("Clear the whole canvas? That removes EVERYTHING on this scene. "
			      "Type \"yes\" to confirm — or say \"clear canvas\" again.");
			return;
		}

		/* He said yes (or no) to a build sketch. Anything else cancels it. */
		if (pendingBuild) {
			if (lower == "yes" || lower == "yes build it" || lower == "build this" ||
			    lower == "go" || lower == "go ahead" || lower == "do it") {
				QString cmd = pendingBuildText;
				pendingBuild = false;
				doBuildOrPreset(cmd, cmd.toLower().trimmed(), true);
				return;
			}
			pendingBuild = false;
		}

		/* Answering a "place person" question: the pose or the spot. */
		if (!pendingPersonText.isEmpty()) {
			bool hasPose = lower.contains("sit") || lower.contains("seat") ||
				       lower.contains("stand");
			bool hasSpot = lower.contains("bottom") || lower.contains("top") ||
				       lower.contains("left") || lower.contains("right") ||
				       lower.contains("center") || lower.contains("centre") ||
				       lower.contains("middle");
			float px = 0.0f, py = 0.0f;
			if (!hasSpot && parseXY(lower, px, py))
				hasSpot = true;
			if (hasPose || hasSpot) {
				QString cmd = pendingPersonText + " " + text;
				pendingPersonText.clear();
				obs_source_t *sceneSource = nullptr;
				obs_scene_t *scene = currentScene(&sceneSource);
				if (scene) {
					doPlacePerson(scene, cmd, cmd.toLower().trimmed());
					obs_source_release(sceneSource);
				}
				return;
			}
			pendingPersonText.clear(); /* anything else cancels it */
		}

		if (lower == "help" || lower.contains("what can you do") ||
		    lower.contains("what do you do")) {
			doHelp();
			return;
		}

		/* Remember the last real command so "repeat" can run it again. */
		bool isMeta = lower == "undo" || lower.contains("undo that") ||
			      lower == "repeat" || lower.contains("do that again") ||
			      lower == "again" || lower.startsWith("save shortcut") ||
			      lower.startsWith("delete shortcut") ||
			      lower == "list shortcuts";
		if (!isMeta)
			lastCommand = text;

		if (lower == "undo" || lower.contains("undo that")) {
			doUndo();
			return;
		}
		if (lower == "repeat" || lower.contains("do that again") || lower == "again") {
			doRepeat();
			return;
		}

		/* Shortcuts. */
		if (lower.startsWith("save shortcut") || lower.startsWith("delete shortcut") ||
		    lower == "list shortcuts" || lower.startsWith("shortcut ") ||
		    lower.startsWith("run shortcut ") || lower.startsWith("run ")) {
			doShortcut(text, lower);
			return;
		}
		if (!lower.contains(' ') && shortcuts.contains(lower)) {
			handleCommand(shortcuts[lower]);
			return;
		}

		/* Read-only questions - answer, don't change anything. */
		if (lower.contains("what time is it") || lower == "time" ||
		    lower.contains("list scenes") || lower.contains("list sources") ||
		    lower.contains("what scene am i on") || lower.contains("which scene am i on") ||
		    lower.contains("how many sources") || lower.contains("am i live") ||
		    lower.contains("is the recording on") || lower.contains("is recording on") ||
		    lower.startsWith("where is ")) {
			doAsk(text, lower);
			return;
		}

		/* Full-scene builds, presets, layouts. */
		if (lower.startsWith("build") || lower.contains("make it look like a professional") ||
		    lower.contains("make it look pro") ||
		    lower.contains(" layout") || lower.contains("layout ") ||
		    lower.startsWith("save this layout") || lower.startsWith("save layout") ||
		    lower.startsWith("load layout")) {
			if (doBuildOrPreset(text, lower, false))
				return;
		}

		obs_source_t *sceneSource = nullptr;
		obs_scene_t *scene = currentScene(&sceneSource);
		if (!scene) {
			reply("No scene is open right now — open a scene first, then try again.");
			return;
		}

		/* Add / move a source between scenes, then switch to the target
		 * scene. "add X from A to B" copies it, "move X from A to B"
		 * takes it out of A. Short forms ("add X to scene B",
		 * "move X to scene B") copy/move from this scene. This runs
		 * BEFORE doAdd / doSceneCommand, so neither steals it.
		 * "move all ... to scene" and "copy layout ... to scene" are
		 * NOT cross-source commands - they fall through below. */
		if (!lower.contains("move all") && !lower.contains("copy layout")) {
			bool cross = false;
			if ((lower.startsWith("add") || lower.startsWith("move") ||
			     lower.contains(" add ") || lower.contains(" move ")) &&
			    lower.contains(" to scene "))
				cross = true;
			else if ((lower.startsWith("add") || lower.startsWith("move")) &&
				 lower.contains(" from ") && lower.contains(" to ")) {
				/* "add X from Gaming to Late Night" (no word
				 * "scene"): only a cross-scene command when
				 * the from-part is a real scene name, so
				 * "move the webcam from top left to bottom
				 * right" is NOT stolen here. */
				int f = lower.indexOf(" from ");
				int t = lower.lastIndexOf(" to ");
				if (f >= 0 && t > f) {
					QString fp = lower.mid(f + 6, t - (f + 6)).trimmed();
					if (fp.startsWith("scene "))
						fp = fp.mid(6).trimmed();
					QStringList names = allSceneNames();
					for (const QString &n : names) {
						if (n.toLower() == fp ||
						    n.toLower().contains(fp) ||
						    fp.contains(n.toLower())) {
							cross = true;
							break;
						}
					}
				}
			}
			if (cross) {
				doCrossSceneSource(scene, text, lower);
				obs_source_release(sceneSource);
				return;
			}
		}

		/* Move a source to another scene (fallback for wordings the
		 * cross-scene check above did not catch). */
		if ((lower.startsWith("move") || lower.contains("move ")) &&
		    lower.contains(" to scene ")) {
			doMoveSourceToScene(scene, text, lower);
			obs_source_release(sceneSource);
			return;
		}

		/* Scene commands. */
		if (lower.contains("scene")) {
			if (doSceneCommand(scene, sceneSource, text, lower)) {
				obs_source_release(sceneSource);
				return;
			}
		}

		/* Stream / record / replay / virtual camera / studio mode. */
		if (lower.contains("stream") || lower.contains("recording") ||
		    lower.contains("replay") || lower.contains("live") ||
		    lower.contains("virtual camera") || lower.contains("studio mode") ||
		    lower.contains("screenshot")) {
			if (doStreamCommand(text, lower)) {
				obs_source_release(sceneSource);
				return;
			}
		}

		if (lower.contains("background")) {
			doBackground(scene, text, lower);
		} else if (lower.contains("hide all") || lower.contains("show all") ||
			   lower.contains("lock all") || lower.contains("unlock all") ||
			   lower.startsWith("hide") || lower.contains(" hide ") ||
			   lower.startsWith("show") || lower.contains(" show ") ||
			   lower.contains("turn off") || lower.contains("turn on") ||
			   lower.contains("unhide") || lower.startsWith("lock") ||
			   lower.contains(" lock ") || lower.startsWith("unlock") ||
			   lower.contains(" unlock ") || lower.contains(" from view") ||
			   lower.contains("off screen") || lower.startsWith("solo") ||
			   lower.contains(" solo ") || lower.startsWith("toggle") ||
			   lower.contains(" toggle ")) {
			doVisibility(scene, text, lower);
		} else if (lower.startsWith("duplicate") || lower.contains(" duplicate ") ||
			   lower.startsWith("copy ") || lower.contains(" copy ")) {
			doDuplicate(scene, text, lower);
		} else if (lower.contains("filter") || lower.contains("opacity") ||
			   lower.contains("opaque") || lower.contains("loop")) {
			doFilter(scene, text, lower);
		} else if (lower.contains("volume") || lower.contains("mute") ||
			   lower.contains("unmute") || lower.contains("silence") ||
			   lower.contains("louder") || lower.contains("quieter") ||
			   lower.contains("fade") || lower.contains("monitor") ||
			   lower.contains("pan ") || lower.contains(" gain ")) {
			doAudio(scene, text, lower);
		} else if (lower.contains("text") || lower.contains("show the time") ||
			   lower.contains("show the date") ||
			   (lower.contains("all text") && lower.contains("same size"))) {
			doText(scene, text, lower);
		} else if (lower.contains("person")) {
			doPlacePerson(scene, text, lower);
		} else if ((lower.startsWith("set") || lower.contains(" set ") ||
			   lower.startsWith("change") || lower.contains(" change ")) &&
			   lower.contains("browser") &&
			   (lower.contains("url") || lower.contains("link") || lower.contains("website"))) {
			doBrowserUrl(scene, text, lower);
		} else if (lower.contains("align") || lower.contains("center") ||
			   lower.contains("centre") || lower.contains("snap") ||
			   lower.contains("frame") || lower.contains("border") ||
			   lower.contains("swap") || lower.contains("opposite corner") ||
			   lower.contains("focus ") || lower.contains("reset the layout") ||
			   lower.contains("tidy") || lower.contains("reset transform") ||
			   lower.contains("reset the transform") || lower.contains("crop") ||
			   lower.contains("same size as") || lower.contains("16:9") ||
			   lower.contains("16 by 9") || lower.contains("on top of")) {
			doLayout(scene, text, lower);
		} else if (lower.contains("rotate") || lower.contains("flip") ||
			   lower.contains("mirror")) {
			doRotateFlip(scene, text, lower);
		} else if (lower.startsWith("remove") || lower.startsWith("delete") ||
			   lower.contains(" remove ") || lower.contains(" delete ") ||
			   lower.contains("get rid of") || lower.contains("clear the scene")) {
			doRemove(scene, text, lower);
		} else if (lower.startsWith("add")) {
			doAdd(scene, text, lower);
		} else if (lower.startsWith("move") || lower.startsWith("nudge") ||
			   lower.contains(" nudge ")) {
			doMove(scene, lower);
		} else if (lower.contains("bigger") || lower.contains("larger") ||
			   lower.contains("smaller") || lower.contains("resize") ||
			   lower.contains("big") || lower.contains("small") ||
			   lower.contains("half") || lower.contains("double") ||
			   lower.contains("twice") || lower.contains("fullscreen") ||
			   lower.contains("full screen") || lower.contains("wide") ||
			   lower.contains("width") || lower.contains("tall") ||
			   lower.contains("height") || lower.contains("fit to screen") ||
			   lower.contains("stretch") || lower.contains("all webcam") ||
			   lower.contains("all camera")) {
			doResize(scene, text, lower);
		} else {
			reply("I didn't catch that. Try: add my webcam bottom right · "
			      "make the game bigger · hide the webcam · go live · undo · "
			      "build me a scene with game fullscreen, webcam bottom right · "
			      "make it look pro. Type \"help\" for the full list.");
		}

		obs_source_release(sceneSource);
	}

	void doHelp()
	{
		reply("I understand plain words — say it any way you like, and if I'm not sure "
		      "I'll ask instead of guessing. What I can do:\n"
		      "- Sources: add webcam / game / display / window / browser / mic / audio / text / image / colour / media — \"add my webcam bottom right\", \"add text hello\", \"add image\" (I'll ask you to pick the file)\n"
		      "- Chat: \"add chat\" — I'll ask you to paste your chat box link first (Streamlabs, StreamElements or any chat overlay link), then I add it as a browser source\n"
		      "- Move & size: \"move the webcam to top left\", \"make the game bigger\", \"make the webcam half the size\", \"resize the image to 50%\", \"set the webcam to 640 by 360\"\n"
		      "- Show & hide: \"hide the webcam\", \"show the chat\", \"lock the game\", \"unlock everything\", \"solo the webcam\"\n"
		      "- Scenes: \"new scene Gaming\", \"switch to scene Gaming\", \"rename this scene to Late Night\", \"duplicate the scene\", \"list scenes\"\n"
		      "- Add / move between scenes (and I switch to that scene): \"add webcam from Gaming to Late Night\" copies it, the original stays in Gaming; \"move webcam from Gaming to Late Night\" moves it out of Gaming; \"add webcam to scene Late Night\" / \"move webcam to scene Late Night\" copy/move it from this scene\n"
		      "- Build it all at once: \"build me a scene with game fullscreen, webcam bottom right, chat on the left and my mic\"\n"
		      "- Make it pro: \"make it look like a professional stream\" — or ask for a style: pro, clean, gaming, just chatting, BRB, starting soon\n"
		      "- Layouts: \"load layout: webcam bottom right 25%; game fullscreen\" — or \"save this layout as late night\" then \"load layout late night\"\n"
		      "- Rotate & flip: \"rotate the webcam 90 degrees\", \"flip the webcam\"\n"
		      "- Filters: \"add LUT to the game\", \"add chroma key to the webcam\", \"add noise suppression to the mic\"\n"
		      "- Audio: \"mute the mic\", \"set the mic volume to 50\", \"fade out the music\"\n"
		      "- Stream: \"go live\", \"stop the stream\", \"start recording\", \"save the replay\", \"start virtual camera\"\n"
		      "- Text: \"change the text to hello\", \"make the text font size 48\", \"make the text red\"\n"
		      "- Remove by name: \"remove webcam\" or \"remove chat\" takes out that exact source\n"
		      "- \"clear canvas\" removes everything — I'll ask you to confirm first (or say it twice)\n"
		      "- Big builds (a whole scene, a makeover, a layout) show you a sketch first — say \"yes\" to build it\n"
		      "- Place a person: \"place person sitting bottom right\" — bottom edge on the seat/floor line (the cutout and pose come from FRIDAY first)\n"
		      "- More: \"fit the webcam to screen\", \"set width to 800\", \"set all webcams to 25%\", \"reset transform\", \"crop 20\", \"same size as\", \"16:9\", \"set opacity to 50\", \"loop the video\", \"show the time\", \"set the browser URL to ...\"\n"
		      "- Shortcuts: \"save shortcut intro = add webcam bottom right\" — then just type \"intro\"\n"
		      "- \"undo\" takes the last change back, \"repeat\" runs the last command again.");
	}

	/* --- File picker: when an image is mentioned with no path, ask him to
	 * pick it FIRST, then build with the file he chose. Never guess. --- */
	QString pickImageFile(const QString &what)
	{
		QString path = QFileDialog::getOpenFileName(
			nullptr, QString("Pick the image for %1").arg(what), QString(),
			"Images (*.png *.jpg *.jpeg *.gif *.bmp *.webp)");
		return path;
	}

	void doBackground(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);

		QString path = quotedPath(text);
		bool wantsImage = lower.contains("image") || lower.contains("picture") ||
				  lower.contains("photo") || !path.isEmpty();

		if (wantsImage) {
			if (path.isEmpty())
				path = pickImageFile("the background");
			if (!path.isEmpty()) {
				/* Remember the old background so undo can bring it back. */
				obs_sceneitem_t *old = obs_scene_find_source(scene, "Background");
				auto undo = makeUndo(UndoEntry::Background, "background");
				if (old) {
					undo->source = obs_source_get_ref(obs_sceneitem_get_source(old));
					captureTransform(undo.get(), old);
					obs_sceneitem_release(old);
				}
				removeNamed(scene, "Background");
				obs_data_t *settings = obs_data_create();
				obs_data_set_string(settings, "file",
						    path.toUtf8().constData());
				obs_source_t *src = obs_source_create("image_source", "Background",
								      settings, nullptr);
				obs_data_release(settings);
				if (!src) {
					reply("I couldn't load that image file — check the file and try again.");
					return;
				}
				obs_sceneitem_t *item = obs_scene_add(scene, src);
				uint32_t nw = obs_source_get_width(src);
				uint32_t nh = obs_source_get_height(src);
				struct vec2 scale = {nw > 0 ? (float)cw / (float)nw : 1.0f,
						     nh > 0 ? (float)ch / (float)nh : 1.0f};
				struct vec2 pos = {0.0f, 0.0f};
				obs_sceneitem_set_scale(item, &scale);
				obs_sceneitem_set_pos(item, &pos);
				obs_sceneitem_set_order_position(item, 0);
				obs_sceneitem_release(item);
				obs_source_release(src);
				pushUndo(std::move(undo));
				reply("Done — that image is now the background, full canvas.");
				return;
			}
			if (lower.contains("use this image") || lower.contains("use that image")) {
				/* "use this image as background" - stretch an image already on the canvas. */
				obs_sceneitem_t *item = findItem(scene, "image");
				if (!item) {
					reply("There's no image on the canvas yet — pick one and I'll use it. (No file was guessed.)");
					return;
				}
				auto undo = makeUndo(UndoEntry::Background, "background");
				obs_sceneitem_t *old = obs_scene_find_source(scene, "Background");
				if (old) {
					undo->source = obs_source_get_ref(obs_sceneitem_get_source(old));
					captureTransform(undo.get(), old);
					obs_sceneitem_release(old);
				}
				obs_source_t *src = obs_sceneitem_get_source(item);
				uint32_t nw = src ? obs_source_get_width(src) : 0;
				uint32_t nh = src ? obs_source_get_height(src) : 0;
				struct vec2 scale = {nw > 0 ? (float)cw / (float)nw : 1.0f,
						     nh > 0 ? (float)ch / (float)nh : 1.0f};
				struct vec2 pos = {0.0f, 0.0f};
				obs_sceneitem_set_scale(item, &scale);
				obs_sceneitem_set_pos(item, &pos);
				obs_sceneitem_set_order_position(item, 0);
				obs_sceneitem_release(item);
				pushUndo(std::move(undo));
				reply("Done — the image is now the background, full canvas.");
				return;
			}
			reply("No image picked — nothing changed. Say it again and pick the file when the window pops up.");
			return;
		}

		bool ok = false;
		uint32_t color = colorForName(lower, ok);
		if (!ok) {
			/* Hex colour: set background to #1A2B3C */
			QRegularExpression hexRe("#([0-9a-fA-F]{6})");
			QRegularExpressionMatch hm = hexRe.match(lower);
			if (hm.hasMatch()) {
				QString hex = hm.captured(1);
				bool hok = false;
				uint32_t rgb = hex.toUInt(&hok, 16);
				if (hok)
					color = 0xFF000000 | rgb;
				ok = hok;
			}
		}
		if (!ok) {
			reply("Which colour? Try: set background to black, white, red, green, "
			      "blue, yellow, purple, pink, orange or grey — or a hex like #1A2B3C. "
			      "Or: use this image as background.");
			return;
		}
		auto undo = makeUndo(UndoEntry::Background, "background");
		obs_sceneitem_t *old = obs_scene_find_source(scene, "Background");
		if (old) {
			undo->source = obs_source_get_ref(obs_sceneitem_get_source(old));
			captureTransform(undo.get(), old);
			obs_sceneitem_release(old);
		}
		removeNamed(scene, "Background");
		obs_data_t *settings = obs_data_create();
		obs_data_set_int(settings, "color", (long long)color);
		obs_data_set_int(settings, "width", (long long)cw);
		obs_data_set_int(settings, "height", (long long)ch);
		obs_source_t *src = obs_source_create("color_source", "Background", settings, nullptr);
		obs_data_release(settings);
		if (!src) {
			reply("I couldn't make a colour background right now.");
			return;
		}
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		struct vec2 pos = {0.0f, 0.0f};
		obs_sceneitem_set_pos(item, &pos);
		obs_sceneitem_set_order_position(item, 0);
		obs_sceneitem_release(item);
		obs_source_release(src);
		pushUndo(std::move(undo));
		reply("Done — background set, full canvas.");
	}

	void removeNamed(obs_scene_t *scene, const char *name)
	{
		obs_sceneitem_t *item = obs_scene_find_source(scene, name);
		if (item) {
			obs_sceneitem_remove(item);
			obs_sceneitem_release(item);
		}
	}

	/* Find an item by source name in a scene (no ref juggling for the caller:
	 * returns an addref'd item or nullptr). */
	obs_sceneitem_t *findItemByName(obs_scene_t *scene, const QString &name)
	{
		obs_sceneitem_t *item = obs_scene_find_source(scene, name.toUtf8().constData());
		return item; /* obs_scene_find_source returns an addref'd item */
	}

	/* Clear everything on the current scene. Only ever called after the
	 * confirm step in handleCommand - never straight from a bare command. */
	void clearCanvas()
	{
		obs_source_t *sceneSource = nullptr;
		obs_scene_t *scene = currentScene(&sceneSource);
		if (!scene) {
			reply("No scene is open right now.");
			return;
		}
		CollectCtx ctx;
		obs_scene_enum_items(scene, collectCb, &ctx);
		int n = (int)ctx.items.size();
		for (obs_sceneitem_t *it : ctx.items)
			obs_sceneitem_remove(it);
		releaseItems(ctx.items);
		obs_source_release(sceneSource);
		reply(QString("Done — cleared the canvas, removed %1 sources.").arg(n));
	}

	void doRemove(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* "remove X and Y" - take out more than one at once. */
		if (lower.contains(" and ")) {
			QString rest = lower;
			rest = rest.remove("remove").remove("delete").trimmed();
			QStringList parts = rest.split(" and ");
			int done = 0;
			for (const QString &p : parts) {
				TargetResult r;
				obs_sceneitem_t *item = findTarget(scene, text, p.trimmed(), r);
				if (r != TargetFound)
					continue;
				auto undo = makeUndo(UndoEntry::Remove, "remove");
				undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
				captureTransform(undo.get(), item);
				undo->oldName = sourceName(item);
				obs_sceneitem_remove(item);
				obs_sceneitem_release(item);
				pushUndo(std::move(undo));
				done++;
			}
			if (done > 0) {
				reply(QString("Done — removed %1 sources.").arg(done));
				return;
			}
			reply("I couldn't find those on the canvas — check the names and try again.");
			return;
		}
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("I couldn't find that on the canvas — check the name and try again.");
			return;
		}
		QString name = sourceName(item);
		auto undo = makeUndo(UndoEntry::Remove, "remove");
		undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
		captureTransform(undo.get(), item);
		undo->oldName = name;
		obs_sceneitem_remove(item);
		obs_sceneitem_release(item);
		pushUndo(std::move(undo));
		reply(QString("Done — removed %1. Say \"undo\" if that wasn't what you meant.").arg(name));
	}

	/* --- Chat overlay links. "Add chat" is NOT a platform chat page:
	 * it is a chat box OVERLAY LINK like Streamlabs or StreamElements
	 * give you - the widget URL you paste in as a browser source.
	 * So the chatbox asks him to paste the link FIRST, then adds it.
	 * Streamlabs and StreamElements are the main ones, but any pasted
	 * chat overlay URL works. Never guess a URL, never default to a
	 * channel. --- */
	bool pendingChat = false;

	void askChat()
	{
		pendingChat = true;
		reply("Paste your chat box link first, sir — from Streamlabs, StreamElements, "
		      "or any other chat overlay. I'll add it as a browser source once you paste it.");
	}

	/* The pasted link arrives as the next message; onSend routes it here. */
	void buildChatFromLink(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		QRegularExpression urlRe("(https?://\\S+)");
		QRegularExpressionMatch m = urlRe.match(text);
		if (!m.hasMatch()) {
			reply("That doesn't look like a link — paste the chat box link from Streamlabs or StreamElements and I'll add it.");
			return;
		}
		addBrowserSource(scene, "Chat", m.captured(1), lower);
	}


	/* Change a browser source's URL: "set the browser URL to https://...". */
	void doBrowserUrl(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		QRegularExpression urlRe("(https?://\\S+)");
		QRegularExpressionMatch m = urlRe.match(text);
		if (!m.hasMatch()) {
			reply("Paste the link too — say: set the browser URL to https://example.com");
			return;
		}
		QString url = m.captured(1);
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			item = findItemByName(scene, "Chat");
			if (!item) {
				CollectCtx ctx;
				obs_scene_enum_items(scene, collectCb, &ctx);
				for (obs_sceneitem_t *it : ctx.items) {
					if (sourceId(it) == "browser_source") {
						item = it;
						obs_sceneitem_addref(item);
						break;
					}
				}
				releaseItems(ctx.items);
			}
		}
		if (!item) {
			reply("No browser source on the canvas yet — add one first.");
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		obs_data_t *settings = obs_source_get_settings(src);
		obs_data_set_string(settings, "url", url.toUtf8().constData());
		obs_source_update(src, settings);
		obs_data_release(settings);
		QString name = sourceName(item);
		obs_sceneitem_release(item);
		reply(QString("Done — %1 now shows %2.").arg(name, url));
	}

	void doAddChat(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* A link was given outright - build it straight away, no questions. */
		QRegularExpression urlRe("(https?://\\S+)");
		QRegularExpressionMatch m = urlRe.match(text);
		if (m.hasMatch()) {
			addBrowserSource(scene, "Chat", m.captured(1), lower);
			return;
		}
		/* Otherwise ask FIRST for the link, then build once he pastes it. */
		askChat();
	}

	/* Add a browser source (chat or plain browser) at a parsed spot. */
	void addBrowserSource(obs_scene_t *scene, const QString &name, const QString &url,
			      const QString &lower)
	{
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		/* Reuse an existing source of the same name instead of stacking up. */
		obs_sceneitem_t *old = findItemByName(scene, name);
		if (old) {
			obs_source_t *src = obs_sceneitem_get_source(old);
			obs_data_t *settings = obs_source_get_settings(src);
			obs_data_set_string(settings, "url", url.toUtf8().constData());
			obs_source_update(src, settings);
			obs_data_release(settings);
			float w = 0.0f, h = 0.0f;
			itemSize(old, w, h);
			placeItem(old, lower, cw, ch, w, h);
			obs_sceneitem_release(old);
			reply(QString("Done — %1 now shows %2.").arg(name, url));
			return;
		}
		QString useName = name;
		obs_data_t *settings = obs_data_create();
		obs_data_set_string(settings, "url", url.toUtf8().constData());
		obs_data_set_int(settings, "width", 1280);
		obs_data_set_int(settings, "height", 720);
		obs_source_t *src = obs_source_create("browser_source", useName.toUtf8().constData(),
						      settings, nullptr);
		obs_data_release(settings);
		if (!src) {
			reply(QString("I couldn't add %1 right now.").arg(name));
			return;
		}
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		float w = 0.0f, h = 0.0f;
		itemSize(item, w, h);
		placeItem(item, lower, cw, ch, w, h);
		auto undo = makeUndo(UndoEntry::Add, "add");
		undo->source = obs_source_get_ref(src);
		undo->oldName = useName;
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		obs_source_release(src);
		reply(QString("Done — added %1.").arg(useName));
	}

	/* Place an item from words: corners, edges, center, or exact x,y. */
	void placeItem(obs_sceneitem_t *item, const QString &lower, uint32_t cw, uint32_t ch,
		       float w, float h)
	{
		struct vec2 pos = {};
		obs_sceneitem_get_pos(item, &pos);
		float x = 0.0f, y = 0.0f;
		if (parseXY(lower, x, y)) {
			pos.x = x;
			pos.y = y;
		} else if (positionFor(lower, cw, ch, w, h, pos)) {
			/* positionFor filled pos */
		} else if (lower.contains("left edge") || lower.contains("left side")) {
			pos.x = 0.0f;
		} else if (lower.contains("right edge") || lower.contains("right side")) {
			pos.x = (float)cw - w;
		} else if (lower.contains("top edge")) {
			pos.y = 0.0f;
		} else if (lower.contains("bottom edge")) {
			pos.y = (float)ch - h;
		} else if (lower.contains("left")) {
			pos.x = 0.0f;
		} else if (lower.contains("right")) {
			pos.x = (float)cw - w;
		} else {
			pos.x = ((float)cw - w) / 2.0f;
			pos.y = ((float)ch - h) / 2.0f;
		}
		if (pos.x < 0.0f)
			pos.x = 0.0f;
		if (pos.y < 0.0f)
			pos.y = 0.0f;
		obs_sceneitem_set_pos(item, &pos);
	}

	void doAdd(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* "add webcam and mic" - add more than one at once. */
		if (lower.startsWith("add ") && lower.contains(" and ")) {
			QString rest = lower.mid(4).trimmed();
			QStringList parts = rest.split(" and ");
			int done = 0;
			for (const QString &p : parts) {
				QString seg = "add " + p.trimmed();
				QString segLower = seg.toLower();
				if (findKind(segLower) || segLower.contains("person")) {
					doAddOne(scene, seg, segLower);
					done++;
				}
			}
			if (done > 0) {
				reply(QString("Done — added %1 sources.").arg(done));
				return;
			}
		}
		doAddOne(scene, text, lower);
	}

	void doAddOne(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);

		/* Chat is special: ask first (unless a URL or platform was given). */
		if (lower.contains("chat") && !lower.contains("http")) {
			const Kind *k = findKind(lower);
			if (k && QString(k->key) == "chat") {
				doAddChat(scene, text, lower);
				return;
			}
		}

		/* A person cutout goes through the pose-aware placer. */
		if (lower.contains("person")) {
			doPlacePerson(scene, text, lower);
			return;
		}

		const Kind *kind = findKind(lower);
		if (!kind) {
			reply("Add what? I can add: webcam, game, display, window, browser, "
			      "mic, audio, text, image, colour, media, chat. Try: add my webcam bottom right.");
			return;
		}

		/* Image with no path: pop the picker FIRST, then build with the pick. */
		QString path = quotedPath(text);
		if (QString(kind->id) == "image_source" && path.isEmpty()) {
			path = pickImageFile("the image");
			if (path.isEmpty()) {
				reply("No image picked — nothing added. Say it again and pick the file when the window pops up.");
				return;
			}
		}

		QString name = kind->name;
		/* A colour bar is a strip, not a fullscreen fill. */
		bool isBar = QString(kind->id) == "color_source" && lower.contains("bar");
		if (isBar)
			name = "Bar";
		/* Give repeats a different name so OBS doesn't clash. */
		obs_sceneitem_t *clash = obs_scene_find_source(scene, name.toUtf8().constData());
		if (clash) {
			obs_sceneitem_release(clash);
			static int n = 2;
			name = QString("%1 %2").arg(name).arg(n++);
		}

		obs_data_t *settings = obs_data_create();
		if (QString(kind->id) == "image_source") {
			obs_data_set_string(settings, "file", path.toUtf8().constData());
		} else if (QString(kind->id) == "browser_source") {
			QRegularExpression urlRe("(https?://\\S+)");
			QRegularExpressionMatch m = urlRe.match(text);
			if (m.hasMatch())
				obs_data_set_string(settings, "url", m.captured(1).toUtf8().constData());
			obs_data_set_int(settings, "width", 1280);
			obs_data_set_int(settings, "height", 720);
		} else if (QString(kind->id) == "text_ft2_source") {
			QString words = path.isEmpty() ? QString() : path;
			if (words.isEmpty()) {
				/* text after "add text" */
				int idx = lower.indexOf("text") + 4;
				words = text.mid(idx).trimmed();
				words.remove('"');
			}
			if (words.isEmpty())
				words = "Text";
			obs_data_set_string(settings, "text", words.toUtf8().constData());
		} else if (QString(kind->id) == "color_source") {
			bool ok = false;
			uint32_t color = colorForName(lower, ok);
			if (ok)
				obs_data_set_int(settings, "color", (long long)color);
			if (isBar) {
				if (!ok)
					obs_data_set_int(settings, "color", (long long)0xFF000000);
				obs_data_set_int(settings, "width", (long long)cw);
				obs_data_set_int(settings, "height", 60);
			}
		} else if (QString(kind->id) == "ffmpeg_source") {
			if (path.isEmpty()) {
				obs_data_release(settings);
				reply("Which video? Add it like this: add media \"C:\\path\\to\\clip.mp4\"");
				return;
			}
			obs_data_set_string(settings, "local_file", path.toUtf8().constData());
			obs_data_set_bool(settings, "is_local_file", true);
		}

		obs_source_t *src = obs_source_create(kind->id, name.toUtf8().constData(), settings, nullptr);
		obs_data_release(settings);
		if (!src) {
			reply(QString("I couldn't add %1 right now.").arg(kind->name));
			return;
		}
		obs_sceneitem_t *item = obs_scene_add(scene, src);

		/* Size + place it. */
		float w = 0.0f, h = 0.0f;
		itemSize(item, w, h);
		struct vec2 pos = {0.0f, 0.0f};
		QString k = kind->key;
		if (k == "webcam") {
			/* Webcam: a third of the canvas wide, keeps its shape. */
			uint32_t nw = obs_source_get_width(src);
			uint32_t nh = obs_source_get_height(src);
			if (nw > 0 && nh > 0) {
				float targetW = (float)cw / 3.0f;
				struct vec2 scale = {targetW / (float)nw,
						     targetW / (float)nw};
				obs_sceneitem_set_scale(item, &scale);
				w = targetW;
				h = (float)nh * scale.y;
			}
			if (!positionFor(lower, cw, ch, w, h, pos)) {
				pos.x = (float)cw - w;
				pos.y = (float)ch - h; /* bottom right by default */
			}
			obs_sceneitem_set_pos(item, &pos);
		} else if (k == "text" || k == "image") {
			/* Shrink big images to fit the canvas. */
			if (w > (float)cw || h > (float)ch) {
				float s = std::min((float)cw / w, (float)ch / h);
				struct vec2 scale = {s, s};
				obs_sceneitem_set_scale(item, &scale);
				w *= s;
				h *= s;
			}
			placeItem(item, lower, cw, ch, w, h);
		} else if (k == "mic" || k == "audio") {
			/* Audio source: no picture on the canvas, it joins the mixer. */
			auto undo = makeUndo(UndoEntry::Add, "add");
			undo->source = obs_source_get_ref(src);
			undo->oldName = name;
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			obs_source_release(src);
			reply(QString("Done — added %1 to the mixer (it has its own slider).").arg(name));
			return;
		} else {
			/* game / display / window / browser / media: full canvas */
			pos.x = 0.0f;
			pos.y = 0.0f;
			obs_sceneitem_set_pos(item, &pos);
		}
		if (isBar) {
			struct vec2 barPos = {0.0f, (float)ch - 60.0f};
			if (lower.contains("top"))
				barPos.y = 0.0f;
			obs_sceneitem_set_pos(item, &barPos);
		}
		auto undo = makeUndo(UndoEntry::Add, "add");
		undo->source = obs_source_get_ref(src);
		undo->oldName = name;
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		obs_source_release(src);
		reply(QString("Done — added %1.").arg(name));
	}


	/* --- Place a person cutout, pose-aware. --- */

	/* Read the pose from his words. Sitting first: "sit" also covers
	 * "sitting". Returns false when no pose word is there at all. */
	bool personPose(const QString &lower, bool &sitting)
	{
		if (lower.contains("sit") || lower.contains("seat") ||
		    lower.contains("sat down")) {
			sitting = true;
			return true;
		}
		if (lower.contains("stand")) {
			sitting = false;
			return true;
		}
		return false;
	}

	bool personHasSpot(const QString &lower)
	{
		if (lower.contains("bottom") || lower.contains("top") ||
		    lower.contains("left") || lower.contains("right") ||
		    lower.contains("center") || lower.contains("centre") ||
		    lower.contains("middle"))
			return true;
		float x = 0.0f, y = 0.0f;
		return parseXY(lower, x, y);
	}

	/* Place a person cutout at the exact spot he names, posed the way
	 * the image shows. The cutout (transparent background) and the pose
	 * reading are FRIDAY's job beforehand - this plugin never looks at
	 * an image and cannot cut one out. It just places the file:
	 * sitting = bottom edge on the seat line, standing = feet on the
	 * floor line, scaled to fit the seat / frame. */
	void doPlacePerson(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		/* 1) Pose first: sitting or standing. */
		bool sitting = false;
		if (!personPose(lower, sitting)) {
			pendingPersonText = text;
			reply("Sitting or standing? Say it like: place person sitting bottom right.");
			return;
		}
		/* 2) Spot: the exact place he names. */
		if (!personHasSpot(lower)) {
			pendingPersonText = text;
			reply("Where should they go? Say a spot like bottom right, center, or top left.");
			return;
		}
		/* 3) Image file: picker FIRST when no path is given. */
		QString path = quotedPath(text);
		if (path.isEmpty()) {
			path = pickImageFile("the person cutout");
			if (path.isEmpty()) {
				reply("No image picked — nothing placed. Say it again and pick the cutout when the window pops up.");
				return;
			}
		}
		/* Name it Person, Person 2, ... so repeats never clash. */
		QString name = "Person";
		obs_sceneitem_t *clash = obs_scene_find_source(scene, name.toUtf8().constData());
		if (clash) {
			obs_sceneitem_release(clash);
			static int personN = 2;
			name = QString("Person %1").arg(personN++);
		}
		obs_data_t *settings = obs_data_create();
		obs_data_set_string(settings, "file", path.toUtf8().constData());
		obs_source_t *src = obs_source_create("image_source", name.toUtf8().constData(),
						      settings, nullptr);
		obs_data_release(settings);
		if (!src) {
			reply("I couldn't add that image right now.");
			return;
		}
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		uint32_t nw = obs_source_get_width(src);
		uint32_t nh = obs_source_get_height(src);
		/* Size: sitting fits the seat (~40% of canvas tall), standing
		 * fills the frame (~80%). A % in his words wins over both. */
		float targetH = (float)ch * (sitting ? 0.40f : 0.80f);
		float pct = 0.0f;
		if (parsePercent(lower, pct))
			targetH = (float)ch * (pct / 100.0f);
		else if (lower.contains("half"))
			targetH *= 0.5f;
		else if (lower.contains("small"))
			targetH *= 0.6f;
		else if (lower.contains("big") || lower.contains("large"))
			targetH *= 1.25f;
		float scale = (nh > 0) ? (targetH / (float)nh) : 1.0f;
		/* Floor / seat line: the bottom edge goes on it. Bottom spots
		 * and the middle of the canvas use the canvas bottom; top spots
		 * use the middle line (the seat line of the upper half). An
		 * exact x,y puts the bottom edge right on the point he gave. */
		float floorY = (float)ch;
		float px = 0.0f, py = 0.0f;
		bool exact = parseXY(lower, px, py);
		if (exact) {
			floorY = py;
		} else if (lower.contains("top")) {
			floorY = (float)ch * 0.5f;
		}
		float w = (nw > 0) ? (float)nw * scale : 0.0f;
		float h = (nh > 0) ? (float)nh * scale : 0.0f;
		/* Never let them poke above their floor line: shrink to fit. */
		if (h > floorY && floorY > 0.0f) {
			scale = floorY / (float)nh;
			w = (float)nw * scale;
			h = floorY;
		}
		struct vec2 sc = {scale, scale};
		obs_sceneitem_set_scale(item, &sc);
		struct vec2 pos = {};
		if (exact) {
			pos.x = px - w / 2.0f;
		} else if (lower.contains("left")) {
			pos.x = 0.0f;
		} else if (lower.contains("right")) {
			pos.x = (float)cw - w;
		} else {
			pos.x = ((float)cw - w) / 2.0f;
		}
		pos.y = floorY - h;
		if (pos.x < 0.0f)
			pos.x = 0.0f;
		if (pos.y < 0.0f)
			pos.y = 0.0f;
		obs_sceneitem_set_pos(item, &pos);
		auto undo = makeUndo(UndoEntry::Add, "add");
		undo->source = obs_source_get_ref(src);
		undo->oldName = name;
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		obs_source_release(src);
		reply(QString("Done — placed %1 %2, bottom edge on the %3, %4% of the canvas tall. "
			      "Say \"make them bigger\" or \"smaller\" to resize, or move them like any source.")
			      .arg(name)
			      .arg(sitting ? "sitting" : "standing")
			      .arg((exact || !lower.contains("top")) ? "floor line" : "middle line")
			      .arg((int)((h / (float)ch) * 100.0f)));
	}

	void doMove(obs_scene_t *scene, const QString &lower)
	{
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, lower, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("Move what? I couldn't find that on the canvas. Try: move the webcam to top left.");
			return;
		}
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		float w = 0.0f, h = 0.0f;
		itemSize(item, w, h);
		struct vec2 pos = {};
		obs_sceneitem_get_pos(item, &pos);
		QString name = sourceName(item);
		auto undo = makeUndo(UndoEntry::Transform, "move");
		undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
		captureTransform(undo.get(), item);

		float step = 50.0f;
		if (lower.contains("a little"))
			step = 10.0f;
		else if (lower.contains("a lot"))
			step = 200.0f;
		else {
			float px = 0.0f;
			if (numberAfter(lower, "pixels", px) || numberAfter(lower, "pixel", px))
				step = px;
		}

		float x = 0.0f, y = 0.0f;
		if (parseXY(lower, x, y)) {
			pos.x = x;
			pos.y = y;
		} else if (lower.contains("left") && !lower.contains("bottom") && !lower.contains("top"))
			pos.x -= step;
		else if (lower.contains("right") && !lower.contains("bottom") && !lower.contains("top"))
			pos.x += step;
		else if (lower.contains("up"))
			pos.y -= step;
		else if (lower.contains("down"))
			pos.y += step;
		else if (!positionFor(lower, cw, ch, w, h, pos)) {
			obs_sceneitem_release(item);
			reply("Move it where? Try: move the webcam to top left, bottom right, or center — or \"move the webcam to 100, 200\".");
			return;
		}
		if (pos.x < 0.0f)
			pos.x = 0.0f;
		if (pos.y < 0.0f)
			pos.y = 0.0f;
		if (pos.x > (float)cw - w)
			pos.x = std::max(0.0f, (float)cw - w);
		if (pos.y > (float)ch - h)
			pos.y = std::max(0.0f, (float)ch - h);
		obs_sceneitem_set_pos(item, &pos);
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		reply(QString("Done — moved %1.").arg(name));
	}

	void doResize(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* All webcams at once: "set all webcams to 25%". */
		if (lower.contains("all webcam") || lower.contains("all camera")) {
			float pct2 = 0.0f;
			if (!parsePercent(lower, pct2)) {
				reply("Set all webcams to what %? Say: set all webcams to 25%.");
				return;
			}
			uint32_t cw2 = 0, ch2 = 0;
			canvasSize(cw2, ch2);
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			int n = 0;
			for (obs_sceneitem_t *it : ctx.items) {
				if (sourceId(it) != "dshow_input")
					continue;
				obs_source_t *s2 = obs_sceneitem_get_source(it);
				uint32_t w2 = s2 ? obs_source_get_width(s2) : 0;
				if (w2 == 0)
					continue;
				float sc2 = ((float)cw2 * (pct2 / 100.0f)) / (float)w2;
				struct vec2 sc = {sc2, sc2};
				obs_sceneitem_set_scale(it, &sc);
				n++;
			}
			releaseItems(ctx.items);
			reply(QString("Done — set %1 webcams to %2% of the canvas wide.").arg(n).arg((int)pct2));
			return;
		}

		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("Resize what? I couldn't find that on the canvas. Try: make the game bigger.");
			return;
		}
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		QString name = sourceName(item);
		struct vec2 scale = {};
		obs_sceneitem_get_scale(item, &scale);
		if (scale.x <= 0.0f)
			scale.x = 1.0f;
		if (scale.y <= 0.0f)
			scale.y = 1.0f;
		auto undo = makeUndo(UndoEntry::Transform, "resize");
		undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
		captureTransform(undo.get(), item);

		/* First number in the command, for width/height-only sizes. */
		float num = 0.0f;
		bool hasNum = false;
		{
			QRegularExpression numRe("(\\d+(\\.\\d+)?)");
			QRegularExpressionMatch nm = numRe.match(lower);
			if (nm.hasMatch()) {
				num = nm.captured(1).toFloat();
				hasNum = true;
			}
		}
		if ((lower.contains("width") || lower.contains("wide") ||
		     lower.contains("height") || lower.contains("tall")) && !hasNum) {
			obs_sceneitem_release(item);
			reply("How big? Say: set the webcam width to 800 — or make the chat 500 wide.");
			return;
		}

		float pct = 0.0f;
		float x = 0.0f, y = 0.0f;
		obs_source_t *src = obs_sceneitem_get_source(item);
		uint32_t nw = src ? obs_source_get_width(src) : 0;
		uint32_t nh = src ? obs_source_get_height(src) : 0;
		if (parsePercent(lower, pct) && nw > 0) {
			/* Resize to a share of the canvas width, keeping shape. */
			float targetW = (float)cw * (pct / 100.0f);
			float s = targetW / (float)nw;
			scale.x = s;
			scale.y = s;
		} else if (parseXY(lower, x, y) && nw > 0 && nh > 0 &&
			   (lower.contains(" by ") || lower.contains('x'))) {
			/* Exact size: "set the webcam to 640 by 360". */
			scale.x = x / (float)nw;
			scale.y = y / (float)nh;
		} else if (lower.contains("half")) {
			scale.x *= 0.5f;
			scale.y *= 0.5f;
		} else if (lower.contains("double") || lower.contains("twice")) {
			scale.x *= 2.0f;
			scale.y *= 2.0f;
		} else if (lower.contains("fullscreen") || lower.contains("full screen") || lower.contains("stretch")) {
			if (nw > 0 && nh > 0) {
				scale.x = (float)cw / (float)nw;
				scale.y = (float)ch / (float)nh;
				struct vec2 pos = {0.0f, 0.0f};
				obs_sceneitem_set_pos(item, &pos);
			}

		} else if (lower.contains("fit to screen") || lower.contains("fit the screen")) {
			/* Uniform fit: whole source inside the canvas, shape kept, centered. */
			if (nw > 0 && nh > 0) {
				float s = std::min((float)cw / (float)nw, (float)ch / (float)nh);
				scale.x = s;
				scale.y = s;
				struct vec2 pos = {((float)cw - (float)nw * s) / 2.0f,
						   ((float)ch - (float)nh * s) / 2.0f};
				obs_sceneitem_set_pos(item, &pos);
			}
		} else if ((lower.contains("width") || lower.contains("wide")) && hasNum) {
			/* Width only: "set the webcam width to 800" / "make the chat 500 wide". */
			if (nw > 0)
				scale.x = num / (float)nw;
		} else if ((lower.contains("height") || lower.contains("tall")) && hasNum) {
			/* Height only: "set the chat height to 400". */
			if (nh > 0)
				scale.y = num / (float)nh;
		} else if (lower.contains("bigger") || lower.contains("larger") ||
			   lower.contains("enlarge") || lower.contains("grow") ||
			   (lower.contains("big") && !lower.contains("small"))) {
			scale.x *= 1.25f;
			scale.y *= 1.25f;
		} else {
			scale.x *= 0.8f;
			scale.y *= 0.8f;
		}
		obs_sceneitem_set_scale(item, &scale);
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		reply(QString("Done — resized %1.").arg(name));
	}

	void doVisibility(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* Bulk: hide all / show all / lock all / unlock all. */
		if (lower.contains("hide all") || lower.contains("show all") ||
		    lower.contains("lock all") || lower.contains("unlock all")) {
			bool show = lower.contains("show all");
			bool lock = lower.contains("lock all");
			bool unlock = lower.contains("unlock all");
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			int n = 0;
			for (obs_sceneitem_t *it : ctx.items) {
				if (lock || unlock)
					obs_sceneitem_set_locked(it, lock);
				else
					obs_sceneitem_set_visible(it, show);
				n++;
			}
			releaseItems(ctx.items);
			if (lock)
				reply(QString("Done — locked all %1 sources.").arg(n));
			else if (unlock)
				reply(QString("Done — unlocked all %1 sources.").arg(n));
			else if (show)
				reply(QString("Done — everything is showing again (%1 sources).").arg(n));
			else
				reply(QString("Done — hid all %1 sources. Say \"show all\" to bring them back.").arg(n));
			return;
		}
		/* Solo: hide everything except one. */
		if (lower.startsWith("solo") || lower.contains(" solo ")) {
			TargetResult r;
			obs_sceneitem_t *keep = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!keep) {
				reply("Solo what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(keep);
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			for (obs_sceneitem_t *it : ctx.items) {
				if (it != keep)
					obs_sceneitem_set_visible(it, false);
			}
			obs_sceneitem_set_visible(keep, true);
			releaseItems(ctx.items);
			obs_sceneitem_release(keep);
			reply(QString("Done — only %1 is showing now. Say \"show all\" to bring the rest back.").arg(name));
			return;
		}
		/* Timed: "show the webcam for 10 seconds" / "hide the chat in 10 seconds". */
		if (lower.contains(" for ") || lower.contains(" in ")) {
			float secs = 0.0f;
			if (numberAfter(lower, "for", secs) || numberAfter(lower, "in", secs)) {
				TargetResult r;
				obs_sceneitem_t *item = findTarget(scene, text, lower, r);
				if (r == TargetAsked)
					return;
				if (!item) {
					reply("I couldn't find that on the canvas.");
					return;
				}
				bool showFirst = lower.contains("show ");
				obs_sceneitem_set_visible(item, showFirst);
				QString name = sourceName(item);
				/* Addref BEFORE scheduling: the timer lambda owns one ref,
				 * so the item stays alive even if it leaves the scene. */
				obs_sceneitem_addref(item);
				QTimer::singleShot((int)(secs * 1000.0f), [item, showFirst]() {
					obs_sceneitem_set_visible(item, !showFirst);
					obs_sceneitem_release(item);
				});
				obs_sceneitem_release(item);
				reply(QString("Done — %1 will %2 in %3 seconds.")
					      .arg(name, showFirst ? "hide" : "show")
					      .arg((int)secs));
				return;
			}
		}
		/* Toggle: show it if it's hidden, hide it if it's showing. */
		if (lower.startsWith("toggle") || lower.contains(" toggle ")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Toggle what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			bool now = !obs_sceneitem_visible(item);
			auto undo = makeUndo(UndoEntry::Visibility, "toggle");
			undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
			undo->visible = !now;
			obs_sceneitem_set_visible(item, now);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is now %2.").arg(name, now ? "showing" : "hidden"));
			return;
		}
		bool hide = lower.startsWith("hide") || lower.contains(" hide ") ||
			    lower.contains("turn off") || lower.contains(" from view") ||
			    lower.contains("off screen");
		bool show = lower.startsWith("show") || lower.contains(" show ") ||
			    lower.contains("unhide") || lower.contains("turn on");
		bool lock = lower.startsWith("lock") || lower.contains(" lock ");
		bool unlock = lower.startsWith("unlock") || lower.contains(" unlock ");
		if (!hide && !show && !lock && !unlock) {
			reply("Hide it, show it, lock it or unlock it? Try: hide the webcam.");
			return;
		}
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("I couldn't find that on the canvas — check the name and try again.");
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		QString name = sourceName(item);
		/* Audio-only sources can't be hidden - offer mute instead. */
		uint32_t flags = src ? obs_source_get_output_flags(src) : 0;
		if ((hide || show) && !(flags & OBS_SOURCE_VIDEO)) {
			obs_sceneitem_release(item);
			reply(QString("%1 is audio only — it has no picture to hide. Say \"mute %2\" instead.").arg(name, name.toLower()));
			return;
		}
		if (lock || unlock) {
			auto undo = makeUndo(UndoEntry::Lock, "lock");
			undo->source = obs_source_get_ref(src);
			undo->locked = obs_sceneitem_locked(item);
			obs_sceneitem_set_locked(item, lock);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is now %2.").arg(name, lock ? "locked" : "unlocked"));
			return;
		}
		auto undo = makeUndo(UndoEntry::Visibility, hide ? "hide" : "show");
		undo->source = obs_source_get_ref(src);
		undo->visible = obs_sceneitem_visible(item);
		obs_sceneitem_set_visible(item, !hide);
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		reply(QString("Done — %1 is now %2.").arg(name, hide ? "hidden" : "showing"));
	}

	void doDuplicate(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* "duplicate the webcam 3 times" */
		int count = 1;
		float n = 0.0f;
		if (numberAfter(lower, "times", n) && n >= 2.0f && n <= 10.0f)
			count = (int)n;
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("Duplicate what? I couldn't find that on the canvas.");
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		QString base = sourceName(item);
		struct vec2 pos = {};
		struct vec2 scale = {};
		obs_sceneitem_get_pos(item, &pos);
		obs_sceneitem_get_scale(item, &scale);
		float rot = obs_sceneitem_get_rot(item);
		QString lastName = base;
		for (int i = 0; i < count; i++) {
			QString newName = QString("%1 copy").arg(base);
			if (count > 1)
				newName = QString("%1 copy %2").arg(base).arg(i + 2);
			obs_sceneitem_t *clash = obs_scene_find_source(scene, newName.toUtf8().constData());
			if (clash) {
				obs_sceneitem_release(clash);
				newName = QString("%1 copy %2").arg(base).arg(i + 2);
			}
			obs_source_t *dup = obs_source_duplicate(src, newName.toUtf8().constData(), false);
			if (!dup) {
				reply(QString("I couldn't duplicate %1 — some sources can't be copied.").arg(base));
				obs_sceneitem_release(item);
				return;
			}
			obs_sceneitem_t *newItem = obs_scene_add(scene, dup);
			struct vec2 npos = {pos.x + 40.0f * (float)(i + 1),
					    pos.y + 40.0f * (float)(i + 1)};
			obs_sceneitem_set_pos(newItem, &npos);
			obs_sceneitem_set_scale(newItem, &scale);
			obs_sceneitem_set_rot(newItem, rot);
			auto undo = makeUndo(UndoEntry::SourceDuplicate, "duplicate");
			undo->source = obs_source_get_ref(dup);
			undo->oldName = newName;
			pushUndo(std::move(undo));
			lastName = newName;
			obs_sceneitem_release(newItem);
			obs_source_release(dup);
		}
		obs_sceneitem_release(item);
		reply(count > 1 ? QString("Done — made %1 copies of %2.")
					 .arg(count)
					 .arg(base)
				: QString("Done — duplicated %1 as %2.").arg(base, lastName));
	}


	/* --- Add / move one source between scenes, then switch. --- */
	QString stripSceneWord(QString part)
	{
		part = part.trimmed();
		part.remove('"');
		QString low = part.toLower();
		if (low.startsWith("the scene "))
			part = part.mid(10).trimmed();
		else if (low.startsWith("scene "))
			part = part.mid(6).trimmed();
		else if (low.startsWith("the "))
			part = part.mid(4).trimmed();
		return part;
	}

	QStringList sceneSourceNames(obs_scene_t *scene)
	{
		CollectCtx ctx;
		obs_scene_enum_items(scene, collectCb, &ctx);
		QStringList names;
		for (obs_sceneitem_t *it : ctx.items)
			names.append(sourceName(it));
		releaseItems(ctx.items);
		return names;
	}

	/* A scene by name: exact first, one partial match, ask when several
	 * match, reply (with the real scene names) when none does.
	 * Returns a fresh reference, or nullptr. *asked is true when the
	 * user has been asked to pick one. */
	obs_source_t *resolveScene(const QString &part, const QString &original, bool &asked)
	{
		asked = false;
		QString wanted = stripSceneWord(part);
		if (wanted.isEmpty()) {
			reply(QString("Which scene? Scenes: %1.").arg(allSceneNames().join(", ")));
			return nullptr;
		}
		obs_source_t *target = findSceneSource(wanted);
		if (target)
			return target;
		QStringList names = allSceneNames();
		QStringList partial;
		for (const QString &n : names) {
			if (n.toLower().contains(wanted.toLower()))
				partial.append(n);
		}
		if (partial.size() == 1)
			return findSceneSource(partial.at(0));
		if (partial.size() > 1) {
			askWhich(original, wanted, partial, true, "scene");
			asked = true;
			return nullptr;
		}
		reply(QString("I couldn't find a scene called \"%1\". Scenes: %2.")
			      .arg(wanted, names.join(", ")));
		return nullptr;
	}

	/* "add X from A to B" (copy) / "move X from A to B" (move out of A),
	 * plus the short forms "add X to scene B" / "move X to scene B"
	 * (from = this scene). Both switch to B when done. A and B may be
	 * any scene, not just the current one. Full forms, with the word
	 * "scene" in them: "add X from scene A to scene B" and
	 * "move X from scene A to scene B". */
	void doCrossSceneSource(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		int addAt = lower.indexOf("add");
		int moveAt = lower.indexOf("move");
		bool isMove = moveAt >= 0 && (addAt < 0 || moveAt < addAt);
		int verbAt = isMove ? moveAt : addAt;
		if (verbAt < 0) {
			reply("I didn't catch that. Say: add webcam from Gaming to Late Night.");
			return;
		}
		int verbLen = isMove ? 4 : 3;
		int toAt = lower.indexOf(" to scene ");
		int toLen = 10;
		if (toAt < 0) {
			toAt = lower.lastIndexOf(" to ");
			toLen = 4;
		}
		if (toAt < 0) {
			reply("Add or move it to which scene? Say: add webcam from Gaming to Late Night.");
			return;
		}
		QString toPart = stripSceneWord(text.mid(toAt + toLen).trimmed());
		QString beforeTo = lower.left(toAt);
		int fromAt = beforeTo.indexOf(" from ");
		QString sourcePart;
		QString fromPart;
		if (fromAt >= 0) {
			sourcePart = text.mid(verbAt + verbLen, fromAt - (verbAt + verbLen)).trimmed();
			fromPart = stripSceneWord(text.mid(fromAt + 6, toAt - (fromAt + 6)).trimmed());
		} else {
			sourcePart = text.mid(verbAt + verbLen, toAt - (verbAt + verbLen)).trimmed();
		}
		sourcePart.remove('"');
		if (sourcePart.toLower().startsWith("the "))
			sourcePart = sourcePart.mid(4).trimmed();
		if (sourcePart.isEmpty()) {
			reply("Add or move what? Say: add webcam from Gaming to Late Night.");
			return;
		}
		QString curName = currentSceneName();
		bool asked = false;
		obs_source_t *toSc = resolveScene(toPart, text, asked);
		if (asked)
			return;
		if (!toSc)
			return;
		QString toName = QString::fromUtf8(obs_source_get_name(toSc));
		obs_source_t *fromSc = nullptr;
		obs_scene_t *fromScene = scene;
		QString fromName = curName;
		if (!fromPart.isEmpty()) {
			fromSc = resolveScene(fromPart, text, asked);
			if (asked) {
				obs_source_release(toSc);
				return;
			}
			if (!fromSc) {
				obs_source_release(toSc);
				return;
			}
			fromName = QString::fromUtf8(obs_source_get_name(fromSc));
			fromScene = obs_scene_from_source(fromSc);
		}
		if (fromName.compare(toName, Qt::CaseInsensitive) == 0) {
			obs_frontend_set_current_scene(toSc);
			lastSceneName = curName;
			if (fromSc)
				obs_source_release(fromSc);
			obs_source_release(toSc);
			reply(QString("That source is already in scene \"%1\" — switched to it.").arg(toName));
			return;
		}
		TargetResult r;
		obs_sceneitem_t *item = findTarget(fromScene, text, sourcePart.toLower().trimmed(), r);
		if (r == TargetAsked) {
			if (fromSc)
				obs_source_release(fromSc);
			obs_source_release(toSc);
			return;
		}
		if (!item) {
			QStringList names = sceneSourceNames(fromScene);
			reply(QString("I couldn't find \"%1\" in scene \"%2\". Sources in %2: %3.")
				      .arg(sourcePart)
					      .arg(fromName)
					      .arg(names.isEmpty() ? QString("(none)") : names.join(", ")));
			if (fromSc)
				obs_source_release(fromSc);
			obs_source_release(toSc);
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		QString name = sourceName(item);
		struct vec2 pos = {};
		struct vec2 scale = {};
		obs_sceneitem_get_pos(item, &pos);
		obs_sceneitem_get_scale(item, &scale);
		float rot = obs_sceneitem_get_rot(item);
		bool vis = obs_sceneitem_visible(item);
		bool locked = obs_sceneitem_locked(item);
		obs_scene_t *targetScene = obs_scene_from_source(toSc);
		if (isMove) {
			auto undo = makeUndo(UndoEntry::SourceMoveScene, "move to scene");
			undo->source = obs_source_get_ref(src);
			undo->oldName = name;
			undo->sceneName = fromName;
			undo->targetSceneName = toName;
			captureTransform(undo.get(), item);
			obs_sceneitem_t *newItem = obs_scene_add(targetScene, src);
			obs_sceneitem_set_pos(newItem, &pos);
			obs_sceneitem_set_scale(newItem, &scale);
			obs_sceneitem_set_rot(newItem, rot);
			obs_sceneitem_set_visible(newItem, vis);
			obs_sceneitem_set_locked(newItem, locked);
			obs_sceneitem_release(newItem);
			obs_sceneitem_remove(item);
			obs_sceneitem_release(item);
			pushUndo(std::move(undo));
			obs_frontend_set_current_scene(toSc);
			lastSceneName = curName;
			if (fromSc)
				obs_source_release(fromSc);
			obs_source_release(toSc);
			reply(QString("Done — moved %1 from scene %2 to scene %3, same spot and size, and switched to %3.")
				      .arg(name)
				      .arg(fromName)
				      .arg(toName));
		} else {
			auto undo = makeUndo(UndoEntry::SourceDuplicate, "add to scene");
			undo->source = obs_source_get_ref(src);
			undo->oldName = name;
			undo->sceneName = fromName;
			undo->targetSceneName = toName;
			captureTransform(undo.get(), item);
			obs_sceneitem_t *newItem = obs_scene_add(targetScene, src);
			obs_sceneitem_set_pos(newItem, &pos);
			obs_sceneitem_set_scale(newItem, &scale);
			obs_sceneitem_set_rot(newItem, rot);
			obs_sceneitem_set_visible(newItem, vis);
			obs_sceneitem_set_locked(newItem, locked);
			obs_sceneitem_release(newItem);
			obs_sceneitem_release(item);
			pushUndo(std::move(undo));
			obs_frontend_set_current_scene(toSc);
			lastSceneName = curName;
			if (fromSc)
				obs_source_release(fromSc);
			obs_source_release(toSc);
			reply(QString("Done — added %1 from scene %2 to scene %3, same spot and size, and switched to %3. The original is still in %2.")
				      .arg(name)
				      .arg(fromName)
				      .arg(toName));
		}
	}

	void doMoveSourceToScene(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* "move the webcam to scene Gaming" */
		int at = lower.indexOf(" to scene ");
		QString scenePart = text.mid(at + 10).trimmed();
		scenePart.remove('"');
		obs_source_t *target = findSceneSource(scenePart);
		if (!target) {
			QStringList names = allSceneNames();
			QStringList partial;
			for (const QString &n : names) {
				if (n.toLower().contains(scenePart.toLower()))
					partial.append(n);
			}
			if (partial.size() == 1) {
				target = findSceneSource(partial.at(0));
			} else if (partial.size() > 1) {
				askWhich(text, scenePart, partial, true, "scene");
				return;
			} else {
				reply(QString("I couldn't find a scene called \"%1\". Scenes: %2.")
					      .arg(scenePart, names.join(", ")));
				return;
			}
		}
		QString before = lower.left(at);
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, before, r);
		if (r == TargetAsked) {
			obs_source_release(target);
			return;
		}
		if (!item) {
			obs_source_release(target);
			reply("Move what? I couldn't find that on the canvas.");
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		QString name = sourceName(item);
		QString targetName = QString::fromUtf8(obs_source_get_name(target));
		QString curName = currentSceneName();
		struct vec2 pos = {};
		struct vec2 scale = {};
		obs_sceneitem_get_pos(item, &pos);
		obs_sceneitem_get_scale(item, &scale);
		float rot = obs_sceneitem_get_rot(item);
		bool vis = obs_sceneitem_visible(item);
		bool locked = obs_sceneitem_locked(item);
		obs_scene_t *targetScene = obs_scene_from_source(target);
		auto undo = makeUndo(UndoEntry::SourceMoveScene, "move to scene");
		undo->source = obs_source_get_ref(src);
		undo->oldName = name;
		undo->sceneName = curName;
		undo->targetSceneName = targetName;
		captureTransform(undo.get(), item);
		obs_sceneitem_t *newItem = obs_scene_add(targetScene, src);
		obs_sceneitem_set_pos(newItem, &pos);
		obs_sceneitem_set_scale(newItem, &scale);
		obs_sceneitem_set_rot(newItem, rot);
		obs_sceneitem_set_visible(newItem, vis);
		obs_sceneitem_set_locked(newItem, locked);
		obs_sceneitem_release(newItem);
		obs_sceneitem_remove(item);
		obs_sceneitem_release(item);
		pushUndo(std::move(undo));
		/* Switch to the target scene, like the add/move cross-scene commands. */
		obs_frontend_set_current_scene(target);
		lastSceneName = curName;
		obs_source_release(target);
		reply(QString("Done — moved %1 to scene %2, same spot and size, and switched to %2.").arg(name, targetName));
	}

	/* Returns true when the command was a scene command. */
	bool doSceneCommand(obs_scene_t *scene, obs_source_t *sceneSource,
			    const QString &text, const QString &lower)
	{
		QString curName = currentSceneName();
		/* Copy the whole layout of one scene into another. */
		if (lower.contains("copy") && lower.contains("layout") && lower.contains(" to scene ")) {
			int at = lower.indexOf(" to scene ");
			QString fromPart = lower.mid(lower.indexOf("layout") + 6, at - (lower.indexOf("layout") + 6)).trimmed();
			fromPart = fromPart.remove("of").remove("scene").trimmed();
			QString toPart = text.mid(lower.indexOf(" to scene ") + 10).trimmed();
			toPart.remove('"');
			obs_source_t *fromSc = findSceneSource(fromPart.isEmpty() ? curName : fromPart);
			obs_source_t *toSc = findSceneSource(toPart);
			if (!fromSc || !toSc) {
				reply("I need two real scenes for that — say: copy the layout of scene Gaming to scene Late Night.");
				if (fromSc)
					obs_source_release(fromSc);
				if (toSc)
					obs_source_release(toSc);
				return true;
			}
			obs_scene_t *fromScene = obs_scene_from_source(fromSc);
			obs_scene_t *toScene = obs_scene_from_source(toSc);
			CollectCtx ctx;
			obs_scene_enum_items(fromScene, collectCb, &ctx);
			int n = 0;
			for (obs_sceneitem_t *it : ctx.items) {
				obs_source_t *src = obs_sceneitem_get_source(it);
				obs_sceneitem_t *ni = obs_scene_add(toScene, src);
				struct vec2 pos = {};
				struct vec2 scale = {};
				obs_sceneitem_get_pos(it, &pos);
				obs_sceneitem_get_scale(it, &scale);
				obs_sceneitem_set_pos(ni, &pos);
				obs_sceneitem_set_scale(ni, &scale);
				obs_sceneitem_set_rot(ni, obs_sceneitem_get_rot(it));
				obs_sceneitem_set_visible(ni, obs_sceneitem_visible(it));
				obs_sceneitem_release(ni);
				n++;
			}
			releaseItems(ctx.items);
			QString fromName = QString::fromUtf8(obs_source_get_name(fromSc));
			QString toName = QString::fromUtf8(obs_source_get_name(toSc));
			obs_source_release(fromSc);
			obs_source_release(toSc);
			reply(QString("Done — copied %1 sources from %2 to %3, same spots and sizes.").arg(n).arg(fromName).arg(toName));
			return true;
		}
		/* Move every source to another scene. */
		if (lower.contains("move all") && lower.contains(" to scene ")) {
			QString toPart = text.mid(lower.indexOf(" to scene ") + 10).trimmed();
			toPart.remove('"');
			obs_source_t *target = findSceneSource(toPart);
			if (!target) {
				reply(QString("I couldn't find a scene called \"%1\".").arg(toPart));
				return true;
			}
			obs_scene_t *targetScene = obs_scene_from_source(target);
			QString targetName = QString::fromUtf8(obs_source_get_name(target));
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			int n = 0;
			for (obs_sceneitem_t *it : ctx.items) {
				obs_source_t *src = obs_sceneitem_get_source(it);
				struct vec2 pos = {};
				struct vec2 scale = {};
				obs_sceneitem_get_pos(it, &pos);
				obs_sceneitem_get_scale(it, &scale);
				float rot = obs_sceneitem_get_rot(it);
				obs_sceneitem_t *ni = obs_scene_add(targetScene, src);
				obs_sceneitem_set_pos(ni, &pos);
				obs_sceneitem_set_scale(ni, &scale);
				obs_sceneitem_set_rot(ni, rot);
				obs_sceneitem_release(ni);
				obs_sceneitem_remove(it);
				n++;
			}
			releaseItems(ctx.items);
			obs_source_release(target);
			reply(QString("Done — moved all %1 sources to scene %2.").arg(n).arg(targetName));
			return true;
		}
		/* New scene. */
		if (lower.contains("new scene") || lower.contains("create scene") ||
		    lower.contains("make a scene") || lower.contains("make scene")) {
			QString name = text.mid(lower.indexOf("scene") + 5).trimmed();
			name.remove('"');
			if (name.isEmpty()) {
				reply("What should the scene be called? Say: new scene Gaming.");
				return true;
			}
			if (findSceneSource(name)) {
				reply(QString("There's already a scene called \"%1\" — pick another name.").arg(name));
				return true;
			}
			auto undo = makeUndo(UndoEntry::SceneCreate, "new scene");
			undo->oldName = curName;
			undo->newName = name;
			obs_source_t *ns = obs_source_create("scene", name.toUtf8().constData(), nullptr, nullptr);
			if (!ns) {
				reply("I couldn't make that scene right now.");
				return true;
			}
			obs_frontend_set_current_scene(ns);
			obs_source_release(ns);
			pushUndo(std::move(undo));
			reply(QString("Done — made scene \"%1\" and switched to it. It's empty — tell me what to add.").arg(name));
			return true;
		}
		/* Duplicate this scene / duplicate scene X. */
		if (lower.contains("duplicate") && lower.contains("scene")) {
			QString name = curName + " copy";
			obs_scene_t *dup = obs_scene_duplicate(scene, name.toUtf8().constData(), OBS_SCENE_DUP_COPY);
			if (!dup) {
				reply("I couldn't duplicate this scene right now.");
				return true;
			}
			auto undo = makeUndo(UndoEntry::SceneDuplicate, "duplicate scene");
			undo->oldName = curName;
			undo->newName = name;
			obs_source_t *dupSrc = obs_scene_get_source(dup);
			obs_frontend_set_current_scene(dupSrc);
			obs_scene_release(dup);
			pushUndo(std::move(undo));
			reply(QString("Done — duplicated \"%1\" as \"%2\" and switched to it.").arg(curName, name));
			return true;
		}
		/* Delete a scene - only when the words clearly mean it. */
		if ((lower.startsWith("delete") || lower.contains(" delete ")) && lower.contains("scene")) {
			TargetResult r;
			obs_source_t *target = findTargetScene(text, lower, "scene", r);
			if (r == TargetAsked)
				return true;
			if (!target) {
				reply("Delete which scene? Say: delete scene Gaming.");
				return true;
			}
			QString tname = QString::fromUtf8(obs_source_get_name(target));
			if (tname.compare(curName, Qt::CaseInsensitive) == 0) {
				obs_source_release(target);
				reply("That's the scene you're standing in — switch to another scene first, then I'll delete it.");
				return true;
			}
			obs_source_remove(target);
			obs_source_release(target);
			reply(QString("Done — deleted scene \"%1\".").arg(tname));
			return true;
		}
		/* Rename a scene. */
		if (lower.contains("rename") && lower.contains("scene")) {
			int toIdx = lower.indexOf(" to ");
			if (toIdx < 0) {
				reply("Rename it to what? Say: rename this scene to Late Night.");
				return true;
			}
			QString newName = text.mid(toIdx + 4).trimmed();
			newName.remove('"');
			QString oldPart = lower.mid(0, toIdx);
			obs_source_t *target = nullptr;
			if (oldPart.contains("this scene") || oldPart.contains("current scene")) {
				target = obs_source_get_ref(sceneSource);
			} else {
				TargetResult r;
				target = findTargetScene(text, lower, "scene", r);
				if (r == TargetAsked)
					return true;
			}
			if (!target) {
				reply("Rename which scene? Say: rename scene Gaming to Late Night.");
				return true;
			}
			QString oldName = QString::fromUtf8(obs_source_get_name(target));
			auto undo = makeUndo(UndoEntry::SceneRename, "rename scene");
			undo->source = obs_source_get_ref(target);
			undo->oldName = oldName;
			undo->newName = newName;
			obs_source_set_name(target, newName.toUtf8().constData());
			obs_source_release(target);
			pushUndo(std::move(undo));
			reply(QString("Done — scene \"%1\" is now \"%2\".").arg(oldName, newName));
			return true;
		}
		/* Switch scenes: "switch to scene Gaming", "go to scene Gaming",
		 * "next scene", "previous scene", "back to the last scene". */
		if (lower.contains("next scene")) {
			QStringList names = allSceneNames();
			int idx = names.indexOf(curName);
			if (names.isEmpty()) {
				reply("There are no scenes to switch to.");
				return true;
			}
			QString next = names.at((idx + 1) % names.size());
			switchToScene(next, curName);
			return true;
		}
		if (lower.contains("previous scene") || lower.contains("last scene") ||
		    lower.contains("back to scene") || lower.contains("switch back")) {
			if (lastSceneName.isEmpty()) {
				reply("I don't know which scene you came from yet — switch scenes once and I'll remember.");
				return true;
			}
			switchToScene(lastSceneName, curName);
			return true;
		}
		if (lower.contains("switch to") || lower.contains("go to scene") ||
		    lower.contains("go to ") || lower.startsWith("scene ")) {
			TargetResult r;
			obs_source_t *target = findTargetScene(text, lower, "scene", r);
			if (r == TargetAsked)
				return true;
			if (!target) {
				reply("Switch to which scene? Say: switch to scene Gaming.");
				return true;
			}
			QString tname = QString::fromUtf8(obs_source_get_name(target));
			obs_source_release(target);
			switchToScene(tname, curName);
			return true;
		}
		return false;
	}

	QString lastSceneName; /* for "switch back" */

	void switchToScene(const QString &name, const QString &from)
	{
		obs_source_t *target = findSceneSource(name);
		if (!target) {
			reply(QString("I couldn't find a scene called \"%1\".").arg(name));
			return;
		}
		auto undo = makeUndo(UndoEntry::SceneSwitch, "switch scene");
		undo->oldName = from;
		undo->newName = name;
		obs_frontend_set_current_scene(target);
		obs_source_release(target);
		lastSceneName = from;
		pushUndo(std::move(undo));
		reply(QString("Done — now on scene \"%1\".").arg(name));
	}

	/* --- Layout verbs: align, center, snap, frames, swap, focus, reset. --- */
	void doLayout(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		/* Reset the whole layout: game fullscreen, webcam bottom right,
		 * chat on the left, mic on. */
		if (lower.contains("reset the layout")) {
			applyPreset(scene, "clean", text);
			reply("Done — layout reset: game fullscreen, webcam bottom right, chat on the left, mic on.");
			return;
		}
		/* Tidy: snap every source's position to a 40px grid. */
		if (lower.contains("tidy")) {
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			int n = 0;
			for (obs_sceneitem_t *it : ctx.items) {
				struct vec2 pos = {};
				obs_sceneitem_get_pos(it, &pos);
				pos.x = roundf(pos.x / 40.0f) * 40.0f;
				pos.y = roundf(pos.y / 40.0f) * 40.0f;
				obs_sceneitem_set_pos(it, &pos);
				n++;
			}
			releaseItems(ctx.items);
			reply(QString("Done — tidied the canvas, snapped %1 sources to the grid.").arg(n));
			return;
		}

		/* Reset one source's transform: full size, no rotation, crop cleared. */
		if (lower.contains("reset transform") || lower.contains("reset the transform")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Reset what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			struct vec2 scale = {1.0f, 1.0f};
			obs_sceneitem_set_scale(item, &scale);
			obs_sceneitem_set_rot(item, 0.0f);
			struct obs_sceneitem_crop crop = {0, 0, 0, 0};
			obs_sceneitem_set_crop(item, &crop);
			obs_sceneitem_release(item);
			reply(QString("Done — reset %1: full size, no rotation, crop cleared.").arg(name));
			return;
		}
		/* Crop a source: "crop the webcam by 20 pixels", "crop left 20". */
		if (lower.contains("crop") && !lower.contains("filter")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Crop what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			struct obs_sceneitem_crop crop = {0, 0, 0, 0};
			obs_sceneitem_get_crop(item, &crop);
			float n = 0.0f;
			bool any = false;
			if (numberAfter(lower, "left", n)) { crop.left = (int)n; any = true; }
			if (numberAfter(lower, "right", n)) { crop.right = (int)n; any = true; }
			if (numberAfter(lower, "top", n)) { crop.top = (int)n; any = true; }
			if (numberAfter(lower, "bottom", n)) { crop.bottom = (int)n; any = true; }
			if (!any) {
				/* Bare number: crop every side by that much. */
				if (numberAfter(lower, "crop", n) || numberAfter(lower, "by", n)) {
					crop.left = crop.right = crop.top = crop.bottom = (int)n;
					any = true;
				}
			}
			if (!any) {
				obs_sceneitem_release(item);
				reply("Crop it by how much? Say: crop the webcam by 20 pixels — or crop left 20.");
				return;
			}
			obs_sceneitem_set_crop(item, &crop);
			obs_sceneitem_release(item);
			reply(QString("Done — cropped %1 (left %2, top %3, right %4, bottom %5).")
				      .arg(name).arg(crop.left).arg(crop.top).arg(crop.right).arg(crop.bottom));
			return;
		}
		/* Same size: "make the webcam the same size as the game". */
		if (lower.contains("same size as")) {
			int at = lower.indexOf("same size as");
			QString leftPart = text.left(at).trimmed();
			QString rightPart = text.mid(at + 12).trimmed();
			TargetResult r1, r2;
			obs_sceneitem_t *item = findTarget(scene, leftPart, leftPart.toLower(), r1);
			if (r1 == TargetAsked)
				return;
			if (!item) {
				reply("Make what the same size? I couldn't find that on the canvas.");
				return;
			}
			obs_sceneitem_t *other = findTarget(scene, rightPart, rightPart.toLower(), r2);
			if (r2 == TargetAsked) {
				obs_sceneitem_release(item);
				return;
			}
			if (!other) {
				obs_sceneitem_release(item);
				reply("Same size as what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			QString otherName = sourceName(other);
			struct vec2 scale = {};
			obs_sceneitem_get_scale(other, &scale);
			obs_sceneitem_set_scale(item, &scale);
			obs_sceneitem_release(item);
			obs_sceneitem_release(other);
			reply(QString("Done — %1 is now the same size as %2.").arg(name, otherName));
			return;
		}
		/* 16:9: "make the webcam 16:9" - keep the height, set the width. */
		if (lower.contains("16:9") || lower.contains("16 by 9")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Make what 16:9? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			obs_source_t *src = obs_sceneitem_get_source(item);
			uint32_t nw = src ? obs_source_get_width(src) : 0;
			uint32_t nh = src ? obs_source_get_height(src) : 0;
			if (nw == 0 || nh == 0) {
				obs_sceneitem_release(item);
				reply(QString("I can't size %1 — it has no picture of its own.").arg(name));
				return;
			}
			struct vec2 scale = {};
			obs_sceneitem_get_scale(item, &scale);
			float h = (float)nh * scale.y;
			scale.x = (h * 16.0f / 9.0f) / (float)nw;
			obs_sceneitem_set_scale(item, &scale);
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is 16:9 now.").arg(name));
			return;
		}

		/* Focus one source: hide the rest and fill the screen with it. */
		if (lower.contains("focus ")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Focus what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			for (obs_sceneitem_t *it : ctx.items) {
				if (it != item)
					obs_sceneitem_set_visible(it, false);
			}
			releaseItems(ctx.items);
			obs_sceneitem_set_visible(item, true);
			obs_source_t *src = obs_sceneitem_get_source(item);
			uint32_t nw = src ? obs_source_get_width(src) : 0;
			uint32_t nh = src ? obs_source_get_height(src) : 0;
			if (nw > 0 && nh > 0) {
				struct vec2 scale = {(float)cw / (float)nw, (float)ch / (float)nh};
				struct vec2 pos = {0.0f, 0.0f};
				obs_sceneitem_set_scale(item, &scale);
				obs_sceneitem_set_pos(item, &pos);
			}
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is fullscreen and everything else is hidden. Say \"show all\" to bring it back.").arg(name));
			return;
		}
		/* Swap two sources' places. */
		if (lower.contains("swap")) {
			/* "swap the webcam and the game" */
			QString rest = lower;
			rest = rest.remove("swap").remove("the").trimmed();
			QStringList parts = rest.split(" and ");
			if (parts.size() < 2) {
				reply("Swap what with what? Say: swap the webcam and the game.");
				return;
			}
			TargetResult r1, r2;
			obs_sceneitem_t *a = findTarget(scene, text, parts.at(0).trimmed(), r1);
			if (r1 == TargetAsked)
				return;
			obs_sceneitem_t *b = findTarget(scene, text, parts.at(1).trimmed(), r2);
			if (r2 == TargetAsked) {
				if (a)
					obs_sceneitem_release(a);
				return;
			}
			if (!a || !b) {
				if (a)
					obs_sceneitem_release(a);
				if (b)
					obs_sceneitem_release(b);
				reply("I couldn't find both of those on the canvas.");
				return;
			}
			struct vec2 pa = {}, pb = {}, sa = {}, sb = {};
			obs_sceneitem_get_pos(a, &pa);
			obs_sceneitem_get_pos(b, &pb);
			obs_sceneitem_get_scale(a, &sa);
			obs_sceneitem_get_scale(b, &sb);
			obs_sceneitem_set_pos(a, &pb);
			obs_sceneitem_set_pos(b, &pa);
			obs_sceneitem_set_scale(a, &sb);
			obs_sceneitem_set_scale(b, &sa);
			QString na = sourceName(a), nb = sourceName(b);
			obs_sceneitem_release(a);
			obs_sceneitem_release(b);
			reply(QString("Done — swapped %1 and %2.").arg(na, nb));
			return;
		}
		/* Move the webcam to the opposite corner. */
		if (lower.contains("opposite corner")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("I couldn't find that on the canvas.");
				return;
			}
			float w = 0.0f, h = 0.0f;
			itemSize(item, w, h);
			struct vec2 pos = {};
			obs_sceneitem_get_pos(item, &pos);
			struct vec2 np = pos;
			if (pos.x < (float)cw / 2.0f)
				np.x = (float)cw - w;
			else
				np.x = 0.0f;
			if (pos.y < (float)ch / 2.0f)
				np.y = (float)ch - h;
			else
				np.y = 0.0f;
			auto undo = makeUndo(UndoEntry::Transform, "opposite corner");
			undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
			captureTransform(undo.get(), item);
			obs_sceneitem_set_pos(item, &np);
			pushUndo(std::move(undo));
			QString name = sourceName(item);
			obs_sceneitem_release(item);
			reply(QString("Done — moved %1 to the opposite corner.").arg(name));
			return;
		}
		/* Frame / border around a source. */
		if (lower.contains("frame") || lower.contains("border")) {
			bool remove = lower.contains("remove") || lower.contains("take off") ||
				      lower.contains("no frame") || lower.contains("no border");
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Frame what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			QString frameName = QString("Frame for %1").arg(name);
			if (remove) {
				removeNamed(scene, frameName.toUtf8().constData());
				obs_sceneitem_release(item);
				reply(QString("Done — took the frame off %1.").arg(name));
				return;
			}
			float w = 0.0f, h = 0.0f;
			itemSize(item, w, h);
			struct vec2 pos = {};
			obs_sceneitem_get_pos(item, &pos);
			int order = obs_sceneitem_get_order_position(item);
			removeNamed(scene, frameName.toUtf8().constData());
			obs_data_t *fs = obs_data_create();
			obs_data_set_int(fs, "color", (long long)0xFF1A1A1A);
			obs_data_set_int(fs, "width", (long long)(w + 16));
			obs_data_set_int(fs, "height", (long long)(h + 16));
			obs_source_t *fsrc = obs_source_create("color_source", frameName.toUtf8().constData(), fs, nullptr);
			obs_data_release(fs);
			if (!fsrc) {
				obs_sceneitem_release(item);
				reply("I couldn't make a frame right now.");
				return;
			}
			obs_sceneitem_t *fitem = obs_scene_add(scene, fsrc);
			struct vec2 fpos = {pos.x - 8.0f, pos.y - 8.0f};
			obs_sceneitem_set_pos(fitem, &fpos);
			obs_sceneitem_set_order_position(fitem, order + 1);
			obs_sceneitem_release(fitem);
			obs_source_release(fsrc);
			obs_sceneitem_release(item);
			reply(QString("Done — framed %1 with a dark border.").arg(name));
			return;
		}
		/* Bring to front / send to back / up/down a layer / above/below. */
		if (lower.contains("front") || lower.contains("back") ||
		    lower.contains("layer") || lower.contains("above") ||
		    lower.contains("below") || lower.contains("on top of")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			int order = obs_sceneitem_get_order_position(item);
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			int top = (int)ctx.items.size() - 1;
			releaseItems(ctx.items);
			if (lower.contains("front")) {
				obs_sceneitem_set_order_position(item, 0);
			} else if (lower.contains("back")) {
				obs_sceneitem_set_order_position(item, top);
			} else if (lower.contains("up one") || lower.contains("up a layer") ||
				   lower.contains("forward")) {
				obs_sceneitem_set_order_position(item, std::max(0, order - 1));
			} else if (lower.contains("down one") || lower.contains("down a layer") ||
				   lower.contains("backward")) {
				obs_sceneitem_set_order_position(item, std::min(top, order + 1));
			} else if (lower.contains("above") || lower.contains("below") ||
					   lower.contains("on top of")) {
				/* "move X above Y" / "put X on top of Y" - one layer over Y. */
				QString rest = lower;
				QString sep = lower.contains("above") ? " above " :
					      (lower.contains("on top of") ? " on top of " : " below ");
				QStringList parts = rest.split(sep);
				if (parts.size() >= 2) {
					TargetResult r2;
					obs_sceneitem_t *other = findTarget(scene, text, parts.at(1).trimmed(), r2);
					if (r2 != TargetAsked && other) {
						int oOrder = obs_sceneitem_get_order_position(other);
						obs_sceneitem_set_order_position(
							item, (lower.contains("above") || lower.contains("on top of")) ? oOrder : oOrder + 1);
						obs_sceneitem_release(other);
					}
				}
			}
			obs_sceneitem_release(item);
			reply(QString("Done — moved %1 in the layer order.").arg(name));
			return;
		}
		/* Align one source with another: "align the webcam with the game". */
		if (lower.contains("align") && lower.contains(" with ")) {
			int at = lower.indexOf(" with ");
			QString leftPart = text.left(at).trimmed();
			QString rightPart = text.mid(at + 6).trimmed();
			TargetResult r1, r2;
			obs_sceneitem_t *item = findTarget(scene, leftPart, leftPart.toLower(), r1);
			if (r1 == TargetAsked)
				return;
			if (!item) {
				reply("Align what with what? I couldn't find that on the canvas.");
				return;
			}
			obs_sceneitem_t *other = findTarget(scene, rightPart, rightPart.toLower(), r2);
			if (r2 == TargetAsked) {
				obs_sceneitem_release(item);
				return;
			}
			if (!other) {
				obs_sceneitem_release(item);
				reply("Align it with what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			QString otherName = sourceName(other);
			struct vec2 opos = {};
			obs_sceneitem_get_pos(other, &opos);
			if (lower.contains("center") || lower.contains("centre")) {
				float ow = 0.0f, oh = 0.0f, w = 0.0f, h = 0.0f;
				itemSize(other, ow, oh);
				itemSize(item, w, h);
				struct vec2 pos = {opos.x + (ow - w) / 2.0f, opos.y + (oh - h) / 2.0f};
				obs_sceneitem_set_pos(item, &pos);
			} else {
				/* Line the top-left corners up. */
				obs_sceneitem_set_pos(item, &opos);
			}
			obs_sceneitem_release(item);
			obs_sceneitem_release(other);
			reply(QString("Done — %1 is lined up with %2.").arg(name, otherName));
			return;
		}
		/* Align / center / snap to grid. */
		if (lower.contains("align") || lower.contains("center") ||
		    lower.contains("centre") || lower.contains("snap")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Align what? I couldn't find that on the canvas.");
				return;
			}
			uint32_t cw2 = 0, ch2 = 0;
			canvasSize(cw2, ch2);
			float w = 0.0f, h = 0.0f;
			itemSize(item, w, h);
			struct vec2 pos = {};
			obs_sceneitem_get_pos(item, &pos);
			QString name = sourceName(item);
			auto undo = makeUndo(UndoEntry::Transform, "align");
			undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
			captureTransform(undo.get(), item);
			if (lower.contains("snap")) {
				pos.x = roundf(pos.x / 40.0f) * 40.0f;
				pos.y = roundf(pos.y / 40.0f) * 40.0f;
			} else if (lower.contains("center") || lower.contains("centre")) {
				if (lower.contains("horizontally") || lower.contains("horizontal")) {
					pos.x = ((float)cw2 - w) / 2.0f;
				} else if (lower.contains("vertically") || lower.contains("vertical")) {
					pos.y = ((float)ch2 - h) / 2.0f;
				} else {
					pos.x = ((float)cw2 - w) / 2.0f;
					pos.y = ((float)ch2 - h) / 2.0f;
				}
			} else if (lower.contains("left")) {
				pos.x = 0.0f;
			} else if (lower.contains("right")) {
				pos.x = (float)cw2 - w;
			} else if (lower.contains("top")) {
				pos.y = 0.0f;
			} else if (lower.contains("bottom")) {
				pos.y = (float)ch2 - h;
			} else {
				obs_sceneitem_release(item);
				reply("Align it where — left, right, top, bottom or center?");
				return;
			}
			obs_sceneitem_set_pos(item, &pos);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — lined up %1.").arg(name));
			return;
		}
		reply("I didn't catch that layout. Try: center the webcam · align the chat left · snap the game to grid.");
	}

	void doRotateFlip(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("Rotate or flip what? I couldn't find that on the canvas.");
			return;
		}
		QString name = sourceName(item);
		auto undo = makeUndo(UndoEntry::Transform, "rotate/flip");
		undo->source = obs_source_get_ref(obs_sceneitem_get_source(item));
		captureTransform(undo.get(), item);
		if (lower.contains("flip") || lower.contains("mirror")) {
			struct vec2 scale = {};
			obs_sceneitem_get_scale(item, &scale);
			if (lower.contains("vertical"))
				scale.y = -scale.y;
			else
				scale.x = -scale.x; /* horizontal / mirror */
			obs_sceneitem_set_scale(item, &scale);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — flipped %1.").arg(name));
			return;
		}
		float rot = obs_sceneitem_get_rot(item);
		float deg = 0.0f;
		if (numberAfter(lower, "rotate", deg) || numberAfter(lower, "by", deg)) {
			rot = deg;
		} else if (lower.contains("left")) {
			rot -= 90.0f;
		} else if (lower.contains("right")) {
			rot += 90.0f;
		} else {
			rot += 90.0f;
		}
		obs_sceneitem_set_rot(item, rot);
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		reply(QString("Done — rotated %1 to %2 degrees.").arg(name).arg((int)rot));
	}

	/* --- Filters: LUT, chroma key, colour correction, audio filters, and
	 * filter management. --- */
	void doFilter(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* Opacity: "set the webcam opacity to 50" - via the Color Correction filter. */
		if (lower.contains("opacity") || lower.contains("opaque") || lower.contains("transparent")) {
			float op = -1.0f;
			float pct3 = 0.0f;
			if (parsePercent(lower, pct3))
				op = pct3;
			else if (numberAfter(lower, "opacity", op))
				;
			else if (numberAfter(lower, "to", op))
				;
			else if (lower.contains("transparent"))
				op = 0.0f;
			else if (lower.contains("opaque"))
				op = 100.0f;
			if (op < 0.0f || op > 100.0f) {
				reply("Opacity from 0 to 100? Say: set the webcam opacity to 50.");
				return;
			}
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Set the opacity on what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			obs_source_t *src = obs_sceneitem_get_source(item);
			obs_source_t *filter = findFilter(src, lower);
			obs_data_t *settings = nullptr;
			if (filter) {
				settings = obs_source_get_settings(filter);
			} else {
				settings = obs_data_create();
			}
			obs_data_set_int(settings, "opacity", (long long)op);
			if (filter) {
				obs_source_update(filter, settings);
			} else {
				obs_source_t *f = obs_source_create("color_filter", "Opacity", settings, nullptr);
				if (f) {
					obs_source_filter_add(src, f);
					obs_source_release(f);
				}
			}
			obs_data_release(settings);
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is %2% opaque now.").arg(name).arg((int)op));
			return;
		}
		/* Loop a video: "loop the video" / "turn looping off for the clip". */
		if (lower.contains("loop")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Loop what? I couldn't find that on the canvas.");
				return;
			}
			QString name = sourceName(item);
			obs_source_t *src = obs_sceneitem_get_source(item);
			if (QString::fromUtf8(obs_source_get_id(src)) != "ffmpeg_source") {
				obs_sceneitem_release(item);
				reply(QString("Looping is for videos — %1 isn't a video source.").arg(name));
				return;
			}
			bool on = !lower.contains("off") && !lower.contains("stop") &&
				  !lower.contains("no loop") && !lower.contains("don't");
			obs_data_t *settings = obs_source_get_settings(src);
			obs_data_set_bool(settings, "looping", on);
			obs_source_update(src, settings);
			obs_data_release(settings);
			obs_sceneitem_release(item);
			reply(QString("Done — %1 will %2.").arg(name, on ? "loop" : "play once"));
			return;
		}

		/* List filters on a source. */
		if (lower.contains("list") && lower.contains("filter")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("List filters on what? I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			QStringList names;
			struct ListCtx {
				QStringList *names;
			};
			ListCtx lctx{&names};
			obs_source_enum_filters(src,
						[](obs_source_t *, obs_source_t *filter, void *param) {
							ListCtx *c = (ListCtx *)param;
							const char *n = obs_source_get_name(filter);
							if (n)
								c->names->append(QString::fromUtf8(n));
						},
						&lctx);
			obs_sceneitem_release(item);
			if (names.isEmpty())
				reply(QString("%1 has no filters on it.").arg(name));
			else
				reply(QString("%1 filters: %2.").arg(name, names.join(", ")));
			return;
		}
		/* Remove all filters from a source. */
		if (lower.contains("remove all") && lower.contains("filter")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			struct RmCtx {
				std::vector<obs_source_t *> filters;
			};
			RmCtx rctx;
			obs_source_enum_filters(src,
						[](obs_source_t *, obs_source_t *filter, void *param) {
							RmCtx *c = (RmCtx *)param;
							c->filters.push_back(filter);
						},
						&rctx);
			int n = 0;
			for (obs_source_t *f : rctx.filters) {
				auto undo = makeUndo(UndoEntry::FilterRemove, "remove filter");
				undo->source = obs_source_get_ref(src);
				undo->filterName = QString::fromUtf8(obs_source_get_name(f));
				undo->filterId = QString::fromUtf8(obs_source_get_id(f));
				obs_source_filter_remove(src, f);
				pushUndo(std::move(undo));
				n++;
			}
			obs_sceneitem_release(item);
			reply(QString("Done — took all %1 filters off %2.").arg(n).arg(name));
			return;
		}
		/* Turn one filter on or off. */
		if (lower.contains("turn off") || lower.contains("turn on") ||
		    lower.contains("enable") || lower.contains("disable")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			obs_source_t *filter = findFilter(src, lower);
			if (!filter) {
				obs_sceneitem_release(item);
				reply("I couldn't find that filter on there — say \"list filters on the game\" to see what's on it.");
				return;
			}
			bool on = lower.contains("turn on") || lower.contains("enable");
			obs_source_set_enabled(filter, on);
			QString fname = QString::fromUtf8(obs_source_get_name(filter));
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is now %2.").arg(fname, on ? "on" : "off"));
			return;
		}
		/* Remove one filter. */
		if (lower.startsWith("remove") || lower.contains(" remove ")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			obs_source_t *filter = findFilter(src, lower);
			if (!filter) {
				obs_sceneitem_release(item);
				reply("I couldn't find that filter on there.");
				return;
			}
			auto undo = makeUndo(UndoEntry::FilterRemove, "remove filter");
			undo->source = obs_source_get_ref(src);
			undo->filterName = QString::fromUtf8(obs_source_get_name(filter));
			undo->filterId = QString::fromUtf8(obs_source_get_id(filter));
			QString fname = undo->filterName;
			obs_source_filter_remove(src, filter);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — took %1 off.").arg(fname));
			return;
		}
		/* Add a filter. */
		struct FilterKind {
			const char *words;
			const char *id;
			const char *name;
		};
		static const FilterKind FILTERS[] = {
			{"lut", "clut_filter", "LUT"},
			{"chroma key", "chroma_key_filter", "Chroma Key"},
			{"color correction", "color_filter", "Color Correction"},
			{"colour correction", "color_filter", "Color Correction"},
			{"noise suppression", "noise_suppress_filter", "Noise Suppression"},
			{"compressor", "compressor_filter", "Compressor"},
			{"gain", "gain_filter", "Gain"},
			{"limiter", "limiter_filter", "Limiter"},
			{"noise gate", "noise_gate_filter", "Noise Gate"},
			{"expander", "expander_filter", "Expander"},
			{"sharpen", "sharpness_filter", "Sharpen"},
			{"scroll", "scroll_filter", "Scroll"},
			{"crop filter", "crop_filter", "Crop"},
			{"mask", "mask_filter", "Image Mask"},
		};
		const FilterKind *fk = nullptr;
		for (const FilterKind &f : FILTERS) {
			if (lower.contains(f.words)) {
				fk = &f;
				break;
			}
		}
		if (!fk) {
			reply("Add which filter? I can add: LUT, chroma key, colour correction, "
			      "noise suppression, compressor, gain, limiter, noise gate, expander, "
			      "sharpen, scroll, crop, image mask. Try: add chroma key to the webcam.");
			return;
		}
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("Add it to what? I couldn't find that on the canvas.");
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		QString sname = sourceName(item);
		obs_data_t *settings = obs_data_create();
		QString path = quotedPath(text);
		if (QString(fk->id) == "clut_filter") {
			if (path.isEmpty())
				path = pickImageFile("the LUT file");
			if (path.isEmpty()) {
				obs_data_release(settings);
				obs_sceneitem_release(item);
				reply("No LUT file picked — nothing added. Say it again and pick the .cube file when the window pops up.");
				return;
			}
			obs_data_set_string(settings, "image_path", path.toUtf8().constData());
		} else if (QString(fk->id) == "mask_filter") {
			if (path.isEmpty())
				path = pickImageFile("the mask image");
			if (path.isEmpty()) {
				obs_data_release(settings);
				obs_sceneitem_release(item);
				reply("No mask image picked — nothing added. Say it again and pick the file when the window pops up.");
				return;
			}
			obs_data_set_string(settings, "image_path", path.toUtf8().constData());
		} else if (QString(fk->id) == "gain_filter") {
			float db = 0.0f;
			if (numberAfter(lower, "gain", db) || numberAfter(lower, "to", db))
				obs_data_set_double(settings, "db", (double)db);
		}
		obs_source_t *filter = obs_source_create(fk->id, fk->name, settings, nullptr);
		obs_data_release(settings);
		if (!filter) {
			obs_sceneitem_release(item);
			reply(QString("I couldn't add %1 right now.").arg(fk->name));
			return;
		}
		auto undo = makeUndo(UndoEntry::FilterAdd, "add filter");
		undo->source = obs_source_get_ref(src);
		undo->filterName = fk->name;
		undo->filterId = fk->id;
		obs_source_filter_add(src, filter);
		pushUndo(std::move(undo));
		obs_source_release(filter);
		obs_sceneitem_release(item);
		reply(QString("Done — added %1 to %2.").arg(fk->name, sname));
	}

	/* --- Audio: volume, mute, fade, monitor, pan, gain. --- */
	void doAudio(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* Mute all / unmute all / all volumes. */
		if (lower.contains("mute all") || lower.contains("unmute all") ||
		    lower.contains("all volumes") || lower.contains("all volume")) {
			bool mute = lower.contains("mute all");
			float vol = 1.0f;
			float pct = 0.0f;
			if (parsePercent(lower, pct))
				vol = pct / 100.0f;
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			int n = 0;
			for (obs_sceneitem_t *it : ctx.items) {
				obs_source_t *src = obs_sceneitem_get_source(it);
				if (lower.contains("all volume"))
					obs_source_set_volume(src, vol);
				else
					obs_source_set_muted(src, mute);
				n++;
			}
			releaseItems(ctx.items);
			if (lower.contains("all volume"))
				reply(QString("Done — set all %1 sources to %2% volume.").arg(n).arg((int)pct));
			else
				reply(QString("Done — %1 all %2 sources.").arg(mute ? "muted" : "unmuted").arg(n));
			return;
		}
		/* Monitor a mic. */
		if (lower.contains("monitor")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Monitor what? I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			enum obs_monitoring_type type = OBS_MONITORING_TYPE_MONITOR_ONLY;
			QString how = "monitor only";
			if (lower.contains("stop") || lower.contains("off")) {
				type = OBS_MONITORING_TYPE_NONE;
				how = "not monitored";
			} else if (lower.contains("and output")) {
				type = OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT;
				how = "monitor and output";
			}
			/* obs_source_set_monitoring_type is deprecated in OBS 33 and
			 * fails the build under /WX (warnings are errors). Its own
			 * implementation just maps to enabled = (type != NONE),
			 * so call the new API directly with the same mapping. */
			obs_source_set_monitoring_enabled(src, type != OBS_MONITORING_TYPE_NONE);
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is now %2.").arg(name, how));
			return;
		}
		/* Pan left / right / center. */
		if (lower.contains("pan ")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Pan what? I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			float bal = 0.0f;
			if (lower.contains("left"))
				bal = -1.0f;
			else if (lower.contains("right"))
				bal = 1.0f;
			obs_source_set_balance_value(src, bal);
			obs_sceneitem_release(item);
			reply(QString("Done — panned %1 %2.").arg(name, bal < 0 ? "left" : (bal > 0 ? "right" : "to center")));
			return;
		}
		/* Fade in / out over about a second. */
		if (lower.contains("fade")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Fade what? I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			bool fadeIn = lower.contains("fade in");
			if (fadeTimer->isActive() && fadeSource)
				obs_source_release(fadeSource);
			fadeSource = obs_source_get_ref(src);
			fadeFrom = obs_source_get_volume(src);
			if (fadeIn) {
				fadeHeldVolume = fadeHeldVolume > 0.0f ? fadeHeldVolume : 1.0f;
				fadeFrom = 0.0f;
				fadeTo = fadeHeldVolume;
				obs_source_set_volume(src, 0.0f);
				obs_source_set_muted(src, false);
			} else {
				fadeHeldVolume = fadeFrom;
				fadeTo = 0.0f;
			}
			fadeStep = 0;
			fadeTimer->start();
			obs_sceneitem_release(item);
			reply(QString("Fading %1 %2…").arg(name, fadeIn ? "in" : "out"));
			return;
		}
		/* Mute / unmute one source. */
		if (lower.contains("mute") || lower.contains("unmute") || lower.contains("silence")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Mute what? I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			bool mute = !lower.contains("unmute");
			auto undo = makeUndo(UndoEntry::Mute, "mute");
			undo->source = obs_source_get_ref(src);
			undo->muted = obs_source_muted(src);
			obs_source_set_muted(src, mute);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — %1 is now %2.").arg(name, mute ? "muted" : "unmuted"));
			return;
		}
		/* Volume: absolute ("set the mic volume to 50") or relative
		 * ("make the mic louder by 10%"). */
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("Change the volume of what? I couldn't find that on the canvas.");
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		QString name = sourceName(item);
		float cur = obs_source_get_volume(src);
		float pct = 0.0f;
		float nv = cur;
		auto undo = makeUndo(UndoEntry::Volume, "volume");
		undo->source = obs_source_get_ref(src);
		undo->volume = cur;
		if (parsePercent(lower, pct)) {
			if (lower.contains("louder") || lower.contains("quieter") ||
			    lower.contains("up by") || lower.contains("down by")) {
				float d = pct / 100.0f;
				nv = lower.contains("louder") || lower.contains("up by") ? cur + d : cur - d;
			} else {
				nv = pct / 100.0f;
			}
		} else if (lower.contains("louder") || lower.contains("turn up")) {
			nv = cur + 0.1f;
		} else if (lower.contains("quieter") || lower.contains("turn down")) {
			nv = cur - 0.1f;
		} else {
			obs_sceneitem_release(item);
			reply("Set the volume to what? Try: set the mic volume to 50.");
			return;
		}
		if (nv < 0.0f)
			nv = 0.0f;
		if (nv > 2.0f)
			nv = 2.0f;
		obs_source_set_volume(src, nv);
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		reply(QString("Done — %1 volume is now %2%.").arg(name).arg((int)(nv * 100.0f)));
	}

	void onFadeTick()
	{
		if (!fadeSource) {
			fadeTimer->stop();
			return;
		}
		fadeStep++;
		float t = (float)fadeStep / 20.0f;
		if (t >= 1.0f) {
			obs_source_set_volume(fadeSource, fadeTo);
			if (fadeTo <= 0.0f)
				obs_source_set_muted(fadeSource, true);
			obs_source_release(fadeSource);
			fadeSource = nullptr;
			fadeTimer->stop();
			return;
		}
		float v = fadeFrom + (fadeTo - fadeFrom) * t;
		obs_source_set_volume(fadeSource, v);
	}

	/* --- Text: content, font, size, colour, outline, shadow, gradient. --- */
	void doText(obs_scene_t *scene, const QString &text, const QString &lower)
	{
		/* Show the time / date on screen as text. */
		if (lower.contains("show the time") || lower.contains("show the date")) {
			bool isDate = lower.contains("show the date");
			std::time_t now = std::time(nullptr);
			std::tm *lt = std::localtime(&now);
			char buf[64];
			if (isDate)
				std::strftime(buf, sizeof(buf), "%B %d, %Y", lt);
			else
				std::strftime(buf, sizeof(buf), "%I:%M %p", lt);
			obs_sceneitem_t *item = ensureText(scene, isDate ? "Date" : "Time",
							   QString::fromUtf8(buf), 48, "top center");
			if (item)
				obs_sceneitem_release(item);
			reply(QString("Done — %1 is on screen at the top.").arg(isDate ? "the date" : "the time"));
			return;
		}
		/* Make all text the same size: "make all text size 48". */
		if (lower.contains("all text") && lower.contains("same size")) {
			float size = 0.0f;
			if (!numberAfter(lower, "size", size)) {
				/* No size given: use the first text source's size. */
				CollectCtx ctx0;
				obs_scene_enum_items(scene, collectCb, &ctx0);
				for (obs_sceneitem_t *it : ctx0.items) {
					if (sourceId(it) == "text_ft2_source") {
						obs_source_t *s0 = obs_sceneitem_get_source(it);
						obs_data_t *set0 = obs_source_get_settings(s0);
						obs_data_t *f0 = obs_data_get_obj(set0, "font");
						if (f0) {
							size = (float)obs_data_get_int(f0, "size");
							obs_data_release(f0);
						}
						obs_data_release(set0);
						break;
					}
				}
				releaseItems(ctx0.items);
			}
			if (size <= 0.0f) {
				reply("Make all the text what size? Say: make all text size 48.");
				return;
			}
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			int n = 0;
			for (obs_sceneitem_t *it : ctx.items) {
				if (sourceId(it) != "text_ft2_source")
					continue;
				obs_source_t *s2 = obs_sceneitem_get_source(it);
				obs_data_t *settings = obs_source_get_settings(s2);
				obs_data_t *font = obs_data_get_obj(settings, "font");
				if (!font) {
					font = obs_data_create();
					obs_data_set_string(font, "face", "Arial");
				}
				obs_data_set_int(font, "size", (long long)size);
				obs_data_set_obj(settings, "font", font);
				obs_data_release(font);
				obs_source_update(s2, settings);
				obs_data_release(settings);
				n++;
			}
			releaseItems(ctx.items);
			reply(QString("Done — set %1 text sources to size %2.").arg(n).arg((int)size));
			return;
		}

		/* Make the text upper/lower case. */
		if (lower.contains("uppercase") || lower.contains("lowercase") ||
		    lower.contains("all caps")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Change the case of what? I couldn't find that on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			obs_data_t *settings = obs_source_get_settings(src);
			QString cur = QString::fromUtf8(obs_data_get_string(settings, "text"));
			QString next = lower.contains("lowercase") ? cur.toLower() : cur.toUpper();
			auto undo = makeUndo(UndoEntry::TextStyle, "text case");
			undo->source = obs_source_get_ref(src);
			undo->settings = snapshotSettings(src);
			obs_data_set_string(settings, "text", next.toUtf8().constData());
			obs_source_update(src, settings);
			obs_data_release(settings);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — %1 now reads \"%2\".").arg(name, next));
			return;
		}
		/* Change the words: "change the text to hello". */
		if (lower.contains("change the text") || lower.contains("set the text") ||
		    lower.contains("text to ")) {
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked)
				return;
			if (!item) {
				reply("Change which text? I couldn't find a text source on the canvas.");
				return;
			}
			obs_source_t *src = obs_sceneitem_get_source(item);
			QString name = sourceName(item);
			QString words;
			int toIdx = lower.indexOf(" to ");
			if (toIdx >= 0)
				words = text.mid(toIdx + 4).trimmed();
			words.remove('"');
			if (words.isEmpty()) {
				obs_sceneitem_release(item);
				reply("Change it to what? Say: change the text to hello world.");
				return;
			}
			/* "set the text to the time" - live clock text. */
			if (words.toLower() == "the time" || words.toLower() == "the date") {
				std::time_t t = std::time(nullptr);
				std::tm tmv = {};
#ifdef _WIN32
				localtime_s(&tmv, &t);
#else
				localtime_r(&t, &tmv);
#endif
				char buf[64] = {};
				if (words.toLower() == "the time")
					std::strftime(buf, sizeof(buf), "%I:%M %p", &tmv);
				else
					std::strftime(buf, sizeof(buf), "%B %d, %Y", &tmv);
				words = QString::fromUtf8(buf);
			}
			auto undo = makeUndo(UndoEntry::TextStyle, "text words");
			undo->source = obs_source_get_ref(src);
			undo->settings = snapshotSettings(src);
			obs_data_t *settings = obs_source_get_settings(src);
			obs_data_set_string(settings, "text", words.toUtf8().constData());
			obs_source_update(src, settings);
			obs_data_release(settings);
			pushUndo(std::move(undo));
			obs_sceneitem_release(item);
			reply(QString("Done — %1 now reads \"%2\".").arg(name, words));
			return;
		}
		/* Everything else needs a text source to work on. */
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, text, lower, r);
		if (r == TargetAsked)
			return;
		if (!item) {
			reply("I couldn't find a text source on the canvas. Add one first: add text hello.");
			return;
		}
		obs_source_t *src = obs_sceneitem_get_source(item);
		QString name = sourceName(item);
		if (sourceId(item) != "text_ft2_source") {
			obs_sceneitem_release(item);
			reply(QString("%1 isn't a text source — pick a text source for that.").arg(name));
			return;
		}
		obs_data_t *settings = obs_source_get_settings(src);
		auto undo = makeUndo(UndoEntry::TextStyle, "text style");
		undo->source = obs_source_get_ref(src);
		undo->settings = snapshotSettings(src);
		bool changed = false;
		QString doneWhat;
		/* Font size: "make the text font size 48" / "text size 48" / font bigger. */
		float size = 0.0f;
		if (numberAfter(lower, "font size", size) || numberAfter(lower, "size", size)) {
			obs_data_t *font = obs_data_get_obj(settings, "font");
			if (!font) {
				font = obs_data_create();
				obs_data_set_string(font, "face", "Arial");
			}
			obs_data_set_int(font, "size", (long long)size);
			obs_data_set_obj(settings, "font", font);
			obs_data_release(font);
			changed = true;
			doneWhat = QString("font size %1").arg((int)size);
		} else if (lower.contains("font bigger") || lower.contains("bigger font")) {
			obs_data_t *font = obs_data_get_obj(settings, "font");
			long long cur = font ? obs_data_get_int(font, "size") : 32;
			if (!font) {
				font = obs_data_create();
				obs_data_set_string(font, "face", "Arial");
			}
			obs_data_set_int(font, "size", cur + 8);
			obs_data_set_obj(settings, "font", font);
			obs_data_release(font);
			changed = true;
			doneWhat = "bigger font";
		} else if (lower.contains("font smaller") || lower.contains("smaller font")) {
			obs_data_t *font = obs_data_get_obj(settings, "font");
			long long cur = font ? obs_data_get_int(font, "size") : 32;
			if (!font) {
				font = obs_data_create();
				obs_data_set_string(font, "face", "Arial");
			}
			obs_data_set_int(font, "size", std::max<long long>(8, cur - 8));
			obs_data_set_obj(settings, "font", font);
			obs_data_release(font);
			changed = true;
			doneWhat = "smaller font";
		}
		/* Font face: "set the text font to Arial". */
		if (lower.contains("font to ")) {
			QString face = text.mid(lower.indexOf("font to ") + 8).trimmed();
			face.remove('"');
			if (!face.isEmpty()) {
				obs_data_t *font = obs_data_get_obj(settings, "font");
				if (!font) {
					font = obs_data_create();
					obs_data_set_int(font, "size", 32);
				}
				obs_data_set_string(font, "face", face.toUtf8().constData());
				obs_data_set_obj(settings, "font", font);
				obs_data_release(font);
				changed = true;
				doneWhat = QString("font %1").arg(face);
			}
		}
		/* Bold / italic. */
		if (lower.contains("bold")) {
			obs_data_t *font = obs_data_get_obj(settings, "font");
			if (!font) {
				font = obs_data_create();
				obs_data_set_string(font, "face", "Arial");
				obs_data_set_int(font, "size", 32);
			}
			uint32_t flags = (uint32_t)obs_data_get_int(font, "flags");
			flags |= 1; /* OBS_FONT_BOLD */
			obs_data_set_int(font, "flags", (long long)flags);
			obs_data_set_obj(settings, "font", font);
			obs_data_release(font);
			changed = true;
			doneWhat = "bold";
		}
		if (lower.contains("italic")) {
			obs_data_t *font = obs_data_get_obj(settings, "font");
			if (!font) {
				font = obs_data_create();
				obs_data_set_string(font, "face", "Arial");
				obs_data_set_int(font, "size", 32);
			}
			uint32_t flags = (uint32_t)obs_data_get_int(font, "flags");
			flags |= 2; /* OBS_FONT_ITALIC */
			obs_data_set_int(font, "flags", (long long)flags);
			obs_data_set_obj(settings, "font", font);
			obs_data_release(font);
			changed = true;
			doneWhat = "italic";
		}
		/* Colour / gradient. */
		bool ok = false;
		uint32_t color = colorForName(lower, ok);
		if (lower.contains("gradient") && ok) {
			/* "make the text gradient red to blue" */
			int toIdx = lower.indexOf(" to ");
			QString second = toIdx >= 0 ? lower.mid(toIdx + 4).trimmed() : QString();
			bool ok2 = false;
			uint32_t color2 = colorForName(second, ok2);
			obs_data_set_int(settings, "color1", (long long)color);
			if (ok2)
				obs_data_set_int(settings, "color2", (long long)color2);
			changed = true;
			doneWhat = "gradient";
		} else if (ok && (lower.contains("color") || lower.contains("colour") ||
				  lower.contains("red") || lower.contains("blue") ||
				  lower.contains("green") || lower.contains("white") ||
				  lower.contains("black") || lower.contains("yellow") ||
				  lower.contains("purple") || lower.contains("pink") ||
				  lower.contains("orange"))) {
			obs_data_set_int(settings, "color1", (long long)color);
			changed = true;
			doneWhat = "colour";
		}
		/* Outline: on/off, colour, size. */
		if (lower.contains("outline")) {
			if (lower.contains("no outline") || lower.contains("remove") ||
			    lower.contains("off")) {
				obs_data_set_bool(settings, "outline", false);
			} else {
				obs_data_set_bool(settings, "outline", true);
				float osz = 0.0f;
				if (numberAfter(lower, "outline", osz))
					obs_data_set_int(settings, "outline_size", (long long)osz);
				else
					obs_data_set_int(settings, "outline_size", 4);
				obs_data_set_int(settings, "outline_color", (long long)0xFF000000);
			}
			changed = true;
			doneWhat = "outline";
		}
		/* Drop shadow. */
		if (lower.contains("shadow")) {
			bool on = !lower.contains("no shadow") && !lower.contains("off");
			obs_data_set_bool(settings, "drop_shadow", on);
			changed = true;
			doneWhat = on ? "drop shadow on" : "drop shadow off";
		}
		/* Alignment. */
		if (lower.contains("align")) {
			uint32_t align = 0;
			if (lower.contains("center") || lower.contains("centre"))
				align = 1;
			else if (lower.contains("right"))
				align = 2;
			obs_data_set_int(settings, "align", (long long)align);
			changed = true;
			doneWhat = "alignment";
		}
		if (!changed) {
			obs_data_release(settings);
			obs_sceneitem_release(item);
			reply("Change the text how? Try: change the text to hello · make the text font size 48 · make the text red · add an outline to the text.");
			return;
		}
		obs_source_update(src, settings);
		obs_data_release(settings);
		pushUndo(std::move(undo));
		obs_sceneitem_release(item);
		reply(QString("Done — %1: %2.").arg(name, doneWhat));
	}

	/* --- Stream / record / replay / virtual camera / studio mode. --- */
	bool doStreamCommand(const QString &text, const QString &lower)
	{
		Q_UNUSED(text);
		/* Virtual camera. */
		if (lower.contains("virtual camera")) {
			if (lower.contains("stop") || lower.contains("off")) {
				if (!obs_frontend_virtualcam_active()) {
					reply("The virtual camera isn't running right now.");
					return true;
				}
				obs_frontend_stop_virtualcam();
				reply("Done — virtual camera stopped.");
				return true;
			}
			if (obs_frontend_virtualcam_active()) {
				reply("The virtual camera is already running.");
				return true;
			}
			obs_frontend_start_virtualcam();
			reply("Done — virtual camera started.");
			return true;
		}
		/* Screenshot. */
		if (lower.contains("screenshot")) {
			obs_frontend_take_screenshot();
			reply("Done — screenshot saved (check your OBS screenshots folder).");
			return true;
		}
		/* Studio mode. */
		if (lower.contains("studio mode")) {
			bool on = !lower.contains("off");
			obs_frontend_set_preview_program_mode(on);
			reply(QString("Done — studio mode %1.").arg(on ? "on" : "off"));
			return true;
		}
		/* Replay buffer: save the replay, start, stop. */
		if (lower.contains("replay")) {
			if (lower.contains("save")) {
				if (!obs_frontend_replay_buffer_active()) {
					reply("The replay buffer isn't running — start it first: start the replay buffer.");
					return true;
				}
				obs_frontend_replay_buffer_save();
				reply("Done — replay saved.");
				return true;
			}
			if (lower.contains("stop")) {
				if (!obs_frontend_replay_buffer_active()) {
					reply("The replay buffer isn't running right now.");
					return true;
				}
				obs_frontend_replay_buffer_stop();
				reply("Done — replay buffer stopped.");
				return true;
			}
			if (obs_frontend_replay_buffer_active()) {
				reply("The replay buffer is already running.");
				return true;
			}
			obs_frontend_replay_buffer_start();
			reply("Done — replay buffer started.");
			return true;
		}
		/* Recording: start, stop, pause, resume. */
		if (lower.contains("recording")) {
			if (lower.contains("pause")) {
				obs_frontend_recording_pause(true);
				reply("Done — recording paused.");
				return true;
			}
			if (lower.contains("resume")) {
				obs_frontend_recording_pause(false);
				reply("Done — recording resumed.");
				return true;
			}
			if (lower.contains("stop")) {
				if (!obs_frontend_recording_active()) {
					reply("You're not recording right now.");
					return true;
				}
				obs_frontend_recording_stop();
				reply("Done — recording stopped.");
				return true;
			}
			if (obs_frontend_recording_active()) {
				reply("You're already recording.");
				return true;
			}
			obs_frontend_recording_start();
			reply("Done — recording started.");
			return true;
		}
		/* Stream: go live / stop. Only when the words clearly mean it. */
		if (lower.contains("stream") || lower.contains("live") ||
		    lower.contains("go live")) {
			if (lower.contains("stop") || lower.contains("end")) {
				if (!obs_frontend_streaming_active()) {
					reply("You're not live right now.");
					return true;
				}
				obs_frontend_streaming_stop();
				reply("Done — stream stopped.");
				return true;
			}
			if (lower.contains("start") || lower.contains("go live") ||
			    lower.contains("go")) {
				if (obs_frontend_streaming_active()) {
					reply("You're already live.");
					return true;
				}
				obs_frontend_streaming_start();
				reply("Done — you're live.");
				return true;
			}
			reply("Start the stream or stop it? Say: go live — or: stop the stream.");
			return true;
		}
		return false;
	}

	/* --- Read-only questions: lists, status, positions. --- */
	void doAsk(const QString &text, const QString &lower)
	{
		Q_UNUSED(text);
		if (lower.contains("what time is it") || lower == "time") {
			std::time_t t = std::time(nullptr);
			std::tm tmv = {};
#ifdef _WIN32
			localtime_s(&tmv, &t);
#else
			localtime_r(&t, &tmv);
#endif
			char buf[64] = {};
			std::strftime(buf, sizeof(buf), "%I:%M %p", &tmv);
			reply(QString("It's %1.").arg(QString::fromUtf8(buf)));
			return;
		}
		if (lower.contains("am i live")) {
			reply(obs_frontend_streaming_active()
				      ? "Yes — you're live right now."
				      : "No — you're not live right now. Say \"go live\" when you're ready.");
			return;
		}
		if (lower.contains("is the recording on") || lower.contains("is recording on")) {
			reply(obs_frontend_recording_active()
				      ? "Yes — recording is on."
				      : "No — you're not recording right now.");
			return;
		}
		if (lower.contains("list scenes")) {
			QStringList names = allSceneNames();
			if (names.isEmpty())
				reply("There are no scenes yet.");
			else
				reply(QString("Scenes: %1. You're on \"%2\".")
					      .arg(names.join(", "), currentSceneName()));
			return;
		}
		if (lower.contains("list sources") || lower.contains("how many sources")) {
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (!scene) {
				reply("No scene is open right now.");
				return;
			}
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			QStringList names;
			for (obs_sceneitem_t *it : ctx.items)
				names.append(sourceName(it));
			releaseItems(ctx.items);
			obs_source_release(sceneSource);
			if (lower.contains("how many"))
				reply(QString("There are %1 sources on \"%2\".")
					      .arg(names.size())
					      .arg(currentSceneName()));
			else if (names.isEmpty())
				reply("This scene is empty.");
			else
				reply(QString("Sources on \"%1\": %2.")
					      .arg(currentSceneName(), names.join(", ")));
			return;
		}
		if (lower.contains("what scene am i on") || lower.contains("which scene am i on")) {
			reply(QString("You're on scene \"%1\".").arg(currentSceneName()));
			return;
		}
		if (lower.startsWith("where is ")) {
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (!scene) {
				reply("No scene is open right now.");
				return;
			}
			TargetResult r;
			obs_sceneitem_t *item = findTarget(scene, text, lower, r);
			if (r == TargetAsked) {
				obs_source_release(sceneSource);
				return;
			}
			if (!item) {
				obs_source_release(sceneSource);
				reply("I couldn't find that on the canvas.");
				return;
			}
			float w = 0.0f, h = 0.0f;
			itemSize(item, w, h);
			struct vec2 pos = {};
			obs_sceneitem_get_pos(item, &pos);
			QString name = sourceName(item);
			obs_sceneitem_release(item);
			obs_source_release(sceneSource);
			reply(QString("%1 is at %2, %3 and is %4 by %5 pixels.")
				      .arg(name)
				      .arg((int)pos.x)
				      .arg((int)pos.y)
				      .arg((int)w)
				      .arg((int)h));
			return;
		}
		reply("I didn't catch that question — try: list scenes · list sources · am I live · where is the webcam.");
	}

	/* --- Shortcuts: teach me a word of your own. --- */
	void doShortcut(const QString &text, const QString &lower)
	{
		if (lower == "list shortcuts") {
			if (shortcuts.isEmpty()) {
				reply("You haven't saved any shortcuts yet. Say: save shortcut intro = add webcam bottom right.");
				return;
			}
			QStringList lines;
			for (auto it = shortcuts.begin(); it != shortcuts.end(); ++it)
				lines.append(QString("%1 = %2").arg(it.key(), it.value()));
			reply(QString("Your shortcuts:\n%1").arg(lines.join("\n")));
			return;
		}
		if (lower.startsWith("delete shortcut")) {
			QString name = text.mid(lower.indexOf("shortcut") + 8).trimmed().toLower();
			name.remove(' ');
			if (!shortcuts.contains(name)) {
				reply(QString("There's no shortcut called \"%1\".").arg(name));
				return;
			}
			deleteShortcut(name);
			reply(QString("Done — deleted shortcut \"%1\".").arg(name));
			return;
		}
		if (lower.startsWith("save shortcut")) {
			QString rest = text.mid(lower.indexOf("shortcut") + 8).trimmed();
			QString name;
			QString command;
			int eq = rest.indexOf('=');
			if (eq >= 0) {
				name = rest.left(eq).trimmed().toLower();
				command = rest.mid(eq + 1).trimmed();
			} else {
				/* "save shortcut intro" - save the last command under that word. */
				name = rest.trimmed().toLower();
				command = lastCommand;
			}
			name.remove(' ');
			if (name.isEmpty()) {
				reply("Save it under what word? Say: save shortcut intro = add webcam bottom right.");
				return;
			}
			if (command.isEmpty()) {
				reply("There's no command to save yet — do something first, then say: save shortcut intro.");
				return;
			}
			saveShortcut(name, command);
			reply(QString("Done — from now on, just type \"%1\" and I'll run: %2").arg(name, command));
			return;
		}
		/* "shortcut intro" / "run intro" - run a saved word. */
		QString name = text.mid(lower.indexOf("shortcut") + 8).trimmed().toLower();
		if (lower.startsWith("run ")) {
			name = text.mid(4).trimmed().toLower();
			if (name.startsWith("shortcut "))
				name = name.mid(9).trimmed();
		}
		name.remove(' ');
		if (!shortcuts.contains(name)) {
			reply(QString("There's no shortcut called \"%1\". Say \"list shortcuts\" to see yours.").arg(name));
			return;
		}
		handleCommand(shortcuts[name]);
	}

	void doUndo()
	{
		if (undoStack.empty()) {
			reply("Nothing to undo yet — I only remember changes from this session.");
			return;
		}
		auto entry = std::move(undoStack.back());
		undoStack.pop_back();
		undoEntry(entry.get());
		reply(QString("Undone — %1 is back how it was.").arg(entry->label));
	}

	void undoEntry(UndoEntry *e)
	{
		switch (e->type) {
		case UndoEntry::Add: {
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (scene && e->source) {
				obs_sceneitem_t *item = obs_scene_find_source(
					scene, e->oldName.toUtf8().constData());
				if (item) {
					obs_sceneitem_remove(item);
					obs_sceneitem_release(item);
				}
			}
			if (sceneSource)
				obs_source_release(sceneSource);
			break;
		}
		case UndoEntry::Remove: {
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (scene && e->source) {
				obs_sceneitem_t *item = obs_scene_add(scene, e->source);
				applyTransform(item, e);
				obs_sceneitem_release(item);
			}
			if (sceneSource)
				obs_source_release(sceneSource);
			break;
		}
		case UndoEntry::Transform:
		case UndoEntry::Visibility:
		case UndoEntry::Lock: {
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (scene && e->source) {
				obs_sceneitem_t *item = obs_scene_find_source(
					scene, e->oldName.toUtf8().constData());
				if (!item) {
					/* Fall back: find by source pointer. */
					CollectCtx ctx;
					obs_scene_enum_items(scene, collectCb, &ctx);
					for (obs_sceneitem_t *it : ctx.items) {
						if (obs_sceneitem_get_source(it) == e->source) {
							item = it;
							obs_sceneitem_addref(item);
							break;
						}
					}
					releaseItems(ctx.items);
				}
				if (item) {
					applyTransform(item, e);
					obs_sceneitem_release(item);
				}
			}
			if (sceneSource)
				obs_source_release(sceneSource);
			break;
		}
		case UndoEntry::Volume:
			if (e->source)
				obs_source_set_volume(e->source, e->volume);
			break;
		case UndoEntry::Mute:
			if (e->source)
				obs_source_set_muted(e->source, e->muted);
			break;
		case UndoEntry::Background: {
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (scene) {
				removeNamed(scene, "Background");
				if (e->source) {
					obs_sceneitem_t *item = obs_scene_add(scene, e->source);
					applyTransform(item, e);
					obs_sceneitem_set_order_position(item, 0);
					obs_sceneitem_release(item);
				}
			}
			if (sceneSource)
				obs_source_release(sceneSource);
			break;
		}
		case UndoEntry::TextStyle:
			if (e->source && e->settings)
				obs_source_update(e->source, e->settings);
			break;
		case UndoEntry::FilterAdd:
			if (e->source && !e->filterName.isEmpty()) {
				obs_source_t *f = findFilter(e->source, e->filterName.toLower());
				if (f)
					obs_source_filter_remove(e->source, f);
			}
			break;
		case UndoEntry::FilterRemove:
			if (e->source && !e->filterId.isEmpty()) {
				obs_source_t *f = obs_source_create(e->filterId.toUtf8().constData(),
								    e->filterName.toUtf8().constData(),
								    nullptr, nullptr);
				if (f) {
					obs_source_filter_add(e->source, f);
					obs_source_release(f);
				}
			}
			break;
		case UndoEntry::SceneCreate:
			if (!e->newName.isEmpty()) {
				obs_source_t *sc = findSceneSource(e->newName);
				if (sc) {
					obs_source_remove(sc);
					obs_source_release(sc);
				}
			}
			if (!e->oldName.isEmpty())
				switchToSceneNoUndo(e->oldName);
			break;
		case UndoEntry::SceneSwitch:
			if (!e->oldName.isEmpty())
				switchToSceneNoUndo(e->oldName);
			break;
		case UndoEntry::SceneRename:
			if (e->source && !e->oldName.isEmpty())
				obs_source_set_name(e->source, e->oldName.toUtf8().constData());
			break;
		case UndoEntry::SceneDuplicate:
			if (!e->newName.isEmpty()) {
				obs_source_t *sc = findSceneSource(e->newName);
				if (sc) {
					obs_source_remove(sc);
					obs_source_release(sc);
				}
			}
			if (!e->oldName.isEmpty())
				switchToSceneNoUndo(e->oldName);
			break;
		case UndoEntry::SourceDuplicate: {
			/* Cross-scene "add": the copy lives in targetSceneName,
			 * not necessarily the current scene, so remove it there.
			 * Plain duplicates have no target scene - fall back to
			 * the current scene, as before. */
			if (!e->targetSceneName.isEmpty() && !e->oldName.isEmpty()) {
				obs_source_t *target = findSceneSource(e->targetSceneName);
				if (target) {
					obs_scene_t *ts = obs_scene_from_source(target);
					obs_sceneitem_t *item = obs_scene_find_source(
						ts, e->oldName.toUtf8().constData());
					if (item) {
						obs_sceneitem_remove(item);
						obs_sceneitem_release(item);
					}
					obs_source_release(target);
				}
				break;
			}
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (scene && !e->oldName.isEmpty()) {
				obs_sceneitem_t *item = obs_scene_find_source(
					scene, e->oldName.toUtf8().constData());
				if (item) {
					obs_sceneitem_remove(item);
					obs_sceneitem_release(item);
				}
			}
			if (sceneSource)
				obs_source_release(sceneSource);
			break;
		}
		case UndoEntry::SourceMoveScene: {
			/* Move it back from the target scene to the origin scene
			 * (e->sceneName), wherever the user is standing now - the
			 * move itself switched scenes, so the current scene is
			 * the target, not the origin. Then switch back. */
			if (e->source && !e->sceneName.isEmpty() &&
			    !e->targetSceneName.isEmpty()) {
				obs_source_t *target = findSceneSource(e->targetSceneName);
				if (target) {
					obs_scene_t *ts = obs_scene_from_source(target);
					obs_sceneitem_t *item = obs_scene_find_source(
						ts, e->oldName.toUtf8().constData());
					if (item) {
						obs_sceneitem_remove(item);
						obs_sceneitem_release(item);
					}
					obs_source_release(target);
				}
				obs_source_t *origin = findSceneSource(e->sceneName);
				if (origin) {
					obs_scene_t *os = obs_scene_from_source(origin);
					obs_sceneitem_t *item = obs_scene_add(os, e->source);
					applyTransform(item, e);
					obs_sceneitem_release(item);
					obs_source_release(origin);
				}
				switchToSceneNoUndo(e->sceneName);
				break;
			}
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (scene && e->source) {
				obs_source_t *target = findSceneSource(e->targetSceneName);
				if (target) {
					obs_scene_t *ts = obs_scene_from_source(target);
					obs_sceneitem_t *item = obs_scene_find_source(
						ts, e->oldName.toUtf8().constData());
					if (item) {
						obs_sceneitem_remove(item);
						obs_sceneitem_release(item);
					}
					obs_source_release(target);
				}
				obs_sceneitem_t *item = obs_scene_add(scene, e->source);
				applyTransform(item, e);
				obs_sceneitem_release(item);
			}
			if (sceneSource)
				obs_source_release(sceneSource);
			break;
		}
		}
	}

	void switchToSceneNoUndo(const QString &name)
	{
		obs_source_t *target = findSceneSource(name);
		if (!target)
			return;
		obs_frontend_set_current_scene(target);
		obs_source_release(target);
	}

	void doRepeat()
	{
		if (lastCommand.isEmpty()) {
			reply("Nothing to repeat yet — tell me to do something first.");
			return;
		}
		QString again = lastCommand;
		lastCommand.clear(); /* don't let the repeat re-arm itself forever */
		reply(QString("(repeating: %1)").arg(again));
		handleCommand(again);
	}

	/* --- Full-scene builds, pro presets, load/save layout. --- */

	/* Find an item by kind id in a scene, or nullptr (addref'd when found). */
	obs_sceneitem_t *findItemByKind(obs_scene_t *scene, const char *id)
	{
		CollectCtx ctx;
		obs_scene_enum_items(scene, collectCb, &ctx);
		obs_sceneitem_t *found = nullptr;
		for (obs_sceneitem_t *it : ctx.items) {
			if (sourceId(it) == id) {
				found = it;
				obs_sceneitem_addref(found);
				break;
			}
		}
		releaseItems(ctx.items);
		return found;
	}

	/* Make sure a source of this kind is on the scene; add it if missing.
	 * Returns the item (addref'd) or nullptr for audio-only kinds. */
	obs_sceneitem_t *ensureSource(obs_scene_t *scene, const char *kindId,
				      const QString &addWords)
	{
		obs_sceneitem_t *item = findItemByKind(scene, kindId);
		if (item)
			return item;
		doAddOne(scene, "add " + addWords, ("add " + addWords).toLower());
		return findItemByKind(scene, kindId);
	}

	/* A text source by name: create it or update the words + size. */
	obs_sceneitem_t *ensureText(obs_scene_t *scene, const QString &name,
				    const QString &words, int fontSize,
				    const QString &placeWords)
	{
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		obs_sceneitem_t *item = findItemByName(scene, name);
		if (!item) {
			obs_data_t *settings = obs_data_create();
			obs_data_set_string(settings, "text", words.toUtf8().constData());
			obs_data_t *font = obs_data_create();
			obs_data_set_string(font, "face", "Arial");
			obs_data_set_int(font, "size", (long long)fontSize);
			obs_data_set_obj(settings, "font", font);
			obs_data_release(font);
			obs_source_t *src = obs_source_create("text_ft2_source", name.toUtf8().constData(),
							      settings, nullptr);
			obs_data_release(settings);
			if (!src)
				return nullptr;
			item = obs_scene_add(scene, src);
			obs_source_release(src);
		} else {
			obs_source_t *src = obs_sceneitem_get_source(item);
			obs_data_t *settings = obs_source_get_settings(src);
			obs_data_set_string(settings, "text", words.toUtf8().constData());
			obs_data_t *font = obs_data_get_obj(settings, "font");
			if (!font) {
				font = obs_data_create();
				obs_data_set_string(font, "face", "Arial");
			}
			obs_data_set_int(font, "size", (long long)fontSize);
			obs_data_set_obj(settings, "font", font);
			obs_data_release(font);
			obs_source_update(src, settings);
			obs_data_release(settings);
		}
		float w = 0.0f, h = 0.0f;
		itemSize(item, w, h);
		placeItem(item, placeWords.toLower(), cw, ch, w, h);
		return item;
	}

	/* A solid colour bar/frame by name: create it or resize + move it. */
	obs_sceneitem_t *ensureBar(obs_scene_t *scene, const QString &name, uint32_t color,
				   float x, float y, float w, float h)
	{
		obs_sceneitem_t *item = findItemByName(scene, name);
		if (!item) {
			obs_data_t *settings = obs_data_create();
			obs_data_set_int(settings, "color", (long long)color);
			obs_data_set_int(settings, "width", (long long)w);
			obs_data_set_int(settings, "height", (long long)h);
			obs_source_t *src = obs_source_create("color_source", name.toUtf8().constData(),
							      settings, nullptr);
			obs_data_release(settings);
			if (!src)
				return nullptr;
			item = obs_scene_add(scene, src);
			obs_source_release(src);
		} else {
			obs_source_t *src = obs_sceneitem_get_source(item);
			obs_data_t *settings = obs_source_get_settings(src);
			obs_data_set_int(settings, "color", (long long)color);
			obs_data_set_int(settings, "width", (long long)w);
			obs_data_set_int(settings, "height", (long long)h);
			obs_source_update(src, settings);
			obs_data_release(settings);
			struct vec2 scale = {1.0f, 1.0f};
			obs_sceneitem_set_scale(item, &scale);
		}
		struct vec2 pos = {x, y};
		obs_sceneitem_set_pos(item, &pos);
		return item;
	}

	/* One segment of a build/layout line, e.g. "webcam bottom right 25%". */
	void applyLayoutSegment(obs_scene_t *scene, const QString &segment, bool &chatNeedsLink)
	{
		QString seg = segment.trimmed();
		if (seg.isEmpty())
			return;
		QString lower = seg.toLower();
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		/* A person in a build goes through the pose-aware placer. */
		if (lower.contains("person")) {
			doPlacePerson(scene, seg, lower);
			return;
		}
		/* Chat in a build: never stall on a question. Use the link if one
		 * was given, otherwise place an empty Chat source and say so. */
		if (lower.contains("chat")) {
			QRegularExpression urlRe("(https?://\\S+)");
			QRegularExpressionMatch m = urlRe.match(seg);
			if (m.hasMatch()) {
				addBrowserSource(scene, "Chat", m.captured(1), lower);
			} else {
				addBrowserSource(scene, "Chat", "", lower);
				chatNeedsLink = true;
			}
			return;
		}
		/* Image in a build: picker FIRST, then build with the pick. */
		if (lower.contains("image") && quotedPath(seg).isEmpty()) {
			QString path = pickImageFile("the image");
			if (path.isEmpty())
				return;
			seg = seg + " \"" + path + "\"";
			lower = seg.toLower();
		}
		doAddOne(scene, "add " + seg, ("add " + seg).toLower());
		/* Size/place the thing just added from the segment's own words. */
		TargetResult r;
		obs_sceneitem_t *item = findTarget(scene, seg, lower, r);
		if (r != TargetFound || !item)
			return;
		float pct = 0.0f;
		if (parsePercent(lower, pct)) {
			obs_source_t *src = obs_sceneitem_get_source(item);
			uint32_t nw = src ? obs_source_get_width(src) : 0;
			uint32_t nh = src ? obs_source_get_height(src) : 0;
			if (nw > 0 && nh > 0) {
				float targetW = (float)cw * (pct / 100.0f);
				float s = targetW / (float)nw;
				struct vec2 scale = {s, s};
				obs_sceneitem_set_scale(item, &scale);
				float w = 0.0f, h = 0.0f;
				itemSize(item, w, h);
				placeItem(item, lower, cw, ch, w, h);
			}
		} else if (lower.contains("fullscreen") || lower.contains("full screen")) {
			obs_source_t *src = obs_sceneitem_get_source(item);
			uint32_t nw = src ? obs_source_get_width(src) : 0;
			uint32_t nh = src ? obs_source_get_height(src) : 0;
			if (nw > 0 && nh > 0) {
				struct vec2 scale = {(float)cw / (float)nw, (float)ch / (float)nh};
				struct vec2 pos = {0.0f, 0.0f};
				obs_sceneitem_set_scale(item, &scale);
				obs_sceneitem_set_pos(item, &pos);
			}
		} else {
			float w = 0.0f, h = 0.0f;
			itemSize(item, w, h);
			placeItem(item, lower, cw, ch, w, h);
		}
		obs_sceneitem_release(item);
	}

	/* A named preset, applied to the current scene. */
	void applyPreset(obs_scene_t *scene, const QString &preset, const QString &text)
	{
		Q_UNUSED(text);
		uint32_t cw = 0, ch = 0;
		canvasSize(cw, ch);
		QString p = preset.toLower();
		auto placePct = [&](obs_sceneitem_t *item, float pct, const QString &place) {
			if (!item)
				return;
			obs_source_t *src = obs_sceneitem_get_source(item);
			uint32_t nw = src ? obs_source_get_width(src) : 0;
			uint32_t nh = src ? obs_source_get_height(src) : 0;
			if (nw == 0 || nh == 0)
				return;
			float targetW = (float)cw * (pct / 100.0f);
			float s = targetW / (float)nw;
			struct vec2 scale = {s, s};
			obs_sceneitem_set_scale(item, &scale);
			float w = 0.0f, h = 0.0f;
			itemSize(item, w, h);
			placeItem(item, place, cw, ch, w, h);
		};
		/* Mic is audio-only: just make sure one is on the scene. */
		auto ensureMic = [&]() {
			if (!findItemByKind(scene, "wasapi_input_capture"))
				doAddOne(scene, "add mic", "add mic");
		};
		if (p == "brb" || p == "starting soon" || p == "ending") {
			/* Dark screen, big words, small webcam. */
			CollectCtx ctx;
			obs_scene_enum_items(scene, collectCb, &ctx);
			for (obs_sceneitem_t *it : ctx.items)
				obs_sceneitem_set_visible(it, false);
			releaseItems(ctx.items);
			QString words = p == "brb" ? "Be Right Back"
					: (p == "starting soon" ? "Starting Soon" : "Thanks for watching");
			obs_sceneitem_t *bg = ensureBar(scene, "Background", 0xFF0A0A0A, 0.0f, 0.0f,
							(float)cw, (float)ch);
			if (bg) {
				obs_sceneitem_set_visible(bg, true);
				obs_sceneitem_set_order_position(bg, 999);
				obs_sceneitem_release(bg);
			}
			obs_sceneitem_t *t = ensureText(scene, "Title", words, 96, "center");
			if (t) {
				obs_sceneitem_set_visible(t, true);
				obs_sceneitem_release(t);
			}
			obs_sceneitem_t *cam = ensureSource(scene, "dshow_input", "webcam");
			if (cam) {
				obs_sceneitem_set_visible(cam, true);
				placePct(cam, 20.0f, "bottom right");
				obs_sceneitem_release(cam);
			}
			ensureMic();
			return;
		}
		if (p == "just chatting") {
			obs_sceneitem_t *game = findItemByKind(scene, "game_capture");
			if (game) {
				obs_sceneitem_set_visible(game, false);
				obs_sceneitem_release(game);
			}
			obs_sceneitem_t *cam = ensureSource(scene, "dshow_input", "webcam");
			if (cam) {
				obs_sceneitem_set_visible(cam, true);
				placePct(cam, 60.0f, "left");
				obs_sceneitem_release(cam);
			}
			obs_sceneitem_t *chat = findItemByName(scene, "Chat");
			if (chat) {
				obs_sceneitem_set_visible(chat, true);
				placePct(chat, 30.0f, "right");
				obs_sceneitem_release(chat);
			}
			ensureMic();
			return;
		}
		/* pro / clean / gaming: game fullscreen underneath everything. */
		obs_sceneitem_t *game = ensureSource(scene, "game_capture", "game");
		if (game) {
			obs_sceneitem_set_visible(game, true);
			obs_source_t *gsrc = obs_sceneitem_get_source(game);
			uint32_t nw = gsrc ? obs_source_get_width(gsrc) : 0;
			uint32_t nh = gsrc ? obs_source_get_height(gsrc) : 0;
			if (nw > 0 && nh > 0) {
				struct vec2 scale = {(float)cw / (float)nw, (float)ch / (float)nh};
				struct vec2 pos = {0.0f, 0.0f};
				obs_sceneitem_set_scale(game, &scale);
				obs_sceneitem_set_pos(game, &pos);
			}
			obs_sceneitem_set_order_position(game, 999);
			obs_sceneitem_release(game);
		}
		obs_sceneitem_t *cam = ensureSource(scene, "dshow_input", "webcam");
		if (cam) {
			obs_sceneitem_set_visible(cam, true);
			float pct = p == "clean" ? 20.0f : (p == "gaming" ? 25.0f : 22.0f);
			placePct(cam, pct, "bottom right");
			if (p != "clean") {
				/* Frame the webcam: a dark bar behind it. */
				float w = 0.0f, h = 0.0f;
				itemSize(cam, w, h);
				struct vec2 pos = {};
				obs_sceneitem_get_pos(cam, &pos);
				int order = obs_sceneitem_get_order_position(cam);
				obs_sceneitem_t *fr = ensureBar(scene, "Webcam Frame", 0xFF1A1A1A,
							       pos.x - 8.0f, pos.y - 8.0f,
							       w + 16.0f, h + 16.0f);
				if (fr) {
					obs_sceneitem_set_visible(fr, true);
					obs_sceneitem_set_order_position(fr, order + 1);
					obs_sceneitem_release(fr);
				}
			}
			obs_sceneitem_release(cam);
		}
		obs_sceneitem_t *chat = findItemByName(scene, "Chat");
		if (p == "clean") {
			if (chat) {
				obs_sceneitem_set_visible(chat, false);
				obs_sceneitem_release(chat);
			}
		} else if (chat) {
			obs_sceneitem_set_visible(chat, true);
			placePct(chat, p == "gaming" ? 20.0f : 18.0f,
				 p == "gaming" ? "right" : "left");
			obs_sceneitem_release(chat);
		}
		if (p == "pro") {
			/* Clean top bar; top right stays clear for alerts. */
			obs_sceneitem_t *bar = ensureBar(scene, "Top Bar", 0xFF1A1A1A, 0.0f, 0.0f,
							 (float)cw, 48.0f);
			if (bar) {
				obs_sceneitem_set_visible(bar, true);
				obs_sceneitem_release(bar);
			}
		}
		ensureMic();
	}

	/* Save this scene's layout under a name, so "load layout <name>" brings it back. */
	void saveLayout(const QString &name)
	{
		obs_source_t *sceneSource = nullptr;
		obs_scene_t *scene = currentScene(&sceneSource);
		if (!scene) {
			reply("No scene is open right now.");
			return;
		}
		CollectCtx ctx;
		obs_scene_enum_items(scene, collectCb, &ctx);
		QStringList entries;
		for (obs_sceneitem_t *it : ctx.items) {
			obs_source_t *src = obs_sceneitem_get_source(it);
			struct vec2 pos = {};
			struct vec2 scale = {};
			obs_sceneitem_get_pos(it, &pos);
			obs_sceneitem_get_scale(it, &scale);
			entries.append(QString("%1|%2|%3|%4|%5|%6|%7|%8")
					       .arg(QString::fromUtf8(obs_source_get_name(src)))
					       .arg(QString::fromUtf8(obs_source_get_id(src)))
					       .arg(pos.x)
					       .arg(pos.y)
					       .arg(scale.x)
					       .arg(scale.y)
					       .arg(obs_sceneitem_get_rot(it))
					       .arg(obs_sceneitem_visible(it) ? 1 : 0));
		}
		releaseItems(ctx.items);
		obs_source_release(sceneSource);
		QSettings s(QSettings::IniFormat, QSettings::UserScope, "OBS", "CanvasChatbox");
		s.setValue("layout/" + name, entries);
		reply(QString("Done — saved this layout as \"%1\" (%2 sources). Say \"load layout %1\" any time to bring it back.").arg(name).arg(entries.size()));
	}

	void loadNamedLayout(const QString &name)
	{
		QSettings s(QSettings::IniFormat, QSettings::UserScope, "OBS", "CanvasChatbox");
		QStringList entries = s.value("layout/" + name).toStringList();
		if (entries.isEmpty()) {
			reply(QString("I don't have a layout called \"%1\". Say \"save this layout as %1\" first.").arg(name));
			return;
		}
		obs_source_t *sceneSource = nullptr;
		obs_scene_t *scene = currentScene(&sceneSource);
		if (!scene) {
			reply("No scene is open right now.");
			return;
		}
		int done = 0, missing = 0;
		for (const QString &e : entries) {
			QStringList f = e.split('|');
			if (f.size() < 8)
				continue;
			obs_source_t *src = obs_get_source_by_name(f.at(0).toUtf8().constData());
			if (!src) {
				missing++;
				continue;
			}
			obs_sceneitem_t *item = obs_scene_add(scene, src);
			struct vec2 pos = {f.at(2).toFloat(), f.at(3).toFloat()};
			struct vec2 scale = {f.at(4).toFloat(), f.at(5).toFloat()};
			obs_sceneitem_set_pos(item, &pos);
			obs_sceneitem_set_scale(item, &scale);
			obs_sceneitem_set_rot(item, f.at(6).toFloat());
			obs_sceneitem_set_visible(item, f.at(7).toInt() != 0);
			obs_sceneitem_release(item);
			obs_source_release(src);
			done++;
		}
		obs_source_release(sceneSource);
		reply(QString("Done — loaded layout \"%1\": %2 sources placed%3.")
			      .arg(name)
			      .arg(done)
			      .arg(missing > 0 ? QString(", %1 no longer exist so I skipped them").arg(missing) : QString()));
	}


	/* One segment in plain words for the preview sketch:
	 * "webcam bottom right 25%" -> "webcam — bottom right, 25% of canvas wide". */
	QString describeSegment(const QString &seg)
	{
		QString lower = seg.toLower().trimmed();
		QString size = "default size";
		float pct = 0.0f;
		if (parsePercent(lower, pct))
			size = QString::number((int)pct) + "% of canvas wide";
		else if (lower.contains("fullscreen") || lower.contains("full screen"))
			size = "fullscreen";
		else if (lower.contains("half"))
			size = "half size";
		else if (lower.contains("small"))
			size = "small";
		else if (lower.contains("big") || lower.contains("large"))
			size = "large";
		QString place = "center";
		if (lower.contains("top left"))
			place = "top left";
		else if (lower.contains("top right"))
			place = "top right";
		else if (lower.contains("bottom left"))
			place = "bottom left";
		else if (lower.contains("bottom right"))
			place = "bottom right";
		else if (lower.contains("left"))
			place = "left side";
		else if (lower.contains("right"))
			place = "right side";
		else if (lower.contains("top"))
			place = "top";
		else if (lower.contains("bottom"))
			place = "bottom";
		QString name = lower;
		static const char *STRIP[] = {
			"fullscreen", "full screen", "bottom right", "bottom left",
			"top right", "top left", "center", "centre", "middle",
			"half", "small", "big", "large", "left", "right", "top",
			"bottom", " my ", " a ", " the ", "add ", "on the", "at the",
		};
		for (const char *w : STRIP)
			name.replace(w, " ");
		QRegularExpression pctRe("\\d+(\\.\\d+)?%");
		name.remove(pctRe);
		name = name.trimmed();
		if (name.isEmpty())
			name = lower;
		return QString("%1 — %2, %3").arg(name).arg(place).arg(size);
	}

	/* What a named preset puts on the canvas, as sketch lines. */
	QStringList presetSketch(const QString &preset)
	{
		QString p = preset.toLower();
		if (p == "pro")
			return {"Game — fullscreen",
				"Webcam — bottom right, 22% of canvas wide, framed",
				"Chat — left side, 18% wide",
				"Top bar — full width, 48px high",
				"Top right — kept clear for alerts",
				"Mic — on"};
		if (p == "clean")
			return {"Game — fullscreen",
				"Webcam — bottom right, 20% of canvas wide",
				"Chat — hidden",
				"Mic — on"};
		if (p == "gaming")
			return {"Game — fullscreen",
				"Webcam — bottom right, 25% of canvas wide, framed",
				"Chat — right side, 20% wide",
				"Mic — on"};
		if (p == "just chatting")
			return {"Game — hidden",
				"Webcam — left side, 60% of canvas wide",
				"Chat — right side, 30% wide",
				"Mic — on"};
		if (p == "brb")
			return {"Background — dark, fullscreen",
				"Title — \"Be Right Back\", big, center",
				"Webcam — bottom right, 20% of canvas wide",
				"Everything else — hidden",
				"Mic — on"};
		if (p == "starting soon")
			return {"Background — dark, fullscreen",
				"Title — \"Starting Soon\", big, center",
				"Webcam — bottom right, 20% of canvas wide",
				"Everything else — hidden",
				"Mic — on"};
		if (p == "ending")
			return {"Background — dark, fullscreen",
				"Title — \"Thanks for watching\", big, center",
				"Webcam — bottom right, 20% of canvas wide",
				"Everything else — hidden",
				"Mic — on"};
		return {};
	}

	/* Print the sketch and wait for his yes. Nothing is built here. */
	void showBuildPreview(const QString &title, const QStringList &lines, const QString &original)
	{
		QString msg = "Here's the plan";
		if (!title.isEmpty())
			msg += " for \"" + title + "\"";
		msg += ":\n";
		int i = 1;
		for (const QString &line : lines)
			msg += QString("%1. %2\n").arg(i++).arg(line);
		msg += "Build this? Type yes.";
		pendingBuild = true;
		pendingBuildText = original;
		reply(msg);
	}

	/* Returns true when the command was a build / preset / layout command.
	 * Big builds are previewed first: when confirmed is false, only the
	 * sketch is shown and nothing changes. When he says yes, the same
	 * command runs again with confirmed=true and the build happens. */
	bool doBuildOrPreset(const QString &text, const QString &lower, bool confirmed)
	{
		/* Save a named layout - no build, no preview needed. */
		if (lower.startsWith("save this layout") || lower.startsWith("save layout")) {
			QString name = text.mid(lower.indexOf("layout") + 6).trimmed();
			if (name.toLower().startsWith("as "))
				name = name.mid(3).trimmed();
			name.remove('"');
			if (name.isEmpty()) {
				reply("Save it under what name? Say: save this layout as late night.");
				return true;
			}
			saveLayout(name.toLower());
			return true;
		}
		if (lower.startsWith("load layout")) {
			QString rest = text.mid(lower.indexOf("layout") + 6).trimmed();
			if (rest.startsWith(':'))
				rest = rest.mid(1).trimmed();
			if (rest.isEmpty()) {
				reply("Load which layout? Say: load layout late night — or paste one like: load layout: webcam bottom right 25%; game fullscreen");
				return true;
			}
			/* Inline layout: segments split by ';'. */
			if (rest.contains(';') || rest.contains("webcam") || rest.contains("game") ||
			    rest.contains("chat") || rest.contains("image") || rest.contains("text")) {
				QStringList segs = rest.split(';');
				if (!confirmed) {
					QStringList lines;
					for (const QString &seg : segs) {
						if (seg.trimmed().isEmpty())
							continue;
						lines.append(describeSegment(seg));
					}
					showBuildPreview("", lines, text);
					return true;
				}
				obs_source_t *sceneSource = nullptr;
				obs_scene_t *scene = currentScene(&sceneSource);
				if (!scene) {
					reply("No scene is open right now.");
					return true;
				}
				bool chatNeedsLink = false;
				for (const QString &seg : segs)
					applyLayoutSegment(scene, seg, chatNeedsLink);
				obs_source_release(sceneSource);
				reply(QString("Done — built the layout (%1 pieces)%2.")
					      .arg(segs.size())
					      .arg(chatNeedsLink ? " — chat is placed but needs its link: say \"set the chat link to <your Streamlabs or StreamElements link>\"" : QString()));
				return true;
			}
			/* Named layout: preview its saved pieces first. */
			if (!confirmed) {
				QSettings s(QSettings::IniFormat, QSettings::UserScope, "OBS", "CanvasChatbox");
				QStringList entries = s.value("layout/" + rest.toLower().remove('"')).toStringList();
				if (entries.isEmpty()) {
					reply(QString("I don't have a layout called \"%1\". Say \"save this layout as %1\" first.").arg(rest));
					return true;
				}
				QStringList lines;
				for (const QString &e : entries) {
					QStringList f = e.split('|');
					if (f.size() < 8)
						continue;
					lines.append(QString("%1 — at %2, %3").arg(f.at(0)).arg(f.at(2)).arg(f.at(3)));
				}
				showBuildPreview("layout \"" + rest + "\"", lines, text);
				return true;
			}
			loadNamedLayout(rest.toLower().remove('"'));
			return true;
		}
		/* "make it look like a professional stream (that took 10 months)". */
		if (lower.contains("make it look like a professional") ||
		    lower.contains("make it look pro")) {
			if (!confirmed) {
				showBuildPreview("pro makeover", presetSketch("pro"), text);
				return true;
			}
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (!scene) {
				reply("No scene is open right now.");
				return true;
			}
			applyPreset(scene, "pro", text);
			obs_source_release(sceneSource);
			reply("Done — pro makeover: game fullscreen, webcam framed bottom right, chat on the left, clean top bar, top right kept clear for alerts, mic on.");
			return true;
		}
		/* Named presets on the current scene. */
		struct PresetName {
			const char *words;
			const char *name;
		};
		static const PresetName PRESETS[] = {
			{"just chatting", "just chatting"},
			{"starting soon", "starting soon"},
			{"gaming", "gaming"},
			{"clean", "clean"},
			{"brb", "brb"},
			{"ending", "ending"},
			{"pro", "pro"},
		};
		for (const PresetName &pn : PRESETS) {
			if (lower.contains(QString(pn.words) + " layout") ||
			    lower.contains(QString("make it ") + pn.words)) {
				if (!confirmed) {
					showBuildPreview(QString(pn.name) + " layout", presetSketch(pn.name), text);
					return true;
				}
				obs_source_t *sceneSource = nullptr;
				obs_scene_t *scene = currentScene(&sceneSource);
				if (!scene) {
					reply("No scene is open right now.");
					return true;
				}
				applyPreset(scene, pn.name, text);
				obs_source_release(sceneSource);
				reply(QString("Done — %1 layout applied.").arg(pn.name));
				return true;
			}
		}
		/* Build a whole scene from words. */
		if (lower.startsWith("build")) {
			/* "build a BRB scene" / "build me a starting soon scene" - new scene + preset. */
			for (const PresetName &pn : PRESETS) {
				if (lower.contains(pn.words) && lower.contains("scene")) {
					QString sceneName = pn.name;
					sceneName[0] = sceneName[0].toUpper();
					if (QString(pn.name) == "just chatting")
						sceneName = "Just Chatting";
					else if (QString(pn.name) == "starting soon")
						sceneName = "Starting Soon";
					else if (QString(pn.name) == "brb")
						sceneName = "BRB";
					if (!confirmed) {
						showBuildPreview(sceneName, presetSketch(pn.name), text);
						return true;
					}
					obs_source_t *exists = findSceneSource(sceneName);
					if (!exists) {
						obs_source_t *ns = obs_source_create(
							"scene", sceneName.toUtf8().constData(), nullptr, nullptr);
						if (ns) {
							obs_frontend_set_current_scene(ns);
							obs_source_release(ns);
						}
					} else {
						obs_frontend_set_current_scene(exists);
						obs_source_release(exists);
					}
					obs_source_t *sceneSource = nullptr;
					obs_scene_t *scene = currentScene(&sceneSource);
					if (scene) {
						applyPreset(scene, pn.name, text);
						obs_source_release(sceneSource);
					}
					reply(QString("Done — built your \"%1\" scene.").arg(sceneName));
					return true;
				}
			}
			/* "build me a scene with game fullscreen, webcam bottom right, chat on the left and my mic" */
			int withIdx = lower.indexOf(" with ");
			if (withIdx < 0) {
				reply("Build it with what? Say: build me a scene with game fullscreen, webcam bottom right, chat on the left and my mic.");
				return true;
			}
			QString parts = text.mid(withIdx + 6).trimmed();
			bool thisScene = lower.contains("build this scene") ||
					 lower.contains("build the scene");
			QString sceneName;
			if (!thisScene) {
				sceneName = "Built Scene";
				QString base = sceneName;
				int n = 2;
				while (findSceneSource(sceneName)) {
					sceneName = QString("%1 %2").arg(base).arg(n++);
				}
			} else {
				sceneName = currentSceneName();
			}
			/* Split on commas and " and ". */
			QStringList segs;
			for (const QString &commaPart : parts.split(',')) {
				for (const QString &andPart : commaPart.split(" and "))
					segs.append(andPart.trimmed());
			}
			if (!confirmed) {
				QStringList lines;
				for (const QString &seg : segs) {
					if (seg.isEmpty())
						continue;
					lines.append(describeSegment(seg));
				}
				showBuildPreview(sceneName, lines, text);
				return true;
			}
			if (!thisScene) {
				obs_source_t *ns = obs_source_create("scene", sceneName.toUtf8().constData(),
								     nullptr, nullptr);
				if (!ns) {
					reply("I couldn't make a new scene right now.");
					return true;
				}
				obs_frontend_set_current_scene(ns);
				obs_source_release(ns);
			}
			obs_source_t *sceneSource = nullptr;
			obs_scene_t *scene = currentScene(&sceneSource);
			if (!scene) {
				reply("No scene is open right now.");
				return true;
			}
			bool chatNeedsLink = false;
			for (const QString &seg : segs)
				applyLayoutSegment(scene, seg, chatNeedsLink);
			obs_source_release(sceneSource);
			reply(QString("Done — built \"%1\" with %2 pieces%3.")
				      .arg(sceneName)
				      .arg(segs.size())
				      .arg(chatNeedsLink ? " — chat is placed but needs its link: say \"set the chat link to <your Streamlabs or StreamElements link>\"" : QString()));
			return true;
		}
		return false;
	}
};

/* ------------------------------------------------------------------ */
/* Style Chatbox - LEFT side dock. Live style/colour editor for the    */
/* streaming app itself, in real time, as you type, no restart.       */
/* Colours ONLY - it cannot add images (that is the Canvas Chatbox's   */
/* job, on the right). Every part gets its OWN separate colour:        */
/* background, text, buttons, panels, borders, mixer, scenes,         */
/* sources, controls, transitions, titles - each changed on its own,  */
/* never one colour for everything.                                    */
/*                                                                     */
/* Examples: "make the buttons red", "text white",                    */
/* "background dark grey", "mixer green", "reset style".              */
/*                                                                     */
/* How it works: each command builds one Qt stylesheet rule for just   */
/* that part and applies it to the OBS main window live. Rules are     */
/* kept per part, so changing the buttons never touches the text.      */
/* Nothing is sent anywhere, no network, no background thread - the    */
/* only work happens when you type (400 ms after you stop typing) or   */
/* hit Send.                                                           */
/* ------------------------------------------------------------------ */

struct StylePart {
	const char *key; /* word that names the part */
	const char *selector; /* Qt stylesheet, %1 = colour */
};

const StylePart STYLE_PARTS[] = {
	{"background",
	 "QMainWindow { background-color: %1; } QDockWidget { background-color: %1; }"},
	{"button", "QPushButton { background-color: %1; }"},
	{"text",
	 "QLabel, QLineEdit, QComboBox, QPushButton, QCheckBox, QRadioButton, "
	 "QSpinBox, QPlainTextEdit, QTreeWidget, QListWidget { color: %1; }"},
	{"panel", "QDockWidget { background-color: %1; } QFrame { background-color: %1; }"},
	{"border", "QDockWidget, QFrame { border: 1px solid %1; }"},
	{"mixer",
	 "QDockWidget#mixerDock { background-color: %1; } "
	 "QDockWidget#mixerDock QSlider::groove:vertical { background: %1; }"},
	{"scene", "#scenes { background-color: %1; }"},
	{"source", "#sources { background-color: %1; }"},
	{"control", "QDockWidget#controlsDock { background-color: %1; }"},
	{"transition", "QDockWidget#transitionsDock { background-color: %1; }"},
	{"title", "QDockWidget::title { background-color: %1; }"},
	{"header", "QDockWidget::title { background-color: %1; }"},
};

bool styleColourFor(const QString &lower, QString &hex)
{
	/* Hex first: #ff0000 */
	QRegularExpression hexRe("#([0-9a-fA-F]{6})");
	QRegularExpressionMatch hm = hexRe.match(lower);
	if (hm.hasMatch()) {
		hex = "#" + hm.captured(1).toUpper();
		return true;
	}
	/* Two-word shades first so "dark grey" beats "grey". */
	struct Named {
		const char *name;
		const char *hex;
	};
	static const Named NAMES[] = {
		{"dark grey", "#333333"}, {"dark gray", "#333333"},
		{"light grey", "#CCCCCC"}, {"light gray", "#CCCCCC"},
		{"dark red", "#8B0000"}, {"dark green", "#006400"},
		{"dark blue", "#00008B"}, {"light blue", "#ADD8E6"},
		{"light green", "#90EE90"}, {"black", "#000000"},
		{"white", "#FFFFFF"}, {"red", "#FF0000"},
		{"green", "#00FF00"}, {"blue", "#0000FF"},
		{"yellow", "#FFFF00"}, {"purple", "#800080"},
		{"pink", "#FFC0CB"}, {"orange", "#FFA500"},
		{"grey", "#808080"}, {"gray", "#808080"},
		{"cyan", "#00FFFF"}, {"magenta", "#FF00FF"},
		{"brown", "#A52A2A"}, {"gold", "#FFD700"},
		{"silver", "#C0C0C0"}, {"teal", "#008080"},
		{"navy", "#000080"}, {"lime", "#00FF00"},
		{"maroon", "#800000"}, {"olive", "#808000"},
		{"aqua", "#00FFFF"}, {"coral", "#FF7F50"},
		{"salmon", "#FA8072"}, {"beige", "#F5F5DC"},
	};
	for (const Named &n : NAMES) {
		if (lower.contains(n.name)) {
			hex = n.hex;
			return true;
		}
	}
	return false;
}

const StylePart *stylePartFor(const QString &lower)
{
	/* "preview"/"canvas" is not an app part - handled by the caller. */
	for (const StylePart &p : STYLE_PARTS) {
		if (lower.contains(p.key))
			return &p;
	}
	return nullptr;
}

class StyleChatbox : public QWidget {
	/* No Q_OBJECT on purpose: connects use lambdas, so no moc step is needed. */
	QPlainTextEdit *log = nullptr;
	QLineEdit *input = nullptr;
	QTimer *liveTimer = nullptr;
	QMap<QString, QString> rules; /* part key -> stylesheet rule */
	QString lastLive; /* last (part + colour) applied live, to avoid log spam */

public:
	StyleChatbox(QWidget *parent = nullptr) : QWidget(parent)
	{
		QVBoxLayout *layout = new QVBoxLayout(this);
		layout->setContentsMargins(6, 6, 6, 6);

		QLabel *title = new QLabel("Style Chatbox — colours for the app, live as you type", this);
		title->setWordWrap(true);
		layout->addWidget(title);

		log = new QPlainTextEdit(this);
		log->setReadOnly(true);
		log->setMaximumBlockCount(200);
		log->setPlaceholderText("Try: make the buttons red");
		layout->addWidget(log, 1);

		QLabel *hint = new QLabel(
			"Colours only, one part at a time — no images here. "
			"Examples: make the buttons red · text white · background dark grey · "
			"mixer green · scenes blue · reset style",
			this);
		hint->setWordWrap(true);
		layout->addWidget(hint);

		QHBoxLayout *row = new QHBoxLayout();
		input = new QLineEdit(this);
		input->setPlaceholderText("Type a colour change… e.g. make the buttons red");
		row->addWidget(input, 1);
		QPushButton *send = new QPushButton("Send", this);
		row->addWidget(send);
		layout->addLayout(row);

		liveTimer = new QTimer(this);
		liveTimer->setSingleShot(true);
		liveTimer->setInterval(400);
		connect(input, &QLineEdit::textChanged, this, [this]() { liveTimer->start(400); });
		connect(liveTimer, &QTimer::timeout, this, [this]() { tryApplyLive(); });
		connect(send, &QPushButton::clicked, this, [this]() { onSend(); });
		connect(input, &QLineEdit::returnPressed, this, [this]() { onSend(); });

		reply("Hi — I change the app's colours, live, one part at a time. "
		      "Try \"make the buttons red\" or \"text white\". "
		      "Type \"help\" for every part, or \"reset style\" to go back to normal. "
		      "I can't add images — that's the Canvas Chatbox on the right.");
	}

	void reply(const QString &text)
	{
		log->appendPlainText(text);
	}

private:
	void applyRules()
	{
		void *mw = obs_frontend_get_main_window();
		if (!mw)
			return;
		QMainWindow *main = (QMainWindow *)mw;
		QString sheet;
		for (auto it = rules.begin(); it != rules.end(); ++it)
			sheet += it.value() + "\n";
		main->setStyleSheet(sheet);
	}

	/* Parse "part + colour" out of a line. Returns false if it is not a
	 * colour command (help/reset/preview are handled by the caller). */
	bool parse(const QString &lower, const StylePart **partOut, QString &hexOut)
	{
		const StylePart *part = stylePartFor(lower);
		if (!part)
			return false;
		QString hex;
		if (!styleColourFor(lower, hex))
			return false;
		*partOut = part;
		hexOut = hex;
		return true;
	}

	void tryApplyLive()
	{
		QString text = input->text().trimmed();
		if (text.isEmpty())
			return;
		QString lower = text.toLower();
		if (lower.contains("reset") || lower.contains("help") ||
		    lower.contains("preview") || lower.contains("canvas"))
			return;
		const StylePart *part = nullptr;
		QString hex;
		if (!parse(lower, &part, hex))
			return;
		QString key = QString("%1=%2").arg(part->key, hex);
		if (key == lastLive)
			return;
		lastLive = key;
		rules[part->key] = QString(part->selector).arg(hex);
		applyRules();
		log->appendPlainText(QString("Live: %1 → %2").arg(part->key, hex));
	}

	void onSend()
	{
		liveTimer->stop();
		QString text = input->text().trimmed();
		if (text.isEmpty())
			return;
		input->clear();
		lastLive.clear();
		log->appendPlainText(QString("> %1").arg(text));
		QString lower = text.toLower();

		if (lower.contains("help") || lower.contains("what can you do")) {
			reply("One part at a time, colours only:\n"
			      "- background, text, buttons, panels, borders\n"
			      "- mixer, scenes, sources, controls, transitions, titles\n"
			      "Say it like: make the buttons red · text white · background dark grey · "
			      "mixer green · scenes blue · borders yellow.\n"
			      "Colours: black, white, red, green, blue, yellow, purple, pink, orange, "
			      "grey, dark grey, light grey, dark/light red/green/blue, cyan, gold, "
			      "or a hex like #FF0000.\n"
			      "\"reset style\" puts everything back to normal.\n"
			      "The canvas video itself can't be recoloured here — for the stream "
			      "background use the Canvas Chatbox on the right.");
			return;
		}
		if (lower.contains("reset")) {
			rules.clear();
			applyRules();
			reply("Done — all colours reset to normal.");
			return;
		}
		if (lower.contains("preview") || lower.contains("canvas")) {
			reply("The preview shows the canvas video, so I can't recolour it here. "
			      "For the stream background, use the Canvas Chatbox on the right — "
			      "say \"set background to black\" there.");
			return;
		}
		if (lower.contains("everything") || lower.contains(" all ") ||
		    lower.endsWith(" all")) {
			reply("I change one part at a time, never everything at once — "
			      "which part? background, text, buttons, panels, borders, mixer, "
			      "scenes, sources, controls, transitions or titles?");
			return;
		}
		const StylePart *part = nullptr;
		QString hex;
		if (!parse(lower, &part, hex)) {
			reply("I need a part and a colour — try: make the buttons red. "
			      "Parts: background, text, buttons, panels, borders, mixer, scenes, "
			      "sources, controls, transitions, titles. Type \"help\" for colours.");
			return;
		}
		rules[part->key] = QString(part->selector).arg(hex);
		applyRules();
		reply(QString("Done — %1 is now %2.").arg(part->key, hex));
	}
};

} // namespace

static QWidget *chatboxWidget = nullptr;
static QWidget *styleWidget = nullptr;

/* OBS puts plugin docks on the right, floating and hidden, by default.
 * Pin a dock to a side instead: un-float it, move it to the area, show it.
 * First run only - after that OBS remembers where the user put the dock. */
static void placeDock(const char *id, Qt::DockWidgetArea area)
{
	void *mw = obs_frontend_get_main_window();
	if (!mw)
		return;
	QMainWindow *main = (QMainWindow *)mw;
	QDockWidget *dock = main->findChild<QDockWidget *>(QString::fromUtf8(id));
	if (!dock)
		return;
	dock->setFloating(false);
	main->addDockWidget(area, dock);
	dock->setVisible(true);
}

bool obs_module_load(void)
{
	/* Canvas Chatbox: docked BESIDE the canvas on the RIGHT, in the OBS
	 * dock area - never on top of the canvas and never inside the scene. */
	chatboxWidget = new CanvasChatbox();
	if (!obs_frontend_add_dock_by_id("canvas-chatbox", "Canvas Chatbox",
					 (void *)chatboxWidget)) {
		blog(LOG_WARNING, "Canvas Chatbox: could not add the dock beside the canvas");
		delete chatboxWidget;
		chatboxWidget = nullptr;
		return false;
	}
	placeDock("canvas-chatbox", Qt::RightDockWidgetArea);

	/* Style Chatbox: docked on the LEFT side, live app colours only. */
	styleWidget = new StyleChatbox();
	if (!obs_frontend_add_dock_by_id("style-chatbox", "Style Chatbox",
					 (void *)styleWidget)) {
		blog(LOG_WARNING, "Style Chatbox: could not add the dock on the left");
		delete styleWidget;
		styleWidget = nullptr;
	} else {
		placeDock("style-chatbox", Qt::LeftDockWidgetArea);
	}
	blog(LOG_INFO, "Canvas Chatbox loaded (right of canvas) + Style Chatbox loaded (left side)");
	return true;
}

void obs_module_unload(void)
{
	/* The docks own the widgets once they are added; nothing to free here. */
	chatboxWidget = nullptr;
	styleWidget = nullptr;
}
