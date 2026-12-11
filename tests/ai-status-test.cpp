#include "xwg.h"
#include "gui/MMainWnd.h"
#include <cstdio>
#include <cstdlib>

#define CHECK(expr) do { if (!(expr)) { \
	std::fprintf(stderr, "AI status test failed at line %d: %s\n", __LINE__, #expr); \
	std::abort(); \
} } while (0)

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
	CHECK(status.find(japanese ? L"\u5019\u88DC\u306F\u307E\u3060\u3042\u308A\u307E\u305B\u3093" :
		L"candidates yet") != MStringW::npos);
	CHECK(status.find(L"ABC") == MStringW::npos);

	display.m_bSolved = TRUE;
	display.m_vMarks.emplace_back(0, 0);
	display.m_vMarks.emplace_back(2, 0);
	display.m_vMarks.emplace_back(4, 0);
	status = helper.GetAIStatus();
	CHECK(status.find(japanese ? L"\u73FE\u5728\u3001\u4E8C\u91CD\u30DE\u30B9\u5358\u8A9E\u306F\u300CABC\u300D\u3067\u3059\u3002" :
		L"Currently, the double-frame word is 'ABC'. ") != MStringW::npos);
	CHECK(status.find(japanese ? L"\u4E8C\u91CD\u30DE\u30B9\u5358\u8A9E\u306E\u5019\u88DC: ABC, CBA\u3002" :
		L"Double-frame word candidates: ABC, CBA. ") != MStringW::npos);
	CHECK(status.find(L"AXB") == MStringW::npos);

	display.m_vMarks.clear();
	display.m_solution.SetCell(4, 0, L'D');
	status = helper.GetAIStatus();
	CHECK(status.find(japanese ? L"\u5019\u88DC\u306F\u3042\u308A\u307E\u305B\u3093" :
		L"no double-frame word candidates.") != MStringW::npos);
	CHECK(status.find(L"ABC") == MStringW::npos);

	mainWnd.m_dict.m_word2clue[L"ABD"] = L"";
	status = helper.GetAIStatus();
	CHECK(status.find(japanese ? L"\u4E8C\u91CD\u30DE\u30B9\u5358\u8A9E\u306E\u5019\u88DC: ABD\u3002" :
		L"Double-frame word candidates: ABD. ") != MStringW::npos);

	mainWnd.m_bAIWatchesMarking = FALSE;
	CHECK(helper.GetAIStatus().empty());
	mainWnd.m_bAIWatchesClues = TRUE;
	status = helper.GetAIStatus();
	CHECK(!status.empty());
	CHECK(status.find(japanese ? L"\u4E8C\u91CD\u30DE\u30B9\u5358\u8A9E\u306E\u5019\u88DC" :
		L"Double-frame word candidates") == MStringW::npos);
	CHECK(status.find(L"ABD") == MStringW::npos);
}

int main() {
	CHECK(SUCCEEDED(XgInitialize()));
	const LCID oldLocale = GetThreadLocale();
	{
		MMainWnd mainWnd(0, nullptr);
		TestLanguage(mainWnd, MAKELANGID(LANG_JAPANESE, SUBLANG_DEFAULT), TRUE);
		TestLanguage(mainWnd, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), FALSE);
	}
	CHECK(SetThreadLocale(oldLocale));
	XgUninitialize();
	return 0;
}
