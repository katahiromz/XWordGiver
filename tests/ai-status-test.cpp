#include "xwg.h"
#include "gui/MMainWnd.h"
#include "gui/EnvVars.h"
#define MString MString
#include "MFile.hpp"
#undef MString
#include <cstdio>
#include <cstdlib>

#define CHECK(expr) do { if (!(expr)) { \
	std::fprintf(stderr, "Regression test failed at line %d: %s\n", __LINE__, #expr); \
	std::abort(); \
} } while (0)

static MMainWnd* s_undoTestMainWnd = nullptr;

static LRESULT CALLBACK UndoTestWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
	if (s_undoTestMainWnd &&
		(message == XGWM_UNDO_UPDATING || message == XGWM_UNDO_UPDATED || message == XGWM_FILECHANGED))
	{
		return s_undoTestMainWnd->WindowProcDx(hwnd, message, wParam, lParam);
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

static void TestLanguage(MMainWnd& mainWnd, LANGID language, BOOL japanese) {
	CHECK(SetThreadLocale(MAKELCID(language, SORT_DEFAULT)));
	CHECK(!!XgIsUserJapanese() == !!japanese);

	auto& display = mainWnd.m_display;
	auto& helper = mainWnd.m_ai_helper;
	display.m_solution = MBoard(5, 2, 0);
	const WCHAR cells[] = L"AXBXC";
	for (INT i = 0; i < 5; ++i)
		display.m_solution.SetCell(i, 0, cells[i]);
	mainWnd.m_dict.m_word2clue.clear();
	mainWnd.m_dict.m_word2clue[L"ABC"] = L"";
	mainWnd.m_dict.m_word2clue[L"CBA"] = L"";
	mainWnd.m_dict.m_word2clue[L"AXB"] = L"";
	mainWnd.m_bAIWatchesBoard = FALSE;
	mainWnd.m_bAIWatchesClues = FALSE;
	mainWnd.m_bAIWatchesMarking = TRUE;
	mainWnd.m_bAIWatchesTags = FALSE;
	display.m_vMarks.clear();
	display.m_bSolved = FALSE;
	auto status = helper.GetAIStatus();
	CHECK(status.find(japanese ? L"候補はまだありません" : L"candidates yet") != MStringW::npos);
	CHECK(status.find(L"ABC") == MStringW::npos);

	display.m_bSolved = TRUE;
	display.m_vMarks.emplace_back(0, 0);
	display.m_vMarks.emplace_back(2, 0);
	display.m_vMarks.emplace_back(4, 0);
	status = helper.GetAIStatus();
	CHECK(status.find(japanese ? L"現在、二重マス単語は「ABC」です。" :
		L"Currently, the double-frame word is 'ABC'. ") != MStringW::npos);
	CHECK(status.find(japanese ? L"二重マス単語の候補: ABC, CBA。" :
		L"Double-frame word candidates: ABC, CBA. ") != MStringW::npos);
	CHECK(status.find(L"AXB") == MStringW::npos);

	display.m_vMarks.clear();
	display.m_solution.SetCell(4, 0, L'D');
	status = helper.GetAIStatus();
	CHECK(status.find(japanese ? L"候補はありません" : L"no double-frame word candidates.") != MStringW::npos);
	CHECK(status.find(L"ABC") == MStringW::npos);

	mainWnd.m_dict.m_word2clue[L"ABD"] = L"";
	status = helper.GetAIStatus();
	CHECK(status.find(japanese ? L"二重マス単語の候補: ABD。" :
		L"Double-frame word candidates: ABD. ") != MStringW::npos);

	mainWnd.m_bAIWatchesMarking = FALSE;
	CHECK(helper.GetAIStatus().empty());
	mainWnd.m_bAIWatchesClues = TRUE;
	status = helper.GetAIStatus();
	CHECK(!status.empty());
	CHECK(status.find(japanese ? L"二重マス単語の候補" : L"Double-frame word candidates") == MStringW::npos);
	CHECK(status.find(L"ABD") == MStringW::npos);
}

static void TestRowAndColumnNormalization(MMainWnd& mainWnd) {
	mainWnd.m_board = MBoard(3, 3, RULE_DONTDIVIDE);
	mainWnd.m_solution = mainWnd.m_board;
	mainWnd.m_bSolved = FALSE;

	const MStringW row = L"ｱｲｳ";
	const MStringW normalizedRow = XgNormalizeString(row);
	CHECK(normalizedRow != row);
	CHECK(mainWnd.SetBoardRowOrColumn(TRUE, 1, row));
	for (INT x = 0; x < 3; ++x)
		CHECK(mainWnd.m_board.GetCell(x, 0) == normalizedRow[x]);

	const MStringW column = L"ｱｲｳ";
	const MStringW normalizedColumn = XgNormalizeString(column);
	CHECK(normalizedColumn != column);
	CHECK(mainWnd.SetBoardRowOrColumn(FALSE, 2, column));
	for (INT y = 0; y < 3; ++y)
		CHECK(mainWnd.m_board.GetCell(1, y) == normalizedColumn[y]);
}

static void TestUndoableBoardCommands(MMainWnd& mainWnd) {
	const WCHAR className[] = L"XWordGiverUndoTestWindow";
	WNDCLASSW wc = {};
	wc.lpfnWndProc = UndoTestWindowProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = className;
	if (!RegisterClassW(&wc))
		CHECK(GetLastError() == ERROR_CLASS_ALREADY_EXISTS);

	HWND hwnd = CreateWindowExW(0, className, L"", WS_POPUP,
		0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
	CHECK(hwnd != nullptr);
	s_undoTestMainWnd = &mainWnd;
	mainWnd.m_hwnd = hwnd;
	xg_hMainWnd = hwnd;

	auto checkUndo = [&](auto action) {
		mainWnd.ClearUndoBuffer();
		mainWnd.m_bFileModified = FALSE;
		mainWnd.m_board = MBoard(3, 3, RULE_DONTDIVIDE);
		mainWnd.m_board.SetCell(0, 0, L'A');
		mainWnd.m_board.SetCell(1, 1, L'B');
		mainWnd.m_solution = mainWnd.m_board;
		const MBoard before = mainWnd.m_board;

		action(hwnd);
		CHECK(mainWnd.CanUndo());
		CHECK(mainWnd.m_bFileModified);
		CHECK(mainWnd.Undo());
		CHECK(mainWnd.m_board == before);
		CHECK(!mainWnd.m_bFileModified);
	};

	checkUndo([&](HWND h) { mainWnd.OnSwapLeftRight(h); });
	checkUndo([&](HWND h) { mainWnd.OnSwapTopBottom(h); });
	checkUndo([&](HWND h) { mainWnd.OnFill(h, TRUE); });

	mainWnd.ClearUndoBuffer();
	mainWnd.m_board = MBoard(3, 3, RULE_DONTDIVIDE);
	mainWnd.m_board.SetCell(0, 0, L'A');
	mainWnd.m_board.SetCell(1, 1, ZEN_BLACK);
	mainWnd.m_solution = mainWnd.m_board;
	mainWnd.OnClearNonBlocks(hwnd);
	CHECK(mainWnd.m_board.GetCell0(0, 0) == ZEN_SPACE);
	CHECK(mainWnd.m_board.NonSpaceCount() == 1);
	CHECK(!mainWnd.m_board.IsFull());

	xg_hMainWnd = nullptr;
	mainWnd.m_hwnd = nullptr;
	s_undoTestMainWnd = nullptr;
	DestroyWindow(hwnd);
	mainWnd.ClearUndoBuffer();
}

static void TestReadAllReportsErrors() {
	WCHAR path[MAX_PATH];
	WCHAR tempPath[MAX_PATH];
	CHECK(GetTempPathW(_countof(tempPath), tempPath) != 0);
	CHECK(GetTempFileNameW(tempPath, L"xwg", 0, path) != 0);

	MFile file;
	CHECK(file.CreateFile(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
	MStringA contents;
	CHECK(!file.ReadAll(contents));
	file.CloseHandle();
	DeleteFileW(path);
}

static void TestEnvironmentRefreshPreservesAppChanges() {
	WCHAR path[32768];
	DWORD length = GetEnvironmentVariableW(L"PATH", path, _countof(path));
	CHECK(length != 0 && length < _countof(path));
	const std::wstring original(path, length);

	CHECK(InitEnvironmentTracking());
	const WCHAR appPath[] = L"XWordGiver application PATH";
	CHECK(SetEnvironmentVariableW(L"PATH", appPath));
	CHECK(_wputenv_s(L"PATH", appPath) == 0);
	CHECK(RefreshEnvironment(FALSE));

	WCHAR refreshed[32768];
	length = GetEnvironmentVariableW(L"PATH", refreshed, _countof(refreshed));
	CHECK(length == _countof(appPath) - 1);
	CHECK(std::wstring(refreshed, length) == appPath);

	CHECK(SetEnvironmentVariableW(L"PATH", original.c_str()));
	CHECK(_wputenv_s(L"PATH", original.c_str()) == 0);
	ClearEnvironment();
}

static void TestCluesDocking() {
	InitCommonControls();
	HWND owner = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW,
		100, 100, 800, 600, nullptr, nullptr, xg_hInstance, nullptr);
	CHECK(owner != nullptr);
	ShowWindow(owner, SW_SHOWNOACTIVATE);
	CHECK(IsWindowVisible(owner));
	RECT rcOwnerClient;
	CHECK(GetClientRect(owner, &rcOwnerClient));
	HWND canvas = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
		0, 0, rcOwnerClient.right, rcOwnerClient.bottom, owner, nullptr, xg_hInstance, nullptr);
	CHECK(canvas != nullptr);

	std::vector<MPlaceInfo> horizontal, vertical;
	MStringMapW clues;
	LOGFONTW font = {};
	CHECK(GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(font), &font));
	MCluesWnd window(horizontal, vertical, clues, font);
	CHECK(window.m_nDockWidth == XG_CLUES_DOCK_DEFAULT_WIDTH);
	window.m_hwndCanvas = canvas;
	window.m_nDockWidth = 150;
	CHECK(window.CreateDx(owner));
	CHECK(window.m_hwndDockSplitter != nullptr);
	CHECK(GetParent(window.m_hwndDockSplitter) == owner);
	CHECK(SendMessageW(window.m_hwndDockSplitter, WM_NCHITTEST, 0, 0) == HTCLIENT);
	CHECK(window.SetDocked(FALSE));
	CHECK(window.m_hwndDockSplitter == nullptr);
	CHECK(window.SetDocked(TRUE));
	CHECK(window.m_nDockWidth == 256);
	CHECK(window.SetDocked(FALSE));

	RECT rcCanvas;
	CHECK(GetWindowRect(canvas, &rcCanvas));
	RECT candidate = { rcCanvas.right - 230, rcCanvas.top + 10,
		rcCanvas.right + 26, rcCanvas.top + 210 };
	window.m_bTitleDrag = TRUE;
	CHECK(SetCursorPos(rcCanvas.right - 1, rcCanvas.top + 10));
	SendMessageW(window, WM_MOVING, 0, LPARAM(&candidate));
	CHECK(window.m_bDockPreviewVisible && IsWindowVisible(window.m_hwndDockPreview));
	RECT preview = window.m_rcDockPreview;
	CHECK(preview.right == rcCanvas.right);
	CHECK(preview.right - preview.left == 256);
	SendMessageW(window, WM_MOVING, 0, LPARAM(&candidate));
	CHECK(window.m_bDockPreviewVisible && IsWindowVisible(window.m_hwndDockPreview) &&
		EqualRect(&preview, &window.m_rcDockPreview));
	CHECK(RedrawWindow(canvas, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW));
	CHECK(window.m_bDockPreviewVisible && IsWindowVisible(window.m_hwndDockPreview));

	RECT outside = { rcCanvas.left - 300, rcCanvas.top, rcCanvas.left - 100, rcCanvas.top + 100 };
	CHECK(SetCursorPos(rcCanvas.left - 100, rcCanvas.top + 10));
	SendMessageW(window, WM_MOVING, 0, LPARAM(&outside));
	CHECK(!window.m_bDockPreviewVisible && !IsWindowVisible(window.m_hwndDockPreview));
	CHECK(SetCursorPos(rcCanvas.right - 1, rcCanvas.top + 10));
	SendMessageW(window, WM_MOVING, 0, LPARAM(&candidate));
	CHECK(window.m_bDockPreviewVisible && IsWindowVisible(window.m_hwndDockPreview));
	CHECK(SetWindowPos(window, nullptr, candidate.left, candidate.top,
		candidate.right - candidate.left, candidate.bottom - candidate.top,
		SWP_NOZORDER | SWP_NOACTIVATE));
	SendMessageW(window, WM_EXITSIZEMOVE, 0, 0);
	CHECK(window.m_bDocked && !window.m_bDockLeft);
	CHECK(window.m_nDockWidth == 256);
	CHECK(!window.m_bDockPreviewVisible);
	CHECK(!IsWindowVisible(window.m_hwndDockPreview));
	CHECK(GetParent(window.m_hwndDockSplitter) == owner);

	CHECK(window.SetDocked(FALSE));
	candidate = { rcCanvas.left - 26, rcCanvas.top + 10,
		rcCanvas.left + 230, rcCanvas.top + 210 };
	window.m_bTitleDrag = TRUE;
	CHECK(SetCursorPos(rcCanvas.left + 1, rcCanvas.top + 10));
	SendMessageW(window, WM_MOVING, 0, LPARAM(&candidate));
	CHECK(window.m_bDockPreviewVisible);
	preview = window.m_rcDockPreview;
	CHECK(preview.left == rcCanvas.left);
	CHECK(preview.right - preview.left == 256);
	CHECK(SetWindowPos(window, nullptr, candidate.left, candidate.top,
		candidate.right - candidate.left, candidate.bottom - candidate.top,
		SWP_NOZORDER | SWP_NOACTIVATE));
	SendMessageW(window, WM_EXITSIZEMOVE, 0, 0);
	CHECK(window.m_bDocked && window.m_bDockLeft);
	CHECK(window.m_nDockWidth == 256);

	RECT rcOwner;
	CHECK(GetClientRect(owner, &rcOwner));
	CHECK(MoveWindow(window.m_hwndDockSplitter, 150, 0, XG_CLUES_DOCK_SPLITTER_WIDTH, 500, FALSE));
	SendMessageW(window.m_hwndDockSplitter, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(3, 10));
	SendMessageW(window.m_hwndDockSplitter, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(23, 10));
	SendMessageW(window.m_hwndDockSplitter, WM_LBUTTONUP, 0, MAKELPARAM(23, 10));
	CHECK(window.m_nDockWidth == 170);
	CHECK(window.SetDocked(FALSE));
	CHECK(window.SetDocked(TRUE));
	CHECK(window.m_nDockWidth == 256);

	window.m_bDockLeft = FALSE;
	CHECK(MoveWindow(window.m_hwndDockSplitter, rcOwner.right - 170 - XG_CLUES_DOCK_SPLITTER_WIDTH,
		0, XG_CLUES_DOCK_SPLITTER_WIDTH, 500, FALSE));
	SendMessageW(window.m_hwndDockSplitter, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(3, 10));
	SendMessageW(window.m_hwndDockSplitter, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(-27, 10));
	SendMessageW(window.m_hwndDockSplitter, WM_LBUTTONUP, 0, MAKELPARAM(-27, 10));
	CHECK(window.m_nDockWidth == 200);
	CHECK(window.SetDocked(FALSE));
	CHECK(window.SetDocked(TRUE));
	CHECK(window.m_nDockWidth == 256);

	CHECK(MoveWindow(window.m_hwndDockSplitter, rcOwner.right - 200 - XG_CLUES_DOCK_SPLITTER_WIDTH,
		0, XG_CLUES_DOCK_SPLITTER_WIDTH, 500, FALSE));
	SendMessageW(window.m_hwndDockSplitter, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(3, 10));
	SendMessageW(window.m_hwndDockSplitter, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(103, 10));
	SendMessageW(window.m_hwndDockSplitter, WM_LBUTTONUP, 0, MAKELPARAM(103, 10));
	CHECK(window.m_nDockWidth == 120);
	CHECK(window.SetDocked(FALSE));
	CHECK(window.SetDocked(TRUE));
	CHECK(window.m_nDockWidth == 256);

	CHECK(DestroyWindow(window));
	CHECK(DestroyWindow(owner));
}

int main(int argc, char** argv) {
	CHECK(SUCCEEDED(XgInitialize()));
	if (argc == 2 && std::string(argv[1]) == "--clues-docking-only") {
		TestCluesDocking();
		XgUninitialize();
		return 0;
	}
	const LCID oldLocale = GetThreadLocale();
	{
		MMainWnd mainWnd(0, nullptr);
		TestLanguage(mainWnd, MAKELANGID(LANG_JAPANESE, SUBLANG_DEFAULT), TRUE);
		TestLanguage(mainWnd, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), FALSE);
		TestRowAndColumnNormalization(mainWnd);
		TestUndoableBoardCommands(mainWnd);
		TestReadAllReportsErrors();
		TestEnvironmentRefreshPreservesAppChanges();
		TestCluesDocking();
	}
	CHECK(SetThreadLocale(oldLocale));
	XgUninitialize();
	return 0;
}
