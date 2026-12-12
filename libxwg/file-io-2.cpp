// file-io-2.cpp --- File Input/Output Part 2
// Author: katahiromz
// License: MIT

#include "file-io-2.h"
#include "board-image.h"
#include "board-text-io.h"
#include "marks.h"
#include <cerrno>
#include <climits>
#include <cstdint>
#include <map>
#include <set>

static BOOL __fastcall XgParseStrictInteger(const MStringW& text, INT& value) {
	if (text.empty())
		return FALSE;
	WCHAR *end = nullptr;
	errno = 0;
	const long parsed = wcstol(text.c_str(), &end, 10);
	if (errno == ERANGE || end == text.c_str() || *end != L'\0' ||
		parsed < INT_MIN || parsed > INT_MAX)
	{
		return FALSE;
	}
	value = INT(parsed);
	return TRUE;
}

static BOOL __fastcall XgParseStrictPositiveInteger(const MStringW& text, INT& value) {
	return XgParseStrictInteger(text, value) && value > 0;
}

#ifdef USE_JSON
	#include "../json/include/nlohmann/json.hpp"
	using json = nlohmann::json;
#endif

// マーク文字列を取得する2。
static void __fastcall XgGetStringOfMarks2(MBoardDisplay& display, MStringW& str) {
	WCHAR sz[64];
	str.clear();
	INT i = 0;
	for (const auto& mark : display.m_vMarks) {
		const WCHAR szLetter[2] = { display.m_solution.GetCell(mark.m_j, mark.m_i), 0 };
		auto letter = XgConvertString(szLetter);
		StringCchPrintfW(sz, _countof(sz), L"MARK%d. (%u, %u): %s\n",
						 i + 1, mark.m_j + 1, mark.m_i + 1, letter.c_str());
		str += sz;
		++i;
	}
}

// XDファイルを読み込む。
BOOL XgLoadXDFile(MBoardDisplay& display, LPCWSTR filename) {
	// とにかく全部読み込む。
	MStringW text;
	if (!XgReadTextFileAll(filename, text, FALSE))
		return FALSE;

	MStringW header, notes;
	MStringListW lines, rows, clues, marks;
	std::vector<MPlaceInfo> vHorzInfo, vVertInfo;
	MStringMapW word2clue;
	std::unordered_map<WCHAR, INT> mapNumCro1;
	std::unordered_map<INT, WCHAR> mapNumCro2;
	XG_VIEW_MODE view_mode = display.m_nViewMode;
	INT nRules = display.m_board.Rules();
	std::vector<MBoardPos> vMarks;

	// 文字列を行に分割する。
	INT iSection = 0;
	INT cEmpty = 0;
	XgStrSplit(lines, text.c_str(), L"\n");

	// 各行について。
	for (auto& line : lines) {
		XgStrTrim(line); // 前後の空白を取り除く。

		if (line.empty() && iSection < 3) {
			if (cEmpty == 1) {
				++iSection;
			}
			++cEmpty; // 空行を数える。
		} else {
			cEmpty = 0;
			switch (iSection) { // セクションに応じて分岐。
			case 0:
				header += line;
				header += L"\r\n";
				break;
			case 1:
				rows.push_back(line);
				break;
			case 2:
				clues.push_back(line);
				break;
			case 3:
				// 二重マス単語。
				if (line.size() > 4 && line.find(L"MARK") == 0 &&
					L'0' <= line[4] && line[4] <= L'9') {
					marks.push_back(line);
				} else if (line.size() > 7 && line.find(L"NUMCRO-") == 0 &&
					L'0' <= line[7] && line[7] <= L'9') {
					// ナンクロモード。
					const auto ich = line.find(L": ");
					if (ich != line.npos && ich + 2 < line.size()) {
						INT number;
						if (XgParseStrictPositiveInteger(line.substr(7, ich - 7), number)) {
							WCHAR ch = line.c_str()[ich + 2];
							mapNumCro1[ch] = number;
							mapNumCro2[number] = ch;
						}
					}
				} else if (line.find(L"Box: ") == 0) {
					// ボックスは廃止。
				} else if (line.find(L"ViewMode:") == 0) {
					// ビューモード。
					view_mode = static_cast<XG_VIEW_MODE>(wcstoul(&line[9], nullptr, 0));
					switch (view_mode) {
					case XG_VIEW_NORMAL:
					case XG_VIEW_SKELETON:
						break;
					default:
						if (XgIsUserJapanese())
							view_mode = XG_VIEW_NORMAL;
						else
							view_mode = XG_VIEW_SKELETON;
					}
				} else if (line.find(L"Policy:") == 0) {
					nRules = (wcstoul(&line[7], nullptr, 0) | RULE_DONTDIVIDE);
				} else {
					notes += line;
					notes += L"\r\n";
				}
				break;
			default:
				break;
			}
		}
	}

	// 妥当性チェック。
	if (header.empty())
		return FALSE;
	if (rows.size() < XG_MIN_SIZE || rows[0].size() < XG_MIN_SIZE)
		return FALSE;
	if (rows.size() > XG_MAX_SIZE || rows[0].size() > XG_MAX_SIZE)
		return FALSE;
	for (auto& line : rows) {
		if (line.size() != rows[0].size())
			return FALSE;
	}

	// 正規化。
	for (auto& line : rows) {
		for (auto& ch : line) {
			if (ch == L' ' || ch == L'_' || ch == ZEN_UNDERLINE)
				ch = ZEN_SPACE;
			else if (ch == L'#' || ch == ZEN_SHARP1 || ch == ZEN_SHARP2 || ch == L'.' || ch == ZEN_DOT)
				ch = ZEN_BLACK;
		}
		line = XgNormalizeString(line);
	}

	// 二重マスを解析する。
	for (auto& mark : marks) {
		if (mark.size() > 4 && mark.substr(0, 4) == L"MARK" &&
			L'0' <= mark[4] && mark[4] <= L'9') {
			const auto i0 = mark.find(L'(');
			const auto i1 = mark.find(L", ");
			const auto i2 = mark.find(L')', i1 == mark.npos ? 0 : i1 + 2);
			if (i0 == mark.npos || i1 == mark.npos || i0 >= i1 ||
				i2 == mark.npos || i1 + 2 >= i2)
				continue;
			INT x, y;
			if (!XgParseStrictPositiveInteger(mark.substr(i0 + 1, i1 - i0 - 1), x) ||
				!XgParseStrictPositiveInteger(mark.substr(i1 + 2, i2 - i1 - 2), y))
				continue;
			--x;
			--y;
			if (0 <= x && x < INT(rows[0].size()) &&
				0 <= y && y < INT(rows.size()) && rows[y][x] != ZEN_BLACK)
			{
				XgSetMark(vMarks, MBoardPos(x, y));
			}
		}
	}

	// 盤面を構築する。
	const INT nColumns = INT(rows[0].size()), nRows = INT(rows.size());
	MBoard board(nColumns, nRows, nRules);
	for (INT iRow = 0; iRow < nRows; ++iRow) {
		for (INT jColumn = 0; jColumn < nColumns; ++jColumn) {
			board.SetCell(jColumn, iRow, rows[iRow][jColumn]);
		}
	}

	display.m_bSolved = FALSE;
	if (board.IsFull() && clues.size()) {
		// 番号付け。
		if (XgDoNumbering(board, vHorzInfo, vVertInfo)) {
			std::set<std::pair<WCHAR, INT>> clueSlots;
			// 単語からカギへの写像を構築する。
			for (auto& str0 : clues) {
				XgStrTrim(str0);
				if (str0 == L"(No clues)" && clueSlots.empty())
					break;
				if (str0.empty() || (str0[0] != L'A' && str0[0] != L'D'))
					return FALSE;
				const auto iDot = str0.find(L'.');
				const auto iTilda = str0.rfind(L'~');
				if (iDot == str0.npos || iTilda == str0.npos || iTilda <= iDot)
					return FALSE;
				INT number;
				if (!XgParseStrictInteger(str0.substr(1, iDot - 1), number) || number <= 0)
					return FALSE;
				if (!clueSlots.emplace(str0[0], number).second)
					return FALSE;
				auto word = str0.substr(iTilda + 1);
				XgStrTrim(word);
				word = XgNormalizeString(word);
				const auto& places = str0[0] == L'A' ? vHorzInfo : vVertInfo;
				BOOL found = FALSE;
				for (const auto& place : places) {
					if (place.m_number == number && place.m_word == word) {
						found = TRUE;
						break;
					}
				}
				if (!found)
					return FALSE;
				auto hint = str0.substr(iDot + 1, iTilda - (iDot + 1));
				XgStrTrim(hint);
				word2clue[word] = hint;
			}
			if (!clueSlots.empty() &&
				clueSlots.size() != vHorzInfo.size() + vVertInfo.size())
			{
				return FALSE;
			}
			display.m_bSolved = !word2clue.empty();
		}
	}

	// 盤面を構築する。
	display.m_vHorzInfo = std::move(vHorzInfo);
	display.m_vVertInfo = std::move(vVertInfo);
	display.m_board = board;
	xg_nRules = board.Rules();
	display.m_solution = board;
	if (display.m_bSolved)
		display.m_board.ClearLetters();
	display.m_caret_pos = { 0, 0 };
	display.m_bCheckingAnswer = FALSE;
	display.m_header = std::move(header);
	display.m_notes = std::move(notes);
	display.m_word2clue = std::move(word2clue);
	display.m_mapNumCro1 = std::move(mapNumCro1);
	display.m_mapNumCro2 = std::move(mapNumCro2);
	display.m_vMarks = std::move(vMarks);
	display.m_bNumCroMode = FALSE;
	display.m_nViewMode = view_mode;
	// XD の NUMCRO 行はモード情報として扱い、番号は解から再生成する。
	if (display.m_mapNumCro1.size())
		XgMakeItNumCro(display);
	return TRUE;
}

