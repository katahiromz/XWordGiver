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

int main() {
	CHECK(SUCCEEDED(XgInitialize()));
	const LCID oldLocale = GetThreadLocale();
	{
		MMainWnd mainWnd(0, nullptr);
		TestLanguage(mainWnd, MAKELANGID(LANG_JAPANESE, SUBLANG_DEFAULT), TRUE);
		TestLanguage(mainWnd, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), FALSE);
		TestRowAndColumnNormalization(mainWnd);
		TestUndoableBoardCommands(mainWnd);
		TestReadAllReportsErrors();
		TestEnvironmentRefreshPreservesAppChanges();
	}
	CHECK(SetThreadLocale(oldLocale));
	XgUninitialize();
	return 0;
}
