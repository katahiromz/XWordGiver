// gui-utils.cpp
// Author: katahiromz
// License: MIT

#include "gui-utils.h"
#include "board-image.h"
#include "board-text-io.h"
#include "image-io.h"
#include "utils.h"
#include "resource.h"

// GetTickCount64 is unavailable on Windows XP.
ULONGLONG __fastcall XgGetTickCount64() noexcept {
	using FnGetTickCount64 = ULONGLONG (WINAPI *)(void);
	static const auto fn = reinterpret_cast<FnGetTickCount64>(
		::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "GetTickCount64"));
	return fn ? fn() : static_cast<ULONGLONG>(::GetTickCount());
}

// ポップアップメニューを読み込む。
HMENU __fastcall XgLoadPopupMenu(HWND hwnd, INT nPos) noexcept {
	return LoadMenuW(xg_hInstance, MAKEINTRESOURCE(2));
}

MStringW __fastcall XgUrlEncode(const MStringW& url) {
	MStringA str;

	size_t len = url.size() * 4;
	str.resize(len);
	if (len > 0)
		WideCharToMultiByte(CP_UTF8, 0, url.c_str(), -1, &str[0], INT(len), nullptr, nullptr);

	len = strlen(str.c_str());
	str.resize(len);

	MStringW ret;
	WCHAR buf[4];
	static const WCHAR s_hex[] = L"0123456789ABCDEF";
	for (auto ch : str) {
		using namespace std;
		if (ch == ' ') {
			ret += L'+';
			continue;
		}
		if (('A' <= ch && ch <= 'Z') || ('a' <= ch && ch <= 'z') ||  ('0' <= ch && ch <= '9')) {
			ret += CHAR(ch);
			continue;
		}

		switch (ch) {
		case L'.': case L'-': case L'_': case L'*':
			ret += CHAR(ch);
			break;
		default:
			buf[0] = L'%';
			buf[1] = s_hex[(ch >> 4) & 0xF];
			buf[2] = s_hex[ch & 0xF];
			buf[3] = 0;
			ret += buf;
			break;
		}
	}

	return ret;
}

// ウェブ検索。
void __fastcall XgDoWebSearch(HWND hwnd, LPCWSTR str) {
	auto query = XgLoadString(IDS_GOOGLESEARCH);
	query += XgUrlEncode(XgNaturalizeString(str));

	::ShellExecuteW(hwnd, nullptr, query.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// コピー。
BOOL __fastcall XgCopyBoard(HWND hwnd, MBoardDisplay& display, HGLOBAL hText, HGLOBAL hDIB, HENHMETAFILE hEMF) {
	BOOL ret = FALSE;
	// クリップボードを開く。
	if (::OpenClipboard(hwnd)) {
		// クリップボードを空にする。
		if (::EmptyClipboard()) {
			if (hText) {
				::SetClipboardData(CF_UNICODETEXT, hText);
				ret = TRUE;
			}
			if (hDIB) {
				::SetClipboardData(CF_DIB, hDIB);
				ret = TRUE;
			}
			if (hEMF) {
				::SetClipboardData(CF_ENHMETAFILE, hEMF);
				ret = TRUE;
			}
		}
		// クリップボードを閉じる。
		::CloseClipboard();
	}
	return ret;
}

// クリップボードにクロスワードをコピー。
BOOL XgCopyBoard(HWND hwnd, MBoardDisplay& display, BOOL bText, BOOL bDIB, BOOL bEMF) {
	auto& board = XgGetDisplayBoard(display);

	HGLOBAL hText = nullptr;
	HGLOBAL hDIB = nullptr;
	HENHMETAFILE hEMF = nullptr;

	if (bText) {
		MStringW text;
		XgTextFromBoard(text, board);
		hText = XgCreateTextDataW(text);
	}
	if (bDIB) {
		hDIB = XgDIBFromBoard(display);
	}
	if (bEMF) {
		hEMF = XgEMFFromBoard(display);
	}

	if (!XgCopyBoard(hwnd, display, hText, hDIB, hEMF)) {
		GlobalFree(hText);
		GlobalFree(hDIB);
		DeleteEnhMetaFile(hEMF);
		return FALSE;
	}

	return TRUE;
}

// コンボボックスのテキストを取得する。
BOOL XgGetComboBoxText(HWND hwndCombo, LPWSTR text, INT length) {
	text[0] = UNICODE_NULL;
	INT iItem = (INT)SendMessageW(hwndCombo, CB_GETCURSEL, 0, 0);
	if (iItem == CB_ERR) {
		return !!GetWindowTextW(hwndCombo, text, length);
	} else {
		INT cch = (INT)SendMessageW(hwndCombo, CB_GETLBTEXTLEN, iItem, 0);
		if (length <= cch)
			return FALSE;
		return SendMessageW(hwndCombo, CB_GETLBTEXT, iItem, (LPARAM)text) != CB_ERR;
	}
}

// 2色を比率(0〜100)で混ぜる。
COLORREF XgBlendColor(COLORREF c1, COLORREF c2, INT percent2) {
	const INT p1 = 100 - percent2;
	return RGB((GetRValue(c1) * p1 + GetRValue(c2) * percent2) / 100,
	           (GetGValue(c1) * p1 + GetGValue(c2) * percent2) / 100,
	           (GetBValue(c1) * p1 + GetBValue(c2) * percent2) / 100);
}

// cell   : 1マスの一辺のピクセル数
// color1 : 左上・右下のマスの色
// color2 : 右上・左下のマスの色
// 戻り値 : 成功時はHBRUSH(使い終わったらDeleteObjectで解放)、失敗時はnullptr
HBRUSH XgCreateCheckerBrush(int cell, COLORREF color1, COLORREF color2)
{
    if (cell <= 0) return nullptr;

    HDC hdcScreen = GetDC(nullptr);
    HDC hdcMem    = CreateCompatibleDC(hdcScreen);
    HBITMAP hbm   = CreateCompatibleBitmap(hdcScreen, cell * 2, cell * 2);
    HBRUSH result = nullptr;

    if (hdcMem && hbm)
    {
        HGDIOBJ hOld = SelectObject(hdcMem, hbm);

        HBRUSH b1 = CreateSolidBrush(color1);
        HBRUSH b2 = CreateSolidBrush(color2);

        RECT rcTL = { 0,    0,    cell,     cell     };
        RECT rcTR = { cell, 0,    cell * 2, cell     };
        RECT rcBL = { 0,    cell, cell,     cell * 2 };
        RECT rcBR = { cell, cell, cell * 2, cell * 2 };

        FillRect(hdcMem, &rcTL, b1);
        FillRect(hdcMem, &rcBR, b1);
        FillRect(hdcMem, &rcTR, b2);
        FillRect(hdcMem, &rcBL, b2);

        DeleteObject(b1);
        DeleteObject(b2);

        SelectObject(hdcMem, hOld);        // ビットマップを選択解除してから使う
        result = CreatePatternBrush(hbm);  // ブラシは内部にコピーを持つ
    }

    if (hbm)    DeleteObject(hbm);         // ブラシ作成後は削除してOK
    if (hdcMem) DeleteDC(hdcMem);
    ReleaseDC(nullptr, hdcScreen);

    return result;
}