// XDファイルを書き込む。
BOOL XgSaveXDFile(MBoardDisplay& display, LPCWSTR filename) {
	// ファイルを作成する。
	FILE *fout = _wfopen(filename, L"wb");
	if (!fout)
		return FALSE;
	auto closeFile = [&]() noexcept -> BOOL {
		if (!fout)
			return TRUE;
		FILE *file = fout;
		fout = nullptr;
		return fclose(file) == 0;
	};

	auto& board = display.m_bSolved ? display.m_solution : display.m_board;
	auto& vHorzInfo = display.m_vHorzInfo;
	auto& vVertInfo = display.m_vVertInfo;
	auto& word2clue = display.m_word2clue;
	auto& vMarks = display.m_vMarks;

	// アジア系を検出する。
	BOOL bAsian = FALSE;
	for (INT i = 0; i < board.Rows(); ++i) {
		for (INT j = 0; j < board.Columns(); ++j) {
			const WCHAR ch = board.GetCell(j, i);
			if (XgIsCharKanaW(ch) || XgIsCharKanjiW(ch) || ch == ZEN_PROLONG || XgIsCharHangulW(ch)) {
				bAsian = TRUE;
				j = board.Columns();
				i = board.Rows();
			}
		}
	}

	try {
		// ヘッダ。
		auto strHeader = display.m_header;
		XgStrTrim(strHeader);
		if (strHeader.empty()) {
			WCHAR szFileTitle[MAX_PATH];
			StringCchCopyW(szFileTitle, _countof(szFileTitle), PathFindFileNameW(filename));
			PathRemoveExtensionW(szFileTitle);
			fprintf(fout, "Title: %s\n", Utf8FromWide(szFileTitle).c_str());
			fprintf(fout, "Author: \n");
			fprintf(fout, "Editor: \n");
			fprintf(fout, "Copyright: \n");
			SYSTEMTIME st;
			::GetLocalTime(&st);
			fprintf(fout, "Date: %04u-%02u-%02u\n", st.wYear, st.wMonth, st.wDay);
		} else {
			XgStrReplace(strHeader, L"\r\n", L"\n");
			XgStrTrim(strHeader);
			fprintf(fout, "%s\n", Utf8FromWide(strHeader).c_str());
		}
		fprintf(fout, "\n\n");

		// マス。
		for (INT i = 0; i < board.Rows(); ++i) {
			MStringW row;
			for (INT j = 0; j < board.Columns(); ++j) {
				const WCHAR ch = board.GetCell(j, i);
				if (bAsian) {
					if (ch == ZEN_SPACE)
						row += ZEN_UNDERLINE;
					else if (ch == ZEN_BLACK)
						row += ZEN_BLACK;
					else
						row += ch;
				} else {
					if (ch == ZEN_SPACE)
						row += L'_';
					else if (ch == ZEN_BLACK)
						row += L'#';
					else
						row += ch;
				}
			}
			if (bAsian) {
				if (display.m_bHiragana)
					row = XgLCMapString(row, LCMAP_HIRAGANA);
			} else {
				row = XgNaturalizeString(row);
				if (!display.m_bLowercase)
					row = XgLCMapString(row, LCMAP_UPPERCASE);
			}
			fprintf(fout, "%s\n", Utf8FromWide(row).c_str());
		}
		fprintf(fout, "\n\n");

		// ヒント。
		if (display.m_bSolved && (vHorzInfo.size() || vVertInfo.size())) {
			char line[512];
			MStringA strACROSS, strDOWN;
			// タテのカギ。
			for (auto& tate_hint : vVertInfo) {
				auto word = tate_hint.m_word;
				StringCchPrintfA(line, _countof(line), "D%d. %s ~ %s\n",
								 tate_hint.m_number,
								 Utf8FromWide(word2clue[word]).c_str(),
								 Utf8FromWide(word).c_str());
				strDOWN += line;
			}
			// ヨコのカギ。
			for (auto& yoko_hint : vHorzInfo) {
				auto word = yoko_hint.m_word;
				StringCchPrintfA(line, _countof(line), "A%d. %s ~ %s\n",
								 yoko_hint.m_number,
								 Utf8FromWide(word2clue[word]).c_str(),
								 Utf8FromWide(word).c_str());
				strACROSS += line;
			}

			fprintf(fout, "%s\n%s\n\n", strACROSS.c_str(), strDOWN.c_str());
		} else {
			// ヒントなし。
			fprintf(fout, "(No clues)\n\n\n");
		}

		// マーク。
		if (vMarks.size()) {
			MStringW strMarks;
			XgGetStringOfMarks2(display, strMarks);
			fprintf(fout, "%s\n\n", Utf8FromWide(strMarks).c_str());
		}

		// ビューモード。
		fprintf(fout, "ViewMode: %d\n\n", display.m_nViewMode);

		// NUMCRO-%04d: <文字> の行を番号順に出力する。読み込み時は解から番号を再生成する。
		if (display.m_bNumCroMode) {
			std::map<INT, WCHAR> mapping;
			for (auto& pair : display.m_mapNumCro1) {
				mapping[pair.second] = pair.first;
			}
			for (auto& pair : mapping) {
				const WCHAR sz[2] = { pair.second, 0 };
				fprintf(fout, "NUMCRO-%04d: %s\n", pair.first, Utf8FromWide(sz).c_str());
			}
			fprintf(fout, "\n");
		}

		// 備考欄。
		if (display.m_notes.size()) {
			auto str = display.m_notes;
			XgStrReplace(str, L"\r\n", L"\n");
			XgStrTrim(str);
			if (str.size()) {
				fprintf(fout, "%s\n", Utf8FromWide(str).c_str());
			}
		}

		// ルール。
		fprintf(fout, "\nPolicy: %d\n", xg_nRules);

		const BOOL write_ok = !ferror(fout);
		const BOOL close_ok = closeFile();
		if (!write_ok || !close_ok) {
			::DeleteFileW(filename);
			return FALSE;
		}
		return TRUE;
	}
	catch(...)
	{
		closeFile();
	}

	// 正しく書き込めなかった。不正なファイルを消す。
	::DeleteFileW(filename);
	return FALSE;
}

struct ECW_ENTRY {
	MStringW word;
	INT iColumn;
	INT iRow;
	MStringW clue;
	BOOL across;
};

static BOOL __fastcall XgReadCrpInteger(LPCWSTR key, LPCWSTR filename, INT& value) {
	WCHAR text[64];
	const DWORD length = GetPrivateProfileStringW(
		L"Cross", key, L"", text, _countof(text), filename);
	if (length == 0 || length >= _countof(text) - 1)
		return FALSE;
	MStringW valueText = text;
	XgStrTrim(valueText);
	return XgParseStrictInteger(valueText, value);
}

static BOOL __fastcall XgReadCrpString(
	LPCWSTR section, LPCWSTR key, LPCWSTR filename, MStringW& value)
{
	WCHAR text[32768];
	const DWORD length = GetPrivateProfileStringW(
		section, key, L"", text, _countof(text), filename);
	if (length >= _countof(text) - 1)
		return FALSE;
	value.assign(text, length);
	return TRUE;
}

BOOL __fastcall XgParseEcwEntry(std::vector<ECW_ENTRY>& entries, const MStringW& line, BOOL across) {
	const auto firstColon = line.find(L':');
	if (firstColon == line.npos)
		return FALSE;
	const auto secondColon = line.find(L':', firstColon + 1);
	if (secondColon == line.npos)
		return FALSE;

	MStringW word = line.substr(0, firstColon);
	MStringW location = line.substr(firstColon + 1, secondColon - firstColon - 1);
	MStringW clue = line.substr(secondColon + 1);
	XgStrTrim(word);
	XgStrTrim(location);
	XgStrTrim(clue);
	if (word.empty() || location.empty())
		return FALSE;

	MStringListW column_and_row;
	XgStrSplit(column_and_row, location, L",");
	if (column_and_row.size() != 2)
		return FALSE;

	XgStrTrim(column_and_row[0]);
	XgStrTrim(column_and_row[1]);
	INT iColumn, iRow;
	if (!XgParseStrictInteger(column_and_row[0], iColumn) ||
		!XgParseStrictInteger(column_and_row[1], iRow) ||
		iColumn <= 0 || iRow <= 0)
		return FALSE;

	ECW_ENTRY entry = { XgNormalizeString(word), iColumn, iRow, clue, across };
	if (entry.word.empty())
		return FALSE;
	entries.push_back(entry);
	return TRUE;
}

// ECW (EclipseCrossword) 形式のファイルを読み込む。
BOOL XgLoadEcwFile(MBoardDisplay& display, LPCWSTR filename) {
	// とにかく全部読み込む。
	MStringW text;
	if (!XgReadTextFileAll(filename, text, TRUE))
		return FALSE;

	// 行に分割する。
	MStringListW lines;
	XgStrSplit(lines, text.c_str(), L"\n");

	MStringW title, copyright, author;
	MStringMapW word2clue;
	INT width = 0, height = 0;
	std::vector<ECW_ENTRY> entries;
	BOOL across = FALSE, down = FALSE;
	std::vector<MPlaceInfo> vHorzInfo, vVertInfo;

	// 1行ずつ処理する。
	for (auto& line : lines) {
		XgStrTrim(line);
		if (line.empty()) // 空行？
			continue;
		if (line[0] == L';') // コメント行？
			continue;

		size_t index;

		index = line.find(L"Title:");
		if (index == 0) {
			title = &line.c_str()[6];
			XgStrTrim(title);
			continue;
		}

		index = line.find(L"Author:");
		if (index == 0) {
			author = &line.c_str()[7];
			XgStrTrim(author);
			continue;
		}

		index = line.find(L"Width:");
		if (index == 0) {
			if (!XgParseStrictInteger(line.substr(6), width) ||
				width <= 1 || width > XG_MAX_SIZE)
				return FALSE;
			continue;
		}

		index = line.find(L"Height:");
		if (index == 0) {
			if (!XgParseStrictInteger(line.substr(7), height) ||
				height <= 1 || height > XG_MAX_SIZE)
				return FALSE;
			continue;
		}

		index = line.find(L"CodePage:");
		if (index == 0) {
			continue;
		}

		index = line.find(L"Copyright:");
		if (index == 0) {
			copyright = &line.c_str()[10];
			XgStrTrim(copyright);
			continue;
		}

		if (line[0] == L'*') {
			line = line.substr(1);
			XgStrTrim(line);
			across = down = FALSE;
			if (lstrcmpiW(line.c_str(), L"Across words") == 0) {
				across = TRUE;
				continue;
			}
			if (lstrcmpiW(line.c_str(), L"Down words") == 0) {
				down = TRUE;
			}
			continue;
		}

		if (across) {
			if (!XgParseEcwEntry(entries, line, TRUE))
				return FALSE;
			continue;
		}
		if (down) {
			if (!XgParseEcwEntry(entries, line, FALSE))
				return FALSE;
			continue;
		}
	}

	if (width < XG_MIN_SIZE || height < XG_MIN_SIZE)
		return FALSE;
	if (width > XG_MAX_SIZE || height > XG_MAX_SIZE)
		return FALSE;

	for (const auto& entry : entries) {
		if (entry.iColumn > width || entry.iRow > height ||
			(entry.across && entry.word.size() > size_t(width - entry.iColumn + 1)) ||
			(!entry.across && entry.word.size() > size_t(height - entry.iRow + 1)))
		{
			return FALSE;
		}
	}

	MBoard board(width, height, display.m_board.Rules(), ZEN_BLACK);
	for (auto& entry : entries) {
		for (size_t i = 0; i < entry.word.size(); ++i) {
			const INT x = entry.across ? INT(i) + entry.iColumn - 1 : entry.iColumn - 1;
			const INT y = entry.across ? entry.iRow - 1 : INT(i) + entry.iRow - 1;
			const WCHAR current = board.GetCell(x, y);
			if (current != ZEN_BLACK && current != entry.word[i])
				return FALSE;
			if (entry.across) {
				board.SetCell(x, y, entry.word[i]);
			} else {
				board.SetCell(x, y, entry.word[i]);
			}
		}
	}

	MStringW header;
	header += L"Title: " + title + L"\r\n";
	header += L"Author: " + author + L"\r\n";
	header += L"Copyright: " + copyright;

	display.m_bSolved = FALSE;
	if (board.IsFull()) {
		// 番号付け。
		if (XgDoNumbering(board, vHorzInfo, vVertInfo)) {
			std::vector<bool> matchedAcross(vHorzInfo.size(), false);
			std::vector<bool> matchedDown(vVertInfo.size(), false);
			for (const auto& entry : entries) {
				const auto& places = entry.across ? vHorzInfo : vVertInfo;
				auto& matched = entry.across ? matchedAcross : matchedDown;
				BOOL found = FALSE;
				for (size_t i = 0; i < places.size(); ++i) {
					const auto& place = places[i];
					if (place.m_jCol == entry.iColumn - 1 &&
						place.m_iRow == entry.iRow - 1 &&
						place.m_word == entry.word)
					{
						if (matched[i])
							return FALSE;
						matched[i] = true;
						found = TRUE;
						break;
					}
				}
				if (!found)
					return FALSE;
			}
			for (bool matched : matchedAcross) {
				if (!matched)
					return FALSE;
			}
			for (bool matched : matchedDown) {
				if (!matched)
					return FALSE;
			}

			// 単語からカギへの写像を構築する。
			for (auto& entry : entries) {
				word2clue[entry.word] = entry.clue;
			}
			display.m_bSolved = !word2clue.empty();
		}
	}

	// 盤面を構築する。
	display.m_vHorzInfo = std::move(vHorzInfo);
	display.m_vVertInfo = std::move(vVertInfo);
	display.m_board = board;
	xg_nRules = board.Rules();
	display.m_solution = board;
	if (display.m_bSolved)
		display.m_board.ClearLetters();
	display.m_caret_pos = { 0, 0 };
	display.m_bCheckingAnswer = FALSE;
	display.m_header = std::move(header);
	display.m_notes.clear();
	display.m_word2clue = std::move(word2clue);
	display.m_mapNumCro1.clear();
	display.m_mapNumCro2.clear();
	display.m_bNumCroMode = FALSE;
	display.m_vMarks.clear();
	display.m_nViewMode = XG_VIEW_SKELETON;
	return TRUE;
}

