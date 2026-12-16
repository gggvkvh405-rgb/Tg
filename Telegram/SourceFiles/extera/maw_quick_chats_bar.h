#pragma once

#include "base/unique_qptr.h"
#include "data/data_peer_id.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "ui/userpic_view.h"

#include <vector>

class PeerData;

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Maw::QuickChatsBar {

[[nodiscard]] bool Enabled();
[[nodiscard]] bool ShowNames();
[[nodiscard]] std::vector<PeerId> PeerIds();
[[nodiscard]] bool Contains(PeerId peerId);

void AddPeer(PeerId peerId);
void RemovePeer(PeerId peerId);
void TogglePeer(PeerId peerId);
void MovePeer(PeerId peerId, int delta);

class Widget final : public Ui::RpWidget {
public:
	Widget(
		QWidget *parent,
		not_null<Window::SessionController*> controller);
	~Widget() override;

	[[nodiscard]] int desiredHeight() const;
	[[nodiscard]] rpl::producer<> layoutChanged() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;

private:
	struct Entry {
		PeerId peerId;
		PeerData *peer = nullptr;
		Ui::PeerUserpicView userpic;
		QRect rect;
		float64 currentX = 0.;
		bool hasCurrentX = false;
	};

	void rebuildEntries();
	void layoutEntries();
	[[nodiscard]] int hitTest(QPoint pos) const;
	[[nodiscard]] QRect addButtonRect() const;
	void clampScroll();

	not_null<Window::SessionController*> _controller;
	std::vector<Entry> _entries;
	PeerId _activePeerId;
	int _hovered = -1;
	bool _hoveredAdd = false;
	int _pressIndex = -1;
	QPoint _pressPos;
	int _dragOffsetX = 0;
	bool _dragging = false;
	Ui::Animations::Basic _slideAnim;
	int _scrollX = 0;
	int _contentWidth = 0;
	rpl::event_stream<> _layoutChanged;
	base::unique_qptr<Ui::PopupMenu> _menu;
};

void ShowAddChatBox(not_null<Window::SessionController*> controller);
void ShowSettingsBox(not_null<Window::SessionController*> controller);

} // namespace Maw::QuickChatsBar
