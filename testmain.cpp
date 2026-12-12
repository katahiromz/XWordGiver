// main.cpp
// Author: katahiromz
// License: MIT

#include "xwg.h"
#include "algo1.h"
#include "algo2.h"
#include "algo3.h"
#include "algo4.h"
#include "algo5.h"
#include "clues.h"
#include "dict.h"
#include "histogram.h"
#include "board-text-io.h"
#include "file-io-2.h"
#include "pat-file-io.h"
#include "flip-board.h"
#include "connectivity.h"
#include "pat-match.h"
#include "resize-board.h"
#include "utils.h"
#include "marks.h"
#include "MPointSizeRect.h"
#include "gui/MColorBox.h"
#include "gui/MJumpDialog.h"
#include "gui/MNewDialog.h"
#include "gui/MNotesDialog.h"
#include "gui/MPatGenDialog.h"
#include "gui/MRulePresetDialog.h"
#include "gui/MThemeDialog.h"
#include "gui/MUILanguageDialog.h"
#include "gui/MWordListDialog.h"
#include "gui/MCluesWnd.h"
#include <type_traits>
#include <utility>

static_assert(std::is_nothrow_constructible<MPoint, INT, INT>::value, "MPoint construction must not throw");
static_assert(std::is_nothrow_constructible<MSize, POINT>::value, "MSize construction must not throw");
static_assert(std::is_nothrow_constructible<MRect, POINT, SIZE>::value, "MRect construction must not throw");
static_assert(noexcept(std::declval<MPoint>() + std::declval<SIZE>()), "point arithmetic must not throw");
static_assert(noexcept(std::declval<MRect&>().NormalizeRect()), "rectangle normalization must not throw");
static_assert(noexcept(std::declval<MRect&>().IntersectRect(nullptr, nullptr)), "rectangle intersection must not throw");
static_assert(noexcept(MBod::size(1, 1)), "board size calculation must not throw");
static_assert(noexcept(std::declval<const MBoard&>() == std::declval<const MBoard&>()),
              "board comparison must not throw");
static_assert(!noexcept(MBod::create(1, 1, 0)), "board allocation can throw");

#define XG_HTML_CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "HTML file test failed at line %d: %s\n", __LINE__, #expr); abort(); \
} } while (0)