// CRP/CRXファイル（Crossword Builder）を読み込む。
BOOL XgLoadCrpFile(MBoardDisplay& display, LPCWSTR filename) {
	// サイズのチェック。
	INT nWidth, nHeight;
	if (!XgReadCrpInteger(L"Width", filename, nWidth) ||
		!XgReadCrpInteger(L"Height", filename, nHeight))
	{
		return FALSE;
	}
	if (nWidth < XG_MIN_SIZE || nHeight < XG_MIN_SIZE)
		return FALSE;
	if (nWidth > XG_MAX_SIZE || nHeight > XG_MAX_SIZE)
		return FALSE;

	// マスの処理。
	std::vector<MStringW> rows;
	for (INT i = 0; i < nHeight; ++i) {
		WCHAR szName[128];
		StringCchPrintf(szName, _countof(szName), L"Line%d", i + 1);
		MStringW str;
		if (!XgReadCrpString(L"Cross", szName, filename, str))
			return FALSE;

		XgStrTrim(str);
		XgStrReplace(str, L",", L"");
		XgStrReplace(str, { ZEN_UNDERLINE } , { ZEN_SPACE });
		str = XgNormalizeString(str);
		if (INT(str.size()) != nWidth)
			return FALSE;

		rows.push_back(str);
	}
	MBoard board(nWidth, nHeight, display.m_board.Rules());
	for (INT iRow = 0; iRow < nHeight; ++iRow) {
		for (INT jColumn = 0; jColumn < nWidth; ++jColumn) {
			board.SetCell(jColumn, iRow, rows[iRow][jColumn]);
		}
	}

	// カギの処理。
	std::vector<MPlaceInfo> vHorzInfo, vVertInfo;
	BOOL isSolved = FALSE;
	MStringMapW word2clue;
	if (board.IsFull()) {
		// 番号付け。
		if (XgDoNumbering(board, vHorzInfo, vVertInfo)) {
			MStringW clueCountText;
			if (!XgReadCrpString(L"Clue", L"Count", filename, clueCountText))
				return FALSE;
			XgStrTrim(clueCountText);
			INT nClueCount = 0;
			if (!clueCountText.empty() &&
				(!XgParseStrictInteger(clueCountText, nClueCount) || nClueCount < 0))
			{
				return FALSE;
			}
			if (nClueCount > 0) { // CRP形式の場合。
				if (nClueCount > INT(vHorzInfo.size() + vVertInfo.size()))
					return FALSE;
				for (INT i = 0; i < nClueCount; ++i) {
					WCHAR szName[128];
					StringCchPrintfW(szName, _countof(szName), L"Clue%d", i + 1);
					MStringW str;
					if (!XgReadCrpString(L"Clue", szName, filename, str))
						return FALSE;
					XgStrTrim(str);
					if (str.empty())
						return FALSE;
					auto ich0 = str.find(L':');
					if (ich0 != str.npos) {
						auto word = XgNormalizeString(str.substr(0, ich0));
						auto hint = str.substr(ich0 + 1);
						word2clue[word] = hint;
					} else {
						word2clue[str] = L"";
					}
				}
			} else { // CRX形式の場合。
				// タテ。
				for (const auto& item : vVertInfo) {
					WCHAR szName[128];
					StringCchPrintfW(szName, _countof(szName), L"Down%d", item.m_number);
					MStringW str;
					if (!XgReadCrpString(L"Clue", szName, filename, str))
						return FALSE;

					XgStrTrim(str);
					if (str.empty())
						continue;
					if (str == L"{N/A}")
						continue;
					word2clue[item.m_word] = str;
				}
				// ヨコ。
				for (const auto& item : vHorzInfo) {
					WCHAR szName[128];
					StringCchPrintfW(szName, _countof(szName), L"Across%d", item.m_number);
					MStringW str;
					if (!XgReadCrpString(L"Clue", szName, filename, str))
						return FALSE;

					XgStrTrim(str);
					if (str.empty())
						continue;
					if (str == L"{N/A}")
						continue;
					word2clue[item.m_word] = str;
				}
			}
			for (const auto& clue : word2clue) {
				BOOL found = FALSE;
				for (const auto& place : vHorzInfo) {
					if (place.m_word == clue.first) {
						found = TRUE;
						break;
					}
				}
				for (const auto& place : vVertInfo) {
					if (place.m_word == clue.first) {
						found = TRUE;
						break;
					}
				}
				if (!found)
					return FALSE;
			}
			isSolved = !word2clue.empty();
		}
	}

	// 盤面を構築する。
	display.m_vHorzInfo = std::move(vHorzInfo);
	display.m_vVertInfo = std::move(vVertInfo);
	display.m_board = board;
	xg_nRules = board.Rules();
	display.m_solution = board;
	display.m_bSolved = isSolved;
	if (display.m_bSolved)
		display.m_board.ClearLetters();
	display.m_caret_pos = { 0, 0 };
	display.m_bCheckingAnswer = FALSE;
	display.m_header.clear();
	display.m_notes.clear();
	display.m_word2clue = std::move(word2clue);
	display.m_mapNumCro1.clear();
	display.m_mapNumCro2.clear();
	display.m_bNumCroMode = FALSE;
	display.m_vMarks.clear();
	display.m_nViewMode = XG_VIEW_NORMAL;
	return TRUE;
}

// XWDファイルのカギ文字列をパースする。
BOOL XgParseClues(MStringMapW& word2clue, const MStringW& text) {
	word2clue.clear();

	for (size_t i = 0;;) {
		auto i3 = text.find(L"≪", i); // U+226A
		if (i3 == text.npos)
			break;
		i3 += wcslen(L"≪"); // U+226A

		auto i4 = text.find(L"≫", i3); // U+226B
		if (i4 == text.npos)
			return FALSE;
		auto word = text.substr(i3, i4 - i3);
		word = XgNormalizeString(word);
		i4 += wcslen(L"≫"); // U+226B

		auto i5 = text.find(L'\n', i4);
		if (i5 == text.npos) {
			auto hint = text.substr(i4);
			XgStrReplace(hint, L"\r", L"");
			XgStrReplace(hint, L"\n", L"");
			XgStrReplace(hint, L"\t", L"");
			XgStrTrim(hint);
			auto inserted = word2clue.emplace(word, hint);
			if (!inserted.second && inserted.first->second != hint)
				return FALSE;
			break;
		} else {
			auto hint = text.substr(i4, i5 - i4);
			XgStrReplace(hint, L"\r", L"");
			XgStrReplace(hint, L"\n", L"");
			XgStrReplace(hint, L"\t", L"");
			XgStrTrim(hint);
			auto inserted = word2clue.emplace(word, hint);
			if (!inserted.second && inserted.first->second != hint)
				return FALSE;
			i = i5;
		}
	}

	return !word2clue.empty();
}

// XWDファイルの二重マスを読み込む。
static void XgSetStringOfMarks(std::vector<MBoardPos>& vMarks, const MBoard& board, LPCWSTR psz) {
	// 初期化する。
	vMarks.clear();

	// 区切り線があるか？
	LPCWSTR pch = XgIsUserJapanese() ? L"――――――――――――――" : L"----------------------------";
	psz = wcsstr(psz, pch);
	if (psz == nullptr) {
		// 区切り線がなければ二重マスの情報はない。
		return;
	}
	psz += wcslen(pch);

	// マーク文字列を解析する。
	while (*psz && *psz != ZEN_ULEFT) {
		// 読み飛ばし。
		while (*psz == L' ' || *psz == L'\r' || *psz == L'\n' || *psz == L'(')
			psz++;
		if (*psz == L'\0' || *psz == ZEN_ULEFT)
			break;

		// 列のインデックスを読み込む。
		const WCHAR *end = psz;
		while (L'0' <= *end && *end <= L'9')
			++end;
		INT j;
		if (end == psz || !XgParseStrictPositiveInteger(MStringW(psz, end), j))
			break;
		psz = end;
		if (!*psz || *psz == ZEN_ULEFT)
			break;

		// 読み飛ばし。
		while (*psz == L' ' || *psz == L',')
			psz++;

		// 行のインデックスを読み込む。
		end = psz;
		while (L'0' <= *end && *end <= L'9')
			++end;
		INT i;
		if (end == psz || !XgParseStrictPositiveInteger(MStringW(psz, end), i))
			break;
		psz = end;
		--i;
		--j;

		// 読み飛ばし。
		while (*psz == L')')
			psz++;

		while (XgIsCharKanaW(*psz) || XgIsCharHankakuAlphaW(*psz) ||
			   XgIsCharZenkakuAlphaW(*psz) || XgIsCharKanjiW(*psz) ||
			   XgIsCharHangulW(*psz) || *psz == ZEN_PROLONG)
		{
			psz++;
		}

		// 終わりであれば終了。
		if (!*psz || *psz == ZEN_ULEFT)
			break;

		if (0 <= j && j < board.Columns() && 0 <= i && i < board.Rows() &&
			board.GetCell(j, i) != ZEN_BLACK)
		{
			XgSetMark(vMarks, MBoardPos(j, i));
		}
	}
}

