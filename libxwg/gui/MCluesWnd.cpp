// MCluesWnd.cpp --- [ヒント]ウィンドウ
// Author: katahiromz
// License: MIT

#include "MCluesWnd.h"
#include "gui-utils.h"

#include <algorithm>

static constexpr INT XG_CLUES_DOCK_HEADER_HEIGHT = 28;
static constexpr INT XG_CLUES_DOCK_FLOAT_ID = 6001;
static constexpr INT XG_CLUES_DOCK_CLOSE_ID = 6002;
static constexpr LPCWSTR XG_CLUES_DOCK_PREVIEW_CLASS = L"XgCluesDockPreview";
// システムメニューのドッキング用コマンド(下位4ビットは0、0xF000未満)。
static constexpr UINT XG_CLUES_SC_DOCK_LEFT = 0x0F10;
static constexpr UINT XG_CLUES_SC_DOCK_RIGHT = 0x0F20;

// 指定スタイルでの「外寸幅 - 客領域幅」を返す。
// ドッキング⇔フローティングの切替で、見た目の幅(客領域幅)を保つために使う。
static INT XgGetFrameExtraWidth(DWORD style, DWORD exStyle) {
	RECT rc = { 0, 0, 100, 100 };
	::AdjustWindowRectEx(&rc, style, FALSE, exStyle);
	return INT(rc.right - rc.left) - 100;
}

// ヘッダーのボタン・メニューの文字列。
enum XG_DOCK_TEXT {
	XG_DOCK_TEXT_RESTORE, XG_DOCK_TEXT_CLOSE,
	XG_DOCK_TEXT_RESTORE_MENU, XG_DOCK_TEXT_CLOSE_MENU,
	XG_DOCK_TEXT_DOCK_LEFT, XG_DOCK_TEXT_DOCK_RIGHT,
};
static LPCWSTR XgDockText(XG_DOCK_TEXT kind) {
	const bool ja = XgIsUserJapanese();
	switch (kind) {
	case XG_DOCK_TEXT_RESTORE:      return ja ? L"ウィンドウに戻す" : L"Restore to window";
	case XG_DOCK_TEXT_CLOSE:        return ja ? L"閉じる" : L"Close";
	case XG_DOCK_TEXT_RESTORE_MENU: return ja ? L"ウィンドウに戻す(&W)" : L"Restore to &window";
	case XG_DOCK_TEXT_CLOSE_MENU:   return ja ? L"閉じる(&C)" : L"&Close";
	case XG_DOCK_TEXT_DOCK_LEFT:    return ja ? L"左にドッキング(&L)" : L"Dock to &left";
	case XG_DOCK_TEXT_DOCK_RIGHT:   return ja ? L"右にドッキング(&R)" : L"Dock to &right";
	}
	return L"";
}

static LRESULT CALLBACK XgDockPreviewWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	switch (uMsg) {
	case WM_ERASEBKGND:
		return TRUE;
	case WM_PAINT:
		{
			PAINTSTRUCT ps;
			HDC hdc = ::BeginPaint(hwnd, &ps);
			RECT rc;
			::GetClientRect(hwnd, &rc);
			// 市松模様の枠線を描く。
			HBRUSH hCheckerBrush = XgCreateCheckerBrush(2, RGB(64, 64, 64), RGB(200, 200, 200));
			::FillRect(hdc, &rc, hCheckerBrush);
			::DeleteObject(hCheckerBrush);
			::InflateRect(&rc, -5, -5);
			// 黒はカラーキーにより透過となる。
			::FillRect(hdc, &rc, GetStockBrush(BLACK_BRUSH));
			::EndPaint(hwnd, &ps);
			return 0;
		}
	case WM_NCHITTEST:
		return HTTRANSPARENT;
	case WM_MOUSEACTIVATE:
		return MA_NOACTIVATE;
	}
	return ::DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

// スクロール領域(ヒントのコントロールを載せる子ウィンドウ)のクラス。
static constexpr LPCWSTR XG_CLUES_SCROLL_PANE_CLASS = L"XgCluesScrollPane";

// 子コントロールからの通知を、そのままMCluesWndに転送する。
static LRESULT CALLBACK XgCluesScrollPaneProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	switch (uMsg) {
	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORSTATIC:
	case WM_COMMAND:
	case WM_VSCROLL:
	case WM_MOUSEWHEEL:
	case WM_CONTEXTMENU:
	case WM_KEYDOWN:
	case WM_KEYUP:
		if (HWND hwndParent = ::GetParent(hwnd))
			return ::SendMessageW(hwndParent, uMsg, wParam, lParam);
		break;
	}
	return ::DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static bool XgIsEditCtrl(HWND hwnd) {
	WCHAR szClass[8] = L"";
	::GetClassNameW(hwnd, szClass, _countof(szClass));
	return ::lstrcmpiW(szClass, L"EDIT") == 0;
}

static MStringW XgGetWindowTextString(HWND hwnd) {
	const INT cch = ::GetWindowTextLengthW(hwnd);
	if (cch <= 0)
		return MStringW();

	std::vector<WCHAR> buffer(static_cast<size_t>(cch) + 1, L'\0');
	const INT copied = ::GetWindowTextW(hwnd, buffer.data(), cch + 1);
	if (copied <= 0)
		return MStringW();
	return MStringW(buffer.data(), static_cast<size_t>(copied));
}

BOOL MCluesWnd::CreateDx(HWND hwndOwner) {
	if (!hwndOwner)
		m_bDocked = FALSE;
	m_hwndOwner = hwndOwner;
	if (m_nWindowX == CW_USEDEFAULT) {
		AdjustPosInfo();
	}

	const DWORD style = m_bDocked
		? WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_BORDER
		: WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
	// ドッキング中は子孫をまとめて二重バッファ描画する(ちらつき防止)。
	const DWORD exstyle = m_bDocked ? WS_EX_COMPOSITED : WS_EX_TOOLWINDOW;
	auto text = XgLoadString(IDS_HINTS);
	if (!CreateWindowDx(hwndOwner, text.c_str(), style, exstyle,
		m_bDocked ? 0 : m_nWindowX, m_bDocked ? 0 : m_nWindowY,
		m_bDocked ? m_nDockWidth : m_nWindowCX, m_bDocked ? 250 : m_nWindowCY))
		return FALSE;

	if (m_bDocked)
		::PostMessageW(hwndOwner, WM_SIZE, 0, 0);
	else
		UpdateSystemMenu();

	ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
	UpdateWindow(m_hwnd);
	return TRUE;
}

BOOL MCluesWnd::CreateDockControls(HWND hwnd) {
	if (m_hwndDockFloatButton || m_hwndDockCloseButton)
		return TRUE;

	m_hwndDockFloatButton = ::CreateWindowExW(0, L"BUTTON", L"↗",
		WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
		0, 0, 0, 0, hwnd, HMENU(XG_CLUES_DOCK_FLOAT_ID), xg_hInstance, nullptr);
	m_hwndDockCloseButton = ::CreateWindowExW(0, L"BUTTON", L"×",
		WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
		0, 0, 0, 0, hwnd, HMENU(XG_CLUES_DOCK_CLOSE_ID), xg_hInstance, nullptr);
	m_hwndDockSplitter = ::CreateWindowExW(0, L"STATIC", nullptr,
		WS_CHILD | WS_VISIBLE | SS_WHITERECT | SS_NOTIFY,
		0, 0, 0, 0, m_hwndOwner, nullptr, xg_hInstance, nullptr);
	if (!m_hwndDockFloatButton || !m_hwndDockCloseButton || !m_hwndDockSplitter ||
		!::SetWindowSubclass(m_hwndDockSplitter, DockSplitterProc, 1, DWORD_PTR(this))) {
		DestroyDockControls();
		return FALSE;
	}

	// ボタンでもTab/Shift+Tab/F6を処理できるようにする。
	::SetWindowSubclass(m_hwndDockFloatButton, DockButtonProc, 2, DWORD_PTR(this));
	::SetWindowSubclass(m_hwndDockCloseButton, DockButtonProc, 2, DWORD_PTR(this));

	CreateDockTooltip(hwnd);

	HFONT hFont = HFONT(::GetStockObject(DEFAULT_GUI_FONT));
	::SendMessageW(m_hwndDockFloatButton, WM_SETFONT, WPARAM(hFont), TRUE);
	::SendMessageW(m_hwndDockCloseButton, WM_SETFONT, WPARAM(hFont), TRUE);
	return TRUE;
}

// Tab / Shift+Tab でフォーカスを移動する。端では反対側に回り込む。
void MCluesWnd::MoveTabFocus(HWND hwndCur, BOOL bBack) {
	std::vector<HWND> order;
	GetTabOrder(order);
	if (order.empty())
		return;

	const size_t n = order.size();
	size_t index;
	auto it = std::find(order.begin(), order.end(), hwndCur);
	if (it == order.end()) {
		index = bBack ? (n - 1) : 0;
	} else {
		const size_t cur = size_t(it - order.begin());
		// ドッキング中は、端から出るときに次／前のドッキングペインへ（Tab / Shift+Tab）。
		// フローティングの他ウィンドウには移動しない。
		if (m_bDocked && m_hwndOwner && ::IsWindow(m_hwndOwner) &&
			((!bBack && cur == n - 1) || (bBack && cur == 0)))
		{
			if (XgIsEditCtrl(hwndCur))
				::SendMessageW(hwndCur, EM_SETSEL, 0, 0);
			::SendMessageW(xg_hMainWnd, XGWM_CYCLE_DOCKED_FOCUS, bBack ? 1 : 0, 0);
			return;
		}
		index = bBack ? ((cur + n - 1) % n) : ((cur + 1) % n);
	}
	HWND hwndNext = order[index];
	if (hwndNext == hwndCur)
		return;

	// 離れる入力欄の選択を解除する。
	if (XgIsEditCtrl(hwndCur))
		::SendMessageW(hwndCur, EM_SETSEL, 0, 0);

	if (XgIsEditCtrl(hwndNext)) {
		// 最初/最後の入力欄に移るときは、見出しまで見えるよう端までスクロールする。
		HWND hwndFirstEdit = nullptr, hwndLastEdit = nullptr;
		for (HWND hwndCtrl : order) {
			if (!XgIsEditCtrl(hwndCtrl))
				continue;
			if (!hwndFirstEdit)
				hwndFirstEdit = hwndCtrl;
			hwndLastEdit = hwndCtrl;
		}
		if (hwndNext == hwndFirstEdit)
			m_svHintsScrollView.Scroll(SB_VERT, SB_TOP, 0);
		else if (hwndNext == hwndLastEdit)
			m_svHintsScrollView.Scroll(SB_VERT, SB_BOTTOM, 0);
		::SendMessageW(hwndNext, EM_SETSEL, 0, -1);
	}
	// フローティング時は先にアクティブ化しないと SetFocus が失敗することがある。
	if (!m_bDocked && m_hwnd && ::GetForegroundWindow() != m_hwnd)
		::SetForegroundWindow(m_hwnd);
	::SetFocus(hwndNext);
	if (::GetFocus() != hwndNext && m_hwnd) {
		::SetForegroundWindow(m_hwnd);
		::SetFocus(hwndNext);
	}
}

