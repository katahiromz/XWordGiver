// MCluesWnd.h --- [ヒント]ウィンドウ
// Author: katahiromz
// License: MIT

#pragma once

#include "MWindowBase.h"
#include "MScrollView.h"

#define XGWM_HIGHLIGHT1 (WM_APP + 200)
#define XGWM_FOCUS_FIRST_CLUE (WM_APP + 201) // 最初(wParam!=0なら最後)のヒント入力欄にフォーカスする。lParam!=0ならヘッダーのボタンも含めたTab順の端。
#define XGWM_CYCLE_DOCKED_FOCUS (WM_APP + 202) // ドッキング中のペインを巡回。wParam!=0 なら逆方向(Shift+Tab)。

constexpr INT XG_CLUES_DOCK_SPLITTER_WIDTH = 6;
constexpr INT XG_CLUES_DOCK_MIN_WIDTH = 120;
constexpr INT XG_CLUES_DOCK_DEFAULT_WIDTH = 220;
// ドッキング候補が出る、キャンバスの左右の端からのマウス ポインタ範囲(96DPI時のピクセル数)。
constexpr INT XG_CLUES_DOCK_SNAP_BAND = 100;

class MCluesWnd : public MWindowBase {
public:
	std::vector<MPlaceInfo>& m_vHorzInfo;
	std::vector<MPlaceInfo>& m_vVertInfo;
	MStringMapW& m_word2clue;
	LOGFONT& m_lfCluesLogFont;
	BOOL m_bTest = FALSE;

	// ヒントウィンドウのスクロールビュー。
	MScrollView			m_svHintsScrollView;
	// ヒントウィンドウのUIフォント。
	HFONT				m_hCluesFont = nullptr;
	INT					m_nWheelDelta = 0;

	// ヒントのコントロールを載せるスクロール領域(ヘッダーの下)。所有権あり。
	HWND				m_hwndScroll = nullptr;

	// 縦のカギのコントロール群。
	HWND				m_hwndVertCaptionStatic = nullptr; // 所有権あり。
	std::vector<HWND>   m_ahwndVertStatics; // 所有権あり。
	std::vector<HWND>   m_ahwndVertEdits; // 所有権あり。

	// 横のカギのコントロール群。
	HWND				m_hwndHorzCaptionStatic = nullptr; // 所有権あり。
	std::vector<HWND>   m_ahwndHorzStatics; // 所有権あり。
	std::vector<HWND>   m_ahwndHorzEdits; // 所有権あり。

	// ヒントウィンドウの位置とサイズ。
	INT m_nWindowX = CW_USEDEFAULT;
    INT m_nWindowY = CW_USEDEFAULT;
	INT m_nWindowCX = 220;
	INT m_nWindowCY = 450;
	BOOL m_bDocked = TRUE;
	BOOL m_bDockLeft = FALSE;
	BOOL m_bTitleDrag = FALSE;
	BOOL m_bDockWidthDrag = FALSE;
	INT m_nDockWidth = XG_CLUES_DOCK_DEFAULT_WIDTH;
	INT m_nSplitterDragOffset = 0;
	HWND m_hwndOwner = nullptr;
	HWND m_hwndDockSplitter = nullptr;
	HWND m_hwndDockPreview = nullptr;
	BOOL m_bDockPreviewVisible = FALSE;
	RECT m_rcDockPreview = {};
	HWND m_hwndDockFloatButton = nullptr;
	HWND m_hwndDockCloseButton = nullptr;
	HWND m_hwndDockTooltip = nullptr;   // ヘッダーのボタンのツールチップ。所有権あり。
	HWND m_hwndDockHot = nullptr;       // マウスが乗っているヘッダーのボタン。所有権はない。
	MStringW m_strDockFloatTip;         // ツールチップの文字列(ツールチップが参照するので保持する)。
	MStringW m_strDockCloseTip;

	// ハイライト。
	HWND m_hwndHighlightVertEdit = nullptr; // m_ahwndVertEdits内部を指す。所有権はない。
	HWND m_hwndHighlightHorzEdit = nullptr; // m_ahwndHorzEdits内部を指す。所有権はない。

	// ジャンプ先番号。
	INT m_nNumber = 0;
	BOOL m_bVert = FALSE;
	HWND m_hwndTrackMenuOn = nullptr;

	// 配置の基準にするキャンバスウィンドウ。所有権はない。
	HWND m_hwndCanvas = nullptr;

	MCluesWnd(std::vector<MPlaceInfo>& vHorzInfo, std::vector<MPlaceInfo>& vVertInfo,
			  MStringMapW& word2clue, LOGFONTW& lfCluesLogFont)
		: m_vHorzInfo(vHorzInfo)
		, m_vVertInfo(vVertInfo)
		, m_word2clue(word2clue)
		, m_lfCluesLogFont(lfCluesLogFont)
	{
	}

	LPCTSTR GetWndClassNameDx() const override { return TEXT("MCluesWnd"); }

	BOOL CreateDx(HWND hwndOwner);
	BOOL SetDocked(BOOL bDocked);

	// ハイライトを更新する。
	void SetHighlight(INT nHorz, INT nVert) noexcept;