// XWDファイル（クロスワード ギバー）を読み込む。
BOOL XgLoadXwdFile(MBoardDisplay& display, LPCWSTR filename) {
	// とにかく全部読み込む。
	HANDLE hFile = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
		return FALSE;
	MAutoCloseHandle auto_close(hFile);
	DWORD size = GetFileSize(hFile, nullptr);
	if (size == INVALID_FILE_SIZE)
		return FALSE;
	if (size % sizeof(WCHAR) != 0)
		return FALSE;
	size /= sizeof(WCHAR);
	MStringW text;
	text.resize(size);
	DWORD has_read, cbSize = DWORD(size * sizeof(WCHAR));
	if (!ReadFile(hFile, text.data(), cbSize, &has_read, nullptr) || has_read != cbSize)
		return FALSE;

	// ヘッダーを取得して、取り除く。
	MStringW header;
	MStringW strHeaderSep = XgIsUserJapanese() ? L"----------(ここから)-----------\r\n" : L"----------(FROM HERE)-----------\r\n";
	auto i0 = text.find(strHeaderSep);
	if (i0 != text.npos) {
		header = text.substr(0, i0);
		text = text.substr(i0 + strHeaderSep.size());
	}
	XgStrTrim(header);

	// フッターの備考欄を取得して、取り除く。
	MStringW notes;
	MStringW strFooterSep = XgIsUserJapanese() ? L"----------(ここまで)-----------" : L"----------(TO HERE)-----------";
	auto i3 = text.find(strFooterSep);
	if (i3 != text.npos) {
		notes = text.substr(i3 + strFooterSep.size());
		MStringW strBelowIsNotes = XgIsUserJapanese() ? L"\r\n(以下、備考欄)" : L"\r\n(Remarks below)";
		if (notes.find(strBelowIsNotes) == 0)
			notes = notes.substr(strBelowIsNotes.size());
		text = text.substr(0, i3);
	}
	XgStrTrim(notes);

	// テキストから盤面を読み込む。
	MBoard board = display.m_board;
	if (!XgBoardFromText(board, text)) {
		return FALSE;
	}

	// 妥当性チェック。
	const INT nColumns = board.Columns(), nRows = board.Rows();
	if (nColumns < XG_MIN_SIZE || nRows < XG_MIN_SIZE)
		return FALSE;
	if (nColumns > XG_MAX_SIZE || nRows > XG_MAX_SIZE)
		return FALSE;

	// カギの処理。
	std::vector<MPlaceInfo> vHorzInfo, vVertInfo;
	BOOL bSolved = FALSE;
	MStringMapW word2clue;
	if (board.IsFull()) {
		// 番号付け。
		if (XgDoNumbering(board, vHorzInfo, vVertInfo)) {
			const BOOL hasClueData = text.find(L"≪") != text.npos;
			if (hasClueData && !XgParseClues(word2clue, text))
				return FALSE;
			if (!word2clue.empty()) {
				for (const auto& pair : word2clue) {
					BOOL found = FALSE;
					for (const auto& place : vHorzInfo) {
						if (place.m_word == pair.first) {
							found = TRUE;
							break;
						}
					}
					for (const auto& place : vVertInfo) {
						if (place.m_word == pair.first) {
							found = TRUE;
							break;
						}
					}
					if (!found)
						return FALSE;
				}
				bSolved = !word2clue.empty();
			}
		}
	}

	// XWDファイルの二重マスを読み込む。
	std::vector<MBoardPos> vMarks;
	XgSetStringOfMarks(vMarks, board, text.c_str());

	// 盤面を構築する。
	display.m_vHorzInfo = std::move(vHorzInfo);
	display.m_vVertInfo = std::move(vVertInfo);
	display.m_board = board;
	xg_nRules = board.Rules();
	display.m_solution = board;
	display.m_bSolved = bSolved;
	if (bSolved)
		display.m_board.ClearLetters();
	display.m_caret_pos = { 0, 0 };
	display.m_bCheckingAnswer = FALSE;
	display.m_header = std::move(header);
	display.m_notes = std::move(notes);
	display.m_word2clue = std::move(word2clue);
	display.m_mapNumCro1.clear();
	display.m_mapNumCro2.clear();
	display.m_bNumCroMode = FALSE;
	display.m_vMarks = std::move(vMarks);
	display.m_nViewMode = XG_VIEW_NORMAL;
	return TRUE;
}

#ifdef USE_JSON

// 文字列のルールを解析する。
static INT __fastcall XgParseRules(const MStringW& str)
{
	INT nRules = 0;
	MStringListW rules;
	if (str.find(L" / ") != str.npos) { // もし" / "が含まれていたら
		XgStrSplit(rules, str.c_str(), L"/"); // "/"で分割する。
	} else { // 含まれていなければ
		XgStrSplit(rules, str.c_str(), L" \t"); // 空白で分割する。
	}
	for (auto& rule : rules) {
		XgStrTrim(rule); // 前後の空白を取り除く。
		if (rule.empty())
			continue;
		if (rule == L"連黒禁" || rule == L"Prohibit adjacent blocks") {
			nRules |= RULE_DONTDOUBLEBLACK;
		} else if (rule == L"四隅黒禁" || rule == L"Prohibit blocks at 4 corners") {
			nRules |= RULE_DONTCORNERBLACK;
		} else if (rule == L"三方黒禁" || rule == L"Prohibit three-way blocks") {
			nRules |= RULE_DONTTRIDIRECTIONS;
		} else if (rule == L"分断禁" || rule == L"No division by blocks") {
			nRules |= RULE_DONTDIVIDE;
		} else if (rule == L"黒斜三連禁" || rule == L"Prohibit diagonal 3 blocks") {
			nRules |= RULE_DONTTHREEDIAGONALS;
		} else if (rule == L"黒斜四連禁" || rule == L"Prohibit diagonal 4 blocks") {
			nRules |= RULE_DONTFOURDIAGONALS;
		} else if (rule == L"黒マス点対称" || rule == L"Point symmetry of blocks") {
			nRules |= RULE_POINTSYMMETRY;
		} else if (rule == L"黒マス上下対称" || rule == L"Vertical symmetry of blocks") {
			nRules |= RULE_LINESYMMETRYV;
		} else if (rule == L"黒マス左右対称" || rule == L"Horizontal symmetry of blocks") {
			nRules |= RULE_LINESYMMETRYH;
		}
	}
	return nRules;
}

static auto XgWideFromJson = [](const json& j) -> MStringW {
	return WideFromUtf8(j.get<std::string>().c_str());
};

// XWJ (JSON)ファイル（クロスワード ギバー）を読み込む。
BOOL XgLoadXwjFile(MBoardDisplay& display, LPCWSTR filename) {
	// とにかく全部読み込む。
	MStringW wide;
	if (!XgReadTextFileAll(filename, wide, FALSE))
		return FALSE;

	BOOL success = TRUE;
	MStringMapW word2clue;

	try {
		MStringA utf8 = Utf8FromWide(wide);
		json j0 = json::parse(utf8.c_str());
		auto readDimension = [&](const char* name) {
			const auto& value = j0[name];
			if (!value.is_number_integer())
				throw 1;
			if (value.is_number_unsigned()) {
				const auto number = value.get<std::uint64_t>();
				if (number > INT_MAX)
					throw 1;
				return static_cast<INT>(number);
			}
			const auto number = value.get<std::int64_t>();
			if (number < INT_MIN || number > INT_MAX)
				throw 1;
			return static_cast<INT>(number);
		};
		INT row_count = readDimension("row_count");
		INT column_count = readDimension("column_count");
		auto cell_data = j0["cell_data"];
		const bool is_solved = j0["is_solved"];
		const bool has_mark = j0["has_mark"];
		const bool has_hints = j0["has_hints"];
		// XWJ は is_numcro でモードを保持し、番号対応は解から再生成する。
		const bool is_numcro = j0.contains("is_numcro") && j0["is_numcro"];
		INT rules = XG_STANDARD_RULES;
		if (j0["policy"].is_number_integer()) {
			rules = INT(j0["policy"]);
		} else if (j0["rules"].is_string()) {
			auto str0 = XgWideFromJson(j0["rules"]);
			rules = XgParseRules(str0);
		}
		MStringW dictionary;
		if (j0["dictionary"].is_string()) {
			dictionary = XgWideFromJson(j0["dictionary"]);
		}
		XG_VIEW_MODE nViewMode = XG_VIEW_NORMAL;
		if (j0["view_mode"].is_number_integer()) {
			switch (int(j0["view_mode"])) {
			case XG_VIEW_NORMAL:
			default:
				nViewMode = XG_VIEW_NORMAL;
				break;
			case XG_VIEW_SKELETON:
				nViewMode = XG_VIEW_SKELETON;
				break;
			}
		}

		if (row_count < XG_MIN_SIZE || column_count < XG_MIN_SIZE) {
			throw 1;
		}
		if (row_count > XG_MAX_SIZE || column_count > XG_MAX_SIZE) {
			throw 1;
		}

		if (row_count != int(cell_data.size())) {
			throw 2;
		}

		MBoard board(column_count, row_count, rules);

		if (!cell_data.is_array()) {
			throw 3;
		}

		for (INT i = 0; i < row_count; ++i) {
			if (!cell_data[i].is_string()) {
				throw 4;
			}

			std::string str1 = cell_data[i];
			MStringW row = WideFromUtf8(str1.c_str()).c_str();
			if (INT(row.size()) != column_count) {
				throw 5;
			}
			for (INT j = 0; j < column_count; ++j) {
				board.SetCell(j, i, row[j]);
			}
		}

		std::vector<MPlaceInfo> vHorzInfo, vVertInfo;
		BOOL isNumbered = FALSE;
		if (is_solved) {
			if (!board.IsFull())
				throw 8;
			isNumbered = XgDoNumbering(board, vHorzInfo, vVertInfo);
		}

		std::vector<MBoardPos> vMarks;
		std::unordered_set<MBoardPos> markedPositions;
		if (has_mark) {
			auto& marks = j0["marks"];
			for (auto& mark : marks) {
				if (!mark.is_array() || mark.size() < 2) {
					throw 6;
				}
				if (!mark[0].is_number_integer() || mark[0] < 1 || mark[0] > row_count ||
					!mark[1].is_number_integer() || mark[1] < 1 || mark[1] > column_count)
				{
					throw 6;
				}
				INT i = mark[0].get<INT>() - 1;
				INT j = mark[1].get<INT>() - 1;
				if (board.GetCell(j, i) == ZEN_BLACK ||
					!markedPositions.emplace(j, i).second)
				{
					throw 6;
				}
				vMarks.emplace_back(j, i);
			}
		}

		if (has_hints) {
			auto hints = j0["hints"];
			auto v = hints["v"];
			auto h = hints["h"];
			auto readHints = [&](const json& entries, const std::vector<MPlaceInfo>& places) {
				if (!entries.is_array())
					throw 7;
				if (is_solved && entries.size() != places.size())
					throw 7;
				for (const auto& data : entries) {
					if (!data.is_array() || data.size() != 3 ||
						!data[0].is_number_integer())
					{
						throw 7;
					}
					int number = data[0].get<int>();
					if (number <= 0)
						throw 7;
					auto word = XgWideFromJson(data[1]);
					auto hint = XgWideFromJson(data[2]);
					if (is_solved) {
						if (!isNumbered)
							throw 7;
						BOOL found = FALSE;
						for (const auto& place : places) {
							if (place.m_number == number && place.m_word == word) {
								found = TRUE;
								break;
							}
						}
						if (!found || !word2clue.emplace(word, hint).second)
							throw 7;
					} else {
						word2clue[word] = hint;
					}
				}
			};
			readHints(v, vVertInfo);
			readHints(h, vHorzInfo);
		}

		auto header = XgWideFromJson(j0["header"]);
		auto notes = XgWideFromJson(j0["notes"]);

		if (success) {
			display.m_bSolved = FALSE;
			if (is_solved) {
				if (isNumbered) {
					display.m_bSolved = !word2clue.empty();
				}
			}

			// 盤面を構築する。
			display.m_vHorzInfo = std::move(vHorzInfo);
			display.m_vVertInfo = std::move(vVertInfo);
			display.m_board = board;
			xg_nRules = board.Rules();
			display.m_solution = board;
			if (display.m_bSolved)
				display.m_board.ClearLetters();
			display.m_caret_pos = { 0, 0 };
			display.m_bCheckingAnswer = FALSE;
			display.m_header = std::move(header);
			display.m_notes = std::move(notes);
			display.m_word2clue = std::move(word2clue);
			display.m_vMarks = std::move(vMarks);
			display.m_nViewMode = nViewMode;
			display.m_mapNumCro1.clear();
			display.m_mapNumCro2.clear();
			display.m_bNumCroMode = !!is_numcro;
			if (display.m_bNumCroMode) {
				XgMakeItNumCro(display);
			}
		}
	} catch (json::exception&) {
		success = FALSE;
	} catch (const std::bad_alloc&) {
		success = FALSE;
	} catch (int) {
		success = FALSE;
	}

	return success;
}