// ドッキング時のヘッダーのボタン用サブクラス プロシージャ。
LRESULT CALLBACK MCluesWnd::DockButtonProc(HWND hwnd, UINT uMsg, WPARAM wParam,
	LPARAM lParam, UINT_PTR id, DWORD_PTR refData)
{
	auto self = reinterpret_cast<MCluesWnd*>(refData);
	switch (uMsg) {
	case WM_GETDLGCODE:
		// メッセージループのIsDialogMessageがTabを先に処理して
		// ボタン2つの間を循環してしまうので、Tabはこのボタン自身が受け取る。
		return ::DefSubclassProc(hwnd, uMsg, wParam, lParam) | DLGC_WANTTAB;
	case WM_CHAR:
		if (wParam == L'\t')
			return 0;
		break;
	case WM_KEYDOWN:
		if (wParam == VK_TAB) {
			self->MoveTabFocus(hwnd, ::GetAsyncKeyState(VK_SHIFT) < 0);
			return 0;
		}
		if (wParam == VK_F6) {
			::SendMessageW(xg_hMainWnd, WM_COMMAND,
				(::GetAsyncKeyState(VK_SHIFT) < 0) ? ID_PANEPREV : ID_PANENEXT, 0);
			return 0;
		}
		break;
	case WM_MOUSEMOVE:
		// マウスが乗ったボタンを記録し、離れたら通知を受け取る。
		if (self->m_hwndDockHot != hwnd) {
			self->m_hwndDockHot = hwnd;
			TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
			::TrackMouseEvent(&tme);
			::InvalidateRect(hwnd, nullptr, FALSE);
		}
		break;
	case WM_MOUSELEAVE:
		if (self->m_hwndDockHot == hwnd) {
			self->m_hwndDockHot = nullptr;
			::InvalidateRect(hwnd, nullptr, FALSE);
		}
		break;
	case WM_NCDESTROY:
		if (self->m_hwndDockHot == hwnd)
			self->m_hwndDockHot = nullptr;
		::RemoveWindowSubclass(hwnd, DockButtonProc, id);
		break;
	}
	// ツールチップにマウス イベントを中継する。
	switch (uMsg) {
	case WM_MOUSEMOVE:
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
		if (self->m_hwndDockTooltip) {
			MSG msg = { hwnd, uMsg, wParam, lParam };
			::SendMessageW(self->m_hwndDockTooltip, TTM_RELAYEVENT, 0, LPARAM(&msg));
		}
		break;
	}
	return ::DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

// ヘッダーのボタンのツールチップを作成する。
BOOL MCluesWnd::CreateDockTooltip(HWND hwnd) {
	if (m_hwndDockTooltip)
		return TRUE;
	m_hwndDockTooltip = ::CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
		WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
		CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
		hwnd, nullptr, xg_hInstance, nullptr);
	if (!m_hwndDockTooltip)
		return FALSE;

	m_strDockFloatTip = XgDockText(XG_DOCK_TEXT_RESTORE);
	m_strDockCloseTip = XgDockText(XG_DOCK_TEXT_CLOSE);

	auto addTool = [&](HWND hwndBtn, MStringW& text) {
		TOOLINFOW ti = { sizeof(ti) };
		ti.uFlags = TTF_IDISHWND; // マウス イベントはDockButtonProcから中継する。
		ti.hwnd = hwnd;
		ti.uId = UINT_PTR(hwndBtn);
		ti.lpszText = const_cast<LPWSTR>(text.c_str());
		::SendMessageW(m_hwndDockTooltip, TTM_ADDTOOLW, 0, LPARAM(&ti));
	};
	addTool(m_hwndDockFloatButton, m_strDockFloatTip);
	addTool(m_hwndDockCloseButton, m_strDockCloseTip);
	return TRUE;
}

// ヘッダーのボタンをオーナー描画する。
// 閉じる: ホバーで赤、フロート(ウィンドウに戻す): ホバーで弱いハイライト。
void MCluesWnd::DrawDockButton(const DRAWITEMSTRUCT* pdis) {
	const BOOL bClose = (pdis->CtlID == UINT(XG_CLUES_DOCK_CLOSE_ID));
	const BOOL bHot = (m_hwndDockHot == pdis->hwndItem);
	const BOOL bPressed = !!(pdis->itemState & ODS_SELECTED);
	HDC hdc = pdis->hDC;
	RECT rc = pdis->rcItem;

	// 色を決める。通常時はヘッダーと同じ色(平らなボタン)。
	const COLORREF face = ::GetSysColor(COLOR_BTNFACE);
	COLORREF bg = face, fg = ::GetSysColor(COLOR_BTNTEXT);
	if (bClose) {
		if (bPressed) {
			bg = RGB(241, 112, 122);
			fg = RGB(255, 255, 255);
		} else if (bHot) {
			bg = RGB(232, 17, 35);
			fg = RGB(255, 255, 255);
		}
	} else {
		const COLORREF hilite = ::GetSysColor(COLOR_HIGHLIGHT);
		if (bPressed)
			bg = XgBlendColor(face, hilite, 40);
		else if (bHot)
			bg = XgBlendColor(face, hilite, 18);
	}

	HBRUSH hbr = ::CreateSolidBrush(bg);
	::FillRect(hdc, &rc, hbr);
	::DeleteObject(hbr);

	// アイコン: Marlettフォント('r'=閉じる、'2'=元に戻す)。無ければDrawFrameControl。
	LOGFONTW lf = {};
	lf.lfHeight = -(rc.bottom - rc.top) * 55 / 100;
	lf.lfCharSet = SYMBOL_CHARSET;
	lf.lfQuality = CLEARTYPE_QUALITY;
	lstrcpyW(lf.lfFaceName, L"Marlett");
	HFONT hFont = ::CreateFontIndirectW(&lf);
	BOOL bDrawn = FALSE;
	if (hFont) {
		HGDIOBJ hOldFont = ::SelectObject(hdc, hFont);
		WCHAR szFace[LF_FACESIZE] = L"";
		::GetTextFaceW(hdc, _countof(szFace), szFace);
		if (lstrcmpiW(szFace, L"Marlett") == 0) {
			::SetBkMode(hdc, TRANSPARENT);
			::SetTextColor(hdc, fg);
			const WCHAR ch = bClose ? L'r' : L'2';
			::DrawTextW(hdc, &ch, 1, &rc,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			bDrawn = TRUE;
		}
		::SelectObject(hdc, hOldFont);
		::DeleteObject(hFont);
	}
	if (!bDrawn) {
		RECT rcIcon = rc;
		::InflateRect(&rcIcon, -4, -4);
		::DrawFrameControl(hdc, &rcIcon, DFC_CAPTION,
			(bClose ? DFCS_CAPTIONCLOSE : DFCS_CAPTIONRESTORE) | DFCS_FLAT);
	}

	// フォーカス表示(Tabで移動したとき)。
	if ((pdis->itemState & ODS_FOCUS) && !(pdis->itemState & ODS_NOFOCUSRECT)) {
		RECT rcFocus = pdis->rcItem;
		::InflateRect(&rcFocus, -3, -3);
		::DrawFocusRect(hdc, &rcFocus);
	}
}

// ヘッダー/ヘッダーのボタンの右クリックメニュー。
void MCluesWnd::ShowDockContextMenu(INT x, INT y) {
	HMENU hMenu = ::CreatePopupMenu();
	if (!hMenu)
		return;
	::AppendMenuW(hMenu, MF_STRING, XG_CLUES_DOCK_FLOAT_ID, XgDockText(XG_DOCK_TEXT_RESTORE_MENU));
	::AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	::AppendMenuW(hMenu, MF_STRING, XG_CLUES_DOCK_CLOSE_ID, XgDockText(XG_DOCK_TEXT_CLOSE_MENU));

	const UINT nCmd = ::TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_RETURNCMD,
		x, y, 0, m_hwnd, nullptr);
	::DestroyMenu(hMenu);
	::PostMessageW(m_hwnd, WM_NULL, 0, 0);
	if (nCmd)
		::PostMessageW(m_hwnd, WM_COMMAND, nCmd, 0);
}

// フローティング時のシステムメニューに、ドッキング用のコマンドを追加する。
void MCluesWnd::UpdateSystemMenu() {
	if (!m_hwnd || m_bDocked)
		return;
	HMENU hSysMenu = ::GetSystemMenu(m_hwnd, FALSE);
	if (!hSysMenu)
		return;

	const UINT uEnable = (m_hwndOwner && ::IsWindow(m_hwndOwner)) ? MF_ENABLED : MF_GRAYED;
	if (::GetMenuState(hSysMenu, XG_CLUES_SC_DOCK_LEFT, MF_BYCOMMAND) == UINT(-1)) {
		// 「閉じる」の直前(区切り線の下)に挿入する。
		::InsertMenuW(hSysMenu, SC_CLOSE, MF_BYCOMMAND | MF_STRING | uEnable,
			XG_CLUES_SC_DOCK_LEFT, XgDockText(XG_DOCK_TEXT_DOCK_LEFT));
		::InsertMenuW(hSysMenu, SC_CLOSE, MF_BYCOMMAND | MF_STRING | uEnable,
			XG_CLUES_SC_DOCK_RIGHT, XgDockText(XG_DOCK_TEXT_DOCK_RIGHT));
		::InsertMenuW(hSysMenu, SC_CLOSE, MF_BYCOMMAND | MF_SEPARATOR, 0, nullptr);
	} else {
		::EnableMenuItem(hSysMenu, XG_CLUES_SC_DOCK_LEFT, MF_BYCOMMAND | uEnable);
		::EnableMenuItem(hSysMenu, XG_CLUES_SC_DOCK_RIGHT, MF_BYCOMMAND | uEnable);
	}
}

void MCluesWnd::DestroyDockControls() {
	if (m_hwndDockTooltip) {
		::DestroyWindow(m_hwndDockTooltip);
		m_hwndDockTooltip = nullptr;
	}
	m_hwndDockHot = nullptr;
	if (m_hwndDockSplitter) {
		::DestroyWindow(m_hwndDockSplitter);
		m_hwndDockSplitter = nullptr;
	}
	if (m_hwndDockFloatButton) {
		::DestroyWindow(m_hwndDockFloatButton);
		m_hwndDockFloatButton = nullptr;
	}
	if (m_hwndDockCloseButton) {
		::DestroyWindow(m_hwndDockCloseButton);
		m_hwndDockCloseButton = nullptr;
	}
}