	// ヒントが変更されたか？
	BOOL IsModified() noexcept;

	// ヒントデータを設定する。
	void SetHintsData() noexcept;

	// ヒントデータを更新する。
	BOOL UpdateHintData();

	// 最初のヒント入力欄にフォーカスを移動する。
	BOOL FocusFirstClue() noexcept { return FocusClueEdge(FALSE); }
	// 最後のヒント入力欄にフォーカスを移動する。
	BOOL FocusLastClue() noexcept { return FocusClueEdge(TRUE); }
	// 最初(bLast=FALSE)または最後(bLast=TRUE)のヒント入力欄にフォーカスを移動する。
	// bIncludeButtons=TRUEなら、ヘッダーのボタンも対象に含めたTab順の端を選ぶ。
	BOOL FocusClueEdge(BOOL bLast, BOOL bIncludeButtons = FALSE) noexcept;

	struct MClueEditData {
		WNDPROC m_fnOldWndProc;
		bool	m_fVert;
		MCluesWnd* m_pParent;
	};

	LRESULT CALLBACK WindowProcDx(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) override;

protected:
	BOOL CreateScrollPane(HWND hwnd);
	BOOL CreateControls(HWND hwnd);
	void DestroyControls();
	void DestroyCtrl(HWND& hwndCtrl);
	void DestroyArray(std::vector<HWND>& ahwndCtrls);
	BOOL CreateDockControls(HWND hwnd);
	// Tabキーで巡回するコントロールを、画面上の並び順で列挙する。
	void GetTabOrder(std::vector<HWND>& order) const;
	// Tab / Shift+Tab でフォーカスを移動する。
	void MoveTabFocus(HWND hwndCur, BOOL bBack);
	static LRESULT CALLBACK DockButtonProc(HWND hwnd, UINT uMsg, WPARAM wParam,
		LPARAM lParam, UINT_PTR id, DWORD_PTR refData);
	void DestroyDockControls();
	// ヘッダーのボタンのツールチップを作成する。
	BOOL CreateDockTooltip(HWND hwnd);
	// ヘッダーのボタンをオーナー描画する。
	void DrawDockButton(const DRAWITEMSTRUCT* pdis);
	// ヘッダー/ヘッダーのボタンの右クリックメニュー(ウィンドウに戻す/閉じる)。
	void ShowDockContextMenu(INT x, INT y);
	// フローティング時のシステムメニューに、ドッキング用のコマンドを追加する。
	void UpdateSystemMenu();
	void PaintDockHeader(HWND hwnd);
	void ResizeDockedPane(HWND hwndSplitter, LPARAM lParam);
	// フローティング時の幅から、ドッキング幅(許容範囲に収めたもの)を求める。
	INT GetDockWidthFor(INT nFloatWidth) const;
	INT GetDockCandidate(const RECT& rcWindow, RECT& rcPreview) const;
	BOOL DrawDockPreview(const RECT& rcPreview);
	void UpdateDockPreview(const RECT& rcWindow);
	void DestroyDockPreview();
	static LRESULT CALLBACK DockSplitterProc(HWND hwnd, UINT uMsg, WPARAM wParam,
		LPARAM lParam, UINT_PTR id, DWORD_PTR refData);
    void AdjustPosInfo();
	void LayoutAcross(HDC hdc, INT& y, MRect& rcClient, MSize& size1, MSize& size2);
	void LayoutDown(HDC hdc, INT& y, MRect& rcClient, MSize& size1, MSize& size2);

	BOOL OnCreate(HWND hwnd, LPCREATESTRUCT /*lpCreateStruct*/);
	void OnDestroy(HWND hwnd);
	void OnCommand(HWND hwnd, int id, HWND hwndCtl, UINT codeNotify) noexcept;
	void OnKey(HWND hwnd, UINT vk, BOOL fDown, int cRepeat, UINT flags) noexcept;
	void OnZoom(HWND hwnd, BOOL bZoomIn);
	void __fastcall OnMouseWheel(HWND hwnd, int xPos, int yPos, int zDelta, UINT fwKeys);
	void OnContextMenu(HWND hwnd, HWND hwndContext, UINT xPos, UINT yPos) noexcept;
	HBRUSH OnCtlColor(HWND hwnd, HDC hdc, HWND hwndChild, int type) noexcept;
	void OnSize(HWND hwnd, UINT /*state*/, int /*cx*/, int /*cy*/);

	// WM_VSCROLL
	void OnVScroll(HWND /*hwnd*/, HWND /*hwndCtl*/, UINT code, int pos) noexcept {
		m_svHintsScrollView.Scroll(SB_VERT, code, pos);
	}

	// WM_GETMINMAXINFO
	void OnGetMinMaxInfo(HWND hwnd, LPMINMAXINFO lpMinMaxInfo) noexcept {
		lpMinMaxInfo->ptMinTrackSize.x = m_bDocked ? XG_CLUES_DOCK_MIN_WIDTH : 256;
		lpMinMaxInfo->ptMinTrackSize.y = 128;
	}

	static LRESULT CALLBACK XgHintEditWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

public:
	// 単体テスト。
	static void UnitTest();
};