// ルールを文字列にする。
static MStringW __fastcall XgGetRulesString(INT rules) {
	MStringW ret;
	BOOL bJapan = XgIsUserJapanese();
	if (rules & RULE_DONTDOUBLEBLACK) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"連黒禁" : L"Prohibit adjacent blocks";
	}
	if (rules & RULE_DONTCORNERBLACK) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"四隅黒禁" : L"Prohibit blocks at 4 corners";
	}
	if (rules & RULE_DONTTRIDIRECTIONS) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"三方黒禁" : L"Prohibit three-way blocks";
	}
	if (rules & RULE_DONTDIVIDE) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"分断禁" : L"No division by blocks";
	}
	if (rules & RULE_DONTTHREEDIAGONALS) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"黒斜三連禁" : L"Prohibit diagonal 3 blocks";
	} else if (rules & RULE_DONTFOURDIAGONALS) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"黒斜四連禁" : L"Prohibit diagonal 4 blocks";
	}
	if (rules & RULE_POINTSYMMETRY) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"黒マス点対称" : L"Point symmetry of blocks";
	}
	if (rules & RULE_LINESYMMETRYV) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"黒マス上下対称" : L"Vertical symmetry of blocks";
	}
	if (rules & RULE_LINESYMMETRYH) {
		if (ret.size())  {
			ret += L" / ";
		}
		ret += bJapan ? L"黒マス左右対称" : L"Horizontal symmetry of blocks";
	}
	ret += L" / ";
	return ret;
}

// XWJ (JSON)ファイル（クロスワード ギバー）を読み込む。
BOOL XgSaveXwjFile(MBoardDisplay& display, LPCWSTR filename) {
	MStringW str, strTable, strMarks;

	// ファイルを作成する。
	HANDLE hFile = ::CreateFileW(filename, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
								 CREATE_ALWAYS, 0, nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
		return FALSE;
	MAutoCloseHandle auto_close(hFile);

	auto& board = display.m_bSolved ? display.m_solution : display.m_board;

	try {
		json j0;
		// 作成者情報。
		auto str0 = MStringW(XgIsUserJapanese() ? L"クロスワード ギバー ver." : L"XWordGiver ver.");
		str0 += XWORDGIVER_VERSION_W;
		j0["creator_info"] = Utf8FromWide(str0).c_str();
		// 行の数。
		j0["row_count"] = board.Rows();
		// 列の数。
		j0["column_count"] = board.Columns();
		// ルール。
		j0["rules"] = Utf8FromWide(XgGetRulesString(xg_nRules)).c_str();
		// ルール（整数値）。
		j0["policy"] = xg_nRules;
		// 辞書名。
		j0["dictionary"] = "";
		// ビューモード。
		j0["view_mode"] = (int)display.m_nViewMode;

		// 盤の切り替え。
		j0["is_solved"] = !!display.m_bSolved;

		// ナンクロモード。
		if (display.m_bNumCroMode) {
			j0["is_numcro"] = true;
			// 番号キーは4桁以上のゼロ埋め10進数、値は対応する1文字。
			// 読み込み時はこの表を復元せず、解から番号を再生成する。
			for (auto& pair : display.m_mapNumCro1) {
				auto ch = pair.first;
				auto number = pair.second;
				WCHAR szNum[64];
				StringCchPrintfW(szNum, _countof(szNum), L"%04d", number);
				const WCHAR szChar[2] = { ch, 0 };
				j0["num_cro"][Utf8FromWide(szNum).c_str()] = Utf8FromWide(szChar).c_str();
			}
		}

		// マス。
		for (INT i = 0; i < board.Rows(); ++i) {
			MStringW row;
			for (INT j = 0; j < board.Columns(); ++j) {
				row += board.GetCell(j, i);
			}
			j0["cell_data"].push_back(Utf8FromWide(row).c_str());
		}

		// 二重マス。
		auto& vMarks = display.m_vMarks;
		if (vMarks.size()) {
			j0["has_mark"] = true;

			MStringW mark_word;
			for (auto& mark : display.m_vMarks) {
				const WCHAR ch = board.GetCell(mark.m_j, mark.m_i);
				mark_word += ch;
			}
			j0["mark_word"] = Utf8FromWide(mark_word).c_str();

			str += L"\t\"marks\": [\r\n";
			for (size_t i = 0; i < vMarks.size(); ++i) {
				json mark;
				mark.push_back(vMarks[i].m_i + 1);
				mark.push_back(vMarks[i].m_j + 1);
				const WCHAR sz[2] = { mark_word[i] , 0 };
				mark.push_back(Utf8FromWide(sz).c_str());
				j0["marks"].push_back(mark);
			}
		} else {
			j0["has_mark"] = false;
		}

		// ヒント。
		auto& vHorzInfo = display.m_vHorzInfo;
		auto& vVertInfo = display.m_vVertInfo;
		auto& word2clue = display.m_word2clue;
		if (vHorzInfo.size() && vVertInfo.size() && word2clue.size()) {
			j0["has_hints"] = true;

			json hints;

			// タテのカギ。
			json v;
			for (auto& tate_hint : vVertInfo) {
				json hint;
				hint.push_back(tate_hint.m_number);
				hint.push_back(Utf8FromWide(tate_hint.m_word).c_str());
				hint.push_back(Utf8FromWide(word2clue[tate_hint.m_word]).c_str());
				v.push_back(hint);
			}
			hints["v"] = v;

			// ヨコのカギ。
			json h;
			for (auto& yoko_hint : vHorzInfo) {
				json hint;
				hint.push_back(yoko_hint.m_number);
				hint.push_back(Utf8FromWide(yoko_hint.m_word).c_str());
				hint.push_back(Utf8FromWide(word2clue[yoko_hint.m_word]).c_str());
				h.push_back(hint);
			}
			hints["h"] = h;

			j0["hints"] = hints;
		} else {
			j0["has_hints"] = false;
		}

		// ヘッダー。
		j0["header"] = Utf8FromWide(display.m_header).c_str();

		// 備考欄。
		j0["notes"] = Utf8FromWide(display.m_notes).c_str();

		// テーマ。
		j0["theme"] = "";

		// UTF-8文字列へ変換する。
		std::string utf8 = j0.dump(1, '\t');
		utf8 += '\n';

		std::string replaced;
		for (auto ch : utf8)
		{
			if (ch == '\n')
				replaced += '\r';
			replaced += ch;
		}
		utf8 = std::move(replaced);

		// ファイルに書き込んで、ファイルを閉じる。
		if (utf8.size() > MAXDWORD)
			return FALSE;
		const DWORD size = static_cast<DWORD>(utf8.size());
		DWORD written = 0;
		if (!::WriteFile(hFile, utf8.data(), size, &written, nullptr) ||
			written != size || !::FlushFileBuffers(hFile))
			return FALSE;
		return TRUE;
	}
	catch(...)
	{
		;
	}

	return FALSE;
}

#endif // def USE_JSON

// CRPファイル（Crossword Builder）を保存する。
BOOL XgSaveCrpFile(MBoardDisplay& display, LPCWSTR filename) {
	// ファイルを作成する。
	FILE *fout = _wfopen(filename, L"w");
	if (!fout)
		return FALSE;

	auto& board = display.m_bSolved ? display.m_solution : display.m_board;

	// 基本情報。
	const INT nColumns = board.Columns(), nRows = board.Rows();
	fprintf(fout,
		"[Version]\n"
		"Ver=0.3.0\n"
		"\n"
		"[Puzzle]\n"
		"Puzzle=0\n"
		"\n"
		"[Cross]\n"
		"Width=%d\n"
		"Height=%d\n", nColumns, nRows);

	// マス。
	for (INT i = 0; i < nRows; ++i) {
		MStringW row;
		for (INT j = 0; j < nColumns; ++j) {
			if (row.size())
				row += L",";
			const WCHAR ch = board.GetCell(j, i);
			if (ch == ZEN_SPACE)
				row += L'＿'; // U+FF3F
			else
				row += ch;
		}
		fprintf(fout, "Line%d=%s\n", i + 1, SjisFromWide(row).c_str());
	}

	// 二重マス。
	std::vector<std::vector<INT>> marks;
	marks.resize(nRows);
	for (auto& mark : marks) {
		mark.resize(nColumns);
	}

	MStringW answer;
	auto& vMarks = display.m_vMarks;
	if (vMarks.size()) {
		for (size_t i = 0; i < vMarks.size(); ++i) {
			answer += board.GetCell(vMarks[i].m_j, vMarks[i].m_i);
			marks[vMarks[i].m_i][vMarks[i].m_j] = INT(i) + 1;
		}
	}

	for (INT i = 0; i < nRows; ++i) {
		MStringA row;
		for (INT j = 0; j < nColumns; ++j) {
			if (row.size())
				row += ",";
			row += to_mstrA(marks[i][j]);
		}
		fprintf(fout, "MarkUpLine%d=%s\n", i + 1, row.c_str());
	}

	fprintf(fout,
		"\n"
		"[Property]\n"
		"Symmetry=None\n"
		"\n"
		"[Clue]\n");

	// ヒント。
	auto& vHorzInfo = display.m_vHorzInfo;
	auto& vVertInfo = display.m_vVertInfo;
	auto& word2clue = display.m_word2clue;
	if (vHorzInfo.size() && vVertInfo.size()) {
		fprintf(fout, "Count=%d\n", INT(vVertInfo.size() + vHorzInfo.size()));
		INT iHint = 1;
		// タテのカギ。
		for (auto& vert : vVertInfo) {
			fprintf(fout, "Clue%d=%s:%s\n", iHint++,
				SjisFromWide(vert.m_word).c_str(),
				SjisFromWide(word2clue[vert.m_word]).c_str());
		}
		// ヨコのカギ。
		for (auto& horz : vHorzInfo) {
			fprintf(fout, "Clue%d=%s:%s\n", iHint++,
				SjisFromWide(horz.m_word).c_str(),
				SjisFromWide(word2clue[horz.m_word]).c_str());
		}
	}

	fprintf(fout,
		"\n"
		"[Numbering]\n"
		"Hint=%s\n"
		"Answer=%s\n"
		"Theme=%s\n"
		"CantUseChar=%s\n",
		"",
		SjisFromWide(answer).c_str(),
		"",
		"");

	const BOOL write_ok = !ferror(fout);
	const BOOL close_ok = fclose(fout) == 0;
	return write_ok && close_ok;
}

// クロスワードのファイルを読み込む。
BOOL XgLoadCrosswordFile(MBoardDisplay& display, LPCWSTR filename) {
	auto dotext = PathFindExtensionW(filename);
	if (lstrcmpiW(dotext, L".xd") == 0) {
		return XgLoadXDFile(display, filename);
	}
	if (lstrcmpiW(dotext, L".ecw") == 0) {
		return XgLoadEcwFile(display, filename);
	}
	if (lstrcmpiW(dotext, L".crp") == 0 || lstrcmpiW(dotext, L".crx") == 0) {
		return XgLoadCrpFile(display, filename);
	}
	if (lstrcmpiW(dotext, L".xwd") == 0) {
		return XgLoadXwdFile(display, filename);
	}
	if (lstrcmpiW(dotext, L".htm") == 0 || lstrcmpiW(dotext, L".html") == 0) {
		return XgLoadHtmlFile(display, filename);
	}
#ifdef USE_JSON
	if (lstrcmpiW(dotext, L".json") == 0 ||
		lstrcmpiW(dotext, L".jso") == 0 ||
		lstrcmpiW(dotext, L".xwj") == 0)
	{
		return XgLoadXwjFile(display, filename);
	}
#endif
	return FALSE;
}

// クロスワードのファイルを書き込む。
BOOL XgSaveCrosswordFile(MBoardDisplay& display, LPCWSTR filename) {
	auto dotext = PathFindExtensionW(filename);
	if (lstrcmpiW(dotext, L".xd") == 0) {
		return XgSaveXDFile(display, filename);
	}
	if (lstrcmpiW(dotext, L".crp") == 0) {
		return XgSaveCrpFile(display, filename);
	}
	if (lstrcmpiW(dotext, L".htm") == 0 || lstrcmpiW(dotext, L".html") == 0) {
		return XgSaveHtmlFile(display, filename);
	}
#ifdef USE_JSON
	if ((lstrcmpiW(dotext, L".json") == 0) ||
		(lstrcmpiW(dotext, L".jso") == 0) ||
		(lstrcmpiW(dotext, L".xwj") == 0))
	{
		return XgSaveXwjFile(display, filename);
	}
#endif
	return FALSE;
}

// 読み込める拡張子か？
BOOL XgCanDotExtLoad(LPCWSTR dotext) {
	return (lstrcmpiW(dotext, L".xd") == 0) ||
		   (lstrcmpiW(dotext, L".ecw") == 0) ||
		   (lstrcmpiW(dotext, L".crp") == 0) ||
		   (lstrcmpiW(dotext, L".crx") == 0) ||
		   (lstrcmpiW(dotext, L".htm") == 0) ||
		   (lstrcmpiW(dotext, L".html") == 0) ||
#ifdef USE_JSON
		   (lstrcmpiW(dotext, L".json") == 0) ||
		   (lstrcmpiW(dotext, L".jso") == 0) ||
		   (lstrcmpiW(dotext, L".xwj") == 0) ||
#endif
		   (lstrcmpiW(dotext, L".xwd") == 0);
}

// 書き込める拡張子か？
BOOL XgCanDotExtSave(LPCWSTR dotext) {
	return (lstrcmpiW(dotext, L".xd") == 0) ||
#ifdef USE_JSON
		   (lstrcmpiW(dotext, L".json") == 0) ||
		   (lstrcmpiW(dotext, L".jso") == 0) ||
		   (lstrcmpiW(dotext, L".xwj") == 0) ||
#endif

		   (lstrcmpiW(dotext, L".crp") == 0) ||
		   (lstrcmpiW(dotext, L".htm") == 0) ||
		   (lstrcmpiW(dotext, L".html") == 0);
}

// 最近使ったファイルのリストを更新。
void XgUpdateRecentlyUsed(MStringListW& mru_list, LPCWSTR text, size_t max_mru_items) {
	MStringListW new_list;
	for (auto& item : mru_list) {
		if (lstrcmpiW(item.c_str(), text) == 0)
			continue;
		new_list.push_back(item);
	}

	new_list.emplace(new_list.begin(), text);

	if (new_list.size() > max_mru_items)
		new_list.resize(max_mru_items);

	mru_list = std::move(new_list);
}

// Hex keeps arbitrary text, including "-->", safely inside an HTML comment.
static std::string XgHtmlEncodeData(const MStringW& text) {
	static const char digits[] = "0123456789ABCDEF";
	const auto bytes = Utf8FromWide(text);
	std::string result;
	for (unsigned char ch : bytes) {
		result += digits[ch >> 4];
		result += digits[ch & 15];
	}
	return result.empty() ? "-" : result;
}

static BOOL XgHtmlDecodeData(const std::string& encoded, MStringW& text) {
	text.clear();
	if (encoded == "-")
		return TRUE;
	if (encoded.empty() || encoded.size() % 2)
		return FALSE;
	MStringA bytes;
	for (size_t i = 0; i < encoded.size(); i += 2) {
		auto digit = [](char ch) -> INT {
			if (ch >= '0' && ch <= '9') return ch - '0';
			if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
			return -1;
		};
		INT hi = digit(encoded[i]), lo = digit(encoded[i + 1]);
		if (hi < 0 || lo < 0 || (hi == 0 && lo == 0))
			return FALSE;
		bytes += char((hi << 4) | lo);
	}
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.c_str(), -1, nullptr, 0))
		return FALSE;
	text = WideFromUtf8(bytes);
	return TRUE;
}