BOOL MCluesWnd::SetDocked(BOOL bDocked) {
	if (!m_hwnd || !!m_bDocked == !!bDocked)
		return TRUE;

	// 切替でフォーカスを持つボタンが破棄されることがあるので、覚えておく。
	const HWND hwndFocusOld = ::GetFocus();
	const BOOL bHadFocus = (hwndFocusOld &&
		(hwndFocusOld == m_hwnd || ::IsChild(m_hwnd, hwndFocusOld)));

	DestroyDockPreview();
	RECT rc;
	::GetWindowRect(m_hwnd, &rc);
	// 切替前の客領域幅。切替後も同じ客領域幅になるように引き継ぐ。
	RECT rcClientOld = {};
	::GetClientRect(m_hwnd, &rcClientOld);
	const INT nClientW = INT(rcClientOld.right - rcClientOld.left);
	const LONG_PTR oldStyle = ::GetWindowLongPtrW(m_hwnd, GWL_STYLE);

	if (bDocked) {
		// フローティング時の位置・サイズを保存し、客領域幅を保ったまま
		// ドッキング幅にする（ドッキング時の高さはオーナー側のレイアウトで決まる）。
		m_nWindowX = rc.left;
		m_nWindowY = rc.top;
		m_nWindowCX = (std::max)(INT(rc.right - rc.left), XG_CLUES_DOCK_MIN_WIDTH);
		m_nWindowCY = (std::max)(INT(rc.bottom - rc.top), 128);
		m_nDockWidth = GetDockWidthFor(
			nClientW + XgGetFrameExtraWidth(WS_CHILD | WS_BORDER, 0));
		::SetWindowLongPtrW(m_hwnd, GWLP_HWNDPARENT, 0);
		::SetWindowLongPtrW(m_hwnd, GWL_STYLE,
			(oldStyle & ~(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME)) |
			WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_BORDER);
		::SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE,
			(::GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE) & ~WS_EX_TOOLWINDOW) | WS_EX_COMPOSITED);
		::SetParent(m_hwnd, m_hwndOwner);
		m_bDocked = TRUE;
		if (!CreateDockControls(m_hwnd)) {
			SetDocked(FALSE);
			ErrorBoxDx(IDS_UNKNOWNERROR);
			return FALSE;
		}
		::SetWindowPos(m_hwnd, nullptr, 0, 0, m_nDockWidth, 250,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
	} else {
		// ドッキング中に変更した幅を保存し、フローティング時は客領域幅を
		// 保ったまま幅を決める（高さは直前のフローティングの値を復元する）。
		m_nDockWidth = GetDockWidthFor(INT(rc.right - rc.left));
		m_nWindowCX = (std::max)(XG_CLUES_DOCK_MIN_WIDTH,
			nClientW + XgGetFrameExtraWidth(
				WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
				WS_EX_TOOLWINDOW));
		m_nWindowCY = (std::max)(m_nWindowCY, 128);
		DestroyDockControls();
		m_bDocked = FALSE;
		::SetWindowLongPtrW(m_hwnd, GWL_STYLE,
			(oldStyle & ~(WS_CHILD | WS_BORDER)) |
			WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN | WS_CLIPSIBLINGS);
		::SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE,
			(::GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW) & ~WS_EX_COMPOSITED);
		::SetParent(m_hwnd, nullptr);
		::SetWindowLongPtrW(m_hwnd, GWLP_HWNDPARENT, LONG_PTR(m_hwndOwner));
		if (m_nWindowX == CW_USEDEFAULT)
			AdjustPosInfo();
		// 復元したサイズが作業領域に収まるようにする。
		{
			RECT rcFloat = { m_nWindowX, m_nWindowY, m_nWindowX + m_nWindowCX, m_nWindowY + m_nWindowCY };
			MONITORINFO mi = { sizeof(mi) };
			if (::GetMonitorInfoW(::MonitorFromRect(&rcFloat, MONITOR_DEFAULTTONEAREST), &mi)) {
				const RECT& rcWork = mi.rcWork;
				m_nWindowCX = (std::min)(m_nWindowCX, INT(rcWork.right - rcWork.left));
				m_nWindowCY = (std::min)(m_nWindowCY, INT(rcWork.bottom - rcWork.top));
				m_nWindowX = (std::max)(INT(rcWork.left), (std::min)(m_nWindowX, INT(rcWork.right) - m_nWindowCX));
				m_nWindowY = (std::max)(INT(rcWork.top), (std::min)(m_nWindowY, INT(rcWork.bottom) - m_nWindowCY));
			}
		}
		::SetWindowPos(m_hwnd, nullptr, m_nWindowX, m_nWindowY, m_nWindowCX, m_nWindowCY,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
		UpdateSystemMenu();
	}

	if (m_hwndOwner && ::IsWindow(m_hwndOwner))
		::SendMessageW(m_hwndOwner, WM_SIZE, 0, 0);

	// ドッキング⇔フローティング切替後はクライアント寸法が変わるので、
	// スクロール領域の配置とスクロール情報を必ず再計算する。
	// (SetWindowPos 由来の WM_SIZE だけでは、スタイル変更直後に古い寸法で
	//  処理されることがある)
	if (m_hwnd && ::IsWindow(m_hwnd)) {
		RECT rcClient = {};
		::GetClientRect(m_hwnd, &rcClient);
		::SendMessageW(m_hwnd, WM_SIZE, SIZE_RESTORED,
			MAKELPARAM(rcClient.right, rcClient.bottom));
		// スタイルが変わったので、ここだけは全体を再描画する。
		::RedrawWindow(m_hwnd, nullptr, nullptr,
			RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
	}

	// フォーカスが失われていれば戻す。元のコントロールが無ければ最初の入力欄へ。
	// フローティングへ切り替えた直後は NOACTIVATE のため、先に前面化が必要。
	if (bHadFocus && m_hwnd && ::IsWindow(m_hwnd)) {
		const HWND hwndNow = ::GetFocus();
		if (!hwndNow || (hwndNow != m_hwnd && !::IsChild(m_hwnd, hwndNow))) {
			if (!m_bDocked)
				::SetForegroundWindow(m_hwnd);
			if (hwndFocusOld && ::IsWindow(hwndFocusOld) &&
				(hwndFocusOld == m_hwnd || ::IsChild(m_hwnd, hwndFocusOld)))
			{
				::SetFocus(hwndFocusOld);
				if (::GetFocus() != hwndFocusOld)
					FocusClueEdge(FALSE);
			} else {
				FocusClueEdge(FALSE);
			}
		}
	}
	return TRUE;
}

// ハイライトを更新する。
void MCluesWnd::SetHighlight(INT nHorz, INT nVert) noexcept {
	HWND hwndVertOld = m_hwndHighlightVertEdit;
	HWND hwndHorzOld = m_hwndHighlightHorzEdit;
	HWND hwndVert = nullptr, hwndHorz = nullptr;

	if (nVert != -1) {
		assert(m_vVertInfo.size() == m_ahwndVertEdits.size());
		for (size_t i = 0; i < m_vVertInfo.size(); ++i) {
			if (m_vVertInfo[i].m_number == nVert) {
				hwndVert = m_ahwndVertEdits[i];
				break;
			}
		}
	}
	if (nHorz != -1) {
		assert(m_vHorzInfo.size() == m_ahwndHorzEdits.size());
		for (size_t j = 0; j < m_vHorzInfo.size(); ++j) {
			if (m_vHorzInfo[j].m_number == nHorz) {
				hwndHorz = m_ahwndHorzEdits[j];
				break;
			}
		}
	}

	m_hwndHighlightVertEdit = hwndVert;
	m_hwndHighlightHorzEdit = hwndHorz;

	// 変化した入力欄だけを再描画する(ちらつき防止)。
	if (hwndVert != hwndVertOld) {
		if (hwndVert)
			::InvalidateRect(hwndVert, nullptr, TRUE);
		if (hwndVertOld)
			::InvalidateRect(hwndVertOld, nullptr, TRUE);
	}
	if (hwndHorz != hwndHorzOld) {
		if (hwndHorz)
			::InvalidateRect(hwndHorz, nullptr, TRUE);
		if (hwndHorzOld)
			::InvalidateRect(hwndHorzOld, nullptr, TRUE);
	}
}

// ハイライトに背景色を付ける。
HBRUSH MCluesWnd::OnCtlColor(HWND hwnd, HDC hdc, HWND hwndChild, int type) noexcept {
	if (hwndChild == m_hwndTrackMenuOn) {
		auto rgbColor = RGB(255, 140, 255);
		SetBkColor(hdc, rgbColor);
		SetDCBrushColor(hdc, rgbColor);
		return GetStockBrush(DC_BRUSH);
	} else if (hwndChild == m_hwndHighlightVertEdit || hwndChild == m_hwndHighlightHorzEdit) {
		auto rgbColor = RGB(140, 255, 255);
		SetBkColor(hdc, rgbColor);
		SetDCBrushColor(hdc, rgbColor);
		return GetStockBrush(DC_BRUSH);
	} else if (hwndChild == GetFocus()) {
		auto rgbColor = RGB(255, 255, 140);
		SetBkColor(hdc, rgbColor);
		SetDCBrushColor(hdc, rgbColor);
		return GetStockBrush(DC_BRUSH);
	} else {
		return FORWARD_WM_CTLCOLOREDIT(hwnd, hdc, hwndChild, ::DefWindowProcW);
	}
}

// ヒントが変更されたか？
BOOL MCluesWnd::IsModified() noexcept {
	if (m_hwnd) {
		for (size_t i = 0; i < m_ahwndVertEdits.size(); ++i) {
			if (::SendMessageW(m_ahwndVertEdits[i], EM_GETMODIFY, 0, 0)) {
				return TRUE;
			}
		}
		for (size_t j = 0; j < m_ahwndHorzEdits.size(); ++j) {
			if (::SendMessageW(m_ahwndHorzEdits[j], EM_GETMODIFY, 0, 0)) {
				return TRUE;
			}
		}
	}
	return FALSE;
}

// ヒントデータを設定する。
void MCluesWnd::SetHintsData() noexcept {
	assert(m_vVertInfo.size() == m_ahwndVertEdits.size());
	for (size_t i = 0; i < m_vVertInfo.size(); ++i) {
		::SetWindowTextW(m_ahwndVertEdits[i], m_word2clue[m_vVertInfo[i].m_word].c_str());
	}
	assert(m_vHorzInfo.size() == m_ahwndHorzEdits.size());
	for (size_t i = 0; i < m_vHorzInfo.size(); ++i) {
		::SetWindowTextW(m_ahwndHorzEdits[i], m_word2clue[m_vHorzInfo[i].m_word].c_str());
	}
}

// Tabキーで巡回するコントロールを、画面上の並び順で列挙する。
// ヘッダーのボタン(ドッキング時のみ) → 入力欄(日本語UIならタテ→ヨコ、それ以外はヨコ→タテ)。
void MCluesWnd::GetTabOrder(std::vector<HWND>& order) const {
	// ヒント入力欄のみ（ヘッダーボタンはマウス・メニュー操作用）。
	order.clear();
	auto add = [&order](HWND hwndCtrl) {
		if (hwndCtrl && ::IsWindow(hwndCtrl) && ::IsWindowVisible(hwndCtrl) &&
			::IsWindowEnabled(hwndCtrl))
		{
			order.push_back(hwndCtrl);
		}
	};
	const auto& first = XgIsUserJapanese() ? m_ahwndVertEdits : m_ahwndHorzEdits;
	const auto& second = XgIsUserJapanese() ? m_ahwndHorzEdits : m_ahwndVertEdits;
	for (HWND hwndEdit : first)
		add(hwndEdit);
	for (HWND hwndEdit : second)
		add(hwndEdit);
}

// 最初のヒント入力欄にフォーカスを移動する。
// 表示順(日本語UIならタテ→ヨコ、それ以外はヨコ→タテ)の先頭を選ぶ。
BOOL MCluesWnd::FocusClueEdge(BOOL bLast, BOOL bIncludeButtons) noexcept {
	if (!m_hwnd)
		return FALSE;

	// Tab順(画面上の並び順)の入力欄だけを取り出し、その先頭または末尾を選ぶ。
	std::vector<HWND> order;
	GetTabOrder(order);
	HWND hwndFirst = nullptr;
	for (HWND hwndCtrl : order) {
		if (!bIncludeButtons && !XgIsEditCtrl(hwndCtrl))
			continue;
		if (!bLast) {
			hwndFirst = hwndCtrl;
			break;
		}
		hwndFirst = hwndCtrl;
	}
	if (!hwndFirst || !::IsWindow(hwndFirst))
		return FALSE;

	// 表示されていなければ表示する。
	if (!::IsWindowVisible(m_hwnd))
		::ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);

	// 配置がまだなら先に済ませる(EnsureCtrlVisibleが正しい位置を使えるように)。
	::SendMessageW(m_hwnd, WM_SIZE, 0, 0);

	// フローティング時は、先にウィンドウをアクティブにする（しないと SetFocus が失敗する）。
	if (!m_bDocked)
		::SetForegroundWindow(m_hwnd);

	// 末尾なら下端まで、先頭なら上端までスクロールする。
	m_svHintsScrollView.Scroll(SB_VERT, bLast ? SB_BOTTOM : SB_TOP, 0);
	if (XgIsEditCtrl(hwndFirst))
		::SendMessageW(hwndFirst, EM_SETSEL, 0, -1);
	::SetFocus(hwndFirst);
	if (::GetFocus() == hwndFirst)
		return TRUE;
	// 再試行（他プロセスが前面を奪った場合など）
	if (!m_bDocked)
		::SetForegroundWindow(m_hwnd);
	::SetFocus(hwndFirst);
	if (::GetFocus() == hwndFirst)
		return TRUE;
	// 失敗時は他の候補、最後にウィンドウ自体へ（フォーカス消失を避ける）
	for (HWND hwndCtrl : order) {
		if (hwndCtrl == hwndFirst)
			continue;
		if (!bIncludeButtons && !XgIsEditCtrl(hwndCtrl))
			continue;
		if (XgIsEditCtrl(hwndCtrl))
			::SendMessageW(hwndCtrl, EM_SETSEL, 0, -1);
		::SetFocus(hwndCtrl);
		if (::GetFocus() == hwndCtrl)
			return TRUE;
	}
	::SetFocus(m_hwnd);
	return ::GetFocus() == m_hwnd;
}