static void XgHtmlFileUnitTest() {
	WCHAR tempPath[MAX_PATH], tempDir[MAX_PATH];
	XG_HTML_CHECK(GetTempPathW(_countof(tempPath), tempPath));
	XG_HTML_CHECK(GetTempFileNameW(tempPath, L"xwg", 0, tempDir));
	XG_HTML_CHECK(DeleteFileW(tempDir));
	XG_HTML_CHECK(CreateDirectoryW(tempDir, nullptr));
	const MStringW dir = MStringW(tempDir) + L"\\";
	const MStringW htmlFile = dir + L"test.html";

	MBoardDisplay source;
	source.m_board = MBoard(2, 2, RULE_DONTDIVIDE);
	source.m_solution = MBoard(2, 2, RULE_DONTDIVIDE);
	source.m_solution.SetCell(0, 0, L'\u30a2');
	source.m_solution.SetCell(1, 0, L'\u30a4');
	source.m_solution.SetCell(0, 1, L'\u30a6');
	source.m_solution.SetCell(1, 1, L'\u30a8');
	source.m_board.SetCell(0, 0, L'\u30a2');
	source.m_bSolved = TRUE;
	source.m_header = L"<title> --> & \u65e5\u672c\u8a9e";
	source.m_notes = L"notes\n&";
	XG_HTML_CHECK(XgDoNumbering(source.m_solution, source.m_vHorzInfo, source.m_vVertInfo));
	source.m_word2clue[source.m_vHorzInfo[0].m_word] = L"<script> & \"clue\"";
	source.m_vMarks.emplace_back(1, 1);
	source.m_vMarks.emplace_back(0, 1);
	source.m_nViewMode = XG_VIEW_SKELETON;
	XgMakeItNumCro(source);
	XG_HTML_CHECK(XgSaveCrosswordFile(source, htmlFile.c_str()));

	MStringA html;
	XG_HTML_CHECK(XgReadFileAll(htmlFile.c_str(), html));
	XG_HTML_CHECK(html.find("&lt;script&gt; &amp; &quot;clue&quot;") != html.npos);
	XG_HTML_CHECK(html.find("href=\"xwordgiver.css\"") != html.npos);
	XG_HTML_CHECK(html.find("src=\"xwordgiver.js\"") != html.npos);
	MStringW boardText;
	XG_HTML_CHECK(XgTextFromBoard(boardText, source.m_solution));
	XG_HTML_CHECK(html.find("<pre hidden id=\"xwordgiver-board-text\">") != html.npos);
	XG_HTML_CHECK(html.find("\n  <head>\n") != html.npos);
	XG_HTML_CHECK(html.find("\n  <body>\n") != html.npos);
	XG_HTML_CHECK(html.find("<div class=\"header\">\n      <h1>Crossword</h1>") != html.npos);
	XG_HTML_CHECK(html.find("<div class=\"board\">\n      <div class=\"grid-wrap\">\n        <div class=\"grid\"") != html.npos);
	XG_HTML_CHECK(html.find("<div class=\"answer\">\n      <p><button type=\"button\" id=\"check\">") != html.npos);
	XG_HTML_CHECK(html.find("<p id=\"check-result\" role=\"status\" hidden>") != html.npos);
	XG_HTML_CHECK(html.find("<div class=\"clues\">\n      <div class=\"clues-across\">") != html.npos);
	XG_HTML_CHECK(html.find("<div class=\"clues-down\">\n        <h2>") != html.npos);
	XG_HTML_CHECK(html.find("\"><div class=\"clue\">&lt;script&gt; &amp; &quot;clue&quot;</div></li>") != html.npos);
	XG_HTML_CHECK(html.find(Utf8FromWide(boardText)) != html.npos);
	XG_HTML_CHECK(html.find("<span class=\"mark-order\">A</span>") != html.npos);
	XG_HTML_CHECK(html.find("<span class=\"mark-order\">B</span>") != html.npos);
	XG_HTML_CHECK(html.find("<div class=\"cell marked\">") != html.npos);
	XG_HTML_CHECK(html.find("id=\"mark-word\" data-answer=\"") != html.npos);
	XG_HTML_CHECK(html.find("id=\"mark-word\" data-answer=\"" + Utf8FromWide(L"\u30a8\u30a6") + "\"") != html.npos);
	MStringA css, script;
	XG_HTML_CHECK(XgReadFileAll((dir + L"xwordgiver.css").c_str(), css));
	XG_HTML_CHECK(css.find(".marked::after") != css.npos);
	XG_HTML_CHECK(XgReadFileAll((dir + L"xwordgiver.js").c_str(), script));
	XG_HTML_CHECK(script.find("watchInput(markWord)") != script.npos);
	MBoardDisplay loaded;
	XG_HTML_CHECK(XgLoadCrosswordFile(loaded, htmlFile.c_str()));
	XG_HTML_CHECK(loaded.m_board == source.m_board && loaded.m_solution == source.m_solution);
	XG_HTML_CHECK(loaded.m_bSolved && loaded.m_header == source.m_header && loaded.m_notes == source.m_notes);
	XG_HTML_CHECK(loaded.m_word2clue == source.m_word2clue);
	XG_HTML_CHECK(loaded.m_vHorzInfo.size() == source.m_vHorzInfo.size());
	XG_HTML_CHECK(loaded.m_vVertInfo.size() == source.m_vVertInfo.size());
	XG_HTML_CHECK(loaded.m_vMarks.size() == 2 && loaded.m_vMarks[0].m_j == 1 && loaded.m_vMarks[0].m_i == 1 &&
		loaded.m_vMarks[1].m_j == 0 && loaded.m_vMarks[1].m_i == 1);
	XG_HTML_CHECK(loaded.m_nViewMode == source.m_nViewMode && loaded.m_mapNumCro1 == source.m_mapNumCro1);

	const auto dataStart = html.find("<!-- XWordGiver-data-v1\n");
	const auto dataEnd = html.find("\n-->", dataStart);
	XG_HTML_CHECK(dataStart != html.npos && dataEnd != html.npos);
	MStringA invalidHtml = html;
	const MStringA originalPlace = "\n2\n0 0 1 ";
	const MStringA movedPlace = "\n2\n0 1 1 ";
	auto placeData = invalidHtml.find(originalPlace, dataStart);
	XG_HTML_CHECK(placeData != invalidHtml.npos && placeData < dataEnd);
	invalidHtml.replace(placeData, originalPlace.size(), movedPlace);
	XG_HTML_CHECK(XgWriteFileAll(htmlFile.c_str(), invalidHtml));
	XG_HTML_CHECK(!XgLoadHtmlFile(loaded, htmlFile.c_str()));

	invalidHtml = html;
	auto duplicateMark = invalidHtml.find("\n0 1\n", dataStart);
	XG_HTML_CHECK(duplicateMark != invalidHtml.npos && duplicateMark < dataEnd);
	invalidHtml.replace(duplicateMark, 5, "\n1 1\n");
	XG_HTML_CHECK(XgWriteFileAll(htmlFile.c_str(), invalidHtml));
	XG_HTML_CHECK(!XgLoadHtmlFile(loaded, htmlFile.c_str()));
	XG_HTML_CHECK(loaded.m_board == source.m_board);

	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.css").c_str()));
	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.js").c_str()));
	source.m_board = source.m_solution;
	XG_HTML_CHECK(XgSaveHtmlFile(source, htmlFile.c_str()));
	XG_HTML_CHECK(XgReadFileAll(htmlFile.c_str(), html));
	XG_HTML_CHECK(html.find("value=\"\" data-answer=") != html.npos);

	source.m_bSolved = FALSE;
	source.m_vHorzInfo.clear();
	source.m_vVertInfo.clear();
	source.m_word2clue.clear();
	source.m_bNumCroMode = FALSE;
	source.m_mapNumCro1.clear();
	source.m_mapNumCro2.clear();
	source.m_vMarks.clear();
	source.m_board.SetCell(1, 1, ZEN_BLACK);
	const MStringW htmFile = dir + L"test.htm";
	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.css").c_str()));
	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.js").c_str()));
	XG_HTML_CHECK(XgSaveCrosswordFile(source, htmFile.c_str()));
	XG_HTML_CHECK(XgReadFileAll(htmFile.c_str(), html));
	XG_HTML_CHECK(XgTextFromBoard(boardText, source.m_board));
	XG_HTML_CHECK(html.find(Utf8FromWide(boardText)) != html.npos);
	XG_HTML_CHECK(html.find("<div class=\"answer\">") == html.npos);
	XG_HTML_CHECK(html.find("<div class=\"clues-across\">") != html.npos &&
		html.find("<div class=\"clues-down\">") != html.npos);
	XG_HTML_CHECK(XgLoadCrosswordFile(loaded, htmFile.c_str()));
	XG_HTML_CHECK(!loaded.m_bSolved && loaded.m_board == source.m_board);
	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.css").c_str()));
	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.js").c_str()));
	XG_HTML_CHECK(XgSaveHtmlFile(source, htmlFile.c_str()));
	XG_HTML_CHECK(XgLoadHtmlFile(loaded, htmlFile.c_str()));
	XG_HTML_CHECK(!loaded.m_bSolved && loaded.m_board == source.m_board);
	XG_HTML_CHECK(XgWriteFileAll(htmlFile.c_str(), "<html>not an XWordGiver file</html>"));
	XG_HTML_CHECK(!XgLoadHtmlFile(loaded, htmlFile.c_str()));
	XG_HTML_CHECK(loaded.m_board == source.m_board);
	XG_HTML_CHECK(XgWriteFileAll(htmlFile.c_str(), "<!-- XWordGiver-data-v1\n0 1 0 0\nINVALID\n-->"));
	XG_HTML_CHECK(!XgLoadHtmlFile(loaded, htmlFile.c_str()));
	XG_HTML_CHECK(loaded.m_board == source.m_board);
	XG_HTML_CHECK(XgWriteFileAll(htmlFile.c_str(), "<!-- XWordGiver-data-v1\n999999999999999999999 0 0 0\n-->"));
	XG_HTML_CHECK(!XgLoadHtmlFile(loaded, htmlFile.c_str()));
	XG_HTML_CHECK(loaded.m_board == source.m_board);
	XG_HTML_CHECK(!XgSaveHtmlFile(source, (dir + L"missing\\test.html").c_str()));

	XG_HTML_CHECK(DeleteFileW(htmlFile.c_str()));
	XG_HTML_CHECK(DeleteFileW(htmFile.c_str()));
	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.css").c_str()));
	XG_HTML_CHECK(DeleteFileW((dir + L"xwordgiver.js").c_str()));
	XG_HTML_CHECK(RemoveDirectoryW(tempDir));
}
#undef XG_HTML_CHECK