static std::string XgHtmlEscape(const MStringW& text) {
	std::string result;
	for (char ch : Utf8FromWide(text)) {
		switch (ch) {
		case '&': result += "&amp;"; break;
		case '<': result += "&lt;"; break;
		case '>': result += "&gt;"; break;
		case '"': result += "&quot;"; break;
		case '\'': result += "&#39;"; break;
		default: result += ch; break;
		}
	}
	return result;
}

class XgHtmlDataReader {
	std::string m_data;
	size_t m_pos = 0;

	void SkipSpace() {
		while (m_pos < m_data.size() &&
			(m_data[m_pos] == ' ' || m_data[m_pos] == '\t' ||
			 m_data[m_pos] == '\r' || m_data[m_pos] == '\n'))
			++m_pos;
	}

public:
	XgHtmlDataReader(const char* data, size_t size) : m_data(data, size) { }

	BOOL ReadToken(std::string& token) {
		SkipSpace();
		const size_t start = m_pos;
		while (m_pos < m_data.size() &&
			m_data[m_pos] != ' ' && m_data[m_pos] != '\t' &&
			m_data[m_pos] != '\r' && m_data[m_pos] != '\n')
			++m_pos;
		if (start == m_pos)
			return FALSE;
		token = m_data.substr(start, m_pos - start);
		return TRUE;
	}

	BOOL ReadInt(INT& value) {
		std::string token;
		if (!ReadToken(token))
			return FALSE;
		char* end;
		errno = 0;
		const long number = strtol(token.c_str(), &end, 10);
		if (errno == ERANGE || end == token.c_str() || end != token.c_str() + token.size() ||
			number < INT_MIN || number > INT_MAX)
			return FALSE;
		value = INT(number);
		return TRUE;
	}

	BOOL ReadText(MStringW& text) {
		std::string token;
		return ReadToken(token) && XgHtmlDecodeData(token, text);
	}

	BOOL AtEnd() {
		SkipSpace();
		return m_pos == m_data.size();
	}
};

static void XgHtmlWritePlaces(std::string& out, const std::vector<MPlaceInfo>& places) {
	out += std::to_string(places.size()) + '\n';
	for (const auto& place : places)
		out += std::to_string(place.m_jCol) + ' ' + std::to_string(place.m_iRow) + ' ' +
			std::to_string(place.m_number) + ' ' + XgHtmlEncodeData(place.m_word) + '\n';
}

static BOOL XgHtmlReadPlaces(XgHtmlDataReader& in, std::vector<MPlaceInfo>& places,
	const MBoard& board, BOOL vertical) {
	INT count;
	if (!in.ReadInt(count) || count < 0 || count > board.Count())
		return FALSE;
	for (INT i = 0; i < count; ++i) {
		INT x, y, number;
		MStringW word;
		if (!in.ReadInt(x) || !in.ReadInt(y) || !in.ReadInt(number) ||
			!in.ReadText(word) || x < 0 || x >= board.Columns() ||
			y < 0 || y >= board.Rows() || number < 1 || number > board.Count() ||
			word.empty() || word.size() > size_t(vertical ? board.Rows() - y : board.Columns() - x))
			return FALSE;
		places.emplace_back(x, y, std::move(word), number);
	}
	return TRUE;
}