// ヒントデータを更新する。
BOOL MCluesWnd::UpdateHintData() {
	if (!m_hwnd)
		return FALSE;

	BOOL updated = FALSE;

	::SendMessageW(xg_hMainWnd, XGWM_UNDO_UPDATING, XG_UNDO_CLUES, 0);
	for (size_t i = 0; i < m_ahwndVertEdits.size(); ++i) {
		if (::SendMessageW(m_ahwndVertEdits[i], EM_GETMODIFY, 0, 0)) {
			updated = TRUE;
			m_word2clue[m_vVertInfo[i].m_word] = XgGetWindowTextString(m_ahwndVertEdits[i]);
			::SendMessageW(m_ahwndVertEdits[i], EM_SETMODIFY, FALSE, 0);
		}
	}
	for (size_t i = 0; i < m_ahwndHorzEdits.size(); ++i) {
		if (::SendMessageW(m_ahwndHorzEdits[i], EM_GETMODIFY, 0, 0)) {
			updated = TRUE;
			m_word2clue[m_vHorzInfo[i].m_word] = XgGetWindowTextString(m_ahwndHorzEdits[i]);
			::SendMessageW(m_ahwndHorzEdits[i], EM_SETMODIFY, FALSE, 0);
		}
	}
	::SendMessageW(xg_hMainWnd, XGWM_UNDO_UPDATED, XG_UNDO_CLUES, !updated);

	return updated;
}