#define XG_FILE_LOAD_CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "File load test failed at line %d: %s\n", __LINE__, #expr); abort(); \
} } while (0)

static void XgFileLoadRegressionTest() {
	WCHAR tempPath[MAX_PATH], tempFile[MAX_PATH];
	XG_FILE_LOAD_CHECK(GetTempPathW(_countof(tempPath), tempPath));
	XG_FILE_LOAD_CHECK(GetTempFileNameW(tempPath, L"xwg", 0, tempFile));

	MBoardDisplay display;
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"[Cross]\nWidth=2\nHeight=1\nLine1=AA\n"));
	XG_FILE_LOAD_CHECK(!XgLoadCrpFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"[Cross]\nWidth=2junk\nHeight=2\nLine1=AA\nLine2=BB\n"));
	XG_FILE_LOAD_CHECK(!XgLoadCrpFile(display, tempFile));

	MStringA longCrpClue =
		"[Cross]\nWidth=2\nHeight=2\nLine1=AB\nLine2=CD\n"
		"[Clue]\nCount=1\nClue1=AB:";
	longCrpClue.append(600, 'x');
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, longCrpClue));
	XG_FILE_LOAD_CHECK(XgLoadCrpFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_word2clue.size() == 1 &&
		display.m_word2clue.begin()->second == MStringW(600, L'x'));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"[Cross]\nWidth=2\nHeight=2\nLine1=AB\nLine2=CD\n"
		"[Clue]\nCount=2\nClue1=AB:first clue\n"));
	XG_FILE_LOAD_CHECK(!XgLoadCrpFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"[Cross]\nWidth=2\nHeight=2\nLine1=AB\nLine2=CD\n"
		"[Clue]\nCount=1\nClue1=ZZ:not on board\n"));
	XG_FILE_LOAD_CHECK(!XgLoadCrpFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"[Cross]\nWidth=4\nHeight=4\n"
		"Line1=AB##\nLine2=CD#E\nLine3=FGHI\nLine4=JKLM\n"
		"[Clue]\nDown1=first clue\nDown4=clue after missing number\n"));
	XG_FILE_LOAD_CHECK(XgLoadCrpFile(display, tempFile));
	BOOL foundDown4 = FALSE;
	for (const auto& place : display.m_vVertInfo) {
		if (place.m_number == 4) {
			auto clue = display.m_word2clue.find(place.m_word);
			foundDown4 = clue != display.m_word2clue.end() &&
				clue->second == L"clue after missing number";
		}
	}
	XG_FILE_LOAD_CHECK(foundDown4);

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAA\nBB\n\n\nX\n\n\nMARK1\nNUMCRO-1\n"));
	XG_FILE_LOAD_CHECK(XgLoadXDFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_vMarks.empty());
	XG_FILE_LOAD_CHECK(display.m_mapNumCro1.empty() && display.m_mapNumCro2.empty());

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAA\nBB\n\n\nX\n\n\nMARK1. (99, 99): X\n"));
	XG_FILE_LOAD_CHECK(XgLoadXDFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_vMarks.empty());

	for (const auto& coordinates : {
		MStringA("2147483648, 1"),
		MStringA("1, 2147483648")
	}) {
		const MStringA malformedMark =
			"Header\n\n\nAA\nBB\n\n\nX\n\n\nMARK1. (" + coordinates + "): X\n";
		XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, malformedMark));
		XG_FILE_LOAD_CHECK(XgLoadXDFile(display, tempFile));
		XG_FILE_LOAD_CHECK(display.m_vMarks.empty());
	}

	display.m_bNumCroMode = TRUE;
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAA\nBB\n\n\nX\n\n\n"));
	XG_FILE_LOAD_CHECK(XgLoadXDFile(display, tempFile));
	XG_FILE_LOAD_CHECK(!display.m_bNumCroMode);

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAB\nCD\n\n\n"
		"A1. first across ~ AB\nA3. second across ~ CD\n"
		"D1. first down ~ AC\nD2. second down ~ BD\n\n\n"
		"NUMCRO-2147483648: A\n"));
	XG_FILE_LOAD_CHECK(XgLoadXDFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_bSolved && !display.m_bNumCroMode);

	MBoardDisplay legacyMarks;
	legacyMarks.m_solution = XgMakeBoard({ L"AB", L"CD" });
	const MStringW markSeparator = XgIsUserJapanese()
		? L"――――――――――――――"
		: L"----------------------------";
	const MStringW legacyMarkText = markSeparator + L"\r\n(99, 99)A\r\n";
	XgSetStringOfMarks(legacyMarks, legacyMarkText.c_str());
	XG_FILE_LOAD_CHECK(legacyMarks.m_vMarks.empty());

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAB\nCD\n\n\n"
		"A1. first across ~ ZZ\nA3. second across ~ CD\n"
		"D1. first down ~ AC\nD2. second down ~ BD\n"));
	XG_FILE_LOAD_CHECK(!XgLoadXDFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAB\nCD\n\n\n"
		"A1. first across ~ AB\nA3. second across ~ CD\n"
		"D1. first down ~ AC\nD2. second down ~ BD\n"));
	XG_FILE_LOAD_CHECK(XgLoadXDFile(display, tempFile) && display.m_bSolved);
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAB\nCD\n\n\n"
		"A1. first across ~ AB\nD1. first down ~ AC\nD2. second down ~ BD\n"));
	XG_FILE_LOAD_CHECK(!XgLoadXDFile(display, tempFile));
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Header\n\n\nAB\nCD\n\n\n"
		"A1. first across ~ AB\nA1. duplicate across ~ AB\n"
		"D1. first down ~ AC\nD2. second down ~ BD\n"));
	XG_FILE_LOAD_CHECK(!XgLoadXDFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Title: test\nWidth: 2\nHeight: 2\n"
		"* Across words\nAB: 1, 1: first\nCD: 1, 2: second\n"
		"* Down words\nAX: 1, 1: conflict\nBD: 2, 1: fourth\n"));
	XG_FILE_LOAD_CHECK(!XgLoadEcwFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Title: test\nWidth: 2junk\nHeight: 2\n"
		"* Across words\nAB: 1, 1: invalid width\n"));
	XG_FILE_LOAD_CHECK(!XgLoadEcwFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Title: test\nWidth: 2\nHeight: 2\n"
		"* Across words\nAB: 1x, 1: invalid coordinate\n"));
	XG_FILE_LOAD_CHECK(!XgLoadEcwFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Title: test\nWidth: 2\nHeight: 2\n* Across words\nABC: 1, 1: too long\n"));
	XG_FILE_LOAD_CHECK(!XgLoadEcwFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Title: test\nWidth: 2\nHeight: 2\n"
		"* Across words\nAB: 1, 1: clue: with colon\nCD: 1, 2: second clue\n"
		"* Down words\nAC: 1, 1: third clue\nBD: 2, 1: fourth clue\n"));
	XG_FILE_LOAD_CHECK(XgLoadEcwFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_bSolved);
	XG_FILE_LOAD_CHECK(display.m_word2clue[L"\uff21\uff22"] == L"clue: with colon");

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Title: test\nWidth: 2\nHeight: 2\n"
		"* Across words\nAB: 1, 1: first\nCD: 1, 2: second\n"));
	XG_FILE_LOAD_CHECK(!XgLoadEcwFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"Title: test\nWidth: 2\nHeight: 2\n"
		"* Across words\nAB: 1, 1: first\nCD: 1, 2: second\n"
		"C: 1, 2: not a crossword entry\n"
		"* Down words\nAC: 1, 1: third\nBD: 2, 1: fourth\n"));
	XG_FILE_LOAD_CHECK(!XgLoadEcwFile(display, tempFile));

	MBoard xwdBoard(2, 2, 0);
	xwdBoard.SetCell(0, 0, L'A');
	xwdBoard.SetCell(1, 0, L'B');
	xwdBoard.SetCell(0, 1, L'C');
	xwdBoard.SetCell(1, 1, L'D');
	MStringW boardText;
	XG_FILE_LOAD_CHECK(XgTextFromBoard(boardText, xwdBoard));
	MStringW xwd = boardText;
	xwd += XgIsUserJapanese() ? MStringW(14, L'\u2015') : L"----------------------------";
	xwd += L"\r\n(99, 99)X\r\n(2, 1)B\r\n";
	HANDLE hFile = CreateFileW(tempFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	XG_FILE_LOAD_CHECK(hFile != INVALID_HANDLE_VALUE);
	DWORD bytesWritten;
	XG_FILE_LOAD_CHECK(WriteFile(hFile, xwd.data(), DWORD(xwd.size() * sizeof(WCHAR)),
		&bytesWritten, nullptr));
	XG_FILE_LOAD_CHECK(bytesWritten == DWORD(xwd.size() * sizeof(WCHAR)));
	XG_FILE_LOAD_CHECK(CloseHandle(hFile));
	XG_FILE_LOAD_CHECK(XgLoadXwdFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_vMarks.size() == 1);
	XG_FILE_LOAD_CHECK(display.m_vMarks[0].m_j == 1 && display.m_vMarks[0].m_i == 0);

	const MStringW xwdSeparator = XgIsUserJapanese()
		? L"――――――――――――――"
		: L"----------------------------";
	auto checkInvalidXwdMark = [&](LPCWSTR mark) {
		MStringW malformedMarkXwd = boardText + L"\r\n" + xwdSeparator + L"\r\n" + mark + L"\r\n";
		HANDLE markFile = CreateFileW(tempFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		XG_FILE_LOAD_CHECK(markFile != INVALID_HANDLE_VALUE);
		DWORD written = 0;
		XG_FILE_LOAD_CHECK(WriteFile(markFile, malformedMarkXwd.data(),
			DWORD(malformedMarkXwd.size() * sizeof(WCHAR)), &written, nullptr));
		XG_FILE_LOAD_CHECK(written == DWORD(malformedMarkXwd.size() * sizeof(WCHAR)));
		XG_FILE_LOAD_CHECK(CloseHandle(markFile));
		XG_FILE_LOAD_CHECK(XgLoadXwdFile(display, tempFile));
		XG_FILE_LOAD_CHECK(display.m_vMarks.empty());
	};
	checkInvalidXwdMark(L"(2147483648, 1)A");
	checkInvalidXwdMark(L"(1, 2147483648)A");
	display.m_vMarks.emplace_back(display.m_solution.Columns(), 0);
	MStringW invalidMarkWord = L"stale";
	XG_FILE_LOAD_CHECK(!XgGetMarkWord(display, invalidMarkWord));
	XG_FILE_LOAD_CHECK(invalidMarkWord.empty());
	display.m_vMarks.pop_back();
	display.m_vMarks.emplace_back(1, 0);

	MStringW duplicateClueXwd = boardText + L"\n≪" +
		XgNormalizeString(L"AB") + L"≫first clue\n≪" +
		XgNormalizeString(L"AB") + L"≫duplicate clue\n";
	display.m_bSolved = TRUE;
	const MBoard previousXwdBoard = display.m_board;
	hFile = CreateFileW(tempFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	XG_FILE_LOAD_CHECK(hFile != INVALID_HANDLE_VALUE);
	XG_FILE_LOAD_CHECK(WriteFile(hFile, duplicateClueXwd.data(),
		DWORD(duplicateClueXwd.size() * sizeof(WCHAR)), &bytesWritten, nullptr));
	XG_FILE_LOAD_CHECK(bytesWritten == DWORD(duplicateClueXwd.size() * sizeof(WCHAR)));
	XG_FILE_LOAD_CHECK(CloseHandle(hFile));
	XG_FILE_LOAD_CHECK(!XgLoadXwdFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_bSolved);
	XG_FILE_LOAD_CHECK(display.m_board == previousXwdBoard);
	XG_FILE_LOAD_CHECK(display.m_vMarks.size() == 1);
	XG_FILE_LOAD_CHECK(display.m_vMarks[0].m_j == 1 && display.m_vMarks[0].m_i == 0);
	display.m_bSolved = FALSE;

	MStringW invalidClueXwd = boardText + L"\n≪ZZ≫not on board\n";
	hFile = CreateFileW(tempFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	XG_FILE_LOAD_CHECK(hFile != INVALID_HANDLE_VALUE);
	XG_FILE_LOAD_CHECK(WriteFile(hFile, invalidClueXwd.data(),
		DWORD(invalidClueXwd.size() * sizeof(WCHAR)), &bytesWritten, nullptr));
	XG_FILE_LOAD_CHECK(bytesWritten == DWORD(invalidClueXwd.size() * sizeof(WCHAR)));
	XG_FILE_LOAD_CHECK(CloseHandle(hFile));
	XG_FILE_LOAD_CHECK(!XgLoadXwdFile(display, tempFile));

	MStringA malformedXwd(reinterpret_cast<const char *>(xwd.data()),
		xwd.size() * sizeof(WCHAR));
	malformedXwd.push_back('X');
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, malformedXwd));
	XG_FILE_LOAD_CHECK(!XgLoadXwdFile(display, tempFile));

#ifdef USE_JSON
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"\xEF\xBB\xBF"
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"\xE2\x96\xA0""A\",\"BC\"],"
		"\"is_solved\":false,\"has_mark\":true,\"marks\":[[1,1,\"\xE2\x96\xA0\"]],"
		"\"has_hints\":false,\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"AB\",\"CD\"],"
		"\"is_solved\":false,\"has_mark\":true,"
		"\"marks\":[[1,1,\"A\"],[1,1,\"A\"]],"
		"\"has_hints\":false,\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"AB\",\"CD\"],"
		"\"is_solved\":false,\"has_mark\":true,\"marks\":[[1.5,1,\"A\"]],"
		"\"has_hints\":false,\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2.5,\"column_count\":2,\"cell_data\":[\"..\",\"..\"],"
		"\"is_solved\":false,\"has_mark\":false,\"has_hints\":false,"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2.5,\"cell_data\":[\"..\",\"..\"],"
		"\"is_solved\":false,\"has_mark\":false,\"has_hints\":false,"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"AB\",\"CD\"],"
		"\"is_solved\":true,\"has_mark\":false,\"has_hints\":true,"
		"\"hints\":{\"v\":[[1,\"AC\",\"first down\"],[2,\"BD\",\"second down\"]],"
		"\"h\":[[1,\"AB\",\"first across\"],[3,\"CD\",\"second across\"]]},"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(XgLoadXwjFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_bSolved && display.m_word2clue.size() == 4);

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"AB\",\"CD\"],"
		"\"is_solved\":true,\"has_mark\":false,\"has_hints\":true,"
		"\"hints\":{\"v\":[[1,\"AC\",\"first down\"],[2,\"BD\",\"second down\"]],"
		"\"h\":[[1,\"AB\",\"first across\"]]},"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"A\\u3000\",\"\\u3000\\u3000\"],"
		"\"is_solved\":true,\"has_mark\":false,\"has_hints\":false,"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"AB\",\"CD\"],"
		"\"is_solved\":true,\"has_mark\":false,\"has_hints\":true,"
		"\"hints\":{\"v\":[[1,\"ZZ\",\"not on board\"]],\"h\":[]},"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":4294967298,\"column_count\":2,\"cell_data\":[\"..\",\"..\"],"
		"\"is_solved\":false,\"has_mark\":false,\"has_hints\":false,"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	MStringA nulTerminatedXwj =
		"\xEF\xBB\xBF"
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"..\",\"..\"],"
		"\"is_solved\":false,\"has_mark\":false,\"has_hints\":false,"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}";
	nulTerminatedXwj.push_back('\0');
	nulTerminatedXwj += "trailing data";
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, nulTerminatedXwj));
	XG_FILE_LOAD_CHECK(!XgLoadXwjFile(display, tempFile));

	display.m_nViewMode = XG_VIEW_SKELETON;
	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile,
		"{\"row_count\":2,\"column_count\":2,\"cell_data\":[\"..\",\"..\"],"
		"\"is_solved\":false,\"has_mark\":false,\"has_hints\":false,"
		"\"policy\":0,\"header\":\"\",\"notes\":\"\"}"));
	XG_FILE_LOAD_CHECK(XgLoadXwjFile(display, tempFile));
	XG_FILE_LOAD_CHECK(display.m_nViewMode == XG_VIEW_NORMAL);
