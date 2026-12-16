#include "extera/maw_quick_chats_bar.h"

#include "base/timer.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_row.h"
#include "extera/extera_config.h"
#include "extera/extera_plugins.h"
#include "extera/maw_glass.h"
#include "extera/maw_motion.h"
#include <unordered_map>
#include "history/history.h"
#include "lang/lang_keys.h"
#include "history/view/history_view_chat_section.h"
#include "main/main_session.h"
#include "window/window_adaptive.h"
#include "window/window_columns.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/userpic_view.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/vertical_layout.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtGui/QContextMenuEvent>
#include <QtGui/QFontMetrics>
#include <QtGui/QMouseEvent>
#include <QtGui/QWheelEvent>

#include <algorithm>

namespace Maw::QuickChatsBar {
namespace {

constexpr auto kKeyEnabled = "maw_quick_bar_enabled";
constexpr auto kKeyShowNames = "maw_quick_bar_show_names";
constexpr auto kKeyPeers = "maw_quick_bar_peers";

struct QuickBarHoverState {
	std::vector<Ui::Animations::Simple> anims;
	std::vector<bool> lastHover;
};

[[nodiscard]] std::unordered_map<const Widget*, QuickBarHoverState*> &QuickBarHoverMap() {
	static auto result = std::unordered_map<const Widget*, QuickBarHoverState*>();
	return result;
}

[[nodiscard]] QuickBarHoverState *EnsureQuickBarHover(Widget *w) {
	auto &map = QuickBarHoverMap();
	if (const auto it = map.find(w); it != map.end()) {
		return it->second;
	}
	const auto s = w->lifetime().make_state<QuickBarHoverState>();
	map.emplace(w, s);
	w->lifetime().add([raw = w] {
		QuickBarHoverMap().erase(raw);
	});
	return s;
}

[[nodiscard]] QString DisplayPeerName(not_null<PeerData*> peer) {
	if (!Extera::Plugins::HasUiHook(u"dialog_name"_q)) {
		return peer->name();
	}
	static auto cacheGen = 0;
	static auto cache = std::unordered_map<uint64, std::pair<int, QString>>();
	const auto gen = Extera::Plugins::UiHookGeneration();
	if (cacheGen != gen) {
		cacheGen = gen;
		cache.clear();
	}
	const auto key = peer->id.value;
	const auto ver = peer->nameVersion();
	if (const auto it = cache.find(key); it != cache.end() && it->second.first == ver) {
		return it->second.second;
	}
	auto name = peer->name();
	if (const auto replaced = Extera::Plugins::UiHookText(
			u"dialog_name"_q,
			nullptr,
			peer,
			name)) {
		name = *replaced;
	}
	cache[key] = { ver, name };
	return name;
}

void SavePeerIds(const std::vector<PeerId> &ids) {
	QStringList parts;
	parts.reserve(int(ids.size()));
	for (const auto id : ids) {
		if (id.value) {
			parts.push_back(QString::number(id.value));
		}
	}
	Extera::Config::Instance().setString(
		QString::fromLatin1(kKeyPeers),
		parts.join(','));
}

} // namespace

bool Enabled() {
	return Extera::Bool(QString::fromLatin1(kKeyEnabled));
}

bool ShowNames() {
	return Extera::Bool(QString::fromLatin1(kKeyShowNames));
}

std::vector<PeerId> PeerIds() {
	std::vector<PeerId> result;
	const auto raw = Extera::String(QString::fromLatin1(kKeyPeers));
	const auto parts = raw.split(',', Qt::SkipEmptyParts);
	result.reserve(parts.size());
	for (const auto &part : parts) {
		bool ok = false;
		const auto val = part.trimmed().toULongLong(&ok);
		if (ok && val != 0) {
			const auto id = PeerId(val);
			if (std::find(result.begin(), result.end(), id) == result.end()) {
				result.push_back(id);
			}
		}
	}
	return result;
}

bool Contains(PeerId peerId) {
	const auto ids = PeerIds();
	return std::find(ids.begin(), ids.end(), peerId) != ids.end();
}

void AddPeer(PeerId peerId) {
	if (!peerId.value) {
		return;
	}
	auto ids = PeerIds();
	if (std::find(ids.begin(), ids.end(), peerId) == ids.end()) {
		ids.push_back(peerId);
		SavePeerIds(ids);
	}
	if (!Enabled()) {
		Extera::Config::Instance().setBool(QString::fromLatin1(kKeyEnabled), true);
	}
}

void RemovePeer(PeerId peerId) {
	auto ids = PeerIds();
	const auto it = std::remove(ids.begin(), ids.end(), peerId);
	if (it != ids.end()) {
		ids.erase(it, ids.end());
		SavePeerIds(ids);
	}
}

void TogglePeer(PeerId peerId) {
	if (Contains(peerId)) {
		RemovePeer(peerId);
	} else {
		AddPeer(peerId);
	}
}

void MovePeer(PeerId peerId, int delta) {
	auto ids = PeerIds();
	const auto it = std::find(ids.begin(), ids.end(), peerId);
	if (it == ids.end()) {
		return;
	}
	const auto idx = int(it - ids.begin());
	const auto target = std::clamp(idx + delta, 0, int(ids.size()) - 1);
	if (target != idx) {
		std::swap(ids[idx], ids[target]);
		SavePeerIds(ids);
	}
}

Widget::Widget(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: RpWidget(parent)
, _controller(controller) {
	setMouseTracking(true);
	setVisible(Enabled());

	_slideAnim.init([=] {
		auto moving = false;
		for (auto i = 0; i < int(_entries.size()); ++i) {
			if (_dragging && i == _pressIndex) {
				continue;
			}
			auto &entry = _entries[i];
			const auto target = float64(entry.rect.x());
			if (!entry.hasCurrentX) {
				entry.currentX = target;
				entry.hasCurrentX = true;
			}
			const auto diff = target - entry.currentX;
			if (std::abs(diff) > 0.4) {
				entry.currentX += diff * 0.28;
				moving = true;
			} else {
				entry.currentX = target;
			}
		}
		update();
		if (!moving) {
			_slideAnim.stop();
		}
	});

	rebuildEntries();

	_controller->activeChatValue(
	) | rpl::on_next([=](Dialogs::Key key) {
		_activePeerId = key.peer() ? key.peer()->id : PeerId();
		update();
	}, lifetime());

	_controller->session().data().unreadBadgeChanges(
	) | rpl::on_next([=] {
		if (_entries.size() < PeerIds().size()) {
			rebuildEntries();
		}
		if (!isHidden()) {
			update();
		}
	}, lifetime());

	// Retry resolving saved peer IDs while initial dialogs load from server.
	const auto retryCount = lifetime().make_state<int>(0);
	const auto retryTimer = lifetime().make_state<base::Timer>();
	retryTimer->setCallback([=] {
		const auto expected = PeerIds().size();
		if (_entries.size() >= expected || ++(*retryCount) > 40) {
			retryTimer->cancel();
			return;
		}
		const auto prev = _entries.size();
		rebuildEntries();
		if (_entries.size() != prev) {
			update();
		}
		if (_entries.size() >= expected) {
			retryTimer->cancel();
		}
	});
	if (_entries.size() < PeerIds().size()) {
		retryTimer->callEach(400);
	}

	Extera::Config::Instance().changes(
	) | rpl::on_next([=](const QString &key) {
		if (key == QLatin1String(kKeyEnabled)
			|| key == QLatin1String(kKeyShowNames)
			|| key == QLatin1String(kKeyPeers)) {
			setVisible(Enabled());
			rebuildEntries();
			*retryCount = 0;
			if (_entries.size() < PeerIds().size()) {
				retryTimer->callEach(400);
			}
			_layoutChanged.fire({});
			update();
		}
	}, lifetime());
}

Widget::~Widget() = default;

int Widget::desiredHeight() const {
	return ShowNames() ? 52 : 48;
}

rpl::producer<> Widget::layoutChanged() const {
	return _layoutChanged.events();
}

void Widget::rebuildEntries() {
	auto oldViews = base::flat_map<PeerId, Ui::PeerUserpicView>();
	for (auto &e : _entries) {
		oldViews.emplace(e.peerId, std::move(e.userpic));
	}
	_entries.clear();
	const auto ids = PeerIds();
	auto &owner = _controller->session().data();
	for (const auto id : ids) {
		if (const auto peer = owner.peerLoaded(id)) {
			Entry entry;
			entry.peerId = id;
			entry.peer = peer;
			if (const auto it = oldViews.find(id); it != oldViews.end()) {
				entry.userpic = std::move(it->second);
			}
			_entries.push_back(std::move(entry));
		}
	}
	layoutEntries();
}

QRect Widget::addButtonRect() const {
	const auto sz = 34;
	return QRect(width() - sz - 10, (height() - sz) / 2, sz, sz);
}

void Widget::layoutEntries() {
	const auto showNames = ShowNames();
	const auto pillH = showNames ? 38 : 36;
	const auto top = (height() - pillH) / 2;
	const auto padX = 10;
	const auto gap = 6;
	const auto avatarSz = showNames ? 28 : 30;
	const auto fm = QFontMetrics(st::semiboldFont);

	auto x = padX;
	for (auto &entry : _entries) {
		auto w = avatarSz + 10;
		if (showNames && entry.peer) {
			const auto nameW = std::min(115, fm.horizontalAdvance(DisplayPeerName(entry.peer)));
			w = 6 + avatarSz + 8 + nameW + 12;
		}
		entry.rect = QRect(x, top, w, pillH);
		if (!entry.hasCurrentX) {
			entry.currentX = x;
			entry.hasCurrentX = true;
		}
		x += w + gap;
	}
	_contentWidth = x + padX;
	clampScroll();
}

void Widget::clampScroll() {
	const auto avail = std::max(0, width() - 54);
	const auto maxScroll = std::max(0, _contentWidth - avail);
	_scrollX = std::clamp(_scrollX, 0, maxScroll);
}

int Widget::hitTest(QPoint pos) const {
	if (addButtonRect().contains(pos)) {
		return -1;
	}
	const auto adjusted = QPoint(pos.x() + _scrollX, pos.y());
	for (auto i = 0; i < int(_entries.size()); ++i) {
		if (_entries[i].rect.contains(adjusted)) {
			return i;
		}
	}
	return -1;
}

void Widget::paintEvent(QPaintEvent *e) {
	layoutEntries();

	QPainter p(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto full = rect();
	const auto dark = Window::Theme::IsNightMode();
	const auto accent = Maw::Glass::AccentColor();

	// Bar background.
	if (Maw::Glass::Enabled() || Maw::Glass::Md3ExpressiveMode()) {
		Maw::Glass::PaintGlassPanel(p, this, QRectF(full), 0., -1., QColor(), false);
	} else {
		p.fillRect(full, st::dialogsBg);
	}

	// Subtle top separator (only in non-MD3E modes).
	if (!Maw::Glass::Md3ExpressiveMode()) {
		p.fillRect(0, 0, width(), 1, st::shadowFg);
	}

	const auto addR = addButtonRect();
	const auto listClip = QRect(0, 0, addR.left() - 6, height());

	if (_entries.empty()) {
		// Empty hint pill.
		const auto hint = tr::lng_exd_quick_empty_hint(tr::now);
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(listClip, Qt::AlignCenter, hint);
	} else {
		p.save();
		p.setClipRect(listClip);
		p.translate(-_scrollX, 0);

		const auto showNames = ShowNames();
		const auto avatarSz = showNames ? 28 : 30;
		const auto fm = QFontMetrics(st::semiboldFont);
		auto &owner = _controller->session().data();

		const auto hoverState = EnsureQuickBarHover(this);
		if (hoverState->anims.size() != _entries.size()) {
			hoverState->anims.resize(_entries.size());
			hoverState->lastHover.assign(_entries.size(), false);
		}
		const auto drawEntry = [&](int i, bool isDragged) {
			auto &entry = _entries[i];
			if (!entry.peer) {
				return;
			}
			const auto drawX = isDragged
				? (entry.rect.x() + _dragOffsetX)
				: int(std::round(entry.hasCurrentX ? entry.currentX : entry.rect.x()));
			const auto r = QRect(drawX, entry.rect.y(), entry.rect.width(), entry.rect.height());
			if (r.right() - _scrollX < 0 || r.left() - _scrollX > listClip.right()) {
				return;
			}

			const auto active = (entry.peerId == _activePeerId);
			const auto hovered = (i == _hovered) || isDragged;
			if (i < int(hoverState->lastHover.size()) && hoverState->lastHover[i] != hovered) {
				const auto from = hoverState->anims[i].value(hoverState->lastHover[i] ? 1. : 0.);
				hoverState->lastHover[i] = hovered;
				hoverState->anims[i].start(
					[this] { update(); },
					from,
					hovered ? 1. : 0.,
					Maw::Motion::Duration(190),
					Maw::Motion::EffectsIn());
			}
			const auto hoverT = (i < int(hoverState->anims.size()))
				? Maw::Motion::Clamp01(hoverState->anims[i].value(hovered ? 1. : 0.))
				: (hovered ? 1. : 0.);
			const auto liftY = hoverT * style::ConvertScaleExact(-1.8);
			const auto pillScale = 1. + 0.035 * hoverT;
			p.save();
			if (hoverT > 0.01) {
				const auto c = QRectF(r).center();
				p.translate(c.x(), c.y() + liftY);
				p.scale(pillScale, pillScale);
				p.translate(-c);
			}

			// Pill background.
			const auto radius = r.height() / 2.;
			if (active || isDragged) {
				auto bg = accent;
				bg.setAlphaF(isDragged ? (dark ? 0.36 : 0.28) : (dark ? (0.28 + 0.08 * hoverT) : (0.20 + 0.06 * hoverT)));
				p.setPen(Qt::NoPen);
				p.setBrush(bg);
				p.drawRoundedRect(QRectF(r), radius, radius);
			} else if (hoverT > 0.01) {
				auto bg = dark
					? QColor(255, 255, 255, int(std::round(26 * hoverT)))
					: QColor(0, 0, 0, int(std::round(16 * hoverT)));
				p.setPen(Qt::NoPen);
				p.setBrush(bg);
				p.drawRoundedRect(QRectF(r), radius, radius);
			}

			// Avatar.
			const auto avX = showNames
				? (r.left() + 6)
				: (r.left() + (r.width() - avatarSz) / 2);
			const auto avY = r.top() + (r.height() - avatarSz) / 2;
			entry.peer->paintUserpic(p, entry.userpic, avX, avY, avatarSz);

			// Unread badge.
			if (const auto history = owner.historyLoaded(entry.peerId)) {
				const auto unread = history->unreadCount();
				if (unread > 0) {
					const auto badgeText = (unread > 99)
						? u"99+"_q
						: QString::number(unread);
					const auto bFont = st::dialogsUnreadFont;
					const auto bFm = QFontMetrics(bFont);
					const auto bH = 15;
					const auto bW = std::max(bH, bFm.horizontalAdvance(badgeText) + 7);
					const auto bRect = QRect(
						avX + avatarSz - bW + 4,
						avY - 3,
						bW,
						bH);
					p.setPen(Qt::NoPen);
					p.setBrush(history->muted() ? st::dialogsUnreadBgMuted->c : accent);
					p.drawRoundedRect(QRectF(bRect), bH / 2., bH / 2.);
					p.setPen(Qt::white);
					p.setFont(bFont);
					p.drawText(bRect, Qt::AlignCenter, badgeText);
				}
			}

			// Chat title.
			if (showNames) {
				const auto textLeft = avX + avatarSz + 7;
				const auto textW = r.right() - textLeft - 9;
				if (textW > 10) {
					const auto name = fm.elidedText(
						DisplayPeerName(entry.peer),
						Qt::ElideRight,
						textW);
					p.setFont(st::semiboldFont);
					p.setPen((active || isDragged)
						? accent
						: Maw::Motion::LerpColor(st::windowFg->c, accent, hoverT * 0.35));
					p.drawText(
						QRect(textLeft, r.top(), textW, r.height()),
						Qt::AlignVCenter | Qt::AlignLeft,
						name);
				}
			}
			p.restore();
		};

		for (auto i = 0; i < int(_entries.size()); ++i) {
			if (_dragging && i == _pressIndex) {
				continue;
			}
			drawEntry(i, false);
		}
		if (_dragging && _pressIndex >= 0 && _pressIndex < int(_entries.size())) {
			drawEntry(_pressIndex, true);
		}
		p.restore();
	}

	// "+" Add button on the right.
	auto addBg = _hoveredAdd
		? accent
		: (dark ? QColor(255, 255, 255, 20) : QColor(0, 0, 0, 14));
	if (_hoveredAdd) {
		addBg.setAlphaF(0.26);
	}
	p.setPen(Qt::NoPen);
	p.setBrush(addBg);
	p.drawRoundedRect(QRectF(addR), addR.height() / 2., addR.height() / 2.);

	p.setPen(QPen(_hoveredAdd ? accent : st::windowFg->c, 2.0, Qt::SolidLine, Qt::RoundCap));
	const auto cx = addR.center().x();
	const auto cy = addR.center().y();
	p.drawLine(QPointF(cx - 5.5, cy), QPointF(cx + 5.5, cy));
	p.drawLine(QPointF(cx, cy - 5.5), QPointF(cx, cy + 5.5));
}

void Widget::mouseMoveEvent(QMouseEvent *e) {
	const auto pos = e->pos();
	if ((e->buttons() & Qt::LeftButton)
		&& _pressIndex >= 0
		&& _pressIndex < int(_entries.size())) {
		if (!_dragging && (pos - _pressPos).manhattanLength() >= 6) {
			_dragging = true;
			setCursor(style::cur_sizehor);
		}
		if (_dragging) {
			_dragOffsetX = pos.x() - _pressPos.x();
			const auto dragCenterX = _entries[_pressIndex].rect.x()
				+ _dragOffsetX
				+ _entries[_pressIndex].rect.width() / 2;
			if (_pressIndex > 0) {
				const auto &prev = _entries[_pressIndex - 1];
				if (dragCenterX < prev.rect.center().x()) {
					const auto oldX = _entries[_pressIndex].rect.x();
					const auto peerId = _entries[_pressIndex].peerId;
					std::swap(_entries[_pressIndex], _entries[_pressIndex - 1]);
					--_pressIndex;
					layoutEntries();
					const auto newX = _entries[_pressIndex].rect.x();
					_pressPos.rx() += (newX - oldX);
					_dragOffsetX = pos.x() - _pressPos.x();
					MovePeer(peerId, -1);
					_slideAnim.start();
				}
			}
			if (_pressIndex + 1 < int(_entries.size())) {
				const auto &next = _entries[_pressIndex + 1];
				if (dragCenterX > next.rect.center().x()) {
					const auto oldX = _entries[_pressIndex].rect.x();
					const auto peerId = _entries[_pressIndex].peerId;
					std::swap(_entries[_pressIndex], _entries[_pressIndex + 1]);
					++_pressIndex;
					layoutEntries();
					const auto newX = _entries[_pressIndex].rect.x();
					_pressPos.rx() += (newX - oldX);
					_dragOffsetX = pos.x() - _pressPos.x();
					MovePeer(peerId, 1);
					_slideAnim.start();
				}
			}
			update();
			return;
		}
	}
	const auto addHit = addButtonRect().contains(pos);
	const auto idx = hitTest(pos);
	const auto emptyHit = _entries.empty() && !addHit;
	if (addHit != _hoveredAdd || idx != _hovered) {
		_hoveredAdd = addHit;
		_hovered = idx;
		setCursor((addHit || idx >= 0 || emptyHit)
			? style::cur_pointer
			: style::cur_default);
		update();
	}
}

void Widget::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pos = e->pos();
	_pressPos = pos;
	_dragOffsetX = 0;
	_dragging = false;
	if (addButtonRect().contains(pos) || _entries.empty()) {
		_pressIndex = -1;
		ShowAddChatBox(_controller);
		return;
	}
	_pressIndex = hitTest(pos);
}

void Widget::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto wasDragging = _dragging;
	const auto pressIdx = _pressIndex;
	const auto releaseOffset = _dragOffsetX;
	_dragging = false;
	_dragOffsetX = 0;
	_pressIndex = -1;
	if (wasDragging) {
		if (pressIdx >= 0 && pressIdx < int(_entries.size())) {
			_entries[pressIdx].currentX = _entries[pressIdx].rect.x() + releaseOffset;
			_entries[pressIdx].hasCurrentX = true;
			_slideAnim.start();
		}
		setCursor(style::cur_pointer);
		update();
		return;
	}
	const auto idx = hitTest(e->pos());
	if (pressIdx >= 0
		&& pressIdx == idx
		&& idx < int(_entries.size())) {
		_controller->showPeerHistory(_entries[idx].peerId);
	}
}

void Widget::leaveEventHook(QEvent *e) {
	if (_hovered != -1 || _hoveredAdd) {
		_hovered = -1;
		_hoveredAdd = false;
		setCursor(style::cur_default);
		update();
	}
	RpWidget::leaveEventHook(e);
}

void Widget::wheelEvent(QWheelEvent *e) {
	const auto delta = (e->angleDelta().x() != 0)
		? e->angleDelta().x()
		: e->angleDelta().y();
	if (delta != 0) {
		_scrollX -= delta / 2;
		clampScroll();
		update();
		e->accept();
		return;
	}
	RpWidget::wheelEvent(e);
}

void Widget::contextMenuEvent(QContextMenuEvent *e) {
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto idx = hitTest(e->pos());
	if (idx >= 0 && idx < int(_entries.size())) {
		const auto peerId = _entries[idx].peerId;
		_menu->addAction(tr::lng_exd_quick_chat_open(tr::now), [=] {
			_controller->showPeerHistory(peerId);
		}, &st::menuIconPin);
		_menu->addAction(tr::lng_exd_split_screen(tr::now), [=] {
			if (const auto peer = _controller->session().data().peerLoaded(peerId)) {
				const auto history = _controller->session().data().history(peer);
				_controller->columns().setThirdSectionInfoEnabled(true);
				if (!_controller->adaptive().isThreeColumn()) {
					_controller->resizeForThirdSection();
				}
				_controller->updateColumnLayout();
				if (!_controller->adaptive().isThreeColumn()) {
					_controller->showToast(tr::lng_exd_split_screen_wide(tr::now));
					return;
				}
				auto memento = std::make_shared<HistoryView::ChatMemento>(
					HistoryView::ChatViewId{ .history = history });
				memento->setAllowThirdColumn(true);
				auto params = Window::SectionShow(
					Window::SectionShow::Way::ClearStack,
					anim::type::normal,
					anim::activation::normal);
				_controller->showSection(std::move(memento), params.withThirdColumn());
				_controller->updateColumnLayout();
			}
		}, &st::menuIconNewWindow);
		if (idx > 0) {
			_menu->addAction(tr::lng_exd_quick_move_left(tr::now), [=] {
				MovePeer(peerId, -1);
			}, &st::menuIconExpand);
		}
		if (idx + 1 < int(_entries.size())) {
			_menu->addAction(tr::lng_exd_quick_move_right(tr::now), [=] {
				MovePeer(peerId, 1);
			}, &st::menuIconExpand);
		}
		_menu->addAction(tr::lng_exd_quick_remove(tr::now), [=] {
			RemovePeer(peerId);
		}, &st::menuIconDelete);
		_menu->addSeparator();
	}
	_menu->addAction(tr::lng_exd_quick_add(tr::now), [=] {
		ShowAddChatBox(_controller);
	}, &st::menuIconAddToFolder);
	_menu->addAction(tr::lng_exd_quick_settings(tr::now), [=] {
		ShowSettingsBox(_controller);
	}, &st::menuIconSettings);
	_menu->popup(e->globalPos());
}

void ShowAddChatBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_exd_quick_select_title());
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		const auto search = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				tr::lng_exd_quick_search()),
			st::boxRowPadding);

		const auto listWrap = content->add(object_ptr<Ui::VerticalLayout>(content));

		auto peers = std::vector<not_null<PeerData*>>();
		for (const auto &row : controller->session().data().chatsList()->indexed()->all()) {
			if (const auto history = row->history()) {
				peers.push_back(history->peer);
				if (peers.size() >= 120) {
					break;
				}
			}
		}

		const auto rebuildList = [=](const QString &query) {
			while (listWrap->count() > 0) {
				delete listWrap->widgetAt(0);
			}
			const auto q = query.trimmed().toLower();
			auto shown = 0;
			for (const auto peer : peers) {
				const auto name = peer->name();
				if (!q.isEmpty() && !name.toLower().contains(q)) {
					continue;
				}
				const auto peerId = peer->id;
				const auto btn = listWrap->add(object_ptr<Ui::SettingsButton>(
					listWrap,
					rpl::single(name),
					st::settingsButtonNoIcon));
				btn->toggleOn(rpl::single(Contains(peerId)));
				btn->toggledChanges() | rpl::on_next([=](bool on) {
					if (on) {
						AddPeer(peerId);
					} else {
						RemovePeer(peerId);
					}
				}, btn->lifetime());
				if (++shown >= 50) {
					break;
				}
			}
			listWrap->resizeToWidth(box->width());
		};

		rebuildList(QString());
		search->changes() | rpl::on_next([=] {
			rebuildList(search->getLastText());
		}, search->lifetime());

		box->addButton(tr::lng_box_done(), [=] {
			box->closeBox();
		});
	}));
}

void ShowSettingsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_exd_quick_title());
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();

		const auto enableBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_exd_quick_show(),
			st::settingsButtonNoIcon));
		enableBtn->toggleOn(
			Extera::Config::Instance().boolChanges(QString::fromLatin1(kKeyEnabled)));
		enableBtn->toggledChanges() | rpl::on_next([=](bool value) {
			Extera::Config::Instance().setBool(QString::fromLatin1(kKeyEnabled), value);
		}, enableBtn->lifetime());

		const auto namesBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_exd_quick_show_names(),
			st::settingsButtonNoIcon));
		namesBtn->toggleOn(rpl::single(ShowNames()));
		namesBtn->toggledChanges() | rpl::on_next([=](bool value) {
			Extera::Config::Instance().setBool(QString::fromLatin1(kKeyShowNames), value);
		}, namesBtn->lifetime());

		const auto pickBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_exd_quick_choose(),
			st::settingsButtonNoIcon));
		pickBtn->setClickedCallback([=] {
			ShowAddChatBox(controller);
		});

		const auto clearBtn = content->add(object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_exd_quick_clear(),
			st::settingsButtonNoIcon));
		clearBtn->setClickedCallback([=] {
			SavePeerIds({});
		});

		Ui::AddDividerText(
			content,
			tr::lng_exd_quick_about());

		box->addButton(tr::lng_box_done(), [=] {
			box->closeBox();
		});
	}));
}

} // namespace Maw::QuickChatsBar