// 入力欄を幅cxにしたときに、全文が表示できる高さを求める。
// 折り返し位置はEDITコントロール自身に計算させる(DrawTextWの結果とは一致しないため)。
// hdcには入力欄と同じフォントを選択しておくこと。
INT MCluesWnd::GetEditHeight(HDC hdc, HWND hwndEdit, INT cx) const noexcept {
	TEXTMETRICW tm = {};
	::GetTextMetricsW(hdc, &tm);

	// 現在の状態から必要な高さを計算する。
	auto calc = [&]() -> INT {
		const INT cLines = INT(::SendMessageW(hwndEdit, EM_GETLINECOUNT, 0, 0));

		// 枠の高さと、文字の描画領域の上下の余白。
		RECT rcWindow = {}, rcClient = {}, rcFormat = {};
		::GetWindowRect(hwndEdit, &rcWindow);
		::GetClientRect(hwndEdit, &rcClient);
		::SendMessageW(hwndEdit, EM_GETRECT, 0, LPARAM(&rcFormat));
		const INT cyFrame = INT((rcWindow.bottom - rcWindow.top) - rcClient.bottom);

		return cLines * INT(tm.tmHeight) + 2 * INT(rcFormat.top) + cyFrame + 2;
	};

	// すでに正しい幅と高さなら、サイズを変えない(ちらつき防止)。
	RECT rcNow = {};
	::GetWindowRect(hwndEdit, &rcNow);
	if (rcNow.right - rcNow.left == cx) {
		const INT cy = calc();
		if (cy == rcNow.bottom - rcNow.top)
			return cy;
	}

	// いったん目的の幅と十分な高さにして、折り返しを確定させる。
	::SetWindowPos(hwndEdit, nullptr, 0, 0, cx, 10000,
		SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
	return calc();
}

void MCluesWnd::LayoutAcross(HDC hdc, INT& y, MRect& rcClient, MSize& size1, MSize& size2) {
	const MRect rcCtrl(MPoint(0, y + 4), MSize(rcClient.Width(), size1.cy + 4));
	m_svHintsScrollView.AddCtrlInfo(m_hwndHorzCaptionStatic, rcCtrl);
	y += size1.cy + 8;
	if (rcClient.Width() - size2.cx - 8 > 0) {
		for (size_t i = 0; i < m_ahwndHorzEdits.size(); ++i) {
			const INT cxEdit = rcClient.Width() - size2.cx;
			const INT cyEdit = GetEditHeight(hdc, m_ahwndHorzEdits[i], cxEdit);
			MRect rcCtrl(MPoint(size2.cx, y), MSize(cxEdit, cyEdit));
			m_svHintsScrollView.AddCtrlInfo(m_ahwndHorzEdits[i], rcCtrl);
			rcCtrl.left = 0;
			rcCtrl.right = size2.cx;
			m_svHintsScrollView.AddCtrlInfo(m_ahwndHorzStatics[i], rcCtrl);
			y += rcCtrl.Height();
		}
	}
}

void MCluesWnd::LayoutDown(HDC hdc, INT& y, MRect& rcClient, MSize& size1, MSize& size2) {
	const MRect rcCtrl(MPoint(0, y + 4), MSize(rcClient.Width(), size1.cy + 4));
	m_svHintsScrollView.AddCtrlInfo(m_hwndVertCaptionStatic, rcCtrl);
	y += size1.cy + 8;
	if (rcClient.Width() - size2.cx - 8 > 0) {
		for (size_t i = 0; i < m_ahwndVertEdits.size(); ++i) {
			const INT cxEdit = rcClient.Width() - size2.cx;
			const INT cyEdit = GetEditHeight(hdc, m_ahwndVertEdits[i], cxEdit);
			MRect rcCtrl(MPoint(size2.cx, y), MSize(cxEdit, cyEdit));
			m_svHintsScrollView.AddCtrlInfo(m_ahwndVertEdits[i], rcCtrl);
			rcCtrl.left = 0;
			rcCtrl.right = size2.cx;
			m_svHintsScrollView.AddCtrlInfo(m_ahwndVertStatics[i], rcCtrl);
			y += rcCtrl.Height();
		}
	}
}

// WM_SIZE
void MCluesWnd::OnSize(HWND hwnd, UINT /*state*/, int /*cx*/, int /*cy*/) {
	// スクロール領域をヘッダーの下に配置する。ヘッダーはスクロールの影響を受けない。
	if (m_hwndScroll) {
		MRect rcFrame;
		::GetClientRect(hwnd, &rcFrame);
		const INT top = m_bDocked ? XG_CLUES_DOCK_HEADER_HEIGHT : 0;
		::MoveWindow(m_hwndScroll, 0, top, rcFrame.right,
			(std::max)(0, INT(rcFrame.bottom) - top), TRUE);
	}

	if (m_bDocked) {
		MRect rcClient;
		::GetClientRect(hwnd, &rcClient);
		const INT buttonWidth = 26;
		if (m_hwndDockCloseButton) {
			::MoveWindow(m_hwndDockCloseButton, rcClient.right - buttonWidth - 2, 1,
				buttonWidth, XG_CLUES_DOCK_HEADER_HEIGHT - 2, TRUE);
		}
		if (m_hwndDockFloatButton) {
			::MoveWindow(m_hwndDockFloatButton, rcClient.right - 2 * buttonWidth - 4, 1,
				buttonWidth, XG_CLUES_DOCK_HEADER_HEIGHT - 2, TRUE);
		}
		// ヘッダーの文字列は幅に依存するので再描画する。
		RECT rcHeader = { 0, 0, rcClient.right, XG_CLUES_DOCK_HEADER_HEIGHT };
		::InvalidateRect(hwnd, &rcHeader, FALSE);
	}

	if (m_hwndVertCaptionStatic == nullptr)
		return;

	m_svHintsScrollView.clear();

	// レイアウトはスクロール領域のクライアント座標で行う。
	MRect rcClient;
	::GetClientRect(m_hwndScroll, &rcClient);
	MSize size1, size2;
	{
		HDC hdc = ::CreateCompatibleDC(nullptr);
		WCHAR label[64];
		StringCchPrintfW(label, _countof(label), XgIsUserJapanese() ? L" タテ%d " : L" D%d ", 999);
		MStringW strLabel = label;
		::SelectObject(hdc, m_hCaptionFont ? m_hCaptionFont : ::GetStockObject(SYSTEM_FIXED_FONT));
		::GetTextExtentPoint32W(hdc, strLabel.data(), INT(strLabel.size()), &size1);
		::SelectObject(hdc, m_hCluesFont);
		::GetTextExtentPoint32W(hdc, strLabel.data(), INT(strLabel.size()), &size2);
		::DeleteDC(hdc);
	}

	HDC hdc = ::CreateCompatibleDC(nullptr);
	HGDIOBJ hFontOld = ::SelectObject(hdc, m_hCluesFont);
	INT y = 0;

	if (XgIsUserJapanese()) {
		// タテのカギ。
		LayoutDown(hdc, y, rcClient, size1, size2);
		// ヨコのカギ。
		LayoutAcross(hdc, y, rcClient, size1, size2);
	} else {
		// ヨコのカギ。
		LayoutAcross(hdc, y, rcClient, size1, size2);
		// タテのカギ。
		LayoutDown(hdc, y, rcClient, size1, size2);
	}

	::SelectObject(hdc, hFontOld);
	::DeleteDC(hdc);

	m_svHintsScrollView.SetExtentForAllCtrls();
	// 位置やサイズが変わったコントロールだけが再描画される。
	m_svHintsScrollView.UpdateAll();
}

void MCluesWnd::PaintDockHeader(HWND hwnd) {
	PAINTSTRUCT ps;
	HDC hdc = ::BeginPaint(hwnd, &ps);
	RECT rcClient;
	::GetClientRect(hwnd, &rcClient);
	// ヘッダーと本体は重ね塗りしない(ちらつき防止)。
	RECT rcBody = ps.rcPaint;
	if (m_bDocked)
		rcBody.top = (std::max)(INT(rcBody.top), XG_CLUES_DOCK_HEADER_HEIGHT);
	if (rcBody.top < rcBody.bottom)
		::FillRect(hdc, &rcBody, ::GetSysColorBrush(COLOR_WINDOW));

	if (m_bDocked && ps.rcPaint.top < XG_CLUES_DOCK_HEADER_HEIGHT) {
		RECT rcHeader = { 0, 0, rcClient.right, XG_CLUES_DOCK_HEADER_HEIGHT };
		// ヘッダーはメモリDCに描いてから一括転送する。
		HDC hdcMem = ::CreateCompatibleDC(hdc);
		HBITMAP hbm = ::CreateCompatibleBitmap(hdc, rcClient.right, XG_CLUES_DOCK_HEADER_HEIGHT);
		const bool buffered = (hdcMem && hbm);
		HGDIOBJ hbmOld = buffered ? ::SelectObject(hdcMem, hbm) : nullptr;
		HDC hdcDraw = buffered ? hdcMem : hdc;

		::FillRect(hdcDraw, &rcHeader, ::GetSysColorBrush(COLOR_BTNFACE));
		::SetBkMode(hdcDraw, TRANSPARENT);
		::SetTextColor(hdcDraw, ::GetSysColor(COLOR_BTNTEXT));
		rcHeader.left = 8;
		rcHeader.right -= 60;
		auto title = XgLoadString(IDS_HINTS);
		::DrawTextW(hdcDraw, title.c_str(), INT(title.size()), &rcHeader,
			DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

		if (buffered) {
			::BitBlt(hdc, 0, 0, rcClient.right, XG_CLUES_DOCK_HEADER_HEIGHT,
				hdcMem, 0, 0, SRCCOPY);
			::SelectObject(hdcMem, hbmOld);
		}
		if (hbm)
			::DeleteObject(hbm);
		if (hdcMem)
			::DeleteDC(hdcMem);
	}
	::EndPaint(hwnd, &ps);
}

void MCluesWnd::ResizeDockedPane(HWND hwndSplitter, LPARAM lParam) {
	POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
	::MapWindowPoints(hwndSplitter, m_hwndOwner, &pt, 1);
	RECT rcOwner;
	::GetClientRect(m_hwndOwner, &rcOwner);
	const INT maxWidth = (std::max)(XG_CLUES_DOCK_MIN_WIDTH, (std::min)(4096,
		INT(rcOwner.right - rcOwner.left) - 128 - XG_CLUES_DOCK_SPLITTER_WIDTH));
	const INT splitterX = pt.x - m_nSplitterDragOffset;
	const INT proposedWidth = m_bDockLeft
		? INT(splitterX - rcOwner.left)
		: INT(rcOwner.right - splitterX - XG_CLUES_DOCK_SPLITTER_WIDTH);
	const INT newWidth = (std::max)(XG_CLUES_DOCK_MIN_WIDTH, (std::min)(maxWidth, proposedWidth));
	if (newWidth == m_nDockWidth)
		return; // 幅が変わらなければ再レイアウトしない。
	m_nDockWidth = newWidth;
	::SendMessageW(m_hwndOwner, WM_SIZE, 0, 0);
}

LRESULT CALLBACK MCluesWnd::DockSplitterProc(HWND hwnd, UINT uMsg, WPARAM wParam,
	LPARAM lParam, UINT_PTR id, DWORD_PTR refData) {
	auto self = reinterpret_cast<MCluesWnd*>(refData);
	switch (uMsg) {
	case WM_SETCURSOR:
		::SetCursor(::LoadCursorW(nullptr, IDC_SIZEWE));
		return TRUE;
	case WM_LBUTTONDOWN:
		self->m_nSplitterDragOffset = GET_X_LPARAM(lParam);
		self->m_bDockWidthDrag = TRUE;
		::SetCapture(hwnd);
		return 0;
	case WM_MOUSEMOVE:
		if (self->m_bDockWidthDrag) {
			self->ResizeDockedPane(hwnd, lParam);
			return 0;
		}
		break;
	case WM_LBUTTONUP:
		if (self->m_bDockWidthDrag) {
			self->ResizeDockedPane(hwnd, lParam);
			self->m_bDockWidthDrag = FALSE;
			::ReleaseCapture();
			return 0;
		}
		break;
	case WM_CANCELMODE:
		if (::GetCapture() == hwnd)
			::ReleaseCapture();
		self->m_bDockWidthDrag = FALSE;
		break;
	case WM_CAPTURECHANGED:
		self->m_bDockWidthDrag = FALSE;
		break;
	case WM_NCDESTROY:
		::RemoveWindowSubclass(hwnd, DockSplitterProc, id);
		break;
	}
	return ::DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

// フローティング時の幅から、ドッキング幅を求める。キャンバスが十分な幅を残せる範囲に収める。
// メインウィンドウのコンテンツ領域（ツールバー下〜ステータス上）を画面座標で返す。
// OnSize と同じ基準。AIヘルパー上下ドック時も全高を取るため、キャンバスではなくこちらを使う。
static void GetOwnerContentRectScreen(HWND hwndOwner, RECT& rcScreen) {
	rcScreen = {};
	if (!hwndOwner || !::IsWindow(hwndOwner))
		return;
	RECT rc;
	::GetClientRect(hwndOwner, &rc);
	// IDW_TOOLBAR=1 / IDW_STATUSBAR=2（MMainWnd.h と同じ）
	if (HWND hTB = ::GetDlgItem(hwndOwner, 1)) {
		if (::IsWindowVisible(hTB)) {
			RECT rcTB;
			::GetWindowRect(hTB, &rcTB);
			rc.top += (rcTB.bottom - rcTB.top);
		}
	}
	if (HWND hSB = ::GetDlgItem(hwndOwner, 2)) {
		if (::IsWindowVisible(hSB)) {
			RECT rcSB;
			::GetWindowRect(hSB, &rcSB);
			rc.bottom -= (rcSB.bottom - rcSB.top);
		}
	}
	if (rc.bottom < rc.top)
		rc.bottom = rc.top;
	::MapWindowPoints(hwndOwner, nullptr, reinterpret_cast<LPPOINT>(&rc), 2);
	rcScreen = rc;
}

INT MCluesWnd::GetDockWidthFor(INT nFloatWidth) const {
	// コンテンツ幅を上限にする（AIヘルパー有無に依存しない）。
	RECT rcContent = {};
	if (m_hwndOwner && ::IsWindow(m_hwndOwner))
		GetOwnerContentRectScreen(m_hwndOwner, rcContent);
	else if (m_hwndCanvas && ::IsWindow(m_hwndCanvas))
		::GetWindowRect(m_hwndCanvas, &rcContent);
	else
		return (std::max)(XG_CLUES_DOCK_MIN_WIDTH, nFloatWidth);
	const INT maxWidth = (std::max)(XG_CLUES_DOCK_MIN_WIDTH,
		INT(rcContent.right - rcContent.left) - 128 - XG_CLUES_DOCK_SPLITTER_WIDTH);
	return (std::max)(XG_CLUES_DOCK_MIN_WIDTH, (std::min)(maxWidth, nFloatWidth));
}

INT MCluesWnd::GetDockCandidate(const RECT& rcWindow, RECT& rcPreview) const {
	if (!m_hwndOwner || !::IsWindow(m_hwndOwner))
		return 0;

	// OnSize と同じコンテンツ領域（全高）。キャンバス基準だと AI 上下ドック時に高さが足りない。
	RECT rcContent;
	GetOwnerContentRectScreen(m_hwndOwner, rcContent);
	const INT contentW = INT(rcContent.right - rcContent.left);
	const INT contentH = INT(rcContent.bottom - rcContent.top);
	if (contentW <= 0 || contentH <= 0)
		return 0;

	const INT widthMax = (std::max)(0, contentW - 128 - XG_CLUES_DOCK_SPLITTER_WIDTH);
	const INT width = (std::min)(GetDockWidthFor(INT(rcWindow.right - rcWindow.left)), widthMax);
	if (width <= 0)
		return 0;

	POINT pt;
	if (!::GetCursorPos(&pt))
		return 0;
	// 上下はコンテンツ内（またはオーナー枠内）で判定。
	RECT rcOwnerScreen;
	::GetWindowRect(m_hwndOwner, &rcOwnerScreen);
	if (pt.y < rcOwnerScreen.top || pt.y > rcOwnerScreen.bottom)
		return 0;

	INT dpi = 96;
	if (HDC hdc = ::GetDC(nullptr)) {
		dpi = ::GetDeviceCaps(hdc, LOGPIXELSX);
		::ReleaseDC(nullptr, hdc);
	}
	const INT band = (std::min)(::MulDiv(XG_CLUES_DOCK_SNAP_BAND, dpi, 96), contentW / 2);

	rcPreview = rcContent;
	// 左端吸着
	if (pt.x >= rcOwnerScreen.left && pt.x <= rcContent.left + band) {
		rcPreview.right = rcPreview.left + width;
		return -1;
	}
	// 右端吸着
	if (pt.x <= rcOwnerScreen.right && pt.x >= rcContent.right - band) {
		rcPreview.left = rcPreview.right - width;
		return 1;
	}
	return 0;
}

BOOL MCluesWnd::DrawDockPreview(const RECT& rcPreview) {
	WNDCLASSW wc = {};
	if (!::GetClassInfoW(xg_hInstance, XG_CLUES_DOCK_PREVIEW_CLASS, &wc)) {
		wc.lpfnWndProc = XgDockPreviewWndProc;
		wc.hInstance = xg_hInstance;
		wc.hbrBackground = HBRUSH(::GetStockObject(BLACK_BRUSH));
		wc.lpszClassName = XG_CLUES_DOCK_PREVIEW_CLASS;
		if (!::RegisterClassW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
			::OutputDebugStringW(L"Failed to register clues docking preview window.\n");
			return FALSE;
		}
	}

	if (!m_hwndDockPreview) {
		m_hwndDockPreview = ::CreateWindowExW(
			WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
			XG_CLUES_DOCK_PREVIEW_CLASS, nullptr, WS_POPUP,
			rcPreview.left, rcPreview.top,
			rcPreview.right - rcPreview.left, rcPreview.bottom - rcPreview.top,
			m_hwnd, nullptr, xg_hInstance, nullptr);
		if (!m_hwndDockPreview) {
			::OutputDebugStringW(L"Failed to create clues docking preview window.\n");
			return FALSE;
		}
		if (!::SetLayeredWindowAttributes(m_hwndDockPreview, RGB(0, 0, 0), 0, LWA_COLORKEY)) {
			::DestroyWindow(m_hwndDockPreview);
			m_hwndDockPreview = nullptr;
			::OutputDebugStringW(L"Failed to configure clues docking preview window.\n");
			return FALSE;
		}
	}

	const BOOL positioned = ::SetWindowPos(m_hwndDockPreview, HWND_TOPMOST,
		rcPreview.left, rcPreview.top,
		rcPreview.right - rcPreview.left, rcPreview.bottom - rcPreview.top,
		SWP_NOACTIVATE | SWP_SHOWWINDOW);
	if (positioned)
		::InvalidateRect(m_hwndDockPreview, nullptr, TRUE);
	else {
		::OutputDebugStringW(L"Failed to position clues docking preview window.\n");
		::ShowWindow(m_hwndDockPreview, SW_HIDE);
	}
	return positioned;
}

void MCluesWnd::UpdateDockPreview(const RECT& rcWindow) {
	RECT rcPreview;
	if (!GetDockCandidate(rcWindow, rcPreview)) {
		DestroyDockPreview();
		return;
	}
	if (m_bDockPreviewVisible && ::IsWindowVisible(m_hwndDockPreview) &&
		::EqualRect(&m_rcDockPreview, &rcPreview))
		return;
	if (DrawDockPreview(rcPreview)) {
		m_rcDockPreview = rcPreview;
		m_bDockPreviewVisible = TRUE;
	} else {
		DestroyDockPreview();
	}
}

void MCluesWnd::DestroyDockPreview() {
	if (m_hwndDockPreview)
		::ShowWindow(m_hwndDockPreview, SW_HIDE);
	m_bDockPreviewVisible = FALSE;
}

/*static*/ LRESULT CALLBACK MCluesWnd::XgHintEditWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	WNDPROC fn;
	auto data = reinterpret_cast<MClueEditData*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	auto pParent = data->m_pParent;

	switch (uMsg) {
	case WM_GETDLGCODE:
		// メッセージループのIsDialogMessageがTabを先に処理してしまわないよう、
		// Tabはこの入力欄自身が受け取る(WM_KEYDOWNでMoveTabFocusを呼ぶ)。
		return ::CallWindowProc(data->m_fnOldWndProc, hwnd, uMsg, wParam, lParam) | DLGC_WANTTAB;

	case WM_CHAR:
		if (wParam == L'\t') { // Tabが押された？
			return 0; // 無視する。
		}
		if (wParam == L'\r' || wParam == L'\n') {
			// 改行が押された。必要ならばカギを更新する。
			if (pParent->IsModified())
				pParent->UpdateHintData();
			::SendMessageW(hwnd, EM_SETMODIFY, FALSE, 0);
			return 0;
		}
		return ::CallWindowProc(data->m_fnOldWndProc, hwnd, uMsg, wParam, lParam);

	case WM_SETFOCUS: // フォーカスを得た。
		if (wParam) {
			// フォーカスを失うコントロールの選択を解除する。
			HWND hwndLoseFocus = HWND(wParam);
			::SendMessageW(hwndLoseFocus, EM_SETSEL, 0, 0);
		}
		// ハイライト。
		{
			bool found = false, vertical = false;
			size_t i = 0;
			if (!found) {
				assert(pParent->m_ahwndVertEdits.size() == pParent->m_vVertInfo.size());
				for (auto& edit : pParent->m_ahwndVertEdits) {
					if (edit == hwnd) {
						found = true;
						vertical = true;
						break;
					}
					++i;
				}
			}
			if (!found) {
				i = 0;
				assert(pParent->m_ahwndHorzEdits.size() == pParent->m_vHorzInfo.size());
				for (auto& edit : pParent->m_ahwndHorzEdits) {
					if (edit == hwnd) {
						found = true;
						vertical = false;
						break;
					}
					++i;
				}
			}
			if (found) {
				const auto number = (vertical ? pParent->m_vVertInfo[i].m_number : pParent->m_vHorzInfo[i].m_number);
				PostMessageW(xg_hMainWnd, XGWM_HIGHLIGHT1, TRUE, MAKELPARAM(number, vertical));
			}
		}

		// フォーカスのあるコントロールが見えるように移動する。
		pParent->m_svHintsScrollView.EnsureCtrlVisible(hwnd);

		// フォーカスを失うコントロールを再描画する。
		if (wParam)
			::InvalidateRect(HWND(wParam), nullptr, TRUE);

		return ::CallWindowProc(data->m_fnOldWndProc, hwnd, uMsg, wParam, lParam);

	case WM_KILLFOCUS:  // フォーカスを失った。
		// ヒントに更新があれば、データを更新し、レイアウトを調整する。
		if (pParent->IsModified()) {
			pParent->UpdateHintData();
			::PostMessageW(*pParent, WM_SIZE, 0, 0);
		}

		// ハイライトを当てる。
		PostMessageW(xg_hMainWnd, XGWM_HIGHLIGHT1, TRUE, MAKELPARAM(-1, false));

		// フォーカスを失うコントロールを再描画する。
		if (wParam)
			::InvalidateRect(HWND(wParam), nullptr, TRUE);

		return ::CallWindowProc(data->m_fnOldWndProc, hwnd, uMsg, wParam, lParam);

	case WM_KEYDOWN:
		if (wParam == VK_RETURN) {
			::PostMessageW(*pParent, WM_SIZE, 0, 0);
			::SetFocus(xg_hMainWnd);
			break;
		}

		// Ctrl+L
		if (wParam == L'L' && ::GetKeyState(VK_CONTROL) < 0 &&
			::GetKeyState(VK_SHIFT) >= 0 && ::GetKeyState(VK_MENU) >= 0)
		{
			PostMessage(xg_hMainWnd, WM_COMMAND, ID_SHOWHIDEHINTS, 0);
			break;
		}

		if (wParam == VK_TAB) {
			pParent->MoveTabFocus(hwnd, ::GetAsyncKeyState(VK_SHIFT) < 0);
			break;
		}

		if (wParam == VK_PRIOR || wParam == VK_NEXT) {
			HWND hwndParent = ::GetParent(hwnd);
			::SendMessageW(hwndParent, uMsg, wParam, lParam);
			break;
		}

		if (wParam == VK_F6) {
			if (::GetAsyncKeyState(VK_SHIFT) < 0)
				::SendMessageW(xg_hMainWnd, WM_COMMAND, ID_PANEPREV, 0);
			else
				::SendMessageW(xg_hMainWnd, WM_COMMAND, ID_PANENEXT, 0);
			break;
		}

		return ::CallWindowProc(data->m_fnOldWndProc, hwnd, uMsg, wParam, lParam);

	case WM_NCDESTROY:
		fn = data->m_fnOldWndProc;
		::LocalFree(data);
		return ::CallWindowProc(fn, hwnd, uMsg, wParam, lParam);

	case WM_MOUSEWHEEL:
		{
			HWND hwndParent = ::GetParent(hwnd);
			::SendMessageW(hwndParent, uMsg, wParam, lParam);
		}
		break;

	default:
		return ::CallWindowProc(data->m_fnOldWndProc, hwnd, uMsg, wParam, lParam);
	}
	return 0;
}

void MCluesWnd::DestroyArray(std::vector<HWND>& ahwndCtrls) {
	for (HWND& hwndCtrl : ahwndCtrls) {
		DestroyCtrl(hwndCtrl);
	}
	ahwndCtrls.clear();
}

void MCluesWnd::DestroyCtrl(HWND& hwndCtrl) {
	if (hwndCtrl) {
		::DestroyWindow(hwndCtrl);
		hwndCtrl = nullptr;
	}
}

void MCluesWnd::DestroyControls() {
	DestroyCtrl(m_hwndVertCaptionStatic);
	DestroyCtrl(m_hwndHorzCaptionStatic);
	DestroyArray(m_ahwndVertStatics);
	DestroyArray(m_ahwndVertEdits);
	DestroyArray(m_ahwndHorzStatics);
	DestroyArray(m_ahwndHorzEdits);
	m_svHintsScrollView.clear();
	m_hwndHighlightVertEdit = nullptr; // 所有権はない。
	m_hwndHighlightHorzEdit = nullptr; // 所有権はない。
}

BOOL MCluesWnd::CreateControls(HWND hwnd) {
	HWND hwndCtrl;

	// タテのカギのタイトル。
	DWORD style = WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_NOTIFY | SS_CENTER | SS_CENTERIMAGE;
	hwndCtrl = ::CreateWindowW(TEXT("STATIC"), XgIsUserJapanese() ? L"【 タテのカギ 】" : L"** DOWN **", style, 0, 0, 0, 0, hwnd, nullptr, xg_hInstance, nullptr);
	if (hwndCtrl == nullptr)
		return FALSE;
	m_hwndVertCaptionStatic = hwndCtrl;
	::SendMessageW(hwndCtrl, WM_SETFONT, WPARAM(m_hCaptionFont ? m_hCaptionFont : ::GetStockObject(SYSTEM_FIXED_FONT)), TRUE);

	// ヨコのカギのタイトル。
	style = WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_NOTIFY | SS_CENTER | SS_CENTERIMAGE;
	hwndCtrl = ::CreateWindowW(TEXT("STATIC"), XgIsUserJapanese() ? L"【 ヨコのカギ 】" : L"** ACROSS **", style, 0, 0, 0, 0, hwnd, nullptr, xg_hInstance, nullptr);
	if (hwndCtrl == nullptr)
		return FALSE;
	m_hwndHorzCaptionStatic = hwndCtrl;
	::SendMessageW(hwndCtrl, WM_SETFONT, WPARAM(m_hCaptionFont ? m_hCaptionFont : ::GetStockObject(SYSTEM_FIXED_FONT)), TRUE);

	MClueEditData *data;
	WCHAR sz[256];

	// タテのカギについて。
	for (const auto& hint : m_vVertInfo) {
		// 左側のラベルを作成。
		StringCchPrintfW(sz, _countof(sz), XgIsUserJapanese() ? L" タテ%d " : L" D%d ", hint.m_number);
		style = WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_NOPREFIX | SS_NOTIFY | SS_CENTERIMAGE;
		hwndCtrl = ::CreateWindowW(TEXT("STATIC"), sz, style, 0, 0, 0, 0, hwnd, nullptr, xg_hInstance, nullptr);
		assert(hwndCtrl);
		::SendMessageW(hwndCtrl, WM_SETFONT, WPARAM(m_hCluesFont), TRUE);
		::SetWindowLongPtrW(hwndCtrl, GWLP_USERDATA, MAKELONG(hint.m_number, TRUE));
		if (hwndCtrl == nullptr)
			return FALSE;
		m_ahwndVertStatics.emplace_back(hwndCtrl);

		// テキストボックス（EDITコントロール）を追加。
		style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | ES_AUTOVSCROLL | ES_MULTILINE;
		hwndCtrl = ::CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), m_word2clue[hint.m_word].c_str(), style, 0, 0, 0, 0, hwnd, nullptr, xg_hInstance, nullptr);
		assert(hwndCtrl);
		::SendMessageW(hwndCtrl, WM_SETFONT, WPARAM(m_hCluesFont), TRUE);
		if (hwndCtrl == nullptr)
			return FALSE;
		data = (MClueEditData*)(::LocalAlloc(LMEM_FIXED, sizeof(MClueEditData)));
		data->m_fVert = true;
		data->m_fnOldWndProc = WNDPROC(::SetWindowLongPtrW(hwndCtrl, GWLP_WNDPROC, LONG_PTR(XgHintEditWndProc)));
		data->m_pParent = this;
		::SetWindowLongPtrW(hwndCtrl, GWLP_USERDATA, LONG_PTR(data));
		m_ahwndVertEdits.emplace_back(hwndCtrl);
	}

	// ヨコのカギについて。
	for (const auto& hint : m_vHorzInfo) {
		// 左側のラベルを作成。
		StringCchPrintfW(sz, _countof(sz), XgIsUserJapanese() ? L" ヨコ%d " : L" A%d ", hint.m_number);
		style = WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_NOPREFIX | SS_NOTIFY | SS_CENTERIMAGE;
		hwndCtrl = ::CreateWindowW(TEXT("STATIC"), sz, style, 0, 0, 0, 0, hwnd, nullptr, xg_hInstance, nullptr);
		assert(hwndCtrl);
		::SendMessageW(hwndCtrl, WM_SETFONT, WPARAM(m_hCluesFont),  TRUE);
		::SetWindowLongPtrW(hwndCtrl, GWLP_USERDATA, MAKELONG(hint.m_number, FALSE));
		if (hwndCtrl == nullptr)
			return FALSE;
		m_ahwndHorzStatics.emplace_back(hwndCtrl);

		// テキストボックス（EDITコントロール）を追加。
		style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | ES_AUTOVSCROLL | ES_MULTILINE;
		hwndCtrl = ::CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), m_word2clue[hint.m_word].c_str(), style, 0, 0, 0, 0, hwnd, nullptr, xg_hInstance, nullptr);
		assert(hwndCtrl);
		::SendMessageW(hwndCtrl, WM_SETFONT, WPARAM(m_hCluesFont), TRUE);
		if (hwndCtrl == nullptr)
			return FALSE;
		data = static_cast<MClueEditData*>(::LocalAlloc(LMEM_FIXED, sizeof(MClueEditData)));
		data->m_fVert = false;
		data->m_fnOldWndProc = WNDPROC(::SetWindowLongPtrW(hwndCtrl, GWLP_WNDPROC, LONG_PTR(XgHintEditWndProc)));
		data->m_pParent = this;
		::SetWindowLongPtrW(hwndCtrl, GWLP_USERDATA, LONG_PTR(data));
		m_ahwndHorzEdits.emplace_back(hwndCtrl);
	}

	return TRUE;
}