// XgSaveHtmlFileで保存されたクロスワードを読み込む。
BOOL XgLoadHtmlFile(MBoardDisplay& display, LPCWSTR filename) {
	MStringA html;
	if (!XgReadFileAll(filename, html))
		return FALSE;
	const MStringA begin = "<!-- XWordGiver-data-v1\n", end = "\n-->";
	auto first = html.find(begin);
	if (first == html.npos)
		return FALSE;
	first += begin.size();
	auto last = html.find(end, first);
	if (last == html.npos)
		return FALSE;

	XgHtmlDataReader in(html.data() + first, last - first);
	INT rules, solved, view, numcro;
	MStringW boardText, solutionText, header, notes;
	if (!in.ReadInt(rules) || !in.ReadInt(solved) || !in.ReadInt(view) || !in.ReadInt(numcro) ||
		(solved != 0 && solved != 1) || (numcro != 0 && numcro != 1) ||
		(view != XG_VIEW_NORMAL && view != XG_VIEW_SKELETON) ||
		!in.ReadText(boardText) || !in.ReadText(solutionText) || !in.ReadText(header) || !in.ReadText(notes))
		return FALSE;

	MBoard board(display.m_board.Columns(), display.m_board.Rows(), rules);
	MBoard solution(display.m_board.Columns(), display.m_board.Rows(), rules);
	if (!XgBoardFromText(board, boardText) || !XgBoardFromText(solution, solutionText) ||
		board.Columns() != solution.Columns() || board.Rows() != solution.Rows() ||
		(solved && !solution.IsFull()))
		return FALSE;
	for (INT y = 0; y < board.Rows(); ++y)
		for (INT x = 0; x < board.Columns(); ++x)
			if ((board.GetCell(x, y) == ZEN_BLACK) != (solution.GetCell(x, y) == ZEN_BLACK))
				return FALSE;

	std::vector<MPlaceInfo> horz, vert;
	if (!XgHtmlReadPlaces(in, horz, solution, FALSE) || !XgHtmlReadPlaces(in, vert, solution, TRUE))
		return FALSE;
	INT count;
	MStringMapW clues;
	if (!in.ReadInt(count) || count < 0 || count > board.Count() * 2)
		return FALSE;
	for (INT i = 0; i < count; ++i) {
		MStringW word, clue;
		if (!in.ReadText(word) || word.empty() || !in.ReadText(clue) || !clues.emplace(word, clue).second)
			return FALSE;
	}
	std::vector<MBoardPos> marks;
	if (!in.ReadInt(count) || count < 0 || count > board.Count())
		return FALSE;
	std::unordered_set<MBoardPos> markedPositions;
	for (INT i = 0; i < count; ++i) {
		INT x, y;
		if (!in.ReadInt(x) || !in.ReadInt(y) || x < 0 || x >= board.Columns() || y < 0 || y >= board.Rows() ||
			board.GetCell(x, y) == ZEN_BLACK || !markedPositions.emplace(x, y).second)
			return FALSE;
		marks.emplace_back(x, y);
	}
	std::unordered_map<WCHAR, INT> map1;
	std::unordered_map<INT, WCHAR> map2;
	// HTML 埋め込みデータでは、ナンクロのモードと文字・番号の対応表を個別に保存する。
	if (!in.ReadInt(count) || count < 0 || count > board.Count())
		return FALSE;
	for (INT i = 0; i < count; ++i) {
		MStringW letter;
		INT number;
		if (!in.ReadText(letter) || letter.size() != 1 || !in.ReadInt(number) || number < 1 ||
			!map1.emplace(letter[0], number).second || !map2.emplace(number, letter[0]).second)
			return FALSE;
	}
	if (!in.AtEnd())
		return FALSE;

	if (solved) {
		std::vector<MPlaceInfo> expectedHorz, expectedVert;
		if (!XgDoNumbering(solution, expectedHorz, expectedVert) ||
			expectedHorz.size() != horz.size() || expectedVert.size() != vert.size())
		{
			return FALSE;
		}
		auto samePlaces = [](const std::vector<MPlaceInfo>& actual,
			const std::vector<MPlaceInfo>& expected) {
			for (size_t i = 0; i < actual.size(); ++i) {
				if (actual[i].m_jCol != expected[i].m_jCol ||
					actual[i].m_iRow != expected[i].m_iRow ||
					actual[i].m_number != expected[i].m_number ||
					actual[i].m_word != expected[i].m_word)
				{
					return FALSE;
				}
			}
			return TRUE;
		};
		if (!samePlaces(horz, expectedHorz) || !samePlaces(vert, expectedVert))
			return FALSE;
		for (const auto& clue : clues) {
			BOOL found = FALSE;
			for (const auto& place : expectedHorz)
				found = found || place.m_word == clue.first;
			for (const auto& place : expectedVert)
				found = found || place.m_word == clue.first;
			if (!found)
				return FALSE;
		}
	}

	display.m_board = std::move(board);
	display.m_solution = std::move(solution);
	display.m_bSolved = solved;
	display.m_vHorzInfo = std::move(horz);
	display.m_vVertInfo = std::move(vert);
	display.m_word2clue = std::move(clues);
	display.m_header = std::move(header);
	display.m_notes = std::move(notes);
	display.m_vMarks = std::move(marks);
	display.m_mapNumCro1 = std::move(map1);
	display.m_mapNumCro2 = std::move(map2);
	display.m_bNumCroMode = numcro;
	display.m_nViewMode = static_cast<XG_VIEW_MODE>(view);
	display.m_caret_pos = { 0, 0 };
	display.m_bCheckingAnswer = FALSE;
	xg_nRules = rules;
	return TRUE;
}

static const char xg_html_style[] = R"XGHTML(
body {
	font-family: sans-serif;
	margin: 1em;
}

.grid-wrap {
	overflow: auto;
}

.grid {
	display: grid;
	grid-template-columns: repeat(var(--columns), 2.8em);
	width: max-content;
	border: 2px solid;
}

.cell {
	position: relative;
	width: 2.8em;
	height: 2.8em;
	box-sizing: border-box;
	border: 1px solid;
}

.block {
	background: #333;
}

.number {
	position: absolute;
	top: 0;
	left: 2px;
	font-size: .65em;
	line-height: 1;
	z-index: 2;
	pointer-events: none;
}

.mark-order {
	position: absolute;
	right: 2px;
	bottom: 0;
	font-size: .65em;
	line-height: 1;
	z-index: 2;
	pointer-events: none;
}

.cell input {
	width: 100%;
	height: 100%;
	box-sizing: border-box;
	border: 0;
	background: transparent;
	text-align: center;
	font-size: 1.3em;
	padding: .35em 0 0;
}

.cell input:focus {
	outline: 2px solid #1683d8;
	outline-offset: -2px;
}

.cell input.wrong {
	background: #ffd6d6;
}

.marked .number,
.marked .mark-order {
	background: #fff;
	padding: 0 1px;
}

.marked.wrong .number,
.marked.wrong .mark-order {
	background: #ffd6d6;
}

.mark-word input {
	font-size: 1.1em;
}

.mark-word input.wrong {
	background: #ffd6d6;
}

.marked::after {
	content: "";
	position: absolute;
	inset: 3px;
	border: 1px solid;
	z-index: 1;
	pointer-events: none;
}

.text {
	white-space: pre-wrap;
}
)XGHTML";

static const char xg_html_script[] = R"XGHTML(
const cells = [...document.querySelectorAll('.cell input')];
const markWord = document.getElementById('mark-word');
const result = document.getElementById('check-result');

function normalize(s) {
	return s.normalize('NFKC')
		.toUpperCase()
		.replace(/[ぁ-ゖ]/g, c =>
			String.fromCharCode(c.charCodeAt(0) + 96))
		.replace(/[ァィゥェォッャュョヵヶ]/g, c => ({
			'ァ': 'ア',
			'ィ': 'イ',
			'ゥ': 'ウ',
			'ェ': 'エ',
			'ォ': 'オ',
			'ッ': 'ツ',
			'ャ': 'ヤ',
			'ュ': 'ユ',
			'ョ': 'ヨ',
			'ヵ': 'カ',
			'ヶ': 'ケ',
		})[c]);
}

let checking = false;
let vertical = false;

function orderedCells() {
	return vertical ? [...cells].sort((a, b) =>
		+a.dataset.x - +b.dataset.x || +a.dataset.y - +b.dataset.y) : cells;
}

function feed(c) {
	const chars = Array.from(normalize(c.value));
	if (!chars.length)
		return;
	const ordered = orderedCells();
	const start = ordered.indexOf(c);
	const count = Math.min(chars.length, ordered.length);
	for (let i = 0; i < count; ++i) {
		const cell = ordered[(start + i) % ordered.length];
		cell.value = i === count - 1 ? chars.slice(i).join('') : chars[i];
		update(cell);
	}
	if (document.activeElement === c && chars.length <= ordered.length) {
		const next = ordered[(start + count) % ordered.length];
		next.focus();
		next.select();
	}
}

function updateResult() {
	if (!result || !cells.length)
		return;
	const solved = cells.every(c => normalize(c.value) === normalize(c.dataset.answer)) &&
		(markWord === null || normalize(markWord.value) === normalize(markWord.dataset.answer));
	result.hidden = !checking;
	if (checking) {
		const message = solved
			? (document.documentElement.lang === 'ja' ? '正解です！' : 'Congratulations!')
			: (document.documentElement.lang === 'ja'
				? 'まだ正解していません。色の付いたマスを確認してください。'
				: 'Not solved yet. Check the highlighted cells and try again.');
		if (result.textContent !== message)
			result.textContent = message;
	}
}

function update(c) {
	c.value = normalize(c.value);
	const wrong = checking && normalize(c.value) !== normalize(c.dataset.answer);
	c.classList.toggle('wrong', wrong);
	if (c !== markWord)
		c.parentElement.classList.toggle('wrong', wrong);
}

function watchInput(c) {
	let compositionValue;
	let committedValue;
	c.addEventListener('compositionstart', () => {
		compositionValue = c.value;
		committedValue = undefined;
	});
	c.addEventListener('input', e => {
		if (!e.isComposing) {
			if (committedValue !== undefined &&
				(e.inputType === 'insertCompositionText' || e.inputType === 'insertFromComposition') &&
				(c.value === committedValue.cell || normalize(c.value) === committedValue.text)) {
				c.value = committedValue.cell;
				committedValue = undefined;
				return;
			}
			committedValue = undefined;
			update(c);
			if (c !== markWord && !(e.inputType || '').startsWith('delete'))
				feed(c);
			updateResult();
		}
	});
	c.addEventListener('compositionend', e => {
		update(c);
		const committedText = c.value;
		if (c !== markWord && !(e.data === '' && c.value === normalize(compositionValue || '')))
			feed(c);
		committedValue = { text: committedText, cell: c.value };
		compositionValue = undefined;
		updateResult();
	});
}

cells.forEach(c => {
	c.tabIndex = cells[0] === c ? 0 : -1;
	c.addEventListener('focus', () => {
		cells.forEach(other => { other.tabIndex = other === c ? 0 : -1; });
		c.select();
	});
	watchInput(c);
	c.addEventListener('click', () => c.select());
	c.addEventListener('keydown', e => {
		if (e.isComposing || e.keyCode === 229)
			return;
		let dx = 0;
		let dy = 0;
		if (e.key === 'ArrowRight')
			dx = 1;
		else if (e.key === 'ArrowLeft')
			dx = -1;
		else if (e.key === 'ArrowDown')
			dy = 1;
		else if (e.key === 'ArrowUp')
			dy = -1;
		else
			return;

		vertical = dy !== 0;
		const next = cells.find(n =>
			+n.dataset.x === +c.dataset.x + dx &&
			+n.dataset.y === +c.dataset.y + dy);
		if (next) {
			e.preventDefault();
			next.focus();
			next.select();
		}
	});
});

if (markWord)
	watchInput(markWord);

const check = document.getElementById('check');
if (check) {
	check.addEventListener('click', () => {
		checking = true;
		cells.forEach(update);
		if (markWord)
			update(markWord);
		updateResult();
	});
}
)XGHTML";

