#pragma once

#include "ui/rp_widget.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtGui/QPainterPath>
#include <QtGui/QPixmap>

#include <memory>
#include <random>
#include <vector>

class History;

namespace Ui {
class VerticalLayout;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Extera {

class CatsOnComposer final : public Ui::RpWidget {
public:
	CatsOnComposer(not_null<QWidget*> parent, QWidget *field);
	~CatsOnComposer() override;

	[[nodiscard]] static bool Enabled();
	[[nodiscard]] static bool ShouldShowFor(History *history);

	void syncWithField(QWidget *field);
	void reloadConfig();

	static void BuildSettingsContent(
		Window::SessionController *controller,
		not_null<Ui::VerticalLayout*> content);
	static void ShowSettingsBox(
		not_null<Window::SessionController*> controller);

protected:
	void showEvent(QShowEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	void paintOverlay();
	struct Cat {
		float baseH = 28.f;
		float h = 28.f;
		float speedMul = 1.f;
		float speed = 60.f;
		int skinIndex = 0; // 0=fat, 1=round, 2=sit
		float x = 0.f;
		float phase = 0.f;
		float air = -1.f;
		float airDur = 0.6f;
		float airH = 20.f;
		float rest = 0.f;
		float tx = 0.f;
		float lean = 0.f;
		float sx = 1.f;
		float sy = 1.f;
		float lifted = 0.f;
		float sceneRot = 0.f;
		int dir = 1;
		bool spin = false;
		bool busy = false;
		bool still = false;
		bool held = false;
		bool flying = false;
		float fy = 0.f;
		float vx = 0.f;
		float vy = 0.f;
		float angle = 0.f;
		float turn = 0.f;
		float blush = 0.f;
		float laugh = 0.f;
		float full = 0.f;
		QString say;
		float sayLeft = 0.f;

		[[nodiscard]] bool free() const { return held || flying; }
	};

	struct Part {
		float x = 0.f;
		float y = 0.f;
		float vx = 0.f;
		float vy = 0.f;
		float life = 0.f;
		float maxLife = 1.f;
		float size = 3.f;
		QColor color;
		bool heart = false;
	};

	struct Treat {
		float x = 0.f;
		float y = 0.f;
		float vy = 0.f;
		float turn = 0.f;
		int targetIndex = -1;
	};

	enum class SceneKind {
		None,
		Duo,
		Salute,
		Leap,
		Parade,
	};

	struct SceneState {
		SceneKind kind = SceneKind::None;
		int phase = 0;
		float t = 0.f;
		float hold = 0.f;
		float total = 0.f;
		float nextHeart = 0.5f;
		float peak = 0.f;
		bool kiss = false;
		bool fired = false;
		std::vector<int> indices;
	};

	void onTick();
	void rebuildCats();
	[[nodiscard]] QPixmap pixmapFor(int skinIndex, float heightPx, qreal dpr);

	[[nodiscard]] float baseY() const;
	[[nodiscard]] float groundY(float x) const;
	[[nodiscard]] float slope(float x) const;
	[[nodiscard]] float lift(const Cat &cat) const;
	[[nodiscard]] float centreY(const Cat &cat) const;
	[[nodiscard]] float catAspect(int skinIndex) const;
	[[nodiscard]] int hit(QPointF pos) const;

	void grab(int idx, QPointF pos);
	void moveGrab(QPointF pos);
	void letGo();
	void dropGrab();
	void feed(int idx);
	void strokeStep(float dt);
	void say(Cat &cat, const QString &text, float seconds);

	void jump(Cat &cat, bool bigOne);
	void live(Cat &cat, float dt);
	void fly(Cat &cat, float dt);
	void updateTreats(float dt);
	void updateParts(float dt);
	void startScene();
	bool updateScene(float dt);
	bool walkToTarget(Cat &cat, float dt);
	void releaseCat(Cat &cat);
	void releaseAll();

	void heartAt(float x, float y, bool big);
	void burstAt(float x, float y, const QColor &color);
	void dustAt(float x, float y);

	void drawCat(QPainter &p, const Cat &cat, QRect &dirty);
	void drawTreat(QPainter &p, const Treat &treat, QRect &dirty);
	void drawPart(QPainter &p, const Part &part, QRect &dirty);
	void drawWords(QPainter &p, const Cat &cat, QRect &dirty);

	QPointer<QWidget> _field;
	QTimer _timer;
	QElapsedTimer _elapsed;
	qint64 _lastNs = 0;
	float _clock = 0.f;
	float _nextScene = 8.f;
	float _amp = 3.5f;
	float _wave = 120.f;
	float _groundBase = 0.f;

	std::mt19937 _rng;
	std::vector<Cat> _cats;
	std::vector<Part> _parts;
	std::vector<Treat> _treats;
	SceneState _scene;

	QPainterPath _heartPath;
	QPainterPath _fishPath;
	QRect _lastDirty;

	int _grabbed = -1;
	bool _dragging = false;
	bool _stroking = false;
	QPointF _downPos;
	QPointF _lastPos;
	float _velX = 0.f;
	float _velY = 0.f;
	float _nextHeart = 0.f;
	qint64 _downMs = 0;
	qint64 _lastMoveMs = 0;
	int _lastTapped = -1;
	qint64 _lastTapMs = 0;
	int _taps = 0;

	int _skinMode = 3;
	int _count = 3;
	float _sizeMul = 1.f;
	float _speedMul = 1.f;
	float _jumpHeightMul = 1.f;
	float _jumpChanceMul = 1.f;
	float _waveAmpMul = 1.f;
	float _opacity = 1.f;
	int _direction = 0;
	bool _scenesEnabled = true;
	bool _interactionsEnabled = true;
};

void ShowCatNotification(const QString &sender, const QString &message);

namespace Cats {

void TrimMemory();

} // namespace Cats

} // namespace Extera