#endif

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, MStringA("\xFF\xFE" "A", 3)));
	MStringW malformedUtf16;
	XG_FILE_LOAD_CHECK(!XgReadTextFileAll(tempFile, malformedUtf16, FALSE));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, MStringA("\xFF\xFE" "A\0B\0", 6)));
	XG_FILE_LOAD_CHECK(XgReadTextFileAll(tempFile, malformedUtf16, FALSE));
	XG_FILE_LOAD_CHECK(malformedUtf16 == L"AB");

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, MStringA("\xFF\xFE" "A\0\0\0B\0", 8)));
	XG_FILE_LOAD_CHECK(!XgReadTextFileAll(tempFile, malformedUtf16, FALSE));

	XG_FILE_LOAD_CHECK(XgWriteFileAll(tempFile, MStringA("A\0B", 3)));
	XG_FILE_LOAD_CHECK(!XgReadTextFileAll(tempFile, malformedUtf16, FALSE));

	MBoardDisplay xdDisplay;
	xdDisplay.m_board = XgMakeBoard({ L"ＡＢ", L"ＣＤ" }, xg_nRules | RULE_DONTDIVIDE);
	xdDisplay.m_solution = xdDisplay.m_board;
	MBoardDisplay xdLoaded;
	XG_FILE_LOAD_CHECK(XgSaveXDFile(xdDisplay, tempFile));
	XG_FILE_LOAD_CHECK(XgLoadXDFile(xdLoaded, tempFile));
	XG_FILE_LOAD_CHECK(xdLoaded.m_board == xdDisplay.m_board);

	XG_FILE_LOAD_CHECK(DeleteFileW(tempFile));
}
#undef XG_FILE_LOAD_CHECK