// スクロール領域を作成する。
BOOL MCluesWnd::CreateScrollPane(HWND hwnd) {
	if (m_hwndScroll)
		return TRUE;

	WNDCLASSW wc = {};
	if (!::GetClassInfoW(xg_hInstance, XG_CLUES_SCROLL_PANE_CLASS, &wc)) {
		wc.lpfnWndProc = XgCluesScrollPaneProc;
		wc.hInstance = xg_hInstance;
		wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
		wc.hbrBackground = ::GetSysColorBrush(COLOR_WINDOW);
		wc.lpszClassName = XG_CLUES_SCROLL_PANE_CLASS;
		if (!::RegisterClassW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
			return FALSE;
	}

	// WS_EX_CONTROLPARENT: IsDialogMessage / Tab 巡回がスクロール内の EDIT まで到達するため必須。
	// （フローティング時に Tab でフォーカスが移らない原因になる）
	m_hwndScroll = ::CreateWindowExW(WS_EX_CONTROLPARENT, XG_CLUES_SCROLL_PANE_CLASS, nullptr,
		WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_VSCROLL,
		0, 0, 0, 0, hwnd, nullptr, xg_hInstance, nullptr);
	return m_hwndScroll != nullptr;
}

// WM_CREATE
BOOL MCluesWnd::OnCreate(HWND hwnd, LPCREATESTRUCT /*lpCreateStruct*/) {
	// 初期化。
	m_ahwndVertStatics.clear();
	m_ahwndVertEdits.clear();
	m_ahwndHorzStatics.clear();
	m_ahwndHorzEdits.clear();
	if (!CreateScrollPane(hwnd))
		return FALSE;
	m_svHintsScrollView.SetParent(m_hwndScroll);
	m_svHintsScrollView.ShowScrollBars(FALSE, TRUE);
	m_hwndHighlightVertEdit = m_hwndHighlightHorzEdit = nullptr;

	if (m_hCluesFont)
		::DeleteObject(m_hCluesFont);
	m_hCluesFont = ::CreateFontIndirectW(&m_lfCluesLogFont);
	if (m_hCluesFont == nullptr)
		m_hCluesFont = HFONT(::GetStockObject(DEFAULT_GUI_FONT));

	// カギのタイトル用に SYSTEM_FIXED_FONT を太字にしたフォントを用意する。
	if (m_hCaptionFont)
		::DeleteObject(m_hCaptionFont);
	{
		LOGFONTW lf = {};
		::GetObjectW(::GetStockObject(SYSTEM_FIXED_FONT), sizeof(lf), &lf);
		lf.lfWeight = FW_BOLD;
		m_hCaptionFont = ::CreateFontIndirectW(&lf);
		if (m_hCaptionFont == nullptr)
			m_hCaptionFont = HFONT(::GetStockObject(SYSTEM_FIXED_FONT));
	}

	if (m_bDocked && !CreateDockControls(hwnd))
		return FALSE;
	if (!CreateControls(m_hwndScroll))
		return FALSE;

	// 再配置。
	::PostMessageW(hwnd, WM_SIZE, 0, 0);
	return TRUE;
}

// WM_DESTROY
void MCluesWnd::OnDestroy(HWND hwnd) {
	UpdateHintData();
	DestroyDockPreview();
	if (m_hwndDockPreview) {
		::DestroyWindow(m_hwndDockPreview);
		m_hwndDockPreview = nullptr;
	}

	// 現在の位置とサイズを保存する。
	MRect rc;
	::GetWindowRect(hwnd, &rc);
	if (!m_bDocked) {
		m_nWindowX = rc.left;
		m_nWindowY = rc.top;
		m_nWindowCX = rc.Width();
		m_nWindowCY = rc.Height();
	}

	DestroyDockControls();
	DestroyControls();
	m_hwndScroll = nullptr; // 子ウィンドウなので親と一緒に破棄される。

	::DeleteObject(m_hCluesFont);
	m_hCluesFont = nullptr;
	if (m_hCaptionFont) {
		::DeleteObject(m_hCaptionFont);
		m_hCaptionFont = nullptr;
	}

	if (m_bDocked && m_hwndOwner)
		::PostMessageW(m_hwndOwner, WM_SIZE, 0, 0);

	if (m_bTest)
		PostQuitMessage(0);

	::SetForegroundWindow(xg_hMainWnd);
}

// WM_COMMAND
void MCluesWnd::OnCommand(HWND hwnd, int id, HWND hwndCtl, UINT codeNotify) noexcept {
	if (id == XG_CLUES_DOCK_FLOAT_ID) {
		SetDocked(FALSE);
		return;
	}
	if (id == XG_CLUES_DOCK_CLOSE_ID) {
		// ドッキング中だと、フォーカスを持つボタンごと消えてフォーカスがNULLになる。
		const HWND hwndOwner = m_hwndOwner;
		::DestroyWindow(hwnd);
		if (hwndOwner && ::IsWindow(hwndOwner) && !::GetFocus())
			::SetFocus(hwndOwner);
		return;
	}
	if (id == ID_JUMPNUMBER) {
		PostMessageW(GetParent(hwnd), WM_COMMAND, id, 0);
		return;
	}
	if (codeNotify == STN_CLICKED) {
		for (size_t i = 0; i < m_ahwndVertStatics.size(); ++i) {
			if (m_ahwndVertStatics[i] == hwndCtl) {
				::SendMessageW(m_ahwndVertEdits[i], EM_SETSEL, 0, -1);
				::SetFocus(m_ahwndVertEdits[i]);
				return;
			}
		}
		for (size_t j = 0; j < m_ahwndHorzStatics.size(); ++j) {
			if (m_ahwndHorzStatics[j] == hwndCtl) {
				::SendMessageW(m_ahwndHorzEdits[j], EM_SETSEL, 0, -1);
				::SetFocus(m_ahwndHorzEdits[j]);
				return;
			}
		}
	}
}

// WM_KEYDOWN / WM_KEYUP
void MCluesWnd::OnKey(HWND hwnd, UINT vk, BOOL fDown, int cRepeat, UINT flags) noexcept {
	if (!fDown)
		return;

	// Ctrl+L
	if (vk == L'L' && ::GetKeyState(VK_CONTROL) < 0 &&
		::GetKeyState(VK_SHIFT) >= 0 && ::GetKeyState(VK_MENU) >= 0)
	{
		PostMessage(xg_hMainWnd, WM_COMMAND, ID_SHOWHIDEHINTS, 0);
		return;
	}

	switch (vk) {
	case VK_PRIOR:
		::PostMessageW(hwnd, WM_VSCROLL, MAKELPARAM(SB_PAGEUP, 0), 0);
		break;

	case VK_NEXT:
		::PostMessageW(hwnd, WM_VSCROLL, MAKELPARAM(SB_PAGEDOWN, 0), 0);
		break;

	case VK_TAB:
		// Shift+Tabなら最後の入力欄、Tabなら最初の入力欄へ。
		// フローティング時も入力欄へ確実にフォーカスする。
		FocusClueEdge(::GetAsyncKeyState(VK_SHIFT) < 0, FALSE);
		break;

	case VK_F6:
		if (::GetAsyncKeyState(VK_SHIFT) < 0)
			::SendMessageW(xg_hMainWnd, WM_COMMAND, ID_PANEPREV, 0);
		else
			::SendMessageW(xg_hMainWnd, WM_COMMAND, ID_PANENEXT, 0);
		break;

	default:
		break;
	}
}

// WM_VSCROLL
void MCluesWnd::OnVScroll(HWND /*hwnd*/, HWND /*hwndCtl*/, UINT code, int pos) noexcept {
	m_svHintsScrollView.Scroll(SB_VERT, code, pos);
}

// WM_GETMINMAXINFO
void MCluesWnd::OnGetMinMaxInfo(HWND hwnd, LPMINMAXINFO lpMinMaxInfo) noexcept {
	lpMinMaxInfo->ptMinTrackSize.x = XG_CLUES_DOCK_MIN_WIDTH;
	lpMinMaxInfo->ptMinTrackSize.y = 128;
}

// ズーム。
void MCluesWnd::OnZoom(HWND hwnd, BOOL bZoomIn) {
	// フォント情報を取得。
	LOGFONTW *plf = &m_lfCluesLogFont;
	LONG height = labs(plf->lfHeight);
	if (height == 0)
		height = 12;
	HDC hdc = ::CreateCompatibleDC(nullptr);
	INT pointsize = MulDiv(height, 72, ::GetDeviceCaps(hdc, LOGPIXELSY));

	// ズームに応じて、フォントサイズを増減。
	if (bZoomIn)
		pointsize += 1;
	else
		pointsize -= 1;

	// 大きすぎない。小さすぎない。
	if (pointsize > 30)
		pointsize = 30;
	if (pointsize < 6)
		pointsize = 6;

	// フォント設定を更新。
	m_lfCluesLogFont.lfHeight = MulDiv(pointsize, ::GetDeviceCaps(hdc, LOGPIXELSY), 72);
	::DeleteDC(hdc);

	// フォントを再作成。
	if (m_hCluesFont)
		::DeleteObject(m_hCluesFont);
	m_hCluesFont = ::CreateFontIndirectW(&m_lfCluesLogFont);

	// フォントをセット。ここでは再描画しない。
	for (auto hwndCtrl : m_ahwndVertStatics)
		SetWindowFont(hwndCtrl, m_hCluesFont, FALSE);
	for (auto hwndCtrl : m_ahwndVertEdits)
		SetWindowFont(hwndCtrl, m_hCluesFont, FALSE);
	for (auto hwndCtrl : m_ahwndHorzStatics)
		SetWindowFont(hwndCtrl, m_hCluesFont, FALSE);
	for (auto hwndCtrl : m_ahwndHorzEdits)
		SetWindowFont(hwndCtrl, m_hCluesFont, FALSE);

	// 再配置してから、まとめて再描画する。
	// (WM_SETREDRAWで止めると子が非表示扱いになり、スクロール範囲を計算できない)
	::SendMessageW(hwnd, WM_SIZE, 0, 0);
	::RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

// WM_MOUSEWHEEL
void __fastcall MCluesWnd::OnMouseWheel(HWND hwnd, int xPos, int yPos, int zDelta, UINT fwKeys) {
	m_nWheelDelta += zDelta;
	const INT nDetents = m_nWheelDelta / WHEEL_DELTA;
	m_nWheelDelta %= WHEEL_DELTA;
	const INT nCount = (nDetents < 0) ? -nDetents : nDetents;
	for (INT i = 0; i < nCount; ++i) {
		const BOOL bDown = (nDetents < 0);
		if (fwKeys & MK_CONTROL) {
			OnZoom(hwnd, !bDown);
		} else {
			::PostMessageW(hwnd, WM_VSCROLL,
				MAKEWPARAM(bDown ? SB_LINEDOWN : SB_LINEUP, 0), 0);
		}
	}
}

// WM_CONTEXTMENU
void MCluesWnd::OnContextMenu(HWND hwnd, HWND hwndContext, UINT xPos, UINT yPos) noexcept {
	// タイトルバーなどの非クライアント領域の右クリックは、既定の処理(システムメニュー)に任せる。
	if (hwndContext == hwnd && INT(xPos) != -1) {
		const LRESULT hit = ::SendMessageW(hwnd, WM_NCHITTEST, 0,
			MAKELPARAM(INT(xPos) & 0xFFFF, INT(yPos) & 0xFFFF));
		if (hit != HTCLIENT) {
			::DefWindowProcW(hwnd, WM_CONTEXTMENU, WPARAM(hwnd),
				MAKELPARAM(INT(xPos) & 0xFFFF, INT(yPos) & 0xFFFF));
			return;
		}
	}

	// ヘッダーのボタン上では「ウィンドウに戻す」「閉じる」のメニューを出す。
	if (m_bDocked && hwndContext &&
		(hwndContext == m_hwndDockFloatButton || hwndContext == m_hwndDockCloseButton))
	{
		INT x = INT(xPos), y = INT(yPos);
		if (x == -1 && y == -1) { // キーボードから。
			RECT rcBtn;
			::GetWindowRect(hwndContext, &rcBtn);
			x = rcBtn.left;
			y = rcBtn.bottom;
		}
		ShowDockContextMenu(x, y);
		return;
	}

	WCHAR szClass[8];
	szClass[0] = 0;
	GetClassNameW(hwndContext, szClass, _countof(szClass));
	if (lstrcmpiW(szClass, L"EDIT") == 0)
		return;
	BOOL bStatic = (lstrcmpiW(szClass, L"STATIC") == 0);

	// メニューを読み込む。
	HMENU hMenu = LoadMenuW(xg_hInstance, MAKEINTRESOURCEW(2));
	HMENU hSubMenu = GetSubMenu(hMenu, 1);

	// スタティックでなければ、番号ジャンプのメニュー項目を削除する。
	LONG nData = (LONG)::GetWindowLongPtrW(hwndContext, GWLP_USERDATA);
	m_nNumber = LOWORD(nData);
	m_bVert = HIWORD(nData);
	if (!bStatic || !m_nNumber)
		DeleteMenu(hSubMenu, ID_JUMPNUMBER, MF_BYCOMMAND);

	if (!m_nNumber) {
		DeleteMenu(hSubMenu, ID_CLEARTHISCLUE, MF_BYCOMMAND);
		DeleteMenu(hSubMenu, ID_GENERATEHINT, MF_BYCOMMAND);
		DeleteMenu(hSubMenu, ID_JUMPNUMBER, MF_BYCOMMAND);
		DeleteMenu(hSubMenu, ID_EXPLAINTHISCLUE, MF_BYCOMMAND);
	}

	// スタティックなら色を変える。
	if (bStatic) {
		m_hwndTrackMenuOn = hwndContext;
		::InvalidateRect(hwndContext, nullptr, TRUE);
	}

	// 右クリックメニューを表示する。
	::SetForegroundWindow(hwnd);
	constexpr auto flags = TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_RETURNCMD;
	const auto nCmd = ::TrackPopupMenu(hSubMenu, flags, xPos, yPos, 0, hwnd, nullptr);

	// 色を戻す。
	if (bStatic) {
		m_hwndTrackMenuOn = nullptr;
		::InvalidateRect(hwndContext, nullptr, TRUE);
	}

	::PostMessageW(hwnd, WM_NULL, 0, 0);

	if (nCmd != 0) {
		PostMessageW(xg_hMainWnd, WM_COMMAND, nCmd, 0);
	}

	::DestroyMenu(hMenu);
}

// 位置情報を調整する。
// キャンバスウィンドウの左右のうち、作業領域とのマージンが大きい側に隣接して配置する。
void MCluesWnd::AdjustPosInfo() {
	// 基準はキャンバスウィンドウ。無ければメインウィンドウで代用する。
	HWND hwndBase = (m_hwndCanvas && ::IsWindow(m_hwndCanvas)) ? m_hwndCanvas : xg_hMainWnd;
	if (!hwndBase)
		return;

	// キャンバスの画面座標での矩形(ウィンドウ全体)。
	RECT rcCanvas;
	::GetWindowRect(hwndBase, &rcCanvas);

	HMONITOR hMon = ::MonitorFromWindow(hwndBase, MONITOR_DEFAULTTONEAREST);
	MONITORINFO info = { sizeof(info) };
	RECT rcWork;
	if (::GetMonitorInfoW(hMon, &info))
		rcWork = info.rcWork;
	else
		::SystemParametersInfo(SPI_GETWORKAREA, 0, &rcWork, 0);

	// キャンバスの左右のマージン。
	const INT marginLeft = rcCanvas.left - rcWork.left;
	const INT marginRight = rcWork.right - rcCanvas.right;

	// マージンが大きい側に隣接させる(同じなら右)。
	INT x;
	if (marginRight >= marginLeft)
		x = rcCanvas.right;
	else
		x = rcCanvas.left - m_nWindowCX;

	// 収まらない場合は作業領域内に収める(キャンバスに重なることがある)。
	if (x + m_nWindowCX > rcWork.right)
		x = rcWork.right - m_nWindowCX;
	if (x < rcWork.left)
		x = rcWork.left;

	// 縦はキャンバスの上端に合わせ、作業領域内に収める。
	INT y = rcCanvas.top;
	if (y + m_nWindowCY > rcWork.bottom)
		y = rcWork.bottom - m_nWindowCY;
	if (y < rcWork.top)
		y = rcWork.top;

	m_nWindowX = x;
	m_nWindowY = y;
}

LRESULT CALLBACK
MCluesWnd::WindowProcDx(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	switch (uMsg) {
	HANDLE_MSG(hWnd, WM_CREATE, OnCreate);
	HANDLE_MSG(hWnd, WM_DESTROY, OnDestroy);
	HANDLE_MSG(hWnd, WM_SIZE, OnSize);
	HANDLE_MSG(hWnd, WM_VSCROLL, OnVScroll);
	HANDLE_MSG(hWnd, WM_KEYDOWN, OnKey);
	HANDLE_MSG(hWnd, WM_KEYUP, OnKey);
	HANDLE_MSG(hWnd, WM_COMMAND, OnCommand);
	HANDLE_MSG(hWnd, WM_MOUSEWHEEL, OnMouseWheel);
	HANDLE_MSG(hWnd, WM_GETMINMAXINFO, OnGetMinMaxInfo);
	HANDLE_MSG(hWnd, WM_CONTEXTMENU, OnContextMenu);
	HANDLE_MSG(hWnd, WM_CTLCOLOREDIT, OnCtlColor);
	HANDLE_MSG(hWnd, WM_CTLCOLORSTATIC, OnCtlColor);
	case XGWM_FOCUS_FIRST_CLUE:
		return FocusClueEdge(wParam != 0, lParam != 0);
	case WM_DRAWITEM:
		if (wParam == XG_CLUES_DOCK_FLOAT_ID || wParam == XG_CLUES_DOCK_CLOSE_ID) {
			DrawDockButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
			return TRUE;
		}
		break;
	case WM_NCRBUTTONUP:
		// ヘッダー(疑似タイトルバー)の右クリック。
		if (m_bDocked && wParam == HTCAPTION) {
			ShowDockContextMenu(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
			return 0;
		}
		break;
	case WM_SYSCOMMAND:
		switch (wParam & 0xFFF0) {
		case XG_CLUES_SC_DOCK_LEFT:
		case XG_CLUES_SC_DOCK_RIGHT:
			if (!m_bDocked && m_hwndOwner) {
				m_bDockLeft = ((wParam & 0xFFF0) == XG_CLUES_SC_DOCK_LEFT);
				SetDocked(TRUE);
			}
			return 0;
		}
		break;
	case WM_PAINT:
		if (m_bDocked) {
			PaintDockHeader(hWnd);
			return 0;
		}
		break;
	case WM_NCHITTEST:
		if (m_bDocked) {
			POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			::ScreenToClient(hWnd, &pt);
			RECT rcClient;
			::GetClientRect(hWnd, &rcClient);
			if (pt.y >= 0 && pt.y < XG_CLUES_DOCK_HEADER_HEIGHT &&
				pt.x >= 0 && pt.x < rcClient.right - 58)
				return HTCAPTION;
		}
		break;
	case WM_NCLBUTTONDOWN:
		if (m_bDocked && wParam == HTCAPTION) {
			RECT rcDocked;
			::GetWindowRect(hWnd, &rcDocked);
			const INT cursorX = GET_X_LPARAM(lParam);
			const INT cursorY = GET_Y_LPARAM(lParam);
			if (!SetDocked(FALSE))
				return 0;
			const INT frame = ::GetSystemMetrics(SM_CXSIZEFRAME);
			const INT maxOffset = (std::max)(frame, m_nWindowCX - frame -
				::GetSystemMetrics(SM_CXSMSIZE));
			const INT offsetX = (std::max)(frame, (std::min)(maxOffset,
				INT(cursorX - rcDocked.left)));
			const INT offsetY = ::GetSystemMetrics(SM_CYSIZEFRAME) +
				::GetSystemMetrics(SM_CYSMCAPTION) / 2;
			::SetWindowPos(hWnd, nullptr, cursorX - offsetX, cursorY - offsetY, 0, 0,
				SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
			m_bTitleDrag = TRUE;
			return ::DefWindowProcW(hWnd, uMsg, wParam, lParam);
		}
		if (!m_bDocked && wParam == HTCAPTION)
			m_bTitleDrag = TRUE;
		break;
	case WM_NCLBUTTONDBLCLK:
		if (wParam == HTCAPTION) {
			SetDocked(!m_bDocked);
			return 0;
		}
		break;
	case WM_MOVING:
		if (m_bTitleDrag && !m_bDocked && m_hwndOwner)
			UpdateDockPreview(*reinterpret_cast<const RECT*>(lParam));
		break;
	case WM_EXITSIZEMOVE:
		if (m_bTitleDrag && !m_bDocked && m_hwndOwner) {
			m_bTitleDrag = FALSE;
			DestroyDockPreview();
			RECT rcWnd, rcPreview;
			::GetWindowRect(hWnd, &rcWnd);
			const INT candidate = GetDockCandidate(rcWnd, rcPreview);
			if (candidate) {
				m_bDockLeft = (candidate < 0);
				SetDocked(TRUE);
			} else {
				m_nWindowX = rcWnd.left;
				m_nWindowY = rcWnd.top;
				m_nWindowCX = (std::max)(INT(rcWnd.right - rcWnd.left), XG_CLUES_DOCK_MIN_WIDTH);
				m_nWindowCY = (std::max)(INT(rcWnd.bottom - rcWnd.top), 128);
			}
			return 0;
		}
		// 枠ドラッグによるリサイズ後も、フローティングサイズを記憶する。
		if (!m_bDocked) {
			RECT rcWnd;
			::GetWindowRect(hWnd, &rcWnd);
			m_nWindowX = rcWnd.left;
			m_nWindowY = rcWnd.top;
			m_nWindowCX = (std::max)(INT(rcWnd.right - rcWnd.left), XG_CLUES_DOCK_MIN_WIDTH);
			m_nWindowCY = (std::max)(INT(rcWnd.bottom - rcWnd.top), 128);
		}
		m_bTitleDrag = FALSE;
		DestroyDockPreview();
		break;
	case WM_ERASEBKGND:
		if (m_bDocked)
			return TRUE;
		break;
	default:
		break;
	}
	return ::DefWindowProcW(hWnd, uMsg, wParam, lParam);
}

// 単体テスト。
void MCluesWnd::UnitTest() {
	std::vector<MPlaceInfo> vHorzInfo = {
		{ 0, 0, L"単語１", 1 },
		{ 1, 0, L"単語２", 2 },
		{ 1, 2, L"単語３", 3 },
	};
	std::vector<MPlaceInfo> vVertInfo = {
		{ 0, 0, L"単語４", 1 },
		{ 0, 1, L"単語５", 2 },
		{ 1, 2, L"単語６", 3 },
		{ 0, 3, L"単語７", 4 },
	};
	MStringMapW word2clue = {
		{ L"単語１", L"これはテストです１" },
		{ L"単語２", L"これはテストです２" },
		{ L"単語３", L"これはテストです３" },
		{ L"単語４", L"これはテストです４" },
		{ L"単語５", L"これはテストです５" },
		{ L"単語６", L"これはテストです６" },
		{ L"単語７", L"これはテストです７" },
	};
	LOGFONT lfUIFont;
    GetObjectW(GetStockFont(DEFAULT_GUI_FONT), sizeof(lfUIFont), &lfUIFont);

	MCluesWnd clues_wnd(vHorzInfo, vVertInfo, word2clue, lfUIFont);
	clues_wnd.m_bTest = TRUE;

	BOOL ret = clues_wnd.CreateDx(nullptr);
	assert(ret);

	MSG msg;
	while (GetMessageW(&msg, nullptr, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	for (auto& pair : word2clue) {
		PrintfW(L"%s --> %s\n", pair.first.c_str(), pair.second.c_str());
	}
}