static BOOL XgWriteHtmlResource(LPCWSTR filename, const char* content) {
	if (PathFileExistsW(filename)) {
		MStringW text;
		if (XgIsUserJapanese()) {
			text = L"ファイル「" + MStringW(filename) + L"」がすでに存在します。\n\nファイルを上書きしますか？";
		} else {
			text = L"The file \"" + MStringW(filename) + L"\" already exists.\n\nDo you want to overwrite the file?";
		}
		INT id = MessageBoxW(xg_hMainWnd, text.c_str(),
			                 XgIsUserJapanese() ? L"上書き確認" : L"Confirm overwrite",
			                 MB_ICONINFORMATION | MB_YESNO);
		if (id == IDNO)
			return TRUE;
	}
	HANDLE file = CreateFileW(filename, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return FALSE;
	const DWORD size = DWORD(strlen(content));
	DWORD written = 0;
	const BOOL ok = WriteFile(file, content, size, &written, nullptr) && written == size;
	return CloseHandle(file) && ok;
}

static BOOL XgWriteCrosswordStyleFile(LPCWSTR filename) {
	return XgWriteHtmlResource(filename, xg_html_style);
}

static BOOL XgWriteCrosswordJSFile(LPCWSTR filename) {
	return XgWriteHtmlResource(filename, xg_html_script);
}

// クロスワードをHTMLに保存する。
BOOL XgSaveHtmlFile(MBoardDisplay& display, LPCWSTR filename) {
	const auto& board = display.m_board;
	const auto& solution = display.m_bSolved ? display.m_solution : board;
	if (board.Columns() != solution.Columns() || board.Rows() != solution.Rows() ||
		(display.m_bSolved && !solution.IsFull()))
		return FALSE;
	MStringW boardText, solutionText;
	if (!XgTextFromBoard(boardText, board) || !XgTextFromBoard(solutionText, solution))
		return FALSE;
	MBoard parsed(board.Columns(), board.Rows(), board.Rules());
	if (!XgBoardFromText(parsed, boardText) || parsed != board ||
		!XgBoardFromText(parsed, solutionText) || parsed != solution)
		return FALSE;
	for (INT y = 0; y < board.Rows(); ++y)
		for (INT x = 0; x < board.Columns(); ++x)
			if ((board.GetCell(x, y) == ZEN_BLACK) != (solution.GetCell(x, y) == ZEN_BLACK))
				return FALSE;
	std::vector<INT> numbers(board.Count(), 0);
	std::vector<bool> marked(board.Count(), false);
	auto setNumbers = [&](const std::vector<MPlaceInfo>& places) {
		for (const auto& place : places) {
			if (place.m_jCol >= 0 && place.m_jCol < board.Columns() &&
				place.m_iRow >= 0 && place.m_iRow < board.Rows())
				numbers[place.m_iRow * board.Columns() + place.m_jCol] = place.m_number;
		}
	};
	setNumbers(display.m_vHorzInfo);
	setNumbers(display.m_vVertInfo);
	for (const auto& mark : display.m_vMarks) {
		if (mark.m_j >= 0 && mark.m_j < board.Columns() && mark.m_i >= 0 && mark.m_i < board.Rows())
			marked[mark.m_i * board.Columns() + mark.m_j] = true;
	}
	std::vector<INT> markOrder(board.Count(), 0);
	MStringW markWord;
	BOOL hasMarkWord = !display.m_vMarks.empty();
	INT markNumber = 0;
	for (const auto& mark : display.m_vMarks) {
		if (mark.m_j < 0 || mark.m_j >= board.Columns() ||
			mark.m_i < 0 || mark.m_i >= board.Rows()) {
			hasMarkWord = FALSE;
			continue;
		}
		const INT index = mark.m_i * board.Columns() + mark.m_j;
		markOrder[index] = ++markNumber;
		const WCHAR ch = solution.GetCell(mark.m_j, mark.m_i);
		if (ch == ZEN_SPACE || ch == ZEN_BLACK)
			hasMarkWord = FALSE;
		markWord += ch;
	}
	auto alphabeticLabel = [](size_t ordinal) {
		std::string label;
		while (ordinal) {
			--ordinal;
			label.insert(label.begin(), char('A' + ordinal % 26));
			ordinal /= 26;
		}
		return label;
	};
	std::string data = std::to_string(board.Rules()) + ' ' + std::to_string(!!display.m_bSolved) +
		' ' + std::to_string(INT(display.m_nViewMode)) + ' ' + std::to_string(!!display.m_bNumCroMode) +
		'\n' + XgHtmlEncodeData(boardText) + '\n' + XgHtmlEncodeData(solutionText) + '\n' +
		XgHtmlEncodeData(display.m_header) + '\n' + XgHtmlEncodeData(display.m_notes) + '\n';
	XgHtmlWritePlaces(data, display.m_vHorzInfo);
	XgHtmlWritePlaces(data, display.m_vVertInfo);
	data += std::to_string(display.m_word2clue.size()) + '\n';
	for (const auto& clue : display.m_word2clue)
		data += XgHtmlEncodeData(clue.first) + ' ' + XgHtmlEncodeData(clue.second) + '\n';
	data += std::to_string(display.m_vMarks.size()) + '\n';
	for (const auto& mark : display.m_vMarks)
		data += std::to_string(mark.m_j) + ' ' + std::to_string(mark.m_i) + '\n';
	data += std::to_string(display.m_mapNumCro1.size()) + '\n';
	// HTML 埋め込みデータの対応表は「文字 番号」の組で、読み込み時にそのまま復元する。
	for (const auto& pair : display.m_mapNumCro1)
		data += XgHtmlEncodeData(MStringW(1, pair.first)) + ' ' + std::to_string(pair.second) + '\n';

	std::string html = "<!doctype html>\n<html lang=\"";
	html += XgIsUserJapanese() ? "ja" : "en";
	html += "\">\n";
	html += "  <head>\n";
	html += "    <meta charset=\"utf-8\">\n";
	html += "    <meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n";
	html += "    <title>";
	html += XgIsUserJapanese() ? XgHtmlEscape(L"クロスワード") : "Crossword";
	html += "</title>\n";
	html += "    <link rel=\"stylesheet\" href=\"xwordgiver.css\">\n";
	html += "    <script defer src=\"xwordgiver.js\"></script>\n";
	html += "  </head>\n";
	html += "  <body>\n";
	html += "    <!-- XWordGiver-data-v1\n";
	html += data + "-->\n";
	html += "    <pre hidden id=\"xwordgiver-board-text\">\n";
	html += XgHtmlEscape(display.m_bSolved ? solutionText : boardText);
	html += "\n    </pre>\n";
	html += "    <div class=\"header\">\n";
	html += "      <h1>";
	html += XgIsUserJapanese() ? XgHtmlEscape(L"クロスワード") : "Crossword";
	html += "</h1>\n";
	html += "      <div class=\"text\">";
	html += XgIsUserJapanese()
		? XgHtmlEscape(L"文字を入力すると次のマスへ進みます。矢印キーでヨコ・タテを切り替えます。")
		: "Type a letter to move to the next cell. Use the arrow keys to switch direction.";
	html += "</div>\n";
	html += "    </div>\n";
	html += "    <div class=\"board\">\n";
	html += "      <div class=\"grid-wrap\">\n";
	html += "        <div class=\"grid\" style=\"--columns:" +
		std::to_string(board.Columns()) + "\" role=\"group\" aria-label=\"";
	html += XgIsUserJapanese() ? XgHtmlEscape(L"クロスワード") : "Crossword";
	html += "\">\n";
	for (INT y = 0; y < board.Rows(); ++y) {
		for (INT x = 0; x < board.Columns(); ++x) {
			if (board.GetCell(x, y) == ZEN_BLACK) {
				html += "          <div class=\"cell block\" aria-hidden=\"true\"></div>\n";
				continue;
			}
			const INT index = y * board.Columns() + x;
			const INT number = numbers[index];
			html += marked[index] ? "          <div class=\"cell marked\">" : "          <div class=\"cell\">";
			if (number) html += "<span class=\"number\">" + std::to_string(number) + "</span>";
			if (markOrder[index])
				html += "<span class=\"mark-order\">" + alphabeticLabel(size_t(markOrder[index])) + "</span>";
			const WCHAR ch = display.m_bSolved && board.IsFull() ? ZEN_SPACE : board.GetCell(x, y);
			const WCHAR answer = solution.GetCell(x, y);
			html += "<input type=\"text\" autocomplete=\"off\" aria-label=\"";
			html += XgIsUserJapanese()
				? std::to_string(y + 1) + "行 " + std::to_string(x + 1) + "列"
				: "Row " + std::to_string(y + 1) + ", column " + std::to_string(x + 1);
			html += "\" data-x=\"" + std::to_string(x) +
				"\" data-y=\"" + std::to_string(y) + "\" value=\"" +
				(ch == ZEN_SPACE ? "" : XgHtmlEscape(MStringW(1, ch))) + "\" data-answer=\"" +
				(display.m_bSolved ? XgHtmlEscape(MStringW(1, answer)) : "") + "\"></div>\n";
		}
	}
	html += "        </div>\n";
	html += "      </div>\n";
	html += "    </div>\n";
	if (display.m_bSolved) {
		html += "    <div class=\"answer\">\n";
		html += "      <p><button type=\"button\" id=\"check\">";
		html += XgIsUserJapanese() ? XgHtmlEscape(L"答え合わせ") : "Check answers";
		html += "</button></p>\n";
		html += "      <p id=\"check-result\" role=\"status\" hidden></p>\n";
		if (hasMarkWord) {
			html += "      <p class=\"mark-word\"><label for=\"mark-word\">";
			html += XgIsUserJapanese() ? XgHtmlEscape(L"答え") : "Answer";
			html += "</label> <input type=\"text\" autocomplete=\"off\" id=\"mark-word\" data-answer=\"" +
				XgHtmlEscape(markWord) + "\"></p>\n";
		}
		html += "    </div>\n";
	}
	auto writeClues = [&](const char* cssClass, const char* title, const std::vector<MPlaceInfo>& places) {
		html += "      <div class=\"" + std::string(cssClass) + "\">\n";
		html += "        <h2>" + std::string(title) + "</h2>\n";
		html += "        <ol>\n";
		for (const auto& place : places) {
			auto it = display.m_word2clue.find(place.m_word);
			html += "          <li value=\"" + std::to_string(place.m_number) + "\"><div class=\"clue\">";
			if (it != display.m_word2clue.end()) html += XgHtmlEscape(it->second);
			html += "</div></li>\n";
		}
		html += "        </ol>\n";
		html += "      </div>\n";
	};
	html += "    <div class=\"clues\">\n";
	writeClues("clues-across", XgIsUserJapanese() ? XgHtmlEscape(L"ヨコのカギ").c_str() : "Across", display.m_vHorzInfo);
	writeClues("clues-down", XgIsUserJapanese() ? XgHtmlEscape(L"タテのカギ").c_str() : "Down", display.m_vVertInfo);
	html += "    </div>\n";
	html += "  </body>\n";
	html += "</html>\n";
	const MStringW directory(filename, PathFindFileNameW(filename) - filename);
	if (!XgWriteCrosswordStyleFile((directory + L"xwordgiver.css").c_str()) ||
		!XgWriteCrosswordJSFile((directory + L"xwordgiver.js").c_str()))
		return FALSE;
	FILE* file = _wfopen(filename, L"wb");
	if (!file)
		return FALSE;
	const BOOL written = fwrite(html.data(), 1, html.size(), file) == html.size();
	return fclose(file) == 0 && written;
}