#define XG_CORE_CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "Core regression failed at line %d: %s\n", __LINE__, #expr); abort(); \
} } while (0)

static void XgCoreRegressionTest() {
	WCHAR tempPath[MAX_PATH], tempRoot[MAX_PATH];
	XG_CORE_CHECK(GetTempPathW(_countof(tempPath), tempPath));
	XG_CORE_CHECK(GetTempFileNameW(tempPath, L"xwg", 0, tempRoot));
	XG_CORE_CHECK(DeleteFileW(tempRoot));
	XG_CORE_CHECK(CreateDirectoryW(tempRoot, nullptr));
	const MStringW root = tempRoot;
	const MStringW sourceDir = root + L"\\source";
	const MStringW outputDir = root + L"\\output";
	XG_CORE_CHECK(CreateDirectoryW(sourceDir.c_str(), nullptr));
	XG_CORE_CHECK(CreateDirectoryW(outputDir.c_str(), nullptr));

	MBoardDisplay looks;
	MBoardImage image;
	image.m_filename = sourceDir + L"\\image.png";
	image.m_binary = "image data";
	looks.m_images.push_back(std::move(image));
	const MStringW looksFile = outputDir + L"\\theme.looks";
	const BOOL looksExported = XgExportLooksFile(looks, looksFile.c_str());
	if (!looksExported)
		fprintf(stderr, "Appearance export failed with Win32 error %lu\n", GetLastError());
	XG_CORE_CHECK(looksExported);
	WCHAR exportedCellCharPercent[32];
	WCHAR expectedCellCharPercent[32];
	GetPrivateProfileStringW(L"Looks", L"CellCharPercents", L"", exportedCellCharPercent,
		_countof(exportedCellCharPercent), looksFile.c_str());
	StringCchPrintfW(expectedCellCharPercent, _countof(expectedCellCharPercent), L"%d",
		looks.m_nCellCharPercents);
	XG_CORE_CHECK(lstrcmpW(exportedCellCharPercent, expectedCellCharPercent) == 0);
	MStringA exportedImage;
	XG_CORE_CHECK(XgReadFileAll((outputDir + L"\\image.png").c_str(), exportedImage));
	XG_CORE_CHECK(exportedImage == "image data");
	XG_CORE_CHECK(looks.m_images[0].m_filename == L"$FILES\\image.png");

	MBoardDisplay failedLooks;
	MBoardImage failedImage;
	failedImage.m_filename = sourceDir + L"\\failed.png";
	failedImage.m_binary = "image data";
	failedLooks.m_images.push_back(std::move(failedImage));
	const MStringW originalImageName = failedLooks.m_images[0].m_filename;
	XG_CORE_CHECK(!XgExportLooksFile(failedLooks, (root + L"\\missing\\theme.looks").c_str()));
	XG_CORE_CHECK(failedLooks.m_images[0].m_filename == originalImageName);

	XG_CORE_CHECK(DeleteFileW((outputDir + L"\\theme.looks").c_str()));
	XG_CORE_CHECK(DeleteFileW((outputDir + L"\\image.png").c_str()));
	XG_CORE_CHECK(RemoveDirectoryW(outputDir.c_str()));
	XG_CORE_CHECK(RemoveDirectoryW(sourceDir.c_str()));
	XG_CORE_CHECK(RemoveDirectoryW(root.c_str()));

	if (sizeof(size_t) <= sizeof(INT)) {
		XG_CORE_CHECK(MBod::size((std::numeric_limits<INT>::max)(),
								 (std::numeric_limits<INT>::max)()) == 0);
	} else {
		XG_CORE_CHECK(MBod::size((std::numeric_limits<INT>::max)(),
								 (std::numeric_limits<INT>::max)()) != 0);
	}
	BOOL invalidBoardRejected = FALSE;
	try {
		MBoard invalid(XG_MAX_SIZE + 1, XG_MIN_SIZE, 0);
	} catch (const std::invalid_argument&) {
		invalidBoardRejected = TRUE;
	}
	XG_CORE_CHECK(invalidBoardRejected);

	MBoard resizeSafe = XgMakeBoard({ L"AB", L"CD" });
	BOOL invalidResizeRejected = FALSE;
	try {
		resizeSafe.SetSize(XG_MAX_SIZE + 1, XG_MIN_SIZE);
	} catch (const std::invalid_argument&) {
		invalidResizeRejected = TRUE;
	}
	XG_CORE_CHECK(invalidResizeRejected && resizeSafe == XgMakeBoard({ L"AB", L"CD" }));

	MBoard assignmentTarget = XgMakeBoard({ L"AB", L"CD" });
	MBoard assignmentSource;
	MBoard movedSource(std::move(assignmentSource));
	BOOL invalidCopyRejected = FALSE;
	try {
		assignmentTarget = assignmentSource;
	} catch (const std::invalid_argument&) {
		invalidCopyRejected = TRUE;
	}
	XG_CORE_CHECK(invalidCopyRejected && assignmentTarget == XgMakeBoard({ L"AB", L"CD" }));

	MBoard maxWidth(XG_MAX_SIZE, XG_MIN_SIZE, 0);
	XgInsertColumns(maxWidth, XG_MAX_SIZE);
	XG_CORE_CHECK(maxWidth.Columns() == XG_MAX_SIZE);
	MBoard maxHeight(XG_MIN_SIZE, XG_MAX_SIZE, 0);
	XgInsertRows(maxHeight, XG_MAX_SIZE);
	XG_CORE_CHECK(maxHeight.Rows() == XG_MAX_SIZE);

	{
		std::string original;
		for (INT i = 0; i < 55; ++i)
			original += char('A' + i % 26);

		QStringA reserved(original.data(), original.size());
		reserved.reserve(2);
		reserved += '!';
		original += '!';
		XG_CORE_CHECK(reserved.size() == original.size());
		XG_CORE_CHECK(memcmp(reserved.data(), original.data(), original.size()) == 0);

		QStringA resized("A");
		resized.resize(4);
		XG_CORE_CHECK(resized.size() == 4 && resized[0] == 'A');
		XG_CORE_CHECK(resized[1] == 0 && resized[2] == 0 && resized[3] == 0);

		QStringW wide(L"AB");
		wide.append(wide.data() + 1, 1);
		XG_CORE_CHECK(wide == L"ABB");

		QStringA assigned(original.data(), original.size());
		const std::string assignedExpected(original.data() + 7, 25);
		assigned.assign(assigned.data() + 7, assignedExpected.size());
		XG_CORE_CHECK(assigned.size() == assignedExpected.size());
		XG_CORE_CHECK(memcmp(assigned.data(), assignedExpected.data(), assignedExpected.size()) == 0);

		QStringA appended(original.data(), original.size());
		const std::string appendedPart(original.data() + 5, 30);
		std::string appendedExpected = original;
		appendedExpected += appendedPart;
		appended.append(appended.data() + 5, appendedPart.size());
		XG_CORE_CHECK(appended.size() == appendedExpected.size());
		XG_CORE_CHECK(memcmp(appended.data(), appendedExpected.data(), appendedExpected.size()) == 0);

		QStringA inserted(original.data(), original.size());
		std::string insertedExpected = original;
		insertedExpected.insert(10, std::string(original.data() + 5, 30));
		inserted.insert(10, inserted.data() + 5, 30);
		XG_CORE_CHECK(inserted.size() == insertedExpected.size());
		XG_CORE_CHECK(memcmp(inserted.data(), insertedExpected.data(), insertedExpected.size()) == 0);

		QStringA replaced(original.data(), original.size());
		std::string replacedExpected = original;
		replacedExpected.replace(10, 4, std::string(original.data() + 5, 30));
		replaced.replace(10, 4, replaced.data() + 5, 30);
		XG_CORE_CHECK(replaced.size() == replacedExpected.size());
		XG_CORE_CHECK(memcmp(replaced.data(), replacedExpected.data(), replacedExpected.size()) == 0);
	}

	MBoard row_board = XgMakeBoard({ L"AB", L"CD", L"EF" });
	XgDeleteRow(row_board, 1);
	XG_CORE_CHECK(row_board.Columns() == 2 && row_board.Rows() == 2);
	XG_CORE_CHECK(row_board.GetCell0(0, 0) == L'A' && row_board.GetCell0(1, 0) == L'B');
	XG_CORE_CHECK(row_board.GetCell0(0, 1) == L'E' && row_board.GetCell0(1, 1) == L'F');

	MStringSetW words;
	for (INT i = 0; i < 20; ++i) {
		MStringW word(L"A");
		word += MStringW(std::to_wstring(i).c_str());
		words.insert(word);
	}
	MStringW nonconnected;
	XG_CORE_CHECK(check_connectivity(words, nonconnected));
	words.insert(L"XYZ");
	XG_CORE_CHECK(!check_connectivity(words, nonconnected));

	MDict dict;
	std::vector<MStringW> candidates;
	INT skip = 0;
	MStringW isolated;
	isolated += ZEN_SPACE;
	isolated += L'A';
	isolated += ZEN_SPACE;
	XG_CORE_CHECK(XgGetCandidatesAddBlack(dict, candidates, isolated, skip, FALSE, FALSE));
	XG_CORE_CHECK(candidates.size() == 1 && skip == 1);
	XG_CORE_CHECK(XgGetCandidatesAddBlack(dict, candidates, isolated, skip, TRUE, FALSE));
	XG_CORE_CHECK(candidates.size() == 1 && skip == 1);
	XG_CORE_CHECK(XgGetCandidatesAddBlack(dict, candidates, isolated, skip, FALSE, TRUE));
	XG_CORE_CHECK(candidates.size() == 1 && skip == 1);

	MBoardDisplay display;
	display.m_board = XgMakeBoard({L"AB", L"CD"}, 0);
	display.m_solution = XgMakeBoard({L"AA", L"AA"}, 0);
	const MBoard original = display.m_board;
	display.m_word2clue[L"old"] = L"clue";
	XG_CORE_CHECK(FAILED(XgFinalizeBoard(display, dict, display.m_word2clue)));
	XG_CORE_CHECK(display.m_board == original && display.m_word2clue[L"old"] == L"clue");
	display.m_solution = original;
	XG_CORE_CHECK(SUCCEEDED(XgFinalizeBoard(display, dict, display.m_word2clue)));
	XG_CORE_CHECK(display.m_bSolved && display.m_board.GetCell0(0, 0) == ZEN_SPACE);

	MStringSetW oversized_words = { MStringW(XG_MAX_SIZE + 1, L'A') };
	const HRESULT oversized_hr = XgAlgo5(
		[](HRESULT, std::vector<MBoard>&, size_t, MStringW&) {},
		MBoard(XG_MIN_SIZE, XG_MIN_SIZE, 0), oversized_words, TRUE, 1, 1);
	XG_CORE_CHECK(oversized_hr == E_INVALIDARG);
}
#undef XG_CORE_CHECK

#define XG_SOLVE_CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "Solve test failed at line %d: %s\n", __LINE__, #expr); abort(); \
} } while (0)

static void XgFixedWordSolveTest() {
	MDict dict;
	XG_SOLVE_CHECK(SUCCEEDED(dict.make_mini_dict(
		MStringListW{L"AB", L"ABCD", L"ABCDE", L"カナ", L"カI", L"ナJ"})));
	std::vector<MBoard> solutions;
	MStringW error;
	auto solve = [&](const MBoard& board) {
		solutions.clear();
		error.clear();
		return XgAlgo4([&](HRESULT, std::vector<MBoard>& result, size_t, MStringW& message) {
			solutions = std::move(result);
			error = std::move(message);
		}, dict, board, 5, 1, FALSE, 1, 1000);
	};

	const MBoard horizontal = XgMakeBoard({
		L"アイスクリーム#",
		L"ABCDEFG#" });
	XG_SOLVE_CHECK(solve(horizontal) == S_OK);
	XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0] == horizontal);

	const MBoard vertical = XgMakeBoard({
		L"アA", L"イB", L"スC", L"クD",
		L"リE", L"ーF", L"ムG", L"##" });
	XG_SOLVE_CHECK(solve(vertical) == S_OK);
	XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0] == vertical);

	const MBoard partial = XgMakeBoard({
		L"アイスクリーム#..",
		L"ABCDEFGHIJ" }, RULE_DONTCORNERBLACK);
	XG_SOLVE_CHECK(solve(partial) == S_OK);
	XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0].IsFull());
	for (INT j = 0; j < 8; ++j)
		XG_SOLVE_CHECK(solutions[0].GetCell0(j, 0) == partial.GetCell0(j, 0));

	// 長い未完成語を許さず、辞書にない長さの完成語は許す。
	std::atomic<bool> cancel(false);
	const MBoard incomplete = XgMakeBoard({
		L"アイス.リーム",
		L"ABC#EFG" }, RULE_DONTDOUBLEBLACK);
	XG_SOLVE_CHECK(XgAlgo1Generate(dict, incomplete, 5, cancel, solutions, error,
		TRUE, 1, 1, 1000) == S_FALSE);

	const MBoard shortWord = XgMakeBoard({ L"ABC#", L"DEFG" });
	XG_SOLVE_CHECK(solve(shortWord) == S_OK);
	XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0] == shortWord);

	MDict symmetricDict;
	XG_SOLVE_CHECK(SUCCEEDED(symmetricDict.make_mini_dict(MStringListW{
		L"AB", L"ABCDEFG", L"アA", L"イA", L"イB", L"スB", L"スC",
		L"クC", L"クD", L"リD", L"リE", L"ーE", L"ーF", L"ムF", L"ムG",
		L"アイスクリームABCDEF", L"AI", L"BJ", L"CK", L"DL", L"EM", L"FN" })));
	auto solveSymmetric = [&](const MBoard& board) {
		solutions.clear();
		error.clear();
		return XgAlgo4([&](HRESULT, std::vector<MBoard>& result, size_t, MStringW& message) {
			solutions = std::move(result);
			error = std::move(message);
		}, symmetricDict, board, 5, 1, FALSE, 1, 1000);
	};
	const MBoard point = XgMakeBoard({
		L"アイスクリーム#",
		L"........" }, RULE_POINTSYMMETRY);
	XG_SOLVE_CHECK(solveSymmetric(point) == S_OK);
	XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0].IsFull());
	XG_SOLVE_CHECK(solutions[0].GetCell0(0, 1) == ZEN_BLACK);
	for (INT j = 0; j < 7; ++j)
		XG_SOLVE_CHECK(solutions[0].GetCell0(j + 1, 1) == L"ABCDEFG"[j]);

	const MBoard verticalSymmetry = XgMakeBoard({
		L"アイスクリーム#",
		L"........" }, RULE_LINESYMMETRYV);
	XG_SOLVE_CHECK(solveSymmetric(verticalSymmetry) == S_OK);
	XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0].IsFull());
	for (INT j = 0; j < 7; ++j)
		XG_SOLVE_CHECK(solutions[0].GetCell0(j, 1) == L"ABCDEFG"[j]);
	XG_SOLVE_CHECK(solutions[0].GetCell0(7, 1) == ZEN_BLACK);

	const MBoard horizontalSymmetry = XgMakeBoard({
		L"#アイスクリーム......#",
		L"ABCDEFGHIJKLMNO" }, RULE_LINESYMMETRYH);
	XG_SOLVE_CHECK(solveSymmetric(horizontalSymmetry) == S_OK);
	XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0].IsFull());
	for (INT j = 0; j < 6; ++j)
		XG_SOLVE_CHECK(solutions[0].GetCell0(j + 8, 0) == L"ABCDEF"[j]);

	symmetricDict.m_forbidden_words.insert(L"ABCDEFG");
	XG_SOLVE_CHECK(solveSymmetric(point) == S_FALSE);

	MDict shortDict;
	XG_SOLVE_CHECK(SUCCEEDED(shortDict.make_mini_dict(MStringListW{L"AB", L"ABCDEFG"})));
	const INT ruleSets[] = {0, RULE_POINTSYMMETRY, RULE_LINESYMMETRYV, RULE_LINESYMMETRYH};
	for (INT rules : ruleSets) {
		const MBoard empty(6, 4, rules);
		XG_SOLVE_CHECK(XgAlgo1Generate(shortDict, empty, 2, cancel, solutions, error,
			FALSE, 1, 1, 1000) == S_OK);
		XG_SOLVE_CHECK(solutions.size() == 1 && solutions[0].AreBlacksOK());
		const MBoard& pattern = solutions[0];
		for (INT direction = 0; direction < 2; ++direction) {
			const INT lines = direction ? pattern.Columns() : pattern.Rows();
			const INT cells = direction ? pattern.Rows() : pattern.Columns();
			for (INT line = 0; line < lines; ++line) {
				INT length = 0;
				for (INT cell = 0; cell < cells; ++cell) {
					const WCHAR ch = direction ? pattern.GetCell0(line, cell) : pattern.GetCell0(cell, line);
					length = ch == ZEN_BLACK ? 0 : length + 1;
					XG_SOLVE_CHECK(length <= 2);
				}
			}
		}
	}
}
#undef XG_SOLVE_CHECK

int main(int argc, char** argv) {
#if defined(_MSC_VER) && !defined(NDEBUG)
	XgEnableMemoryLeakDetection();
#endif
	try {
		HRESULT hr = XgInitialize();
		if (FAILED(hr)) {
			printf("XgInitialize failed: 0x%08lX\n", hr);
			return hr;
		}

		if (argc == 2 && strcmp(argv[1], "--html-io-only") == 0) {
			XgHtmlFileUnitTest();
			XgUninitialize();
			return S_OK;
		}
		if (argc == 2 && strcmp(argv[1], "--fixed-word-solve-only") == 0) {
			XgFixedWordSolveTest();
			XgUninitialize();
			return S_OK;
		}
		if (argc == 2 && strcmp(argv[1], "--core-regressions-only") == 0) {
			XgCoreRegressionTest();
			XgUninitialize();
			return S_OK;
		}
		if (argc == 2 && strcmp(argv[1], "--file-load-regressions-only") == 0) {
			XgFileLoadRegressionTest();
			XgUninitialize();
			return S_OK;
		}

		XgUnitTest();
		XgCoreRegressionTest();
		MDict::unittest();
		XgHistogramUnitTest();
		XgBoardTextIOUnitTest();
		XgHtmlFileUnitTest();
		XgFileLoadRegressionTest();
		//XgPatFileUnitTest(); // 時間がかかる
		XgFlipBoardUnitTest();
		//XgAlgo1UnitTest();
		//XgAlgo2UnitTest();
		//XgAlgo3UnitTest();
		//XgAlgo4UnitTest();

		//MUILanguageDialog::UnitTest();
		//MNewDialog::UnitTest();
		//MJumpDialog::UnitTest();
		//MNotesDialog::UnitTest();
		//MTextBoxDialog::UnitTest();

		XgAlgo1UnitTest();
		XgAlgo2UnitTest();
		XgAlgo3UnitTest();
		XgAlgo4UnitTest();
		XgAlgo5UnitTest();
		//MCluesWnd::UnitTest();

		//MPatternDialog::UnitTest();
		//MRulePresetDialog::UnitTest();
		//Clues_UnitTest();

		XgUninitialize();
	} catch (const std::bad_alloc&) {
		XgUninitialize();
		return E_OUTOFMEMORY;
	}

	return S_OK;
}
