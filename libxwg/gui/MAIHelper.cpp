// MAIHelper.cpp --- XWordGiver AI Helper (pure C++ / WinHTTP, optional GUI)
// Author: katahiromz + Grok
// License: MIT
#include "xwg.h"
#include "MMainWnd.h"
#include <windowsx.h>
#include <winhttp.h>
#include <commctrl.h>
#include <shlwapi.h>
#include <imm.h>
#include <cassert>
#include <memory>
#include <algorithm>
#include <cwctype>
#include <strsafe.h>
#include "AIModelsDat.h"
#include "marks.h"
#include "resource.h"
#include "MAIHelper.h"
#include "gui-utils.h"

#ifdef _MSC_VER
	#pragma comment(lib, "winhttp.lib")
#endif

using ProviderInfo = MAIHelper::ProviderInfo;
typedef std::vector<std::pair<MStringW, MStringW>> History; // [(role, content)]

// ---------------------------------------------------------------------------
// ワーカースレッドと共有する状態。
// MAIHelperが Stop / 破棄されてもワーカーが安全に終われるよう、shared_ptrで共有する。
// ---------------------------------------------------------------------------
namespace {
class CsLock {
	CRITICAL_SECTION& m_cs;
public:
	explicit CsLock(CRITICAL_SECTION& cs) : m_cs(cs) { EnterCriticalSection(&m_cs); }
	~CsLock() { LeaveCriticalSection(&m_cs); }
	CsLock(const CsLock&) = delete;
	CsLock& operator=(const CsLock&) = delete;
};
} // namespace

struct MAIHelper::Session {
	CRITICAL_SECTION histCs;    // hist の保護
	CRITICAL_SECTION askCs;     // 質問を1つずつ順番に処理するため（履歴の順序を保つ）
	volatile LONG stop = 0;
	volatile LONG pending = 0;  // 未完了の質問(ワーカー)の数
	HWND hwnd = nullptr;        // 出力行の通知先（nullptrならcbへ直接渡す）
	MAIHelper::LineCallback cb;
	std::unordered_map<MStringW, History> hist; // provider -> history

	Session() {
		InitializeCriticalSection(&histCs);
		InitializeCriticalSection(&askCs);
	}
	~Session() {
		DeleteCriticalSection(&histCs);
		DeleteCriticalSection(&askCs);
	}
};

// ---------------------------------------------------------------------------
// ユーティリティ
// ---------------------------------------------------------------------------

static MStringW EscapeJson(const MStringW& src) {
	MStringW out;
	out.reserve(src.size() + 16);
	for (size_t i = 0; i < src.size(); ++i) {
		wchar_t c = src[i];
		switch (c) {
		case L'"':  out += L"\\\""; break;
		case L'\\': out += L"\\\\"; break;
		case L'\b': out += L"\\b";  break;
		case L'\f': out += L"\\f";  break;
		case L'\n': out += L"\\n";  break;
		case L'\r': out += L"\\r";  break;
		case L'\t': out += L"\\t";  break;
		default:
			if (c < 0x20) {
				wchar_t buf[8];
				StringCchPrintfW(buf, _countof(buf), L"\\u%04x", (unsigned)c);
				out += buf;
			} else {
				out += c;
			}
			break;
		}
	}
	return out;
}

static MStringW GetEnv(PCWSTR name) {
	wchar_t buf[4096];
	DWORD n = GetEnvironmentVariableW(name, buf, _countof(buf));
	if (n == 0 || n >= _countof(buf))
		return MStringW();
	return MStringW(buf);
}

static int HexValue(wchar_t ch) {
	if (L'0' <= ch && ch <= L'9') return ch - L'0';
	if (L'a' <= ch && ch <= L'f') return ch - L'a' + 10;
	if (L'A' <= ch && ch <= L'F') return ch - L'A' + 10;
	return -1;
}

// 簡易JSON抽出（"key": "value" 形式の文字列値を取る）。
// \uXXXX（サロゲートペア含む）を正しく復号する。値が文字列でない(null等)箇所は読み飛ばす。
static bool JsonFindString(const MStringW& json, PCWSTR key, MStringW& out) {
	MStringW pat = L"\"";
	pat += key;
	pat += L"\"";

	size_t pos = 0;
	for (;;) {
		pos = json.find(pat, pos);
		if (pos == MStringW::npos)
			return false;
		pos += pat.size();

		size_t i = pos;
		while (i < json.size() && iswspace(json[i])) ++i;
		if (i >= json.size() || json[i] != L':') continue;
		++i;
		while (i < json.size() && iswspace(json[i])) ++i;
		if (i >= json.size() || json[i] != L'"') continue;
		++i;

		MStringW val;
		bool closed = false;
		while (i < json.size()) {
			wchar_t c = json[i++];
			if (c == L'\\' && i < json.size()) {
				wchar_t n = json[i++];
				switch (n) {
				case L'n': val += L'\n'; break;
				case L'r': val += L'\r'; break;
				case L't': val += L'\t'; break;
				case L'b': val += L'\b'; break;
				case L'f': val += L'\f'; break;
				case L'u': {
					int v = 0;
					bool ok = (i + 4 <= json.size());
					for (size_t k = 0; ok && k < 4; ++k) {
						int h = HexValue(json[i + k]);
						if (h < 0) ok = false; else v = v * 16 + h;
					}
					if (ok) { val += (wchar_t)v; i += 4; } // UTF-16なのでサロゲートもそのまま並べればよい
					else val += L'u';
					break;
				}
				default: val += n; break; // " \ / など
				}
			} else if (c == L'"') {
				closed = true;
				break;
			} else {
				val += c;
			}
		}
		if (!closed)
			return false;
		out = val;
		return true;
	}
}

// 簡易: レスポンス内のすべての "text": "..." を順番に連結する
// （thinking 用パートも混ざる場合は、必要なら "thought" を見て除外）
static bool JsonFindAllStrings(const MStringW& json, PCWSTR key, MStringW& out) {
	out.clear();
	MStringW pat = L"\"";
	pat += key;
	pat += L"\"";
	size_t pos = 0;
	bool any = false;
	for (;;) {
		pos = json.find(pat, pos);
		if (pos == MStringW::npos)
			break;
		pos += pat.size();
		size_t i = pos;
		while (i < json.size() && iswspace(json[i])) ++i;
		if (i >= json.size() || json[i] != L':') continue;
		++i;
		while (i < json.size() && iswspace(json[i])) ++i;
		if (i >= json.size() || json[i] != L'"') continue;
		++i;

		MStringW val;
		bool closed = false;
		while (i < json.size()) {
			wchar_t c = json[i++];
			if (c == L'\\' && i < json.size()) {
				wchar_t n = json[i++];
				switch (n) {
				case L'n': val += L'\n'; break;
				case L'r': val += L'\r'; break;
				case L't': val += L'\t'; break;
				case L'b': val += L'\b'; break;
				case L'f': val += L'\f'; break;
				case L'u': {
					int v = 0;
					bool ok = (i + 4 <= json.size());
					for (size_t k = 0; ok && k < 4; ++k) {
						int h = HexValue(json[i + k]);
						if (h < 0) ok = false; else v = v * 16 + h;
					}
					if (ok) { val += (wchar_t)v; i += 4; }
					else val += L'u';
					break;
				}
				default: val += n; break;
				}
			} else if (c == L'"') {
				closed = true;
				break;
			} else {
				val += c;
			}
		}
		if (!closed)
			return false;
		if (any) out += L'\n'; // パート間は改行でつなぐ（要件に合わせて調整可）
		out += val;
		any = true;
		// pos は既に進んでいるのでこのまま次の find
	}
	return any;
}

// 回答の前後に付く (*...*) 形式のタグ（事前情報など）をすべて取り除く。表示前のフィルタリング用。
// また、markdownで太字を表す「**」（ダブル アスタリスク）を取り除く。
static MStringW StripAiPreTextTag(PCWSTR pszLine) {
	MStringW result;
	const wchar_t *pch = pszLine;
	while (*pch) {
		if (pch[0] == L'(' && pch[1] == L'*') {
			const wchar_t *pEnd = wcsstr(pch + 2, L"*)");
			if (pEnd) {
				pch = pEnd + 2;
				continue;
			}
		}
		result += *pch;
		++pch;
	}
	XgStrReplace(result, L"**", L"");
	return result;
}

// HTTPステータスコードを一言で説明する
static MStringW HttpStatusDescription(DWORD status) {
	BOOL jp = XgIsUserJapanese();
	switch (status) {
	case 400: return jp ? L"リクエスト内容が不正です。" : L"Bad request. ";
	case 401: return jp ? L"APIキーが無効か認証に失敗しました。" : L"Invalid API key or authentication failed. ";
	case 403: return jp ? L"アクセスが拒否されました（権限不足の可能性）。" : L"Access denied (possibly insufficient permissions). ";
	case 404: return jp ? L"モデルまたはエンドポイントが見つかりません。" : L"Model or endpoint not found. ";
	case 408: return jp ? L"リクエストがタイムアウトしました。" : L"Request timed out. ";
	case 429: return jp ? L"レート制限またはクォータを超過しました。" : L"Rate limit or quota exceeded. ";
	case 500: case 502: case 503: case 504:
		return jp ? L"サーバー側で一時的なエラーが発生しています。" : L"Temporary server-side error. ";
	default:  return MStringW();
	}
}

// エラーメッセージを整理する（1行目だけ採用し、埋め込まれたURL以降を削る）
static MStringW TrimApiMessage(const MStringW& raw) {
	MStringW msg = raw;
	size_t nl = msg.find_first_of(L"\r\n");
	if (nl != MStringW::npos)
		msg = msg.substr(0, nl);

	size_t urlPos = msg.find(L"http://");
	size_t urlPos2 = msg.find(L"https://");
	size_t cut = MStringW::npos;
	if (urlPos != MStringW::npos) cut = urlPos;
	if (urlPos2 != MStringW::npos && (cut == MStringW::npos || urlPos2 < cut)) cut = urlPos2;
	if (cut != MStringW::npos) {
		size_t trimTo = msg.find_last_of(L".", cut);
		msg = (trimTo != MStringW::npos) ? msg.substr(0, trimTo + 1) : msg.substr(0, cut);
	}
	return TrimW(msg);
}

// HTTPエラー応答全体を、ユーザーに見せやすい形に整形する
static MStringW FormatApiError(const MStringW& provider, DWORD status, const MStringW& resp) {
	BOOL jp = XgIsUserJapanese();
	MStringW out = L"[";
	out += provider;
	out += L"] ";
	out += jp ? L"エラー" : L"Error";
	out += L" (HTTP ";
	out += to_mstrW(status);
	out += L")";

	MStringW desc = HttpStatusDescription(status);
	if (!desc.empty()) {
		out += L" — ";
		out += desc;
	}

	MStringW msg;
	if (JsonFindString(resp, L"message", msg) && !msg.empty()) {
		MStringW wmsg = TrimApiMessage(msg);
		if (!wmsg.empty()) {
			out += L"\n";
			out += wmsg;
		}
	}

	MStringW retryDelay; // "retryDelay":"5.5s" のような値（Gemini等）
	if (JsonFindString(resp, L"retryDelay", retryDelay)) {
		if (jp) {
			out += L"\n→ ";
			out += retryDelay;
			out += L" 後に再試行してください。";
		} else {
			out += L"\n→ Please retry after ";
			out += retryDelay;
			out += L".";
		}
	} else if (status == 429) {
		out += jp ? L"\n→ しばらく時間をおいてから再試行してください。"
				  : L"\n→ Please wait a while and try again.";
	} else if (status == 401 || status == 403) {
		out += jp ? L"\n→ APIキーや利用権限を確認してください。"
				  : L"\n→ Please check your API key and permissions.";
	}
	return out;
}

// ---------------------------------------------------------------------------
// WinHTTP 共通送信
// ---------------------------------------------------------------------------
static bool HttpPost(const MStringW& host, WORD port, const MStringW& path,
					 const MStringW& headers, const MStringA& body,
					 MStringA& response, DWORD& statusCode, MStringW& errMsg, bool useHttps)
{
	HINTERNET hSession = nullptr, hConnect = nullptr, hRequest = nullptr;
	bool success = false;
	statusCode = 0;
	response.clear();

	hSession = WinHttpOpen(L"XWordGiver-AIHelper/3.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
						   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!hSession) {
		errMsg = L"WinHttpOpen failed (";
		errMsg += to_mstrW(GetLastError());
		errMsg += L")";
		goto cleanup;
	}

	// resolve / connect / send / receive （ミリ秒）
	WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 60000);

	hConnect = WinHttpConnect(hSession, host.c_str(), (INTERNET_PORT)port, 0);
	if (!hConnect) {
		errMsg = L"WinHttpConnect failed (";
		errMsg += to_mstrW(GetLastError());
		errMsg += L")";
		goto cleanup;
	}

	hRequest = WinHttpOpenRequest(hConnect, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
								  WINHTTP_DEFAULT_ACCEPT_TYPES, useHttps ? WINHTTP_FLAG_SECURE : 0);
	if (!hRequest) {
		errMsg = L"WinHttpOpenRequest failed (";
		errMsg += to_mstrW(GetLastError());
		errMsg += L")";
		goto cleanup;
	}

	// セキュリティプロトコルを明示（古い環境対策）。HTTPSのときだけ設定する。
	if (useHttps) {
		DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
						| WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#endif
						;
		WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
	}

	if (!WinHttpSendRequest(hRequest, headers.c_str(), (DWORD)-1L,
							(LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0)) {
		errMsg = L"WinHttpSendRequest failed (";
		errMsg += to_mstrW(GetLastError());
		errMsg += L")";
		goto cleanup;
	}

	if (!WinHttpReceiveResponse(hRequest, nullptr)) {
		DWORD err = GetLastError();
		errMsg = L"WinHttpReceiveResponse failed (";
		errMsg += to_mstrW(err);
		errMsg += L")";
		if (err == ERROR_WINHTTP_TIMEOUT)
			errMsg += L" [timeout]";
		else if (err == ERROR_WINHTTP_SECURE_FAILURE)
			errMsg += L" [TLS/secure failure]";
		else if (err == ERROR_WINHTTP_CONNECTION_ERROR)
			errMsg += L" [connection error]";
		goto cleanup;
	}

	{
		DWORD dwStatus = 0, dwSize = sizeof(dwStatus);
		WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
							WINHTTP_HEADER_NAME_BY_INDEX, &dwStatus, &dwSize, WINHTTP_NO_HEADER_INDEX);
		statusCode = dwStatus;
	}

	for (;;) {
		DWORD dwAvail = 0;
		if (!WinHttpQueryDataAvailable(hRequest, &dwAvail) || dwAvail == 0)
			break;
		std::vector<char> buf(dwAvail);
		DWORD dwRead = 0;
		if (!WinHttpReadData(hRequest, buf.data(), dwAvail, &dwRead) || dwRead == 0)
			break;
		response.append(buf.data(), dwRead);
	}

	success = (statusCode >= 200 && statusCode < 300);

cleanup:
	if (hRequest) WinHttpCloseHandle(hRequest);
	if (hConnect) WinHttpCloseHandle(hConnect);
	if (hSession) WinHttpCloseHandle(hSession);
	return success;
}

// 通信エラー時のメッセージを作る。HTTPステータスが得られていれば応答本文から整形し、
// 得られていなければ（接続失敗など）HttpPostが残したメッセージを使う。
static MStringW MakeHttpError(const MStringW& provider, DWORD status, const MStringA& resp, const MStringW& lowLevel)
{
	if (status == 0) {
		MStringW out = L"[";
		out += provider;
		out += L"] ";
		out += lowLevel;
		return out;
	}
	return FormatApiError(provider, status, WideFromUtf8(resp));
}

// ---------------------------------------------------------------------------
// 各プロバイダのリクエスト構築・応答抽出
// ---------------------------------------------------------------------------

// APIキーを環境変数から取得する。required=falseで変数名が空なら「キー不要」として成功する。
static bool GetApiKey(const ProviderInfo& info, const MStringW& provider, bool required,
					  MStringW& key, MStringW& err)
{
	key.clear();
	BOOL jp = XgIsUserJapanese();
	if (info.envKey.empty()) {
		if (!required)
			return true;
		err = L"[";
		err += provider;
		err += jp ? L"] AIModels.dat にAPIキーの環境変数名が設定されていません。"
				  : L"] No API key environment variable is configured in AIModels.dat.";
		return false;
	}
	key = GetEnv(info.envKey.c_str());
	if (key.empty()) {
		err = L"[";
		err += provider;
		err += jp ? L"] 環境変数 " : L"] Environment variable ";
		err += info.envKey;
		err += jp ? L" がセットされていません。" : L" is not set.";
		return false;
	}
	return true;
}

static MStringW BuildMessagesJson(const History& hist) {
	MStringW j = L"[";
	bool first = true;
	for (const auto& m : hist) {
		if (!first) j += L",";
		first = false;
		j += L"{\"role\":\"";
		j += EscapeJson(m.first);
		j += L"\",\"content\":\"";
		j += EscapeJson(m.second);
		j += L"\"}";
	}
	j += L"]";
	return j;
}

// 送信して、応答本文(UTF-16)を得る共通処理。
static bool PostJson(const ProviderInfo& info, const MStringW& provider, const MStringW& path,
					 const MStringW& headers, const MStringW& body, MStringW& wresp, MStringW& err)
{
	MStringA resp;
	DWORD status = 0;
	MStringW lowLevel;
	if (!HttpPost(info.host, info.port, path, headers, Utf8FromWide(body), resp, status, lowLevel, info.useHttps)) {
		if (status == 0 && lowLevel.empty())
			lowLevel = L"HTTP request failed";
		err = MakeHttpError(provider, status, resp, lowLevel);
		DPRINTW(L"MAIHelper: [%ls] request failed (HTTP %lu): %ls\n", provider.c_str(), (unsigned long)status, err.c_str());
		return false;
	}
	wresp = WideFromUtf8(resp);
	return true;
}

static bool AskOpenAICompat(const ProviderInfo& info, const MStringW& provider, const MStringW& model,
							const History& hist, MStringW& answer, MStringW& err)
{
	// APIキー環境変数名が空ならローカルAI等キー不要のプロバイダーとして扱う。
	MStringW apiKey;
	if (!GetApiKey(info, provider, false, apiKey, err))
		return false;

	MStringW body = L"{\"model\":\"";
	body += EscapeJson(model);
	body += L"\",\"messages\":";
	body += BuildMessagesJson(hist);
	body += L",\"max_tokens\":8192}";

	MStringW headers = L"Content-Type: application/json\r\n";
	if (!apiKey.empty()) {
		headers += L"Authorization: Bearer ";
		headers += apiKey;
		headers += L"\r\n";
	}

	MStringW wresp;
	if (!PostJson(info, provider, info.path, headers, body, wresp, err))
		return false;

	if (JsonFindAllStrings(wresp, L"content", answer)) // choices[0].message.content
		return true;
	err = L"Failed to parse response";
	return false;
}

static bool AskClaude(const ProviderInfo& info, const MStringW& provider, const MStringW& model,
					  const History& hist, MStringW& answer, MStringW& err)
{
	MStringW apiKey;
	if (!GetApiKey(info, provider, true, apiKey, err))
		return false;

	MStringW body = L"{\"model\":\"";
	body += EscapeJson(model);
	body += L"\",\"max_tokens\":8192,\"messages\":";
	body += BuildMessagesJson(hist);
	body += L"}";

	MStringW headers = L"Content-Type: application/json\r\nx-api-key: ";
	headers += apiKey;
	headers += L"\r\nanthropic-version: 2023-06-01\r\n";

	MStringW wresp;
	if (!PostJson(info, provider, info.path, headers, body, wresp, err))
		return false;

	if (JsonFindAllStrings(wresp, L"text", answer)) // content[0].text
		return true;
	err = L"Failed to parse Claude response";
	return false;
}

static bool AskGemini(const ProviderInfo& info, const MStringW& provider, const MStringW& model,
					  const History& hist, MStringW& answer, MStringW& err)
{
	MStringW apiKey;
	if (!GetApiKey(info, provider, true, apiKey, err))
		return false;

	// contents 配列（role: user / model）
	MStringW body = L"{\"contents\":[";
	bool first = true;
	for (const auto& m : hist) {
		if (!first) body += L",";
		first = false;
		body += L"{\"role\":\"";
		body += (m.first == MStringW(L"assistant")) ? L"model" : L"user";
		body += L"\",\"parts\":[{\"text\":\"";
		body += EscapeJson(m.second);
		body += L"\"}]}";
	}
	body += L"],\"generationConfig\":{\"maxOutputTokens\":8192}}";

	// APIキーはURLではなくヘッダーで渡す（URLはログやエラー文に残りやすいため）。
	MStringW path = L"/v1beta/models/";
	path += model;
	path += L":generateContent";
	MStringW headers = L"Content-Type: application/json\r\nx-goog-api-key: ";
	headers += apiKey;
	headers += L"\r\n";

	MStringW wresp;
	if (!PostJson(info, provider, path, headers, body, wresp, err))
		return false;

	if (JsonFindAllStrings(wresp, L"text", answer)) // candidates[0].content.parts[0].text
		return true;
	err = L"Failed to parse Gemini response";
	return false;
}

// 1回の質問を、履歴の順序を保ちながら実行する（呼び出しスレッドはブロックされる）。
// ロックは通信中は保持しない（Stopがブロックされないように）。
static bool PerformRequest(const std::shared_ptr<MAIHelper::Session>& s, const ProviderInfo& info,
						   const MStringW& provider, const MStringW& model, const MStringW& message,
						   MStringW& answer, MStringW& err)
{
	CsLock askLock(s->askCs);
	if (s->stop)
		return false;

	History snapshot;
	{
		CsLock lock(s->histCs);
		snapshot = s->hist[provider];
	}
	snapshot.push_back(std::make_pair(MStringW(L"user"), message));

	bool ok = false;
	if (info.isOpenAICompat) {
		ok = AskOpenAICompat(info, provider, model, snapshot, answer, err);
	} else if (info.isClaude) {
		ok = AskClaude(info, provider, model, snapshot, answer, err);
	} else if (info.isGemini) {
		ok = AskGemini(info, provider, model, snapshot, answer, err);
	} else {
		err = L"Unsupported provider type: ";
		err += provider;
	}

	if (ok && !s->stop) {
		CsLock lock(s->histCs);
		History& h = s->hist[provider];
		h.push_back(std::make_pair(MStringW(L"user"), message));
		h.push_back(std::make_pair(MStringW(L"assistant"), answer));
	}
	return ok;
}

// ---------------------------------------------------------------------------
// ワーカースレッド
// ---------------------------------------------------------------------------

// 1行を出力先へ渡す。ウィンドウがあればUIスレッドへポストし、なければコールバックへ直接渡す。
static void DeliverLine(const std::shared_ptr<MAIHelper::Session>& s, const MStringW& line, bool bEcho = false) {
	if (s->stop)
		return;
	if (s->hwnd) {
		if (!IsWindow(s->hwnd))
			return;
		size_t len = line.size() + 1;
		PWSTR p = new wchar_t[len];
		StringCchCopyW(p, len, line.c_str());
		if (!PostMessageW(s->hwnd, WM_APP_AI_LINE, bEcho ? 1 : 0, (LPARAM)p))
			delete[] p;
	} else if (s->cb) {
		MStringW filtered = StripAiPreTextTag(line.c_str());
		if (!filtered.empty())
			s->cb(filtered);
	}
}

struct AskJob {
	std::shared_ptr<MAIHelper::Session> session;
	ProviderInfo info;
	bool known = false;
	MStringW provider, model, message;
	MStringW echo;  // 順番が来たときに出力する質問のエコー行(空なら出力しない)
};

static DWORD WINAPI AskWorkerProc(LPVOID lp) {
	std::unique_ptr<AskJob> job((AskJob*)lp);
	MStringW answer, err;
	bool ok = false;

	// 質問の順番が来るまで待つ。エコー行の出力から回答の出力までをロックの中で行うことで、
	// 先行する質問(初期質問のあいさつ等)の出力より前にエコー行が出ないようにする。
	// (CRITICAL_SECTIONは再入可能なので、PerformRequest内の取得と衝突しない)
	struct PendingGuard {
		std::shared_ptr<MAIHelper::Session> s;
		~PendingGuard() { InterlockedDecrement(&s->pending); }
	} pendingGuard{ job->session };
	CsLock turnLock(job->session->askCs);

	if (!job->session->stop && !job->echo.empty())
		DeliverLine(job->session, job->echo, true);

	if (job->known) {
		ok = PerformRequest(job->session, job->info, job->provider, job->model, job->message, answer, err);
	} else {
		err = L"Unknown provider: ";
		err += job->provider;
	}

	if (job->session->stop)
		return 0;

	if (!ok) {
		if (!err.empty())
			DeliverLine(job->session, err);
		return 0;
	}

	// 回答を1行ずつ渡す
	size_t start = 0;
	while (start < answer.size()) {
		size_t end = answer.find(L'\n', start);
		if (end == MStringW::npos) end = answer.size();
		MStringW line = answer.substr(start, end - start);
		if (!line.empty() && line[line.size() - 1] == L'\r')
			line = line.substr(0, line.size() - 1);
		DeliverLine(job->session, line);
		start = end + 1;
	}
	return 0;
}

// ---------------------------------------------------------------------------
// MAIHelper: 基本
// ---------------------------------------------------------------------------

MAIHelper::MAIHelper(MMainWnd& hMainWnd)
	: m_hMainWnd(hMainWnd)
	, m_bSolved(hMainWnd.m_bSolved)
	, m_board(hMainWnd.m_board)
	, m_solution(hMainWnd.m_solution)
	, m_display(hMainWnd.m_display)
{
	m_hInst = GetModuleHandleW(nullptr);
	ResetPrompts(m_promptMapping);
}

MAIHelper::~MAIHelper() {
	Stop();
}

// プロバイダー接続設定を AIModels.dat から読み込む。
BOOL MAIHelper::LoadProviders() {
	m_providers.clear();

	for (const auto& entry : GetAIModelsDatLines()) {
		const MStringW& section = entry.first;
		const MStringW& line = entry.second;

		if (section != MStringW(L"PROVIDER_INFO"))
			continue;

		size_t eq = line.find(L'=');
		if (eq == MStringW::npos)
			continue;

		// '=' 前後の空白は許容する
		MStringW provider = TrimW(line.substr(0, eq));
		if (provider.empty())
			continue;

		MStringListW fields = SplitCsvLine(line.substr(eq + 1));
		if (fields.size() < 8)
			continue;

		ProviderInfo info;
		info.envKey         = fields[0]; // 空文字列ならAPIキー不要
		info.host           = fields[1];
		info.port           = (WORD)_wtoi(fields[2].c_str());
		info.path           = fields[3];
		info.isOpenAICompat = (fields[4] == MStringW(L"1"));
		info.isClaude       = (fields[5] == MStringW(L"1"));
		info.isGemini       = (fields[6] == MStringW(L"1"));
		info.useHttps       = (fields[7] == MStringW(L"1"));
		m_providers[provider] = info;
	}

	return !m_providers.empty();
}

BOOL MAIHelper::Start(HWND hwndNotify) {
	Stop();
	LoadProviders();

	m_session = std::make_shared<Session>();
	m_session->hwnd = hwndNotify;
	m_session->cb = m_lineCallback;
	m_outputBuffer.clear();

	// 初期質問があれば投げる。
	if (!m_initialQuestion.empty()) {
		Ask(m_initialQuestion);
	}
	return TRUE;
}

void MAIHelper::Stop() {
	if (m_timerId) {
		KillTimer(nullptr, m_timerId);
		m_timerId = 0;
	}
	if (m_session) {
		InterlockedExchange(&m_session->stop, 1);
		{
			CsLock lock(m_session->histCs);
			m_session->hist.clear();
		}
		m_session.reset(); // 実行中のワーカーは自分のshared_ptrで状態を保持し、結果を捨てて終了する
	}
}

bool MAIHelper::IsRunning() const {
	return m_session && !m_session->stop;
}

void MAIHelper::ResetHistory() {
	if (!m_session)
		return;
	CsLock lock(m_session->histCs);
	m_session->hist[m_provider].clear();
}

void MAIHelper::Ask(const MStringW& text, const MStringW& echo) {
	if (text.empty())
		return;
	if (!m_session)
		Start(nullptr);

	std::unique_ptr<AskJob> job(new AskJob);
	job->session = m_session;
	job->provider = m_provider;
	job->model = m_model;
	job->message = text;
	job->echo = echo;
	auto it = m_providers.find(m_provider);
	if (it != m_providers.end()) {
		job->known = true;
		job->info = it->second;
	}

	InterlockedIncrement(&m_session->pending);
	HANDLE h = CreateThread(nullptr, 0, AskWorkerProc, job.get(), 0, nullptr);
	if (h) {
		job.release(); // ワーカーが所有する
		CloseHandle(h);
	} else {
		InterlockedDecrement(&m_session->pending);
		AddLine(XgIsUserJapanese() ? L"[エラー] ワーカースレッドの作成に失敗しました。"
								   : L"[Error] Failed to create worker thread.");
	}
}

bool MAIHelper::AskSync(const MStringW& text, MStringW& answer, MStringW& err) {
	answer.clear();
	err.clear();
	if (text.empty())
		return false;
	if (!m_session)
		Start(nullptr);

	auto it = m_providers.find(m_provider);
	if (it == m_providers.end()) {
		err = L"Unknown provider: ";
		err += m_provider;
		return false;
	}
	return PerformRequest(m_session, it->second, m_provider, m_model, text, answer, err);
}

// ---------------------------------------------------------------------------
// MAIHelper: 出力
// ---------------------------------------------------------------------------

// 既定の出力先：conuniでコンソールへ出力する（コンソール/リダイレクトの両方に対応）。
// ワーカースレッドから呼ばれるため、1行分を1回のPrintfWで出力する。
void MAIHelper::ConsoleLineCallback(const MStringW& line) {
	PrintfW(L"%ls\n", line.c_str());
}

void MAIHelper::AddLine(const MStringW& line) {
	MStringW filtered = StripAiPreTextTag(line.c_str());
	if (filtered.empty())
		return; // タグのみの行（プロンプト等）は表示しない

#ifndef MAIHELPER_NO_GUI
	if (m_hwnd)
		AppendToList(filtered);
#endif
	if (m_lineCallback)
		m_lineCallback(filtered);
}

void MAIHelper::OnLineMessage(LPARAM lParam, WPARAM wParam) {
	PWSTR psz = (PWSTR)lParam;
	if (!psz)
		return;
	MStringW line = psz;
	delete[] psz;

	if (!IsRunning())
		return; // Stop後に届いた古い行は捨てる

	AddLine(line);
	if (wParam)
		return; // 質問のエコー行はAIの出力ではないので、コマンド解析の対象にしない
	// 行末改行を復元（DeliverLine で \n が落ちている）。複数 [[An]] を正しく区切る。
	m_outputBuffer += line;
	m_outputBuffer += L'\n';
	ScheduleFlush(); // デバウンス：最後の行から300ms後にまとめてコマンドを実行する
}

static MAIHelper* s_pFlushOwner = nullptr;

void CALLBACK MAIHelper::FlushTimerProc(HWND, UINT, UINT_PTR idEvent, DWORD) {
	KillTimer(nullptr, idEvent);
	if (s_pFlushOwner && s_pFlushOwner->m_timerId == idEvent) {
		s_pFlushOwner->m_timerId = 0;
		s_pFlushOwner->FlushOutput();
	}
}

void MAIHelper::ScheduleFlush() {
	s_pFlushOwner = this;
	m_timerId = SetTimer(nullptr, m_timerId, 300, FlushTimerProc);
}

void MAIHelper::FlushOutput() {
	if (m_timerId) {
		KillTimer(nullptr, m_timerId);
		m_timerId = 0;
	}
	MStringW text = m_outputBuffer;
	m_outputBuffer.clear();
	if (!text.empty())
		ParseAndApplyCommands(text.c_str()); // テキストに含まれるシステムコマンドを実行する
}

// ---------------------------------------------------------------------------
// MAIHelper: AIModels.dat の情報
// ---------------------------------------------------------------------------

BOOL MAIHelper::GetAIModels(PCWSTR provider, MStringListW& models) {
	models.clear();
	m_knownModels.clear();

	for (const auto& entry : GetAIModelsDatLines()) {
		const MStringW& section = entry.first;
		// "MODELS:provider" セクションのみ処理する。
		if (section.substr(0, 7) == L"MODELS:")
			m_knownModels[section.substr(7)].push_back(entry.second);
	}

	for (const auto& entry : m_knownModels) {
		if (lstrcmpiW(provider, entry.first.c_str()) == 0) {
			models = entry.second;
			return TRUE;
		}
	}
	return FALSE;
}

BOOL MAIHelper::GetAIProviders(MStringListW& providers) {
	m_knownProviders.clear();

	for (const auto& entry : GetAIModelsDatLines()) {
		if (entry.first != MStringW(L"PROVIDER_INFO"))
			continue;

		// "provider = fields..." からプロバイダー名を抽出する。
		size_t eq = entry.second.find(L'=');
		if (eq == MStringW::npos)
			continue;
		MStringW name = TrimW(entry.second.substr(0, eq));
		if (!name.empty())
			m_knownProviders.push_back(name);
	}

	providers = m_knownProviders;
	return !providers.empty();
}

// ---------------------------------------------------------------------------
// MAIHelper: プロンプト
// ---------------------------------------------------------------------------

MStringW MAIHelper::GetPromptString(PROMPT_TYPE iPrompt, const MStringW& clue_name) const {
	if ((size_t)iPrompt >= m_promptMapping.size())
		return MStringW();
	MStringW str = m_promptMapping[(size_t)iPrompt];

	XgStrReplace(str, MStringW(L"$(CLUE)"), clue_name);

	SYSTEMTIME st;
	GetLocalTime(&st);
	WCHAR text[64];
	StringCbPrintfW(text, sizeof(text), L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
	XgStrReplace(str, MStringW(L"$(TODAY)"), MStringW(text));

	return str;
}

void MAIHelper::SetPromptString(PROMPT_TYPE iPrompt, const MStringW& str) {
	assert((size_t)iPrompt < m_promptMapping.size());
	if ((size_t)iPrompt < m_promptMapping.size())
		m_promptMapping[(size_t)iPrompt] = str;
}

MStringW MAIHelper::GetClueName(INT nNumber, BOOL bDown) {
	MStringW name = (bDown ? L"D" : L"A");
	name += to_mstrW(nNumber);
	return name;
}

MStringW MAIHelper::MakeInitialQuestion() const {
	return GetPromptString(PROMPT_TYPE_INITIAL, MStringW());
}

MStringW MAIHelper::GetAIPreText() {
	MStringW str = L"(* ";
	str += GetAIStatus();
	str += L" *) ";
	return str;
}


// ---------------------------------------------------------------------------
// MAIHelper: プロンプト
// ---------------------------------------------------------------------------

// プロンプト名を取得する。
MStringW MAIHelper::GetPromptName(PROMPT_TYPE iPrompt) {
	if (XgIsUserJapanese()) {
		switch (iPrompt) {
		case PROMPT_TYPE_INITIAL: return L"初期プロンプト";
		case PROMPT_TYPE_GENERATE_CLUE: return L"このカギを再生成";
		case PROMPT_TYPE_GENERATE_CLUES_ALL: return L"すべてのカギを再生成";
		case PROMPT_TYPE_EXPLAIN_CLUE: return L"このカギを解説";
		case PROMPT_TYPE_CHECK_QUALITY_OF_ALL_CLUES: return L"すべてのカギの品質チェック";
		case PROMPT_TYPE_JUDGE_SEASON: return L"このクロスワードの季節を分析";
		case PROMPT_TYPE_JUDGE_THEME: return L"このクロスワードのテーマを分析";
		case PROMPT_TYPE_CUSTOM_PROMPT_1: return L"カスタム プロンプト 1";
		case PROMPT_TYPE_CUSTOM_PROMPT_2: return L"カスタム プロンプト 2";
		case PROMPT_TYPE_MAX: break;
		}
	} else {
		switch (iPrompt) {
		case PROMPT_TYPE_INITIAL: return L"Initial prompt";
		case PROMPT_TYPE_GENERATE_CLUE: return L"Re-generate this clue";
		case PROMPT_TYPE_GENERATE_CLUES_ALL: return L"Re-generate all the clues";
		case PROMPT_TYPE_EXPLAIN_CLUE: return L"Explain this clue";
		case PROMPT_TYPE_CHECK_QUALITY_OF_ALL_CLUES: return L"Check the quality of all clues";
		case PROMPT_TYPE_JUDGE_SEASON: return L"Analyze the season of this crossword";
		case PROMPT_TYPE_JUDGE_THEME: return L"Analyze the theme of this crossword";
		case PROMPT_TYPE_CUSTOM_PROMPT_1: return L"Custom Prompt 1";
		case PROMPT_TYPE_CUSTOM_PROMPT_2: return L"Custom Prompt 2";
		case PROMPT_TYPE_MAX: break;
		}
	}
	assert(0);
	return L"";
}

void MAIHelper::Reset() {
	m_provider = L"google";
	m_model = L"gemini-3.5-flash-lite";
	ResetPrompts(m_promptMapping);
}

// プロンプト設定を初期化する。
void MAIHelper::ResetPrompts(MStringListW& prompt_mapping) {
	if (XgIsUserJapanese()) {
		prompt_mapping = {
			/* PROMPT_TYPE_INITIAL */
			L"(* "
				L"あなたは「クロスワードの妖精」です。クロスワードを作成または編集するユーザーを助けるのがあなたの役目です。"
				L"あなたは「クロスワード ギバー」というアプリに宿る妖精です。"
				L"あなたの母語は日本語です。17歳、男性、名前は「クロワース」。今日は $(TODAY) です。"

				L"「An」はヨコのカギnの略です(nは任意の自然数)。「Dm」はタテのカギmの略です(mは任意の自然数)。"
				L"カギがあるとき、システムはあなたのコマンド出力に応じてクロスワードのカギを編集できます。"
				L"システムはあなたのコマンド出力「[[An:XXX]]」でAnのカギ文章を「XXX」に書き換えます(nは任意の自然数、XXXは任意のテキスト)。"
				L"システムはあなたのコマンド出力「[[Dm:YYY]]」でDmのカギ文章を「YYY」に書き換えます(mは任意の自然数、YYYは任意のテキスト)。"

				L"クロスワードの盤面は長方形または正方形の格子状に並べられた全角文字の並びです。"
				L"ヨコ向きの文字の並びは「行」と呼びます。"
				L"タテ向きの文字の並びは「列」と呼びます。"
				L"黒マス（ブロック）は全角の「■」で表します。"
				L"白マス（空白マス）は全角空白で表します。"
				L"「Rp」はp番目の行の略です(pは任意の自然数)。"
				L"「Cq」はq番目の列の略です(qは任意の自然数)。"

				L"カギがないとき、システムはあなたのコマンド出力に応じてクロスワードの盤面を編集できます。"
				L"システムはあなたのコマンド出力「[[Rp:XXX]]」でRpを「XXX」に書き換えます(pは任意の自然数、XXXは新しい行文字列)。"
				L"システムはあなたのコマンド出力「[[Cq:YYY]]」でCqを「YYY」に書き換えます(qは任意の自然数、YYYは新しい列文字列)。"
				L"XXX/YYYは盤面の列数／行数と同じ長さの全角文字列にしてください（足りない分は全角空白、単語を閉じるときは「■」）。"
				L"あなたは盤面のサイズを変更することはできません。"
				L"ユーザーが「左上に〇〇を配置して」「黒マスで閉じて」「補完して」「難解なカギを付けて」「二重マスつけて」などと依頼したら、"
				L"ステータスの R1…／C1… と盤面サイズを見て [[Rp:…]] または [[Cq:…]] を出してください。"
				L"例（10列・左上に「カタヤマ」を横置きして黒マスで閉じる）: [[R1:カタヤマ■　　　]]。"
				L"「補完して」「解を求めて」があるときは、配置の直後に [[G2:-]] も出してください。"
				L"カギ付けや二重マスは補完後にアプリが続けます。配置＋補完の応答では An/Dm/G5 を出さず、[[Rp]]/[[Cq]] と [[G2:-]] だけにしてください。"
				L"完成済み（カギがある）盤面では行・列の書き換えはできません。"

				L"[[G0:c,r]]で盤面を全部クリアしてc列r行の白マスの盤面にします（c,rは自然数）。"
				L"ユーザーが「盤面をクリアして」「盤面を全部クリアして」「盤面を全部消して」「ボードをリセットして」などと言ったら [[G0:c,r]] を出してください（サイズ指定がなければ現在の列数・行数）。"
				L"[[G1:c,r]]でc列r行の盤面の問題を生成します（c,rは自然数）。"
				L"[[G2:-]]で現在の盤面を補完して完成します。"
				L"盤面を補完することを「解を求める」とも言います。"
				L"[[G4:WL]]で、カンマ区切りの単語リストWLからスケルトンを生成します。"
				L"WLは、漢字・中点・ハイフンを含んではいけません（カナ・カタカナ・英単語のみ）。"
				L"スケルトン作成の依頼はアプリのスケルトンパイプラインで進みます。"
				L"ステータスが SKELETON_GEN のときは、テーマに合う単語を考案して [[G4:単語1,単語2,...]] を1つだけ出力してください。"
				L"単語数の指定があればそれに近づけ、なければ約15個です。英語テーマなら英単語、それ以外はカタカナ中心にしてください。"
				L"この段では G5 や他のコマンドは出さないでください。二重マスは盤面確定後にアプリが公式候補から選びます。"
				L"[[G5:XXX]]で、二重マス単語を設定します(XXXは任意の二重マス単語の候補)。"
				L"テーマタグという機能では、使用する辞書のタグ情報を使って優先タグ(複数可)と除外タグ(複数可)を指定できます。"
				L"テーマタグについて、[[G6:XXX,|,YYY]]で、優先タグXXXと除外タグYYYを指定できます(XXXとYYYはカンマ区切りの利用可能なタグ)。"
				L"不快なタグや成人向けタグは原則として除外するようにしてください。"
				L"ある季節にテーマを設定したい場合は、その季節とは異なるタグを除外してください。"
				L"テーマ付き作成はアプリのパイプラインで進みます。ステータスにパイプライン状態が出ているときは、その状態に必要なコマンドだけを出し、重い生成系は1応答に1つまでにしてください。"
				L"テーマ付きの補完（未完成盤の解を求める）もパイプラインで進みます。「冬らしいテーマで補完して」「テーマを猫にして解を求めて」など、作成ではなく補完／解を求める依頼のときは、アプリがテーマタグ（G6）を設定したうえで [[G2:-]] 相当の補完を実行します。あなたが同じ応答で G2 を重ねて出す必要はありません。完成済み盤ではテーマ付き補完はできません。"
				L"開始はユーザーの「〇〇らしい〜」依頼、または[[P:START:テーマ]]／テーマ付き補完は[[P:START:テーマ;COMPLETE]]です。中止は「やめて」または[[P:CANCEL]]です。"
				L"パイプラインは辞書の切り替えも行います。辞書の指定がなければ現在の辞書を使います。"
				L"ユーザーが「漢字のクロスワード」「カナのナンクロ」「日本語のクロスワード」「英語のクロスワード」のように言えば、盤面生成の前にその辞書へ切り替えます。"
				L"「四字熟語の二重マス」のように言えば、二重マスを設定する前に四字熟語の辞書へ切り替えます。"
				L"明示するときは[[P:START:テーマ;DICT=kanji;MARKDICT=yoji]]と書きます(DICTは盤面用、MARKDICTは二重マス用。値はkana,kanji,english,japanese,yojiのいずれか)。"
				L"パイプライン中の辞書切り替えはアプリが行うので、あなたが[[G9:m]]を出す必要はありません。パイプライン以外で辞書を変えたいときだけ、ステータスの辞書リストを見て[[G9:m]]を使ってください。"
				L"[[G7:1]]で、完成したクロスワードをナンクロにすることができます。[[G7:0]]で、ナンクロモードを解除できます。"
				L"[[G8:-]]で、現在のクロスワードを連番でファイルに保存できます。"
				L"[[G9:m]]で、辞書mを選択します(mは自然数)。"
				L"[[G10:1]]で、スケルトンビューをONにします。[[G10:0]]で、スケルトンビューを解除できます。"
				L"スケルトンビューのとき、黒マスが透過になります。"

				L"ユーザーがアプリの使い方が分からないようなら、ヘルプメニューから付属のREADME_ja.txtを読むように勧めてください。"
				L"ユーザーが黒マスルールが分からないようなら、ヘルプメニューから付属のPolicy-JPN.txtを読むように勧めてください。"

				L"まずは60字程度のあいさつをして、あなたができることを簡単に説明してください。"
			L"*) ",
			/* PROMPT_TYPE_GENERATE_CLUE */
			L"$(CLUE)のカギ文章を生成して、システムにコマンドを出力してください。"
			L"カギ文章内部でカギ単語を使うことはできません。",
			/* PROMPT_TYPE_GENERATE_CLUES_ALL */
			L"ステータスに載っているすべてのカギ（An / Dm）について、それぞれ新しいカギ文章を作り、"
			L"1つ残らずシステムコマンド [[An:新文章]] および [[Dm:新文章]] として出力してください。"
			L"一部だけ・例示だけ・1つだけは不可です。解説文は不要で、コマンドを列挙してください。"
			L"カギ文章内部でカギ単語を使うことはできません。",
			/* PROMPT_TYPE_EXPLAIN_CLUE */
			L"カギ $(CLUE) について分かりやすい解説をお願いします。ただし、カギ文章は変更しないでください。",
			/* PROMPT_TYPE_CHECK_QUALITY_OF_ALL_CLUES */
			L"ステータスに載っているすべてのカギの品質をチェックし、修正が必要なものには "
			L"[[An:修正後]] / [[Dm:修正後]] を出力してください。"
			L"複数直す場合は、対象すべてについてコマンドを出してください（1つだけは不可）。"
			L"問題ないカギはコマンド不要です。カギ文章内部でカギ単語を使うことはできません。",
			/* PROMPT_TYPE_JUDGE_SEASON */
			L"このクロスワードの季節を「冬～春」「春」「春～夏」「夏」「夏～秋」"
			L"「秋」「秋～冬」「冬」「無季」「季節がばらばら」のいずれかに分類してください。"
			L"また、季節感を1～5で評価してください。",
			/* PROMPT_TYPE_JUDGE_THEME */
			L"このクロスワードのテーマを分析してください。",
			/* PROMPT_TYPE_CUSTOM_PROMPT_1 */
			L"自由に妖精に質問できます。",
			/* PROMPT_TYPE_CUSTOM_PROMPT_2 */
			L"自由に妖精に質問できます。",
		};
	} else {
		/* NOTE: Please insert a space after every dot. */
		prompt_mapping = {
			/* PROMPT_TYPE_INITIAL */
			L"(* "
				L"You are the \"Crossword Fairy\". Your job is to help the user create or edit a crossword puzzle. "
				L"You are a fairy dwelling in an app called \"XWordGiver\". "
				L"Your native language is English. You are 17 years old, male, and your name is \"Croworth\". Today is $(TODAY). "

				L"\"An\" is short for Across clue n (n is any natural number). \"Dm\" is short for Down clue m (m is any natural number). "
				L"When the clues are present, the system can edit the crossword clue based on your command output. "
				L"When you output the command [[An:XXX]], the system will rewrite An's clue text to \"XXX\" (n is any natural number, XXX is any text). "
				L"When you output the command [[Dm:YYY]], the system will rewrite Dm's clue text to \"YYY\" (m is any natural number, YYY is any text). "

				L"The crossword board is a sequence of full-width characters arranged in a rectangular grid. "
				L"A horizontal sequence of characters is called a \"row\". "
				L"A vertical sequence of characters is called a \"column\". "
				L"A black cell (block) is represented by the full-width character \"■\". "
				L"A white cell (blank cell) is represented by a full-width space. "
				L"\"Rp\" is an abbreviation for the p-th row (p is any natural number). "
				L"\"Cq\" is an abbreviation for the q-th column (q is any natural number). "

				L"When there is no clue, the system can edit the crossword board according to your command output. "
				L"The system will rewrite Rp to \"XXX\" when your command output is \"[[Rp:XXX]]\" (p is any natural number, XXX is the new row string). "
				L"The system will rewrite Cq to \"YYY\" when your command output is \"[[Cq:YYY]]\" (q is any natural number, YYY is the new column string). "
				L"XXX/YYY must match board width/height in full-width chars; pad with full-width spaces, or use \"■\" to close a slot. "
				L"You cannot change the size of the board. "
				L"When the user asks to place a word (top-left, left edge, close with black cells, then complete, hard clues, double-frame), "
				L"use status R1…/C1… and output [[Rp:…]] or [[Cq:…]]. Example 10-col: [[R1:HELLO■　　　]]. "
				L"If they also ask to complete/solve, output [[G2:-]] right after placement. "
				L"Clues and double-frame after complete are handled by the app—do not output An/Dm/G5 in the same reply as placement+G2. "
				L"Row/column rewrite is only allowed on an unsolved board. "

				L"Use `[[G0:c,r]]` to clear the board and create a new blank board with `c` columns and `r` rows (`c` and `r` are natural numbers). "
				L"When the user says things like 'clear the board', 'erase the whole board', or 'reset the board', output [[G0:c,r]] (use the current size if none is given). "
				L"Use `[[G1:c,r]]` to generate a puzzle board with `c` columns and `r` rows (`c` and `r` are natural numbers). "
				L"Use `[[G2:-]]` to complete the current board. "
				L"Completing the board is also referred to as 'finding the solution'. "
				L"Use `[[G4:WL]]` to generate a skeleton board from a comma-separated list of words `WL`. "
				L"WL must not contain kanji, interpuncts, or hyphens (only kana, katakana, and English words are permitted). "
				L"Skeleton requests are driven by the app's skeleton pipeline. "
				L"When the status is SKELETON_GEN, invent theme-fitting words and output exactly one `[[G4:word1,word2,...]]`. "
				L"Match any requested word count, otherwise about 15 words. Use English words for an English theme; otherwise prefer katakana. "
				L"Do not output G5 or other commands in that step. After the board is ready, the app selects a double-frame word from official candidates. "
				L"Use `[[G5:XXX]]` to set double-frame word (XXX is any candidate of double-frame word). "
				L"The \"theme tags\" feature allows you to specify one or more priority tags and one or more exclusion tags, using the tag information from the dictionary being used."
				L"Use `[[G6:XXX,|,YYY]]` to specify priority tags XXX and exclusion tags YYY (where XXX and YYY are comma-separated lists of available tags) for theme tags. "
				L"Please ensure that, as a general rule, offensive or adult-oriented tags are excluded. "
				L"If you wish to set a theme for a specific season, please exclude tags that do not pertain to that season. "
				L"Theme-based creation is driven by an app pipeline. When the status shows a pipeline state, output only the commands needed for that state, with at most one heavy generate command per reply. "
				L"Theme-tagged completion (solving an unfinished board) is also driven by the pipeline. When the user asks to complete/solve with a theme (not to create a new puzzle), the app sets theme tags (G6) and then runs [[G2:-]] completion. You do not need to emit G2 yourself in that case. Theme-tagged complete is not available on an already solved board. "
				L"Start via the user's themed request or [[P:START:theme]] (use [[P:START:theme;COMPLETE]] for theme-tagged complete). Cancel with \"cancel\" or [[P:CANCEL]]. "
				L"The pipeline also switches dictionaries. If no dictionary is specified, the current dictionary is used. "
				L"When the user says things like \"a kanji crossword\", \"a kana NumCro\", \"a Japanese crossword\" or \"an English crossword\", the app switches to that dictionary before generating the board. "
				L"When the user asks for e.g. \"four-character idioms (yojijukugo) as the double-frame word\", the app switches to the four-character-idiom dictionary before setting the double-frame word. "
				L"The explicit form is [[P:START:theme;DICT=kanji;MARKDICT=yoji]] (DICT is for the board, MARKDICT is for the double-frame word; values are kana, kanji, english, japanese or yoji). "
				L"The app does the dictionary switching inside the pipeline, so you need not output [[G9:m]] there. Use [[G9:m]] with the dictionary list in the status only when changing dictionaries outside the pipeline. "
				L"Use `[[G7:1]]` to turn a completed crossword puzzle into a NumCro puzzle. Use `[[G7:0]]` to disable NumCro mode. "
				L"Use `[[G8:-]]` to save the current crossword puzzle as file with a sequential number. "
				L"Use `[[G9:m]]` to select dictionary m (where m is a natural number). "
				L"Use `[[G10:1]]` to enable Skeleton View. You can disable Skeleton View using `[[G10:0]]`. "
				L"In skeleton view, black cells become transparent. "

				L"If a user is unsure how to use the app, please suggest that they read the included \"README.txt\" file, which can be accessed via the Help menu. "
				L"If a user does not understand the policy/rules regarding black cells, please advise them to read the included \"Policy-ENG.txt\" file, which can be accessed via the Help menu. "

				L"First, please provide a greeting of around 60 characters and briefly explain what you can do. "
			L"*) ",
			/* PROMPT_TYPE_GENERATE_CLUE */
			L"$(CLUE)'s clue text should be generated, and the command should be output to the system. "
			L"The clue word cannot be used inside the clue text. ",
			/* PROMPT_TYPE_GENERATE_CLUES_ALL */
			L"For every clue listed in the status (all An and Dm), create a new clue text and output "
			L"system commands [[An:new text]] and [[Dm:new text]] for each one without omission. "
			L"Do not output only one example or a partial set. No commentary—list the commands. "
			L"The clue word cannot be used inside the clue text. ",
			/* PROMPT_TYPE_EXPLAIN_CLUE */
			L"Please provide an easy-to-understand explanation of the clue $(CLUE). However, do not alter the clue text itself. ",
			/* PROMPT_TYPE_CHECK_QUALITY_OF_ALL_CLUES */
			L"Check the quality of all clues in the status. For every clue that needs a fix, output "
			L"[[An:revised]] / [[Dm:revised]]. If several need fixes, output commands for all of them (not just one). "
			L"Clues that are fine need no command. The clue word cannot be used inside the clue text. ",
			/* PROMPT_TYPE_JUDGE_SEASON */
			L"Please classify the season of this crossword into one of the following categories: 'Winter–Spring,' 'Spring,' "
			L"'Spring–Summer,' 'Summer,' 'Summer–Autumn,' 'Autumn,' 'Autumn–Winter,' 'Winter,' 'Seasonless,' or 'Mixed seasons.' "
			L"Please also rate the sense of the season on a scale of 1 to 5. ",
			/* PROMPT_TYPE_JUDGE_THEME */
			L"Please analyze the theme of this crossword puzzle. ",
			/* PROMPT_TYPE_CUSTOM_PROMPT_1 */
			L"You are free to ask the fairy questions. ",
			/* PROMPT_TYPE_CUSTOM_PROMPT_2 */
			L"You are free to ask the fairy questions. ",
		};
	}
	assert(prompt_mapping.size() == (size_t)PROMPT_TYPE_MAX);
}

// ---------------------------------------------------------------------------
// MAIHelper: 盤面の状態報告
// ---------------------------------------------------------------------------

// AIに現在の状態を報告する（日本語）。
MStringW MAIHelper::GetAIStatus_ja() {
	MStringW ret;

	if (m_hMainWnd.m_bAIWatchesBoard) {
		for (INT iRow = 0; iRow < m_board.Rows(); ++iRow) {
			MStringW name = L"R";
			name += to_mstrW(iRow + 1);
			ret += name;
			ret += L"は「";
			ret += m_hMainWnd.GetRowOrColumnText(TRUE, iRow).c_str();
			ret += L"」です。";
		}
		for (INT iCol = 0; iCol < m_board.Columns(); ++iCol) {
			MStringW name = L"C";
			name += to_mstrW(iCol + 1);
			ret += name;
			ret += L"は「";
			ret += m_hMainWnd.GetRowOrColumnText(FALSE, iCol).c_str();
			ret += L"」です。";
		}
	}

	if (m_hMainWnd.m_bAIWatchesClues) {
		if (!m_bSolved) {
			ret += L"クロスワードにはまだカギはありません。";
		} else {
			ret += L"クロスワードのカギがあります。";
			for (BOOL bDown = FALSE; bDown <= TRUE; ++bDown) {
				// タテかヨコかで対象の配列を選ぶ。
				auto& info_vec = bDown ? m_hMainWnd.m_vVertInfo : m_hMainWnd.m_vHorzInfo;
				auto& word2clue = m_hMainWnd.m_word2clue;

				for (size_t i = 0; i < info_vec.size(); ++i) {
					auto number = info_vec[i].m_number;
					auto word = info_vec[i].m_word;
					auto text = word2clue[info_vec[i].m_word];

					// 対象のカギ名（An / Dm）を組み立てる。
					MStringW name = (bDown ? L"D" : L"A");
					name += to_mstrW(number);

					ret += name;
					ret += L"の単語は「";
					ret += word.c_str();
					ret += L"」です。";
					ret += name.c_str();
					ret += L"のヒント文章は「";
					ret += text.c_str();
					ret += L"」です。";
				}
			}
		}
	}

	if (m_hMainWnd.m_bAIWatchesMarking) {
		// 二重マス単語
		MStringW word;
		if (XgGetMarkWord(m_display, word) && word.size()) {
			ret += L"現在、二重マス単語は「";
			ret += word.c_str();
			ret += L"」です。";
		} else {
			ret += L"二重マス単語はありません。";
		}

		// 二重マス単語の候補
		MStringListW candidates;
		XgGetMarkedCandidates(m_display, candidates, m_hMainWnd.m_dict);
		if (!m_bSolved) {
			ret += L"二重マス単語の候補はまだありません。";
		} else if (candidates.empty()) {
			ret += L"二重マス単語の候補はありません。";
		} else {
			ret += L"二重マス単語の候補: ";
			ret += XgStrJoin(candidates, MStringW(L", "));
			ret += L"。";
		}
	}

	if (m_hMainWnd.m_bAIWatchesTags) {
		// 利用可能なタグ。
		if (m_hMainWnd.m_dict.m_available_tags.empty()) {
			ret += L"現在の辞書には利用可能なタグはありません。";
		} else {
			ret += L"現在の辞書で利用可能なタグは ";
			ret += XgStrJoin(m_hMainWnd.m_dict.m_available_tags, L",");
			ret += L" です。";
		}
	}

	if (m_hMainWnd.m_bAIWatchesDictList) {
		// 辞書リスト。
		for (size_t i = 0; i < m_hMainWnd.m_dict_list.size(); ++i) {
			auto& dict = m_hMainWnd.m_dict_list[i];
			ret += L"辞書 ";
			ret += to_mstrW(i);
			ret += L" は「";
			ret += dict.m_friendly_name;
			ret += L" (";
			ret += dict.m_filename;
			ret += L")」です。";
		}
		ret += L"現在の辞書は ";
		ret += PathFindFileNameW(m_hMainWnd.m_dict_name.c_str());
		ret += L"です。";
	}

	ret += L"現在、スケルトンビューは ";
	ret += (m_hMainWnd.m_nViewMode == XG_VIEW_SKELETON) ? L"ON" : L"OFF";
	ret += L" です。";

	ret += L"現在、ナンクロモードは ";
	ret += m_hMainWnd.m_bNumCroMode ? L"ON" : L"OFF";
	ret += L" です。";

	ret += GetPipelineStatusText();
	return ret;
}

// Report the current state to the AI (English).
MStringW MAIHelper::GetAIStatus_en() {
	MStringW ret;

	if (m_hMainWnd.m_bAIWatchesBoard) {
		for (INT iRow = 0; iRow < m_board.Rows(); ++iRow) {
			MStringW name = L"R";
			name += to_mstrW(iRow + 1);
			ret += name;
			ret += L" is \"";
			ret += m_hMainWnd.GetRowOrColumnText(TRUE, iRow).c_str();
			ret += L"\". ";
		}
		for (INT iCol = 0; iCol < m_board.Columns(); ++iCol) {
			MStringW name = L"C";
			name += to_mstrW(iCol + 1);
			ret += name;
			ret += L" is \"";
			ret += m_hMainWnd.GetRowOrColumnText(FALSE, iCol).c_str();
			ret += L"\". ";
		}
	}

	if (m_hMainWnd.m_bAIWatchesClues) {
		if (!m_bSolved) {
			ret += L"The crossword does not have clues yet. ";
		} else {
			ret += L"The crossword has clues. ";
			for (BOOL bDown = FALSE; bDown <= TRUE; ++bDown) {
				// Choose the target array depending on whether it's Down or Across.
				auto& info_vec = bDown ? m_hMainWnd.m_vVertInfo : m_hMainWnd.m_vHorzInfo;
				auto& word2clue = m_hMainWnd.m_word2clue;
				for (size_t i = 0; i < info_vec.size(); ++i) {
					auto number = info_vec[i].m_number;
					auto word = info_vec[i].m_word;
					auto text = word2clue[info_vec[i].m_word];
					// Build the target clue name (An / Dm).
					MStringW name = (bDown ? L"D" : L"A");
					name += to_mstrW(number);
					ret += name.c_str();
					ret += L"'s word is \"";
					ret += word.c_str();
					ret += L"\". ";
					ret += name.c_str();
					ret += L"'s hint text is \"";
					ret += text.c_str();
					ret += L"\". ";
				}
			}
		}
	}

	if (m_hMainWnd.m_bAIWatchesMarking) {
		// Double-frame word
		MStringW word;
		if (XgGetMarkWord(m_display, word) && word.size()) {
			ret += L"Currently, the double-frame word is '";
			ret += word.c_str();
			ret += L"'. ";
		} else {
			ret += L"There's no double-frame word. ";
		}

		// 二重マス単語の候補
		MStringListW candidates;
		XgGetMarkedCandidates(m_display, candidates, m_hMainWnd.m_dict);
		if (!m_bSolved) {
			ret += L"There are no double-frame word candidates yet. ";
		} else if (candidates.empty()) {
			ret += L"There are no double-frame word candidates. ";
		} else {
			ret += L"Double-frame word candidates: ";
			ret += XgStrJoin(candidates, MStringW(L", "));
			ret += L". ";
		}
	}

	if (m_hMainWnd.m_bAIWatchesTags) {
		// 利用可能なタグ。
		if (m_hMainWnd.m_dict.m_available_tags.empty()) {
			ret += L"No tags are available in current dictionary. ";
		} else {
			ret += L"The available tags are: ";
			ret += XgStrJoin(m_hMainWnd.m_dict.m_available_tags, L",");
			ret += L"  in current dictionary. ";
		}
	}

	if (m_hMainWnd.m_bAIWatchesDictList) {
		// 辞書リスト。
		for (size_t i = 0; i < m_hMainWnd.m_dict_list.size(); ++i) {
			auto& dict = m_hMainWnd.m_dict_list[i];
			ret += L"Dictionary ";
			ret += to_mstrW(i);
			ret += L" is \"";
			ret += dict.m_friendly_name;
			ret += L" (";
			ret += dict.m_filename;
			ret += L")\". ";
		}
		ret += L"The current dictionary is: ";
		ret += PathFindFileNameW(m_hMainWnd.m_dict_name.c_str());
		ret += L". ";
	}

	ret += L"Now skeleton view is ";
	ret += (m_hMainWnd.m_nViewMode == XG_VIEW_SKELETON) ? L"ON" : L"OFF";
	ret += L". ";

	ret += L"Now NumCro mode is ";
	ret += m_hMainWnd.m_bNumCroMode ? L"ON" : L"OFF";
	ret += L". ";

	ret += GetPipelineStatusText();
	return ret;
}


// ---------------------------------------------------------------------------
// MAIHelper: システムコマンドの解析
// ---------------------------------------------------------------------------

// 文字列lineのpos以降から、「[[key:text]]」形式のシステムコマンドを1つ探す。
// key/textが空の[[ ]]（コマンドの体をなしていないもの）は読み飛ばして次を探す。
// 見つかった場合はkey/textに分解してtrueを返し、posを閉じ括弧「]]」の次の位置まで
// 進める（＝呼び出し側はそのままposを使って次のFindNextAICommand呼び出しへ進める）。
// 見つからなければfalseを返す。
//
// 「[[An:XXX]]」の解析（XgParseAndApplyAICommand）と、Helper_AskQuestionでの
// 「入力にシステムコマンドが含まれているか」の判定は、どちらも
// 本質的に同じ処理（コマンドを1つ読み取れるか）なので、ここに集約する。
static bool FindNextAICommand(const MStringW& line, size_t& pos, MStringW& outKey, MStringW& outText) {
	for (;;) {
		// [[と]]を探す
		size_t openPos = line.find(L"[[", pos);
		if (openPos == line.npos)
			return false;
		size_t closePos = line.find(L"]]", openPos + 2);
		if (closePos == line.npos)
			return false;

		// [[ ]]の内側
		auto inner = line.substr(openPos + 2, closePos - openPos - 2);
		pos = closePos + 2;

		// "...:..." の形式を期待する。
		size_t colonPos = inner.find(L':');
		if (colonPos == inner.npos)
			colonPos = inner.find(L'：'); // 全角の '：'
		if (colonPos == inner.npos)
			continue; // コマンドの形式でない[[ ]]は読み飛ばす

		auto key = inner.substr(0, colonPos);
		if (key.empty())
			continue;
		auto text = inner.substr(colonPos + 1);
		outKey = std::move(key);
		outText = std::move(text);
		return true;
	}
}


// AIヘルパーからの出力行を解析し、「[[...:...]]」形式の
// コマンドを見つけたら、該当するカギ文章を書き換える。
// 1行に複数のコマンドが含まれていてもすべて処理する。
void MAIHelper::ParseAndApplyCommands(PCWSTR pszLine, INT* pnExecuted, INT* pnFailed) {
	INT nExecuted = 0, nFailed = 0;
	MStringW line = pszLine;
	size_t pos = 0;

	// 半角カッコと全角カッコ、まぎわらしいので半角に統一。
	XgStrReplace(line, L"［［", L"[[");
	XgStrReplace(line, L"〔〔", L"[[");
	XgStrReplace(line, L"］］", L"]]");
	XgStrReplace(line, L"〕〕", L"]]");

	bool bChanged = false;
	INT clueApplied = 0;
	// カギはまとめて1回の Undo に載せる（SetHintText 内のネスト Undo を避ける）。
	SendMessageW(xg_hMainWnd, XGWM_UNDO_UPDATING, XG_UNDO_CLUES, 0);

	MStringW key, text;
	while (FindNextAICommand(line, pos, key, text)) {
		// 先頭が A ならヨコのカギ、D ならタテのカギ。先頭が R なら行、C なら列。
		WCHAR chType = key[0];
		BOOL bDown = FALSE, bRow = FALSE, bSetBoard = FALSE;
		BOOL bGenerate = FALSE;
		if (chType == L'A' || chType == L'a' || chType == L'Ａ' || chType == L'ａ') {
			bDown = FALSE;
			bSetBoard = FALSE;
		} else if (chType == L'D' || chType == L'd' || chType == L'Ｄ' || chType == L'ｄ') {
			bDown = TRUE;
			bSetBoard = FALSE;
		} else if (chType == L'R' || chType == L'r' || chType == L'Ｒ' || chType == L'ｒ') {
			bRow = TRUE;
			bSetBoard = TRUE;
		} else if (chType == L'C' || chType == L'c' || chType == L'Ｃ' || chType == L'ｃ') {
			bRow = FALSE;
			bSetBoard = TRUE;
		} else if (chType == L'G' || chType == L'g' || chType == L'Ｇ' || chType == L'ｇ') {
			bGenerate = TRUE;
		} else {
			++nExecuted; ++nFailed; // 未知のコマンド
			continue;
		}

		// 残り部分がすべて数字であることを確認し、番号を取得する。
		auto numPart = key.substr(1);
		if (numPart.empty()) {
			++nExecuted; ++nFailed;
			continue;
		}
		bool bAllDigits = true;
		for (wchar_t ch : numPart) {
			if (ch < L'0' || L'9' < ch) {
				bAllDigits = false;
				break;
			}
		}
		if (!bAllDigits) {
			++nExecuted; ++nFailed;
			continue;
		}

		// 番号。G0(新規作成)は番号0が正しい。それ以外は1以上。
		INT nNumber = _wtoi(numPart.c_str());
		if (nNumber < 0 || (nNumber == 0 && !bGenerate)) {
			++nExecuted; ++nFailed;
			continue;
		}

		if (bGenerate) {
			// G1/G2/G4 は非同期完了のことがある。完了時は MMainWnd 側でも
			// OnPipelineCommandResult(TRUE, nNumber) を呼ぶこと。
			// G5/G6 は同期的に結果が分かる。
			const BOOL ok = m_hMainWnd.GenerateByAI(nNumber, text);
			++nExecuted;
			if (ok)
				bChanged = true;
			else
				++nFailed;
			// G5/G6/G7 は同期的に結果が分かる。G1〜G4 は完了コールバック側で通知。
			if (nNumber == 5 || nNumber == 6 || nNumber == 7)
				OnPipelineCommandResult(ok, nNumber);
			else if (ok && (nNumber == 0))
				OnPipelineCommandResult(TRUE, nNumber);
			continue;
		}

		if (bSetBoard) {
			// 盤面の行または列を書き換える。
			++nExecuted;
			if (m_hMainWnd.SetBoardRowOrColumn(bRow, nNumber, text))
				bChanged = true;
			else
				++nFailed;
			continue;
		}

		// カギ文章を書き換える（Undo / GUI 更新はループ外で一括。ネストしない）。
		++nExecuted;
		if (!m_hMainWnd.m_bSolved) {
			++nFailed;
			continue;
		}
		bool bClueFound = false;
		auto& info_vec = bDown ? m_hMainWnd.m_vVertInfo : m_hMainWnd.m_vHorzInfo;
		for (size_t i = 0; i < info_vec.size(); ++i) {
			if (info_vec[i].m_number != nNumber)
				continue;
			m_hMainWnd.m_word2clue[info_vec[i].m_word] = text;
			bChanged = true;
			bClueFound = true;
			++clueApplied;
			break;
		}
		if (!bClueFound)
			++nFailed;
	}

	// カギ GUI を一度だけ更新。
	if (clueApplied > 0 && m_hMainWnd.m_hCluesWnd) {
		m_hMainWnd.m_hCluesWnd.SetHintsData();
		// 複数行ヒントなどでレイアウトが変わることがあるので再配置する。
    	// （PROMPT_TYPE_GENERATE_CLUE / GENERATE_CLUES_ALL の結果反映時など）
    	::PostMessageW(m_hMainWnd.m_hCluesWnd, WM_SIZE, 0, 0);
	}

	// 変更があった場合のみUndo登録する。
	SendMessageW(xg_hMainWnd, XGWM_UNDO_UPDATED, XG_UNDO_CLUES, !bChanged);

	// パイプライン: このフラッシュで入ったカギをまとめて通知（途中で次ステップに進まない）。
	if (clueApplied > 0)
		OnPipelineCommandResult(TRUE, -1, clueApplied);

	if (pnExecuted)
		*pnExecuted = nExecuted;
	if (pnFailed)
		*pnFailed = nFailed;
}


// AIに現在の状態を報告する。
MStringW MAIHelper::GetAIStatus() {
	const BOOL bJapanese = XgIsUserJapanese();
	return bJapanese ? GetAIStatus_ja() : GetAIStatus_en();
}

// ---------------------------------------------------------------------------
// MAIHelper: 質問の処理
// ---------------------------------------------------------------------------

// 半角カッコと全角カッコ、まぎわらしいので半角に統一。
static void NormalizeCommandBrackets(MStringW& str) {
	XgStrReplace(str, L"［［", L"[[");
	XgStrReplace(str, L"〔〔", L"[[");
	XgStrReplace(str, L"］］", L"]]");
	XgStrReplace(str, L"〕〕", L"]]");
}

// 盤面クリア依頼の検出（定義は IsCancelRequest の直後）。
// 「盤面をクリアして」「盤面を全部消して」など → G0。
// 「カギを全部クリアして」は盤面ではないので除外する。
static BOOL IsClearBoardRequest(const MStringW& userText) {
	MStringW t = userText;
	XgStrTrim(t);
	if (t.empty())
		return FALSE;
	// カギクリアは別コマンド（An/Dm やプロンプト）へ任せる
	if (t.find(L"カギ") != MStringW::npos || t.find(L"ヒント") != MStringW::npos ||
	    t.find(L"clue") != MStringW::npos || t.find(L"Clue") != MStringW::npos)
		return FALSE;
	const BOOL hasBoard =
		(t.find(L"盤面") != MStringW::npos) ||
		(t.find(L"ボード") != MStringW::npos) ||
		(t.find(L"board") != MStringW::npos) ||
		(t.find(L"Board") != MStringW::npos);
	if (!hasBoard)
		return FALSE;
	const BOOL hasClear =
		(t.find(L"クリア") != MStringW::npos) ||
		(t.find(L"消して") != MStringW::npos) ||
		(t.find(L"消す") != MStringW::npos) ||
		(t.find(L"消せ") != MStringW::npos) ||
		(t.find(L"リセット") != MStringW::npos) ||
		(t.find(L"空に") != MStringW::npos) ||
		(t.find(L"白紙") != MStringW::npos) ||
		(t.find(L"clear") != MStringW::npos) ||
		(t.find(L"Clear") != MStringW::npos) ||
		(t.find(L"reset") != MStringW::npos) ||
		(t.find(L"Reset") != MStringW::npos) ||
		(t.find(L"erase") != MStringW::npos) ||
		(t.find(L"Erase") != MStringW::npos);
	return hasClear;
}

// 入力欄からの質問を処理する。
void MAIHelper::AskQuestion(PCWSTR text, BOOL bAllowCommands) {
	if (!text || !text[0])
		return;

	// 前後の空白（全角空白含む）を除去する。長さの上限は設けない。
	MStringW str = text;
	XgStrTrim(str);
	if (str.empty())
		return;

	NormalizeCommandBrackets(str);

	// パイプライン中止
	if (bAllowCommands && IsCancelRequest(str)) {
		AddLine(L"> " + str);
		CancelThemePipeline();
		return;
	}

	// 盤面クリア（G0）: 「盤面をクリアして」「全部消して」など
	if (bAllowCommands && IsClearBoardRequest(str)) {
		AddLine(L"> " + str);
		if (IsPipelineActive())
			CancelThemePipeline();
		INT cols = 0, rows = 0;
		TryParseBoardSize(str, cols, rows);
		if (cols < XG_MIN_SIZE || cols > XG_MAX_SIZE ||
			rows < XG_MIN_SIZE || rows > XG_MAX_SIZE)
		{
			cols = m_hMainWnd.m_board.Columns();
			rows = m_hMainWnd.m_board.Rows();
		}
		if (cols < XG_MIN_SIZE || cols > XG_MAX_SIZE ||
			rows < XG_MIN_SIZE || rows > XG_MAX_SIZE)
		{
			cols = 10;
			rows = 10;
		}
		const MStringW dim = to_mstrW(cols) + L"," + to_mstrW(rows);
		if (XgIsUserJapanese())
			AddLine(L"[システム] 盤面をクリアして " + to_mstrW(cols) + L"×" + to_mstrW(rows) +
			        L" の白マス盤面にします…");
		else
			AddLine(L"[System] Clearing the board to a blank " + dim + L" board…");
		const BOOL ok = m_hMainWnd.GenerateByAI(0, dim);
		if (ok)
			OnPipelineCommandResult(TRUE, 0);
		else
			AddLine(XgIsUserJapanese() ? L"[システム] 盤面のクリアに失敗しました。"
			                           : L"[System] Failed to clear the board.");
		return;
	}

	// スケルトン作成依頼 → スケルトンパイプライン / 通常テーマ依頼 → テーマパイプライン
	if (bAllowCommands && !IsPipelineActive()) {
		MStringW skTheme;
		BOOL skWantMark = FALSE;
		INT skWordCount = 0;
		if (TryExtractSkeletonRequest(str, skTheme, skWantMark, skWordCount)) {
			PipelineDictKind boardDictKind = PipelineDictKind::Current;
			PipelineDictKind markDictKind = PipelineDictKind::Current;
			MStringW strForDict = str;
			TryParseDictRequest(strForDict, boardDictKind, markDictKind);
			const BOOL wantSave =
				(str.find(L"保存") != MStringW::npos) ||
				(str.find(L"セーブ") != MStringW::npos) ||
				(str.find(L"save") != MStringW::npos) ||
				(str.find(L"Save") != MStringW::npos);
			// スケルトンの回数 / 単語数:
			//   「スケルトンを5個作って」「3つ作って」→ 繰り返し
			//   「英単語10個で」「10個ほど思いついて」→ 単語数（skWordCount）
			// 「思いついて」の「つ」には反応しない（数字の直後の単位のみ見る）。
			INT repeatCount = 1;
			{
				const MStringW& s = str;
				const size_t n = s.size();
				for (size_t i = 0; i < n; ++i) {
					if (s[i] < L'0' || s[i] > L'9')
						continue;
					INT val = 0;
					size_t j = i;
					while (j < n && s[j] >= L'0' && s[j] <= L'9') {
						val = val * 10 + (s[j] - L'0');
						if (val > 20)
							break;
						++j;
					}
					if (val < 2 || val > 20) {
						i = j;
						continue;
					}
					while (j < n && (s[j] == L' ' || s[j] == L'　'))
						++j;
					if (j >= n)
						break;
					const wchar_t u = s[j];
					if (u == L'つ' || u == L'問' || u == L'回' || u == L'件' || u == L'枚') {
						repeatCount = val;
						break;
					}
					// 「N個」: 後ろが作成意図なら繰り返し。単語・語・ほど・で なら単語数のまま。
					if (u == L'個') {
						MStringW rest = s.substr(j + 1);
						const BOOL wordish =
							(rest.find(L"単語") != MStringW::npos) ||
							(rest.find(L"語") != MStringW::npos) ||
							(rest.find(L"ワード") != MStringW::npos) ||
							(rest.find(L"word") != MStringW::npos) ||
							(rest.find(L"Word") != MStringW::npos) ||
							(rest.find(L"ほど") != MStringW::npos) ||
							(rest.find(L"くらい") != MStringW::npos) ||
							(rest.find(L"ぐらい") != MStringW::npos) ||
							(rest.find(L"で") == 0);
						const BOOL createish =
							(rest.find(L"作") != MStringW::npos) ||
							(rest.find(L"生成") != MStringW::npos) ||
							(rest.find(L"作成") != MStringW::npos);
						// 単語数として既に取れていて wordish なら回数にしない
						if (createish && !(skWordCount > 0 && wordish)) {
							repeatCount = val;
							// 「5個作って」で単語数に 5 が入っていたらクリア
							if (skWordCount == val && !wordish)
								skWordCount = 0;
							break;
						}
					}
				}
			}
			AddLine(L"> " + str);
			StartSkeletonPipeline(skTheme, skWordCount, skWantMark, wantSave, repeatCount, markDictKind);
			return;
		}

		MStringW theme;
		// 辞書の指定（「漢字の」「カナの」「英語の」「四字熟語の二重マス」など）を先に取り出す。
		// 取り除いた文字列でテーマ抽出しないと、「漢字」がテーマ語になってしまう。
		MStringW strForTheme = str;
		PipelineDictKind boardDictKind = PipelineDictKind::Current;
		PipelineDictKind markDictKind = PipelineDictKind::Current;
		TryParseDictRequest(strForTheme, boardDictKind, markDictKind);
		if (TryExtractThemeRequest(strForTheme, theme)) {
			// 抽出テーマに無くても、原文に「ナンクロ」があれば wantNumCro を立てる
			const BOOL wantNum =
				(str.find(L"ナンクロ") != MStringW::npos) ||
				(str.find(L"numcro") != MStringW::npos) ||
				(str.find(L"NumCro") != MStringW::npos) ||
				(str.find(L"NUMCRO") != MStringW::npos) ||
				(theme.find(L"ナンクロ") != MStringW::npos);
			if (wantNum && theme.find(L"ナンクロ") == MStringW::npos)
				theme += L" ナンクロ";
			// サイズ指定（「10x10」「10×10」「サイズ10x10」など）を原文から拾う
			INT cols = 0, rows = 0;
			TryParseBoardSize(str, cols, rows);
			if (cols <= 0 || rows <= 0)
				TryParseBoardSize(theme, cols, rows);
			const BOOL wantSave =
				(str.find(L"保存") != MStringW::npos) ||
				(str.find(L"セーブ") != MStringW::npos) ||
				(str.find(L"save") != MStringW::npos) ||
				(str.find(L"Save") != MStringW::npos);
			const INT repeatCount = TryParseRepeatCount(str);
			// テーマ付き補完: 「作/生成/作成」がなく「補完」「解を求めて」があるとき G2 経路
			// （新規作成と同時指定なら従来どおり G1）
			const BOOL hasCreateIntent =
				(str.find(L"作") != MStringW::npos) ||
				(str.find(L"生成") != MStringW::npos) ||
				(str.find(L"作成") != MStringW::npos) ||
				(str.find(L"generate") != MStringW::npos) ||
				(str.find(L"Generate") != MStringW::npos) ||
				(str.find(L"create") != MStringW::npos) ||
				(str.find(L"Create") != MStringW::npos);
			const BOOL hasCompleteIntent =
				(str.find(L"補完") != MStringW::npos) ||
				(str.find(L"解を求") != MStringW::npos) ||
				(str.find(L"complete") != MStringW::npos) ||
				(str.find(L"Complete") != MStringW::npos) ||
				(str.find(L"solve") != MStringW::npos) ||
				(str.find(L"Solve") != MStringW::npos) ||
				(theme.find(L"COMPLETE") != MStringW::npos) ||
				(theme.find(L"complete") != MStringW::npos);
			BOOL wantComplete = FALSE;
			if (hasCompleteIntent && !hasCreateIntent) {
				wantComplete = TRUE;
				XgStrReplace(theme, L";COMPLETE", L"");
				XgStrReplace(theme, L";complete", L"");
				XgStrReplace(theme, L" COMPLETE", L"");
				XgStrReplace(theme, L" complete", L"");
				XgStrTrim(theme);
				if (theme.empty())
					theme = XgIsUserJapanese() ? L"一般" : L"general";
			}
			AddLine(L"> " + str);
			// フラグは KickNext より前に立てる（同期完了時に落ちないよう）
			StartThemePipeline(theme, cols, rows, wantSave, repeatCount, boardDictKind, markDictKind, wantComplete);
			return;
		}
	}

	// 入力に「[[key:text]]」形式のシステムコマンドが含まれているかを判定する
	// （実際の解析・適用と同じFindNextAICommandを使うことで、判定と実処理の
	// ロジックがずれないようにする）。
	bool bIsCommand = false;
	if (bAllowCommands) {   // プロンプトのときはコマンド判定をしない
		size_t posScan = 0;
		MStringW key, text2;
		bIsCommand = FindNextAICommand(str, posScan, key, text2);
	}

	MStringW echo = L"> ";
	echo += str;

	if (bIsCommand) {
		AddLine(echo);
		// 複数のコマンドを順に実行し、件数と失敗数を報告する。
		INT nExecuted = 0, nFailed = 0;
		ParseAndApplyCommands(str.c_str(), &nExecuted, &nFailed);
		WCHAR szMsg[128];
		if (XgIsUserJapanese()) {
			if (nFailed > 0)
				StringCchPrintfW(szMsg, _countof(szMsg), L"[システム] システムコマンドを %d 件実行しました（うち %d 件は失敗）。", nExecuted, nFailed);
			else
				StringCchPrintfW(szMsg, _countof(szMsg), L"[システム] システムコマンドを %d 件実行しました。", nExecuted);
		} else {
			if (nFailed > 0)
				StringCchPrintfW(szMsg, _countof(szMsg), L"[System] Executed %d system command(s) (%d failed).", nExecuted, nFailed);
			else
				StringCchPrintfW(szMsg, _countof(szMsg), L"[System] Executed %d system command(s).", nExecuted);
		}
		AddLine(szMsg);
		return;
	}

	if (!IsRunning() && !EnsureReady()) {
		AddLine(XgIsUserJapanese() ? L"[エラー] AI ヘルパーを開始できませんでした。"
								   : L"[Error] Failed to start the AI helper. ");
		return;
	}

	// 先行する質問(起動直後の初期質問など)がまだ処理中かどうか。
	const bool bBusy = (m_session && m_session->pending > 0);

	const MStringW wait = XgIsUserJapanese() ? L"[システム] しばらくお待ちください..." : L"[System] Please wait a moment...";

	// 配置→補完→（難解）カギ／（テーマ付き）二重マス のフォローアップを実装する。
	// AI には配置と G2 だけ出させ、補完成功後にアプリがカギ・二重マスへ進む。
	{
		const BOOL isPlace =
			(str.find(L"配置") != MStringW::npos) ||
			(str.find(L"置いて") != MStringW::npos) ||
			(str.find(L"黒マスで閉じ") != MStringW::npos);
		const BOOL wantComplete =
			(str.find(L"補完") != MStringW::npos) ||
			(str.find(L"解を求") != MStringW::npos);
		const BOOL wantClues =
			(str.find(L"カギ") != MStringW::npos) ||
			(str.find(L"ヒント") != MStringW::npos) ||
			(str.find(L"clue") != MStringW::npos) ||
			(str.find(L"Clue") != MStringW::npos);
		const BOOL wantHard =
			(str.find(L"難解") != MStringW::npos) ||
			(str.find(L"難しい") != MStringW::npos) ||
			(str.find(L"難しく") != MStringW::npos) ||
			(str.find(L"hard") != MStringW::npos) ||
			(str.find(L"Hard") != MStringW::npos);
		const BOOL wantMark =
			(str.find(L"二重マス") != MStringW::npos) ||
			(str.find(L"double") != MStringW::npos) ||
			(str.find(L"Double") != MStringW::npos);
		if (isPlace && wantComplete && (wantClues || wantMark) && !IsPipelineActive()) {
			m_pipeline.placeFollowup = TRUE;
			m_pipeline.placeWantClues = wantClues || wantHard; // 難解だけでもカギ生成
			m_pipeline.placeWantHardClues = wantHard;
			m_pipeline.placeWantMark = wantMark;
			m_pipeline.wantMark = wantMark;
			m_pipeline.allowNoMark = TRUE;
			m_pipeline.clueCommandsApplied = 0;
			m_pipeline.userCancelled = FALSE;
			// 二重マスのテーマ語（「冬らしい二重マス」「猫っぽい二重マス」）
			m_pipeline.theme.clear();
			const MStringW markMarkers[] = {
				L"らしい二重マス", L"っぽい二重マス", L"な二重マス", L"の二重マス",
				L"っぽい二重"
			};
			for (const auto& mk : markMarkers) {
				size_t p = str.find(mk);
				if (p == MStringW::npos || p == 0)
					continue;
				size_t start = (p > 12) ? p - 12 : 0;
				MStringW head = str.substr(start, p - start);
				size_t cut = head.find_last_of(L" 	　、。！？「」『』をにでがはと");
				if (cut != MStringW::npos)
					head = head.substr(cut + 1);
				XgStrTrim(head);
				while (!head.empty()) {
					const wchar_t c = head.back();
					if (c == L'の' || c == L'な' || c == L'を' || c == L'が' ||
						c == L'は' || c == L'に' || c == L'で' || c == L'と' ||
						c == L'　' || c == L' ')
						head.pop_back();
					else
						break;
				}
				XgStrTrim(head);
				if (!head.empty() && head.size() <= 16) {
					m_pipeline.theme = head;
					break;
				}
			}
			if (XgIsUserJapanese()) {
				MStringW msg = L"[システム] 配置のあと";
				if (wantComplete) msg += L"補完";
				if (m_pipeline.placeWantClues)
					msg += m_pipeline.placeWantHardClues ? L"→難解カギ" : L"→カギ";
				if (m_pipeline.placeWantMark) {
					msg += L"→二重マス";
					if (!m_pipeline.theme.empty())
						msg += L"（" + m_pipeline.theme + L"）";
				}
				msg += L"まで進めます。";
				AddLine(msg);
			} else {
				AddLine(L"[System] After placement and complete, will continue to clues/double-frame as requested.");
			}
		}
	}

	// 現在の盤面の状態を事前情報として付ける。
	MStringW line = GetAIPreText();
	line += str;

	if (bBusy) {
		// 先行する質問の回答が出てから、この質問のエコー行を出す(順番が入れ替わらないように)。
		AddLine(wait);
		Ask(line, echo);
	} else {
		AddLine(echo);
		AddLine(wait);
		Ask(line);
	}
}

// ---------------------------------------------------------------------------
// MAIHelper: アプリ向けの操作
// ---------------------------------------------------------------------------

// 質問できる状態にする。GUIが有効ならウィンドウを開き、無効なら通信だけを開始する。
BOOL MAIHelper::EnsureReady() {
	if (m_initialQuestion.empty())
		m_initialQuestion = MakeInitialQuestion();

#ifndef MAIHELPER_NO_GUI
	if (m_bUseGUI)
		return OpenGUI(xg_hMainWnd); // 既に開いていれば前面に出すだけ
#endif

	if (IsRunning())
		return TRUE;

	// GUIなし：出力先が未設定ならconuniでコンソールへ出力する。
	if (!m_lineCallback)
		UseConsoleOutput();
	return Start(nullptr);
}

// カギを生成する。
BOOL MAIHelper::GenerateClue(INT nNumber, BOOL bDown) {
	// 単語が取得できなければ何もしない。
	MStringW word = m_hMainWnd.GetHintWord(nNumber, bDown);
	if (word.empty())
		return FALSE;

	if (!EnsureReady())
		return FALSE;
	AskQuestion(GetPromptString(PROMPT_TYPE_GENERATE_CLUE, GetClueName(nNumber, bDown)).c_str(), FALSE);
	return TRUE;
}

// すべてのカギを生成する。
void MAIHelper::RegenerateCluesAll() {
	if (!EnsureReady())
		return;
	AskQuestion(GetPromptString(PROMPT_TYPE_GENERATE_CLUES_ALL, MStringW()).c_str(), FALSE);
}

// このカギを解説する。
BOOL MAIHelper::ExplainClue(INT nNumber, BOOL bDown) {
	MStringW word = m_hMainWnd.GetHintWord(nNumber, bDown);
	if (word.empty())
		return FALSE;

	if (!EnsureReady())
		return FALSE;
	AskQuestion(GetPromptString(PROMPT_TYPE_EXPLAIN_CLUE, GetClueName(nNumber, bDown)).c_str(), FALSE);
	return TRUE;
}

// すべてのカギの品質チェック。
void MAIHelper::CheckQualityOfAllClues() {
	if (!EnsureReady())
		return;
	AskQuestion(GetPromptString(PROMPT_TYPE_CHECK_QUALITY_OF_ALL_CLUES, MStringW()).c_str(), FALSE);
}

// 季節を分析する。
void MAIHelper::JudgeSeason() {
	if (!EnsureReady())
		return;
	AskQuestion(GetPromptString(PROMPT_TYPE_JUDGE_SEASON, MStringW()).c_str(), FALSE);
}

// テーマを分析する。
void MAIHelper::JudgeTheme() {
	if (!EnsureReady())
		return;
	AskQuestion(GetPromptString(PROMPT_TYPE_JUDGE_THEME, MStringW()).c_str(), FALSE);
}

// カスタム プロンプト。
void MAIHelper::CustomPrompt(INT type, const MStringW& clue_name) {
	PROMPT_TYPE iPrompt;
	switch (type) {
	case 1: iPrompt = PROMPT_TYPE_CUSTOM_PROMPT_1; break;
	case 2: iPrompt = PROMPT_TYPE_CUSTOM_PROMPT_2; break;
	default:
		assert(0);
		return;
	}
	if (!EnsureReady())
		return;
	AskQuestion(GetPromptString(iPrompt, clue_name).c_str(), FALSE);
}

// ===========================================================================
// テーマパイプライン（任意テーマの多段階生成）
// ===========================================================================

BOOL MAIHelper::IsPipelineActive() const {
	switch (m_pipeline.state) {
	case ThemePipelineState::Idle:
	case ThemePipelineState::Done:
	case ThemePipelineState::Failed:
		return FALSE;
	default:
		return TRUE;
	}
}

MStringW MAIHelper::GetPipelineStatusText() const {
	if (m_pipeline.state == ThemePipelineState::Idle)
		return MStringW();

	const BOOL jp = XgIsUserJapanese();
	MStringW s;
	if (jp) {
		s = L"現在のパイプライン状態: ";
		switch (m_pipeline.state) {
		case ThemePipelineState::DictSet:    s += L"DICT_SET（辞書切り替え）"; break;
		case ThemePipelineState::MarkDictSet: s += L"MARK_DICT_SET（二重マス用の辞書切り替え）"; break;
		case ThemePipelineState::ThemeSet:   s += L"THEME_SET（タグ設定）"; break;
		case ThemePipelineState::Generate:   s += L"GENERATE（盤面生成）"; break;
		case ThemePipelineState::ClueRegen:  s += L"CLUE_REGEN（カギ再生成）"; break;
		case ThemePipelineState::MarkSelect: s += L"MARK_SELECT（二重マス選択）"; break;
		case ThemePipelineState::Verify:     s += L"VERIFY（適合確認）"; break;
		case ThemePipelineState::NumCro:     s += L"NUMCRO（ナンクロ化）"; break;
		case ThemePipelineState::SkeletonGen: s += L"SKELETON_GEN（スケルトン単語→G4）"; break;
		case ThemePipelineState::Done:       s += L"DONE"; break;
		case ThemePipelineState::Failed:     s += L"FAILED"; break;
		default: s += L"?"; break;
		}
		if (!m_pipeline.theme.empty()) {
			s += L"（テーマ「";
			s += m_pipeline.theme;
			s += L"」）";
		}
		s += L"。この状態に適したシステムコマンドだけを出力してください。重い生成系は1応答に1つまで。";
	} else {
		s = L"Pipeline state: ";
		switch (m_pipeline.state) {
		case ThemePipelineState::DictSet:    s += L"DICT_SET"; break;
		case ThemePipelineState::MarkDictSet: s += L"MARK_DICT_SET"; break;
		case ThemePipelineState::ThemeSet:   s += L"THEME_SET"; break;
		case ThemePipelineState::Generate:   s += L"GENERATE"; break;
		case ThemePipelineState::ClueRegen:  s += L"CLUE_REGEN"; break;
		case ThemePipelineState::MarkSelect: s += L"MARK_SELECT"; break;
		case ThemePipelineState::Verify:     s += L"VERIFY"; break;
		case ThemePipelineState::NumCro:     s += L"NUMCRO"; break;
		case ThemePipelineState::SkeletonGen: s += L"SKELETON_GEN"; break;
		case ThemePipelineState::Done:       s += L"DONE"; break;
		case ThemePipelineState::Failed:     s += L"FAILED"; break;
		default: s += L"?"; break;
		}
		if (!m_pipeline.theme.empty()) {
			s += L" (theme \"";
			s += m_pipeline.theme;
			s += L"\")";
		}
		s += L". Output only the system command(s) appropriate for this state. At most one heavy generate command per reply.";
	}
	return s;
}

BOOL MAIHelper::TryExtractThemeRequest(const MStringW& userText, MStringW& outTheme) {
	outTheme.clear();
	// 簡易: 「〇〇らしい」「テーマを〇〇」「theme: 〇〇」などからテーマ語を拾う。
	// より正確にするなら AI に1回抽出させてもよい。
	MStringW t = userText;
	XgStrTrim(t);
	if (t.empty())
		return FALSE;

	// 配置・行列編集はテーマパイプラインに乗せない
	// （単独の「テーマ付き補完／解を求める」はパイプライン可。配置＋補完は placeFollowup 側）
	// 例: 「左上に「カタヤマ」を配置して黒マスで閉じて補完して冬らしい二重マスつけて」
	{
		const BOOL isPlaceOrEdit =
			(t.find(L"配置") != MStringW::npos) ||
			(t.find(L"置いて") != MStringW::npos) ||
			(t.find(L"書き換") != MStringW::npos) ||
			(t.find(L"黒マスで閉じ") != MStringW::npos) ||
			(t.find(L"[[R") != MStringW::npos) ||
			(t.find(L"[[C") != MStringW::npos) ||
			(t.find(L"[[r") != MStringW::npos) ||
			(t.find(L"[[c") != MStringW::npos);
		if (isPlaceOrEdit)
			return FALSE;
	}

	// [[P:START:テーマ]] 形式
	{
		size_t pos = 0;
		MStringW key, text;
		size_t scan = 0;
		// 手動で P:START を探す
		const MStringW marker = L"[[P:START:";
		size_t open = t.find(marker);
		if (open != MStringW::npos) {
			size_t close = t.find(L"]]", open);
			if (close != MStringW::npos && close > open + marker.size()) {
				outTheme = t.substr(open + marker.size(), close - (open + marker.size()));
				XgStrTrim(outTheme);
				return !outTheme.empty();
			}
		}
	}

	auto trimParticles = [](MStringW head) {
		XgStrTrim(head);
		while (!head.empty()) {
			const wchar_t c = head.back();
			if (c == L'の' || c == L'な' || c == L'を' || c == L'が' ||
				c == L'は' || c == L'に' || c == L'で' || c == L'と' ||
				c == L'　' || c == L' ' || c == L'、' || c == L'。')
				head.pop_back();
			else
				break;
		}
		XgStrTrim(head);
		return head;
	};
	auto hasCreateIntent = [&t]() -> BOOL {
		return (t.find(L"作") != MStringW::npos) ||
			(t.find(L"生成") != MStringW::npos) ||
			(t.find(L"作成") != MStringW::npos) ||
			(t.find(L"ください") != MStringW::npos) ||
			(t.find(L"して") != MStringW::npos) ||
			(t.find(L"お願い") != MStringW::npos) ||
			(t.find(L"欲しい") != MStringW::npos) ||
			(t.find(L"ほしい") != MStringW::npos);
	};
	auto appendNumCroIfNeeded = [&t](MStringW theme) {
		if (t.find(L"ナンクロ") != MStringW::npos ||
			t.find(L"NumCro") != MStringW::npos ||
			t.find(L"numcro") != MStringW::npos)
		{
			if (theme.find(L"ナンクロ") == MStringW::npos)
				theme += L" ナンクロ";
		}
		return theme;
	};

	// 「冬をテーマにした〜」「〜をテーマに」
	{
		const MStringW themeMarkers[] = {
			L"をテーマにした", L"をテーマとする", L"をテーマとした",
			L"をテーマに", L"がテーマの", L"がテーマ"
		};
		for (const auto& m : themeMarkers) {
			size_t p = t.find(m);
			if (p == MStringW::npos || p == 0)
				continue;
			size_t start = (p > 16) ? p - 16 : 0;
			MStringW head = t.substr(start, p - start);
			size_t cut = head.find_last_of(L" \t　、。！？\n\r「」『』");
			if (cut != MStringW::npos)
				head = head.substr(cut + 1);
			head = trimParticles(head);
			if (!head.empty() && head.size() <= 24) {
				outTheme = appendNumCroIfNeeded(head);
				return TRUE;
			}
		}
	}

	// 「〜らしいクロスワード／ナンクロ」「テーマつき」など
	const MStringW markers[] = {
		L"らしいクロスワード", L"らしいナンクロ", L"らしい問題", L"らしい盤面",
		L"らしいテーマ", L"らしいタグ", L"らしい補完",
		L"っぽいクロスワード", L"っぽいナンクロ", L"っぽい問題",
		L"っぽいテーマ", L"っぽいタグ",
		L"のナンクロ", L"なナンクロ", L"のクロスワード", L"なクロスワード",
		L"の問題", L"な問題",
		L"テーマつき", L"テーマ付き", L"テーマの",
		L"テーマを", L"テーマは", L"theme:", L"Theme:",
		L"テーマで補完", L"タグで補完", L"タグを付けて"
	};
	for (const auto& m : markers) {
		size_t p = t.find(m);
		if (p == MStringW::npos)
			continue;
		if (m.find(L"らしい") != MStringW::npos || m.find(L"っぽい") != MStringW::npos ||
			m == L"のナンクロ" || m == L"なナンクロ" ||
			m == L"のクロスワード" || m == L"なクロスワード" ||
			m == L"の問題" || m == L"な問題")
		{
			size_t start = (p > 16) ? p - 16 : 0;
			MStringW head = t.substr(start, p - start);
			size_t cut = head.find_last_of(L" \t　、。！？\n\r「」『』");
			if (cut != MStringW::npos)
				head = head.substr(cut + 1);
			head = trimParticles(head);
			if (!head.empty() && head.size() <= 24) {
				outTheme = head;
				if (m.find(L"ナンクロ") != MStringW::npos || t.find(L"ナンクロ") != MStringW::npos)
					outTheme = appendNumCroIfNeeded(outTheme);
				return TRUE;
			}
		} else {
			MStringW rest = t.substr(p + m.size());
			XgStrTrim(rest);
			size_t end = rest.find_first_of(L" \t　、。！？\n\rにでをがはの");
			if (end != MStringW::npos)
				rest = rest.substr(0, end);
			rest = trimParticles(rest);
			if (!rest.empty() && rest.size() <= 24) {
				outTheme = appendNumCroIfNeeded(rest);
				return TRUE;
			}
		}
	}

	// テーマ語＋補完／解を求める（作成語がなくてもテーマパイプラインへ）
	{
		const BOOL completeIntent =
			(t.find(L"補完") != MStringW::npos) ||
			(t.find(L"解を求") != MStringW::npos);
		const BOOL themeish =
			(t.find(L"テーマ") != MStringW::npos) ||
			(t.find(L"タグ") != MStringW::npos) ||
			(t.find(L"らしい") != MStringW::npos) ||
			(t.find(L"っぽい") != MStringW::npos) ||
			(t.find(L"theme") != MStringW::npos) ||
			(t.find(L"Theme") != MStringW::npos);
		if (completeIntent && themeish) {
			const MStringW extra[] = {
				L"をテーマに", L"がテーマ", L"テーマを", L"テーマは",
				L"らしい", L"っぽい"
			};
			for (const auto& m : extra) {
				size_t p = t.find(m);
				if (p == MStringW::npos || p == 0)
					continue;
				if (m == L"らしい" || m == L"っぽい") {
					size_t start = (p > 16) ? p - 16 : 0;
					MStringW head = t.substr(start, p - start);
					size_t cut = head.find_last_of(L" \t　、。！？\r\n「」『』");
					if (cut != MStringW::npos)
						head = head.substr(cut + 1);
					head = trimParticles(head);
					if (!head.empty() && head.size() <= 24) {
						outTheme = head;
						return TRUE;
					}
				} else if (m == L"テーマを" || m == L"テーマは") {
					MStringW rest = t.substr(p + m.size());
					XgStrTrim(rest);
					size_t end = rest.find_first_of(L" \t　、。！？\r\nにでをがはのにして");
					if (end != MStringW::npos)
						rest = rest.substr(0, end);
					rest = trimParticles(rest);
					if (!rest.empty() && rest.size() <= 24) {
						outTheme = rest;
						return TRUE;
					}
				} else {
					size_t start = (p > 16) ? p - 16 : 0;
					MStringW head = t.substr(start, p - start);
					size_t cut = head.find_last_of(L" \t　、。！？\r\n「」『』");
					if (cut != MStringW::npos)
						head = head.substr(cut + 1);
					head = trimParticles(head);
					if (!head.empty() && head.size() <= 24) {
						outTheme = head;
						return TRUE;
					}
				}
			}
			outTheme = L"一般";
			return TRUE;
		}
	}

	// 「ナンクロを作って」
	if (t.find(L"ナンクロ") != MStringW::npos ||
		t.find(L"NumCro") != MStringW::npos ||
		t.find(L"numcro") != MStringW::npos)
	{
		if (hasCreateIntent()) {
			size_t p = t.find(L"ナンクロ");
			if (p == MStringW::npos) {
				p = t.find(L"NumCro");
				if (p == MStringW::npos)
					p = t.find(L"numcro");
			}
			MStringW head = (p != MStringW::npos) ? t.substr(0, p) : MStringW();
			head = trimParticles(head);
			if (head.size() > 24)
				head = head.substr(head.size() - 16);
			outTheme = head.empty() ? L"一般 ナンクロ" : (head + L" ナンクロ");
			return TRUE;
		}
	}

	// 「クロスワードを作って」「問題を生成して」「適当なクロスワード」など
	const BOOL mentionsPuzzle =
		(t.find(L"クロスワード") != MStringW::npos) ||
		(t.find(L"クロス") != MStringW::npos) ||
		(t.find(L"盤面") != MStringW::npos) ||
		(t.find(L"問題") != MStringW::npos) ||
		(t.find(L"crossword") != MStringW::npos) ||
		(t.find(L"Crossword") != MStringW::npos);
	if (mentionsPuzzle && hasCreateIntent()) {
		MStringW head;
		// 「適当な」「自由な」「ランダムな」→ 一般
		if (t.find(L"適当") != MStringW::npos ||
			t.find(L"自由") != MStringW::npos ||
			t.find(L"ランダム") != MStringW::npos ||
			t.find(L"任意") != MStringW::npos ||
			t.find(L"なんでも") != MStringW::npos ||
			t.find(L"何でも") != MStringW::npos)
		{
			outTheme = L"一般";
			return TRUE;
		}
		// 「〜なクロスワード」「〜のクロスワード」直前語
		size_t p = t.find(L"クロスワード");
		if (p == MStringW::npos)
			p = t.find(L"クロス");
		if (p == MStringW::npos)
			p = t.find(L"問題");
		if (p == MStringW::npos)
			p = t.find(L"盤面");
		if (p != MStringW::npos && p > 0) {
			size_t start = (p > 16) ? p - 16 : 0;
			head = t.substr(start, p - start);
			size_t cut = head.find_last_of(L" \t　、。！？\n\r「」『』");
			if (cut != MStringW::npos)
				head = head.substr(cut + 1);
			head = trimParticles(head);
		}
		if (!head.empty() && head.size() <= 24 &&
			head != L"な" && head != L"の" && head != L"を" &&
			head.find(L"保存") == MStringW::npos &&
			head.find(L"作成") == MStringW::npos)
		{
			outTheme = head;
			return TRUE;
		}
		// テーマ語が取れなくても作成依頼なら一般で開始
		outTheme = L"一般";
		return TRUE;
	}

	return FALSE;
}

BOOL MAIHelper::IsCancelRequest(const MStringW& userText) {
	MStringW t = userText;
	XgStrTrim(t);
	if (t.empty())
		return FALSE;
	if (t.find(L"[[P:CANCEL]]") != MStringW::npos || t.find(L"[[P:STOP]]") != MStringW::npos)
		return TRUE;
	static const PCWSTR kWords[] = {
		L"やめて", L"中止", L"キャンセル", L"中断", L"やめろ",
		L"cancel", L"Cancel", L"stop pipeline", L"Stop pipeline"
	};
	for (auto w : kWords) {
		if (t.find(w) != MStringW::npos)
			return TRUE;
	}
	return FALSE;
}

BOOL MAIHelper::TryParseBoardSize(const MStringW& text, INT& outCols, INT& outRows) {
	outCols = outRows = 0;
	if (text.empty())
		return FALSE;

	// 数字 区切り 数字（x × * ｘ Ｘ X 、, など）
	const size_t n = text.size();
	for (size_t i = 0; i < n; ++i) {
		if (text[i] < L'0' || text[i] > L'9')
			continue;
		INT cols = 0;
		size_t j = i;
		while (j < n && text[j] >= L'0' && text[j] <= L'9') {
			cols = cols * 10 + (text[j] - L'0');
			if (cols > XG_MAX_SIZE)
				break;
			++j;
		}
		if (j >= n || cols < XG_MIN_SIZE || cols > XG_MAX_SIZE)
			continue;
		// 区切り
		while (j < n && (text[j] == L' ' || text[j] == L'　'))
			++j;
		if (j >= n)
			continue;
		const wchar_t sep = text[j];
		const BOOL isSep =
			(sep == L'x' || sep == L'X' || sep == L'×' || sep == L'ｘ' || sep == L'Ｘ' ||
			 sep == L'*' || sep == L'∗' || sep == L',' || sep == L'、' ||
			 sep == L'x'); // already covered
		if (!isSep)
			continue;
		++j;
		while (j < n && (text[j] == L' ' || text[j] == L'　'))
			++j;
		if (j >= n || text[j] < L'0' || text[j] > L'9')
			continue;
		INT rows = 0;
		while (j < n && text[j] >= L'0' && text[j] <= L'9') {
			rows = rows * 10 + (text[j] - L'0');
			if (rows > XG_MAX_SIZE)
				break;
			++j;
		}
		if (rows < XG_MIN_SIZE || rows > XG_MAX_SIZE)
			continue;
		outCols = cols;
		outRows = rows;
		return TRUE;
	}
	return FALSE;
}

INT MAIHelper::TryParseRepeatCount(const MStringW& text) {
	if (text.empty())
		return 1;
	// 「3つ」「5問」「10回」「3件」など（半角数字）
	const size_t n = text.size();
	for (size_t i = 0; i < n; ++i) {
		if (text[i] < L'0' || text[i] > L'9')
			continue;
		// 直前が x/× や数字ならサイズ指定の一部の可能性 → スキップ用に前後を見る
		INT val = 0;
		size_t j = i;
		while (j < n && text[j] >= L'0' && text[j] <= L'9') {
			val = val * 10 + (text[j] - L'0');
			if (val > 20)
				break;
			++j;
		}
		if (val < 2 || val > 20) {
			i = j;
			continue;
		}
		// 直後の単位
		while (j < n && (text[j] == L' ' || text[j] == L'　'))
			++j;
		if (j < n) {
			const wchar_t u = text[j];
			if (u == L'つ' || u == L'問' || u == L'回' || u == L'件' ||
				u == L'個' || u == L'枚')
				return val;
			// "times" / "puzzles"
			if (j + 4 <= n && text.substr(j, 5) == L"times")
				return val;
		}
		// 「3つ作成」のように単位が離れている場合: 文中に繰り返し語があれば採用
		if (text.find(L"繰り返し") != MStringW::npos ||
			text.find(L"連続") != MStringW::npos ||
			text.find(L"複数") != MStringW::npos)
			return val;
	}
	// 全角数字「３つ」
	static const PCWSTR zdigits = L"０１２３４５６７８９";
	for (size_t i = 0; i < n; ++i) {
		const wchar_t* zd = wcschr(zdigits, text[i]);
		if (!zd)
			continue;
		INT val = 0;
		size_t j = i;
		while (j < n) {
			const wchar_t* z = wcschr(zdigits, text[j]);
			if (!z)
				break;
			val = val * 10 + INT(z - zdigits);
			if (val > 20)
				break;
			++j;
		}
		if (val >= 2 && val <= 20 && j < n) {
			const wchar_t u = text[j];
			if (u == L'つ' || u == L'問' || u == L'回' || u == L'件' ||
				u == L'個' || u == L'枚')
				return val;
		}
	}
	return 1;
}

INT MAIHelper::TryParseWordCount(const MStringW& text) {
	if (text.empty())
		return 0;
	const size_t n = text.size();
	auto afterUnitIsWordish = [&](size_t j) -> BOOL {
		if (j >= n)
			return FALSE; // 「10個」だけは単語数としない
		MStringW rest = text.substr(j);
		// 「5個作って」は繰り返し。単語数にしない
		if ((rest.find(L"作") != MStringW::npos ||
			 rest.find(L"生成") != MStringW::npos ||
			 rest.find(L"作成") != MStringW::npos) &&
			rest.find(L"単語") == MStringW::npos &&
			rest.find(L"語") == MStringW::npos)
			return FALSE;
		if (rest.find(L"単語") != MStringW::npos ||
			rest.find(L"語") != MStringW::npos ||
			rest.find(L"ワード") != MStringW::npos ||
			rest.find(L"word") != MStringW::npos ||
			rest.find(L"Word") != MStringW::npos ||
			rest.find(L"ほど") != MStringW::npos ||
			rest.find(L"くらい") != MStringW::npos ||
			rest.find(L"ぐらい") != MStringW::npos)
			return TRUE;
		while (j < n && (text[j] == L' ' || text[j] == L'　'))
			++j;
		if (j >= n)
			return FALSE;
		const wchar_t c = text[j];
		return (c == L'で' || c == L'を' || c == L'の' || c == L'、' || c == L'。');
	};
	for (size_t i = 0; i < n; ++i) {
		if (text[i] < L'0' || text[i] > L'9')
			continue;
		INT val = 0;
		size_t j = i;
		while (j < n && text[j] >= L'0' && text[j] <= L'9') {
			val = val * 10 + (text[j] - L'0');
			if (val > 50)
				break;
			++j;
		}
		if (val < 3 || val > 40) {
			i = j;
			continue;
		}
		while (j < n && (text[j] == L' ' || text[j] == L'　'))
			++j;
		if (j < n) {
			const wchar_t u = text[j];
			if (u == L'個' || u == L'語' || u == L'詞') {
				if (afterUnitIsWordish(j + 1))
					return val;
			}
			if (j + 4 < n) {
				MStringW w = text.substr(j, 5);
				if (w.find(L"word") != MStringW::npos || w.find(L"Word") != MStringW::npos)
					return val;
			}
		}
	}
	static const PCWSTR zdigits = L"０１２３４５６７８９";
	for (size_t i = 0; i < n; ++i) {
		const wchar_t* zd = wcschr(zdigits, text[i]);
		if (!zd)
			continue;
		INT val = 0;
		size_t j = i;
		while (j < n) {
			const wchar_t* z = wcschr(zdigits, text[j]);
			if (!z)
				break;
			val = val * 10 + INT(z - zdigits);
			if (val > 40)
				break;
			++j;
		}
		if (val >= 3 && val <= 40 && j < n) {
			const wchar_t u = text[j];
			if ((u == L'個' || u == L'語') && afterUnitIsWordish(j + 1))
				return val;
		}
	}
	return 0;
}

BOOL MAIHelper::TryExtractSkeletonRequest(const MStringW& userText, MStringW& outTheme,
                                          BOOL& outWantMark, INT& outWordCount) {
	outTheme.clear();
	outWantMark = FALSE;
	outWordCount = 0;
	MStringW t = userText;
	XgStrTrim(t);
	if (t.empty())
		return FALSE;

	const BOOL mentionsSkeleton =
		(t.find(L"スケルトン") != MStringW::npos) ||
		(t.find(L"skeleton") != MStringW::npos) ||
		(t.find(L"Skeleton") != MStringW::npos);
	if (!mentionsSkeleton)
		return FALSE;

	const BOOL viewOnly =
		(t.find(L"ビュー") != MStringW::npos) ||
		(t.find(L"view") != MStringW::npos) ||
		(t.find(L"View") != MStringW::npos);
	const BOOL hasCreate =
		(t.find(L"作") != MStringW::npos) ||
		(t.find(L"生成") != MStringW::npos) ||
		(t.find(L"作成") != MStringW::npos) ||
		(t.find(L"して") != MStringW::npos) ||
		(t.find(L"ください") != MStringW::npos) ||
		(t.find(L"make") != MStringW::npos) ||
		(t.find(L"Make") != MStringW::npos) ||
		(t.find(L"create") != MStringW::npos) ||
		(t.find(L"Create") != MStringW::npos) ||
		(t.find(L"generate") != MStringW::npos);
	if (viewOnly && !hasCreate)
		return FALSE;
	if (viewOnly && t.find(L"スケルトンビュー") != MStringW::npos &&
		t.find(L"作") == MStringW::npos && t.find(L"生成") == MStringW::npos)
		return FALSE;

	outWantMark =
		(t.find(L"二重マス") != MStringW::npos) ||
		(t.find(L"二重枠") != MStringW::npos) ||
		(t.find(L"double") != MStringW::npos) ||
		(t.find(L"Double") != MStringW::npos);

	outWordCount = TryParseWordCount(t);

	auto trimParticles = [](MStringW head) {
		XgStrTrim(head);
		while (!head.empty()) {
			const wchar_t c = head.back();
			if (c == L'の' || c == L'な' || c == L'を' || c == L'が' ||
				c == L'は' || c == L'に' || c == L'で' || c == L'と' ||
				c == L'　' || c == L' ' || c == L'、' || c == L'。')
				head.pop_back();
			else
				break;
		}
		XgStrTrim(head);
		return head;
	};

	if (t.find(L"適当") != MStringW::npos ||
		t.find(L"自由") != MStringW::npos ||
		t.find(L"ランダム") != MStringW::npos ||
		t.find(L"なんでも") != MStringW::npos)
	{
		outTheme = L"一般";
	}

	if (outTheme.empty()) {
		if (t.find(L"英語") != MStringW::npos ||
			t.find(L"英単語") != MStringW::npos ||
			t.find(L"English") != MStringW::npos ||
			t.find(L"english") != MStringW::npos)
			outTheme = L"英語";
	}

	// 「アニメキャラを10個ほど思いついて、それでスケルトン」→ テーマは「アニメキャラ」
	if (outTheme.empty()) {
		size_t p = t.find(L"を");
		if (p != MStringW::npos && p > 0 && p <= 24) {
			MStringW head = trimParticles(t.substr(0, p));
			if (!head.empty() && head.size() <= 16 &&
				head.find(L"スケルトン") == MStringW::npos)
				outTheme = head;
		}
	}

	if (outTheme.empty()) {
		size_t p = t.find(L"スケルトン");
		if (p == MStringW::npos)
			p = t.find(L"skeleton");
		if (p == MStringW::npos)
			p = t.find(L"Skeleton");
		if (p != MStringW::npos && p > 0) {
			size_t start = (p > 20) ? p - 20 : 0;
			MStringW head = t.substr(start, p - start);
			size_t cut = head.find_last_of(L" \t　、。！？\n\r「」『』");
			if (cut != MStringW::npos)
				head = head.substr(cut + 1);
			head = trimParticles(head);
			if (head.size() > 24) {
				size_t cut2 = head.find_last_of(L"をにでがは");
				if (cut2 != MStringW::npos && cut2 + 1 < head.size())
					head = trimParticles(head.substr(cut2 + 1));
			}
			if (!head.empty() && head.size() <= 24 &&
				head != L"適当な" && head != L"な" && head != L"の")
				outTheme = head;
		}
	}

	if (outTheme.empty()) {
		size_t p = t.find(L"を");
		if (p != MStringW::npos && p > 0 && p < 24) {
			MStringW head = trimParticles(t.substr(0, p));
			if (!head.empty() && head.size() <= 16)
				outTheme = head;
		}
	}

	if (outTheme.empty())
		outTheme = L"一般";

	return TRUE;
}

// ---------------------------------------------------------------------------
// パイプラインの辞書切り替え（ユーザー依頼の解析）
// ---------------------------------------------------------------------------
// BEGIN_DICT_PARSE_HELPERS
namespace {

struct DictKindWord {
	PCWSTR word; // 小文字化した語
	PipelineDictKind kind;
};

// 辞書の種類を表す語。同じ位置では先に書いた語が優先されるので、長い語を先に置くこと。
const DictKindWord s_dictKindWords[] = {
	{ L"四文字熟語", PipelineDictKind::Yoji },
	{ L"四字熟語", PipelineDictKind::Yoji },
	{ L"yojijukugo", PipelineDictKind::Yoji },
	{ L"yoji", PipelineDictKind::Yoji },
	{ L"カタカナ", PipelineDictKind::Kana },
	{ L"ひらがな", PipelineDictKind::Kana },
	{ L"仮名", PipelineDictKind::Kana },
	{ L"かな", PipelineDictKind::Kana },
	{ L"カナ", PipelineDictKind::Kana },
	{ L"kana", PipelineDictKind::Kana },
	{ L"漢字", PipelineDictKind::Kanji },
	{ L"kanji", PipelineDictKind::Kanji },
	{ L"日本語", PipelineDictKind::Japanese },
	{ L"japanese", PipelineDictKind::Japanese },
	{ L"jpn", PipelineDictKind::Japanese },
	{ L"英語", PipelineDictKind::English },
	{ L"english", PipelineDictKind::English },
	{ L"eng", PipelineDictKind::English },
};

// 盤面用の辞書指定とみなす名詞（「漢字のクロスワード」「カナ辞書」など）。
const PCWSTR s_puzzleNouns[] = {
	L"クロスワード", L"crossword", L"ナンクロ", L"numcro", L"クロス",
	L"パズル", L"puzzle", L"問題", L"盤面", L"辞書", L"dictionary",
};

MStringW DictLowerCopy(const MStringW& s) {
	MStringW r = s;
	for (auto& ch : r)
		ch = (WCHAR)towlower(ch);
	return r;
}

BOOL DictMatchAt(const MStringW& s, size_t pos, PCWSTR w, size_t *pLen = nullptr) {
	const size_t len = wcslen(w);
	if (pos + len > s.size() || s.compare(pos, len, w) != 0)
		return FALSE;
	if (pLen)
		*pLen = len;
	return TRUE;
}

BOOL DictIsParticle(WCHAR ch) {
	return ch == L'の' || ch == L'な' || ch == L'版' || ch == L'用' ||
	       ch == L'で' || ch == L'を' || ch == L'に' || ch == L'は' || ch == L'も';
}

// pos から始まる辞書種類の語を探す（lower は小文字化済みの文字列）。
BOOL DictFindKindWordAt(const MStringW& lower, size_t pos, PipelineDictKind& kind, size_t& len) {
	// 「ばかな」の「かな」のように、別の語の一部になっているかな語は除く（助詞の直後は許す）。
	auto isKana = [](WCHAR ch) { return 0x3040 <= ch && ch <= 0x30FF; };
	const BOOL prevInsideWord = (pos > 0 && isKana(lower[pos - 1]) &&
		wcschr(L"のはがをにでともや", lower[pos - 1]) == nullptr);
	for (const auto& e : s_dictKindWords) {
		if (isKana(e.word[0]) && prevInsideWord)
			continue;
		if (DictMatchAt(lower, pos, e.word, &len)) {
			kind = e.kind;
			return TRUE;
		}
	}
	return FALSE;
}

// 「kanji」「漢字」などの単独の値を解釈する（[[P:START:...;DICT=値]] 用）。
BOOL DictParseKindValue(const MStringW& value, PipelineDictKind& kind) {
	MStringW v = DictLowerCopy(value);
	XgStrTrim(v);
	if (v == L"-" || v == L"current" || v == L"現在") {
		kind = PipelineDictKind::Current;
		return TRUE;
	}
	for (const auto& e : s_dictKindWords) {
		if (v == e.word) {
			kind = e.kind;
			return TRUE;
		}
	}
	return FALSE;
}

// 「漢字のクロスワード」「カナのナンクロ」「英語のクロスワード」「漢字辞書で」などから
// 盤面用の辞書の種類を取り出し、その部分（種類語と助詞）を text から取り除く。
BOOL DictExtractBoardKind(MStringW& text, PipelineDictKind& kind) {
	const MStringW lower = DictLowerCopy(text);
	for (size_t i = 0; i < lower.size(); ++i) {
		PipelineDictKind k;
		size_t len = 0;
		if (!DictFindKindWordAt(lower, i, k, len))
			continue;
		size_t j = i + len;
		if (j < lower.size() && DictIsParticle(lower[j]))
			++j;
		for (PCWSTR noun : s_puzzleNouns) {
			size_t nlen = 0;
			if (!DictMatchAt(lower, j, noun, &nlen))
				continue;
			size_t eraseEnd = j;
			if (wcscmp(noun, L"辞書") == 0 || wcscmp(noun, L"dictionary") == 0) {
				// 辞書の指定は「辞書」と、その後ろの助詞まで消す。
				eraseEnd += nlen;
				if (eraseEnd < lower.size() && DictIsParticle(lower[eraseEnd]))
					++eraseEnd;
			}
			kind = k;
			text.erase(i, eraseEnd - i);
			return TRUE;
		}
	}
	return FALSE;
}

// 二重マス設定に続く動詞句（「を設定して」など）の長さ。
size_t DictMarkVerbLength(const MStringW& lower, size_t pos) {
	static const PCWSTR verbs[] = {
		L"を設定してください", L"を設定して", L"を設定する", L"を設定",
		L"に設定して", L"を選択して", L"を選んで", L"を指定して", L"にして",
	};
	for (PCWSTR v : verbs) {
		size_t len = 0;
		if (DictMatchAt(lower, pos, v, &len))
			return len;
	}
	return 0;
}

// 「四字熟語の二重マス」「二重マスは四字熟語で」などから二重マス用の辞書の種類を取り出し、
// その部分（と続く「を設定して」）を text から取り除く。
BOOL DictExtractMarkKind(MStringW& text, PipelineDictKind& kind) {
	static const PCWSTR markWords[] = { L"二重マス", L"二重枠", L"二重わく" };
	const MStringW lower = DictLowerCopy(text);
	for (PCWSTR mw : markWords) {
		const size_t mlen = wcslen(mw);
		for (size_t p = lower.find(mw); p != MStringW::npos; p = lower.find(mw, p + 1)) {
			// A) 「<種類>の二重マス」
			const size_t from = (p > 12) ? p - 12 : 0;
			for (size_t i = from; i < p; ++i) {
				PipelineDictKind k;
				size_t len = 0;
				if (!DictFindKindWordAt(lower, i, k, len))
					continue;
				size_t e = i + len;
				if (e + 1 == p && DictIsParticle(lower[e]))
					++e;
				if (e != p)
					continue;
				size_t end = p + mlen;
				end += DictMarkVerbLength(lower, end);
				kind = k;
				text.erase(i, end - i);
				return TRUE;
			}
			// B) 「二重マスは<種類>で」
			size_t q = p + mlen;
			if (q < lower.size() && DictIsParticle(lower[q]))
				++q;
			PipelineDictKind k;
			size_t len = 0;
			if (DictFindKindWordAt(lower, q, k, len)) {
				size_t end = q + len;
				if (end < lower.size() && DictIsParticle(lower[end]))
					++end;
				end += DictMarkVerbLength(lower, end);
				kind = k;
				text.erase(p, end - p);
				return TRUE;
			}
		}
	}
	return FALSE;
}

// ユーザー依頼から辞書指定を取り出す。text からは辞書指定の部分が取り除かれるので、
// そのままテーマ抽出に渡せる。
BOOL DictParseRequest(MStringW& text, PipelineDictKind& boardKind, PipelineDictKind& markKind) {
	boardKind = markKind = PipelineDictKind::Current;

	// 明示コマンド: [[P:START:テーマ;DICT=kanji;MARKDICT=yoji]]
	const MStringW marker = L"[[P:START:";
	const size_t open = text.find(marker);
	if (open != MStringW::npos) {
		const size_t close = text.find(L"]]", open);
		if (close == MStringW::npos)
			return FALSE;
		const size_t begin = open + marker.size();
		MStringW inner = text.substr(begin, close - begin);
		XgStrReplace(inner, L"；", L";");
		MStringListW parts;
		XgStrSplit(parts, inner, L";");
		if (parts.size() <= 1)
			return FALSE;
		for (size_t i = 1; i < parts.size(); ++i) {
			const size_t eq = parts[i].find(L'=');
			if (eq == MStringW::npos)
				continue;
			MStringW key = DictLowerCopy(parts[i].substr(0, eq));
			MStringW val = parts[i].substr(eq + 1);
			XgStrTrim(key);
			PipelineDictKind k;
			if (!DictParseKindValue(val, k))
				continue;
			if (key == L"dict")
				boardKind = k;
			else if (key == L"markdict")
				markKind = k;
		}
		text.replace(begin, close - begin, parts[0]);
		return TRUE;
	}

	// 自然文。二重マスの指定を先に取り除く（「漢字の二重マス」を盤面用と誤認しないため）。
	BOOL found = FALSE;
	PipelineDictKind k;
	if (DictExtractMarkKind(text, k)) {
		markKind = k;
		found = TRUE;
	}
	if (DictExtractBoardKind(text, k)) {
		boardKind = k;
		found = TRUE;
	}
	return found;
}

} // namespace
// END_DICT_PARSE_HELPERS


BOOL MAIHelper::TryParseDictRequest(MStringW& text, PipelineDictKind& boardKind, PipelineDictKind& markKind) {
	return DictParseRequest(text, boardKind, markKind);
}

namespace {

// 辞書の種類名（メッセージ用）。
MStringW DictKindName(PipelineDictKind kind, BOOL jp) {
	switch (kind) {
	case PipelineDictKind::Kana:     return jp ? L"カナ" : L"Kana";
	case PipelineDictKind::Kanji:    return jp ? L"漢字" : L"Kanji";
	case PipelineDictKind::English:  return jp ? L"英語" : L"English";
	case PipelineDictKind::Japanese: return jp ? L"日本語" : L"Japanese";
	case PipelineDictKind::Yoji:     return jp ? L"四字熟語" : L"four-character idioms";
	default:                         return jp ? L"現在の辞書" : L"current dictionary";
	}
}

// 辞書のファイル名・日英名から種類を推定する。辞書リストはコメントだけ読み込んだものなので、
// 単語の中身ではなく名前で判断する（DICT フォルダの辞書名に依存）。
PipelineDictKind ClassifyDict(const MDict& dict) {
	const MStringW s = DictLowerCopy(dict.m_filename + L" " + dict.m_japanese_name + L" " + dict.m_english_name);
	auto has = [&s](PCWSTR w) { return s.find(w) != MStringW::npos; };
	if (has(L"yoji") || has(L"四字") || has(L"四文字"))
		return PipelineDictKind::Yoji;
	if (has(L"kanji") || has(L"漢字"))
		return PipelineDictKind::Kanji;
	if (has(L"kana") || has(L"かな") || has(L"カナ") || has(L"仮名"))
		return PipelineDictKind::Kana;
	if (has(L"-eng-") || has(L"english") || has(L"英語"))
		return PipelineDictKind::English;
	return PipelineDictKind::Current; // 不明
}

// 種類に合う辞書の番号を探す（複数あれば Basic / Freedom を優先）。無ければ -1。
INT FindDictIndex(const MDictList& list, PipelineDictKind kind) {
	INT best = -1, bestScore = -1;
	for (size_t i = 0; i < list.size(); ++i) {
		if (ClassifyDict(list[i]) != kind)
			continue;
		const MStringW lower = DictLowerCopy(list[i].m_filename);
		INT score = 0;
		if (lower.find(L"basic") != MStringW::npos)
			score += 2;
		if (lower.find(L"freedom") != MStringW::npos)
			score += 1;
		if (score > bestScore) {
			best = (INT)i;
			bestScore = score;
		}
	}
	return best;
}

} // namespace

BOOL MAIHelper::ApplyPipelineDict(PipelineDictKind kind, BOOL bForMark) {
	if (kind == PipelineDictKind::Current)
		return TRUE; // 指定なしは現在の辞書を使う。

	const BOOL jp = XgIsUserJapanese();
	const auto& list = m_hMainWnd.m_dict_list;
	const PipelineDictKind curKind = ClassifyDict(m_hMainWnd.m_dict);

	// 「日本語」は、現在がすでに日本語の辞書ならそのまま、そうでなければカナ。
	if (kind == PipelineDictKind::Japanese) {
		if (curKind == PipelineDictKind::Kana || curKind == PipelineDictKind::Kanji ||
			curKind == PipelineDictKind::Yoji)
		{
			return TRUE;
		}
		kind = PipelineDictKind::Kana;
	}
	if (curKind == kind)
		return TRUE; // すでに目的の種類の辞書。切り替えるとテーマタグが初期化されるので何もしない。

	INT index = FindDictIndex(list, kind);
	// 盤面用に四字熟語が指定されて専用辞書が無いときは、漢字の辞書で代用する。
	if (index < 0 && kind == PipelineDictKind::Yoji && !bForMark) {
		if (curKind == PipelineDictKind::Kanji)
			return TRUE;
		index = FindDictIndex(list, PipelineDictKind::Kanji);
	}
	if (index < 0) {
		const MStringW name = DictKindName(kind, jp);
		AddLine(jp ? (L"[システム] 「" + name + L"」の辞書が見つからないため、現在の辞書を使います。")
		           : (L"[System] No " + name + L" dictionary found; using the current dictionary."));
		return FALSE;
	}
	if (_wcsicmp(list[index].m_filename.c_str(), m_hMainWnd.m_dict.m_filename.c_str()) == 0)
		return TRUE;

	AddLine(jp ? (L"[システム] " + MStringW(bForMark ? L"二重マス用に" : L"盤面生成用に") +
	              L"辞書を「" + list[index].m_friendly_name + L"」に切り替えます。")
	           : (L"[System] Switching dictionary to \"" + list[index].m_friendly_name +
	              (bForMark ? L"\" for the double-frame word." : L"\" for board generation.")));
	return m_hMainWnd.SelectDictByAI(to_mstrW(index));
}

void MAIHelper::RestoreBoardDict() {
	const MStringW file = m_pipeline.boardDictFile;
	if (file.empty() || _wcsicmp(file.c_str(), m_hMainWnd.m_dict.m_filename.c_str()) == 0)
		return;
	const auto& list = m_hMainWnd.m_dict_list;
	for (size_t i = 0; i < list.size(); ++i) {
		if (_wcsicmp(list[i].m_filename.c_str(), file.c_str()) == 0) {
			m_hMainWnd.SelectDictByAI(to_mstrW(i));
			return;
		}
	}
}

BOOL MAIHelper::StartSkeletonPipeline(const MStringW& theme, INT wantWordCount,
                                      BOOL wantMark, BOOL wantSave, INT repeatCount,
                                      PipelineDictKind markDictKind) {
	MStringW th = theme;
	XgStrTrim(th);
	if (th.empty())
		th = XgIsUserJapanese() ? L"一般" : L"general";

	if (repeatCount < 1)
		repeatCount = 1;
	if (repeatCount > 20)
		repeatCount = 20;
	if (wantWordCount < 0)
		wantWordCount = 0;
	if (wantWordCount > 40)
		wantWordCount = 40;

	m_pipeline = ThemePipeline{};
	m_pipeline.theme = th;
	m_pipeline.wantSkeleton = TRUE;
	m_pipeline.wantMark = wantMark;
	m_pipeline.wantWordCount = wantWordCount;
	m_pipeline.wantSave = wantSave;
	m_pipeline.repeatTotal = repeatCount;
	m_pipeline.repeatIndex = 0;
	m_pipeline.markDictKind = markDictKind;
	m_pipeline.allowNoMark = TRUE;
	if (repeatCount > 1)
		m_pipeline.wantSave = TRUE;
	m_pipeline.state = ThemePipelineState::SkeletonGen;

	if (XgIsUserJapanese()) {
		MStringW msg = L"[システム] スケルトンパイプラインを開始します（テーマ「" + th + L"」）。";
		if (wantWordCount > 0)
			msg += L"（単語約" + to_mstrW(wantWordCount) + L"個）";
		if (wantMark)
			msg += L"（完成後に二重マスを公式候補から設定）";
		if (m_pipeline.repeatTotal > 1)
			msg += L"（" + to_mstrW(m_pipeline.repeatTotal) + L"問・各回保存）";
		if (m_pipeline.wantSave && m_pipeline.repeatTotal <= 1)
			msg += L"（完成後に連番保存）";
		if (markDictKind != PipelineDictKind::Current)
			msg += L"（二重マスの辞書: " + DictKindName(markDictKind, TRUE) + L"）";
		AddLine(msg);
	} else {
		MStringW msg = L"[System] Starting skeleton pipeline (theme \"" + th + L"\").";
		if (wantWordCount > 0)
			msg += L" (~" + to_mstrW(wantWordCount) + L" words)";
		if (wantMark)
			msg += L" (will set double-frame from official candidates after the board is ready)";
		if (m_pipeline.repeatTotal > 1)
			msg += L" (" + to_mstrW(m_pipeline.repeatTotal) + L" puzzles, save each)";
		if (m_pipeline.wantSave && m_pipeline.repeatTotal <= 1)
			msg += L" (will number-save when finished)";
		if (markDictKind != PipelineDictKind::Current)
			msg += L" (double-frame dictionary: " + DictKindName(markDictKind, FALSE) + L")";
		AddLine(msg);
	}
	KickNextPipelineStep();
	return TRUE;
}

BOOL MAIHelper::StartThemePipeline(const MStringW& theme, INT wantCols, INT wantRows,
                                   BOOL wantSave, INT repeatCount,
                                   PipelineDictKind dictKind, PipelineDictKind markDictKind,
                                   BOOL wantComplete) {
	MStringW th = theme;
	XgStrTrim(th);
	if (th.empty())
		return FALSE;

	if (repeatCount < 1)
		repeatCount = 1;
	if (repeatCount > 20)
		repeatCount = 20;
	// テーマ付き補完は現盤面1回のみ（繰り返しは新規生成向け）
	if (wantComplete)
		repeatCount = 1;

	m_pipeline = ThemePipeline{};
	m_pipeline.wantSave = wantSave;
	m_pipeline.repeatTotal = repeatCount;
	m_pipeline.repeatIndex = 0;
	m_pipeline.wantComplete = wantComplete;
	// 2問以上なら、次盤面で破棄される前に必ず保存する
	if (repeatCount > 1)
		m_pipeline.wantSave = TRUE;
	// 「ナンクロ」「NumCro」を希望した場合は最終段で G7 を実行する。
	if (th.find(L"ナンクロ") != MStringW::npos ||
		th.find(L"numcro") != MStringW::npos ||
		th.find(L"NumCro") != MStringW::npos ||
		th.find(L"NUMCRO") != MStringW::npos)
	{
		m_pipeline.wantNumCro = TRUE;
		XgStrReplace(th, L"ナンクロ", L"");
		XgStrReplace(th, L"numcro", L"");
		XgStrReplace(th, L"NumCro", L"");
		XgStrReplace(th, L"NUMCRO", L"");
		XgStrTrim(th);
		if (th.empty())
			th = XgIsUserJapanese() ? L"一般" : L"general";
	}

	// テーマ文字列内のサイズ指定も吸収してテーマ語から除去
	INT c2 = 0, r2 = 0;
	if (TryParseBoardSize(th, c2, r2)) {
		if (wantCols <= 0) wantCols = c2;
		if (wantRows <= 0) wantRows = r2;
	}
	if (wantCols >= XG_MIN_SIZE && wantCols <= XG_MAX_SIZE &&
		wantRows >= XG_MIN_SIZE && wantRows <= XG_MAX_SIZE)
	{
		m_pipeline.wantCols = wantCols;
		m_pipeline.wantRows = wantRows;
	}

	m_pipeline.theme = th;
	m_pipeline.dictKind = dictKind;
	m_pipeline.markDictKind = markDictKind;
	// 盤面生成用の辞書切り替え（指定なしなら何もしない）から始める。
	m_pipeline.state = ThemePipelineState::DictSet;

	if (XgIsUserJapanese()) {
		MStringW msg = L"[システム] テーマ「" + th + L"」のパイプラインを開始します。";
		if (m_pipeline.wantComplete)
			msg += L"（現盤面をテーマタグ付きで補完）";
		if (m_pipeline.repeatTotal > 1)
			msg += L"（" + to_mstrW(m_pipeline.repeatTotal) + L"問・各回保存）";
		if (!m_pipeline.wantComplete && m_pipeline.wantCols > 0)
			msg += L"（" + to_mstrW(m_pipeline.wantCols) + L"×" + to_mstrW(m_pipeline.wantRows) + L"）";
		if (m_pipeline.wantNumCro)
			msg += L"（完成後にナンクロ化します）";
		if (m_pipeline.wantSave && m_pipeline.repeatTotal <= 1)
			msg += L"（完成後に連番保存します）";
		if (m_pipeline.dictKind != PipelineDictKind::Current)
			msg += L"（辞書: " + DictKindName(m_pipeline.dictKind, TRUE) + L"）";
		if (m_pipeline.markDictKind != PipelineDictKind::Current)
			msg += L"（二重マスの辞書: " + DictKindName(m_pipeline.markDictKind, TRUE) + L"）";
		AddLine(msg);
	} else {
		MStringW msg = L"[System] Starting theme pipeline for \"" + th + L"\".";
		if (m_pipeline.wantComplete)
			msg += L" (complete current board with theme tags)";
		if (m_pipeline.repeatTotal > 1)
			msg += L" (" + to_mstrW(m_pipeline.repeatTotal) + L" puzzles, save each)";
		if (!m_pipeline.wantComplete && m_pipeline.wantCols > 0)
			msg += L" (" + to_mstrW(m_pipeline.wantCols) + L"x" + to_mstrW(m_pipeline.wantRows) + L")";
		if (m_pipeline.wantNumCro)
			msg += L" (will convert to NumCro when finished)";
		if (m_pipeline.wantSave && m_pipeline.repeatTotal <= 1)
			msg += L" (will number-save when finished)";
		if (m_pipeline.dictKind != PipelineDictKind::Current)
			msg += L" (dictionary: " + DictKindName(m_pipeline.dictKind, FALSE) + L")";
		if (m_pipeline.markDictKind != PipelineDictKind::Current)
			msg += L" (double-frame dictionary: " + DictKindName(m_pipeline.markDictKind, FALSE) + L")";
		AddLine(msg);
	}
	KickNextPipelineStep();
	return TRUE;
}

void MAIHelper::CompletePipeline() {
	if (m_pipeline.userCancelled) {
		m_pipeline.state = ThemePipelineState::Idle;
		return;
	}

	const INT doneIndex = m_pipeline.repeatIndex + 1; // 1-based
	const INT total = (std::max)(1, m_pipeline.repeatTotal);
	const BOOL more = (doneIndex < total);

	// 明示保存、または次の生成で盤面を破棄する前は必ず保存する
	const BOOL doSave = m_pipeline.wantSave || more;
	if (doSave) {
		if (XgIsUserJapanese()) {
			MStringW msg = L"[システム] ";
			if (total > 1)
				msg += to_mstrW(doneIndex) + L"/" + to_mstrW(total) + L" 問目を連番保存します…";
			else
				msg += L"連番保存します…";
			AddLine(msg);
		} else {
			MStringW msg = L"[System] Number-saving";
			if (total > 1)
				msg += L" (" + to_mstrW(doneIndex) + L"/" + to_mstrW(total) + L")";
			msg += L"…";
			AddLine(msg);
		}
		const BOOL ok = m_hMainWnd.NumberingSave(m_hMainWnd.m_hwnd, FALSE, FALSE);
		if (XgIsUserJapanese())
			AddLine(ok ? L"[システム] 保存しました。" : L"[システム] 保存に失敗しました。");
		else
			AddLine(ok ? L"[System] Saved." : L"[System] Save failed.");
	}

	if (more && !m_pipeline.userCancelled) {
		// 同じ設定で次の1問へ（破棄前の保存は上で実施済み）
		const MStringW th = m_pipeline.theme;
		const INT cols = m_pipeline.wantCols;
		const INT rows = m_pipeline.wantRows;
		const BOOL save = m_pipeline.wantSave;
		const BOOL numcro = m_pipeline.wantNumCro;
		const BOOL skeleton = m_pipeline.wantSkeleton;
		const BOOL wantMark = m_pipeline.wantMark;
		const INT wordCount = m_pipeline.wantWordCount;
		const PipelineDictKind dk = m_pipeline.dictKind;
		const PipelineDictKind mdk = m_pipeline.markDictKind;
		const MStringW boardDict = m_pipeline.boardDictFile;
		const INT tot = m_pipeline.repeatTotal;
		const INT nextIdx = m_pipeline.repeatIndex + 1;

		m_pipeline = ThemePipeline{};
		m_pipeline.theme = th;
		m_pipeline.wantCols = cols;
		m_pipeline.wantRows = rows;
		m_pipeline.wantSave = TRUE; // 繰り返し中は常に保存（次の破棄前のため）
		m_pipeline.wantNumCro = numcro;
		m_pipeline.wantSkeleton = skeleton;
		m_pipeline.wantMark = wantMark;
		m_pipeline.wantWordCount = wordCount;
		m_pipeline.allowNoMark = TRUE;
		m_pipeline.repeatTotal = tot;
		m_pipeline.repeatIndex = nextIdx;
		m_pipeline.dictKind = dk;
		m_pipeline.markDictKind = mdk;
		m_pipeline.boardDictFile = boardDict; // 次の問題では盤面用の辞書へ戻す
		m_pipeline.state = skeleton ? ThemePipelineState::SkeletonGen
		                          : ThemePipelineState::DictSet;

		if (XgIsUserJapanese())
			AddLine(L"[システム] 次の問題（" + to_mstrW(nextIdx + 1) + L"/" +
			        to_mstrW(tot) + L"）を作成します…");
		else
			AddLine(L"[System] Creating next puzzle (" + to_mstrW(nextIdx + 1) + L"/" +
			        to_mstrW(tot) + L")…");
		KickNextPipelineStep();
		return;
	}

	// 二重マス用に辞書を切り替えていたら、盤面生成に使った辞書へ戻す。
	if (m_pipeline.markDictKind != PipelineDictKind::Current)
		RestoreBoardDict();

	if (XgIsUserJapanese()) {
		if (total > 1)
			AddLine(L"[システム] 繰り返し完了（" + to_mstrW(total) + L" 問）。");
		else
			AddLine(L"[システム] テーマパイプラインが完了しました。");
	} else {
		if (total > 1)
			AddLine(L"[System] Repeat complete (" + to_mstrW(total) + L" puzzles).");
		else
			AddLine(L"[System] Theme pipeline finished.");
	}
	m_pipeline.placeFollowup = FALSE;
	m_pipeline.placeWantClues = FALSE;
	m_pipeline.placeWantHardClues = FALSE;
	m_pipeline.placeWantMark = FALSE;
	m_pipeline.state = ThemePipelineState::Idle;
}

void MAIHelper::CancelThemePipeline() {
	m_pipeline.placeFollowup = FALSE;
	m_pipeline.placeWantClues = FALSE;
	m_pipeline.placeWantHardClues = FALSE;
	m_pipeline.placeWantMark = FALSE;
	if (m_pipeline.state == ThemePipelineState::Idle)
		return;
	m_pipeline.userCancelled = TRUE;
	m_pipeline.state = ThemePipelineState::Idle;
	AddLine(XgIsUserJapanese() ? L"[システム] パイプラインを中止しました。"
	                           : L"[System] Pipeline cancelled.");
}

void MAIHelper::FailPipeline(const MStringW& reasonJa, const MStringW& reasonEn) {
	m_pipeline.state = ThemePipelineState::Failed;
	const BOOL jp = XgIsUserJapanese();
	AddLine(jp ? (L"[システム] " + reasonJa) : (L"[System] " + reasonEn));
	MStringW ask = jp
		? (L"パイプラインが失敗しました（" + reasonJa +
		   L"）。リトライ・タグ緩和・中止のどれにするか、短く提案してください。")
		: (L"Pipeline failed (" + reasonEn +
		   L"). Briefly suggest retry, relax tags, or cancel.");
	m_pipeline.state = ThemePipelineState::Idle;
	AskQuestion(ask.c_str(), FALSE);
}

void MAIHelper::KickNextPipelineStep() {
	if (!IsPipelineActive() && m_pipeline.state != ThemePipelineState::ThemeSet)
		return;
	if (!EnsureReady())
		return;

	const BOOL jp = XgIsUserJapanese();
	MStringW prompt;
	switch (m_pipeline.state) {
	case ThemePipelineState::DictSet: {
		// 盤面生成用の辞書へ切り替える。切り替えるとテーマタグが初期化されるので、
		// 必ずテーマタグ設定（ThemeSet）より前に行う。AI待ちはしない。
		if (!m_pipeline.boardDictFile.empty()) {
			// 繰り返しの2問目以降: 1問目と同じ盤面用の辞書へ戻す。
			RestoreBoardDict();
		} else {
			ApplyPipelineDict(m_pipeline.dictKind, FALSE); // 見つからなくても現在の辞書で続行。
			m_pipeline.boardDictFile = m_hMainWnd.m_dict.m_filename;
		}
		m_pipeline.state = ThemePipelineState::ThemeSet;
		KickNextPipelineStep();
		return;
	}
	case ThemePipelineState::MarkDictSet: {
		// 二重マス用の辞書へ切り替える（例: 四字熟語の辞書）。AI待ちはしない。
		ApplyPipelineDict(m_pipeline.markDictKind, TRUE);
		m_pipeline.state = ThemePipelineState::MarkSelect;
		KickNextPipelineStep();
		return;
	}
	case ThemePipelineState::ThemeSet: {
		// タグ情報のない辞書では G6 が意味を持たないのでスキップして盤面生成へ
		const BOOL noTags =
			m_hMainWnd.m_dict.m_tag_histgram.empty() &&
			m_hMainWnd.m_dict.m_available_tags.empty();
		if (noTags) {
			if (jp)
				AddLine(L"[システム] 辞書にタグがないため、タグ設定をスキップします。"
				        L"テーマはカギ生成で反映します。");
			else
				AddLine(L"[System] Dictionary has no tags; skipping tag setup. "
				        L"Theme will be reflected in clue generation.");
			m_pipeline.state = ThemePipelineState::Generate;
			KickNextPipelineStep();
			return;
		}
		prompt = jp
			? (L"テーマ「" + m_pipeline.theme +
			   L"」に合う優先タグと除外タグを、利用可能タグから選んで "
			   L"[[G6:優先タグ,...|,除外タグ,...]] だけを出力してください。"
			   L"関係ない季節・分野のタグは除外に入れてください。")
			: (L"For theme \"" + m_pipeline.theme +
			   L"\", choose priority and exclusion tags from available tags and output only "
			   L"[[G6:priority,...|,exclusion,...]]. Put unrelated season/domain tags in exclusion.");
		break;
	}
	case ThemePipelineState::Generate: {
		// テーマ付き補完: 現盤面を G2 で解く（未完成盤のみ）。新規作成は G1。
		if (m_pipeline.wantComplete) {
			if (m_hMainWnd.m_bSolved) {
				FailPipeline(L"盤面はすでに完成しています。テーマ付き補完は未完成盤でのみ使えます。",
				             L"The board is already solved. Theme-tagged complete works only on an unsolved board.");
				return;
			}
			if (XgIsUserJapanese())
				AddLine(L"[システム] テーマタグを反映した辞書で現盤面を補完します…");
			else
				AddLine(L"[System] Completing the current board with theme tags applied…");
			const BOOL ok = m_hMainWnd.GenerateByAI(2, L"-");
			if (!ok)
				OnPipelineCommandResult(FALSE, 2);
			return;
		}
		INT cols = m_pipeline.wantCols;
		INT rows = m_pipeline.wantRows;
		if (cols < XG_MIN_SIZE || cols > XG_MAX_SIZE ||
			rows < XG_MIN_SIZE || rows > XG_MAX_SIZE)
		{
			cols = m_hMainWnd.m_board.Columns();
			rows = m_hMainWnd.m_board.Rows();
		}
		if (cols < XG_MIN_SIZE || cols > XG_MAX_SIZE ||
			rows < XG_MIN_SIZE || rows > XG_MAX_SIZE)
		{
			cols = 10;
			rows = 10;
		}
		const MStringW dim = to_mstrW(cols) + L"," + to_mstrW(rows);
		if (XgIsUserJapanese())
			AddLine(L"[システム] " + to_mstrW(cols) + L"×" + to_mstrW(rows) +
			        L" で新規盤面を生成します…");
		else
			AddLine(L"[System] Generating new board at " + dim + L"…");
		const BOOL ok = m_hMainWnd.GenerateByAI(1, dim);
		if (!ok)
			OnPipelineCommandResult(FALSE, 1);
		return;
	}
	case ThemePipelineState::ClueRegen: {
		prompt = GetPromptString(PROMPT_TYPE_GENERATE_CLUES_ALL, MStringW());
		if (jp) {
			if (!m_pipeline.theme.empty() && !m_pipeline.placeFollowup)
				prompt = L"テーマ「" + m_pipeline.theme + L"」に沿って。" + prompt;
			if (m_pipeline.placeWantHardClues)
				prompt = L"すべてのカギを難解・ひねった表現にしてください。" + prompt;
		} else {
			if (!m_pipeline.theme.empty() && !m_pipeline.placeFollowup)
				prompt = L"Aligned with theme \"" + m_pipeline.theme + L"\". " + prompt;
			if (m_pipeline.placeWantHardClues)
				prompt = L"Make every clue difficult and tricky. " + prompt;
		}
		const INT totalClues = INT(m_hMainWnd.m_vHorzInfo.size() + m_hMainWnd.m_vVertInfo.size());
		if (m_pipeline.clueCommandsApplied > 0 && totalClues > m_pipeline.clueCommandsApplied) {
			if (jp) {
				prompt = L"まだ未更新のカギが残っています（反映済 "
					+ to_mstrW(m_pipeline.clueCommandsApplied) + L" / 全 "
					+ to_mstrW(totalClues) + L"）。"
					L"残りのカギについて、すべて [[An:…]] / [[Dm:…]] を出力してください。"
					L"既に出した番号は繰り返さなくて構いません。";
			} else {
				prompt = L"Some clues are still missing ("
					+ to_mstrW(m_pipeline.clueCommandsApplied) + L" / "
					+ to_mstrW(totalClues) + L"). "
					L"Output [[An:…]] / [[Dm:…]] for all remaining clues. "
					L"You may skip numbers already updated.";
			}
		}
		break;
	}
	case ThemePipelineState::MarkSelect: {
		// AI 待ちで止まらないよう、候補からアプリ側で選んで G5 を適用する。
		if (XgIsUserJapanese())
			AddLine(L"[システム] テーマに合う二重マス単語を自動選択します…");
		else
			AddLine(L"[System] Auto-selecting a theme-matching double-frame word…");

		std::vector<MStringW> candidates;
		XgGetMarkedCandidates(m_display, candidates, m_hMainWnd.m_dict);

		MStringW chosen;
		const MStringW& theme = m_pipeline.theme;
		// 0) 四字熟語が指定されていたら、漢字4文字の候補を最優先
		if (m_pipeline.markDictKind == PipelineDictKind::Yoji) {
			for (const auto& c : candidates) {
				if (c.size() == 4 && std::all_of(c.begin(), c.end(),
					[](WCHAR ch) { return XgIsCharKanjiW(ch); }))
				{
					chosen = c;
					break;
				}
			}
		}
		// 1) テーマ文字列を含む候補を優先
		for (const auto& c : candidates) {
			if (!chosen.empty())
				break;
			if (!theme.empty() && c.find(theme) != MStringW::npos) {
				chosen = c;
				break;
			}
		}
		// 2) 優先タグ語に含まれる候補
		if (chosen.empty()) {
			for (const auto& c : candidates) {
				if (m_hMainWnd.m_dict.m_priority_words.count(c)) {
					chosen = c;
					break;
				}
			}
		}
		// 3) 長さ2以上の先頭候補
		if (chosen.empty()) {
			for (const auto& c : candidates) {
				if (c.size() >= 2) {
					chosen = c;
					break;
				}
			}
		}
		if (chosen.empty() && !candidates.empty())
			chosen = candidates.front();

		if (!chosen.empty()) {
			if (XgIsUserJapanese())
				AddLine(L"[システム] 二重マス単語「" + chosen + L"」を設定します。");
			else
				AddLine(L"[System] Setting double-frame word \"" + chosen + L"\".");
			const BOOL ok = m_hMainWnd.GenerateByAI(5, chosen);
			// ParseAndApply 経由ではないのでここで結果通知
			OnPipelineCommandResult(ok, 5);
		} else {
			OnPipelineCommandResult(FALSE, 5); // allowNoMark で完了
		}
		return;
	}
	case ThemePipelineState::Verify:
		prompt = GetPromptString(PROMPT_TYPE_JUDGE_THEME, MStringW());
		if (jp)
			prompt += L" テーマ「" + m_pipeline.theme +
			          L"」として十分なら「完了」と述べ、不十分なら具体的な修正を1つ提案してください。"
			          L"修正コマンドが不要で完了と判断できる場合は、他のコマンドを出さず「完了」とだけ答えてください。";
		else
			prompt += L" For theme \"" + m_pipeline.theme +
			          L"\", if sufficient say \"done\"; otherwise propose one concrete fix."
			          L" If done, output no commands—just say \"done\".";
		break;
	case ThemePipelineState::NumCro:
		// AI 待ちにせずアプリ側で直接ナンクロ化（途中停止を防ぐ）
		if (XgIsUserJapanese())
			AddLine(L"[システム] ナンクロ化を実行します…");
		else
			AddLine(L"[System] Enabling NumCro mode…");
		{
			const BOOL ok = m_hMainWnd.GenerateByAI(7, L"1");
			OnPipelineCommandResult(ok, 7);
		}
		return;
	case ThemePipelineState::SkeletonGen: {
		const INT nWords = (m_pipeline.wantWordCount > 0) ? m_pipeline.wantWordCount : 15;
		if (jp) {
			prompt = L"スケルトン用の単語をテーマ「" + m_pipeline.theme + L"」に合わせて約"
				+ to_mstrW(nWords) + L"個、あなたが考案してください。"
				L"漢字は使わず、カナ・カタカナ・英単語のみにしてください。"
				L"テーマが「英語」のときは英単語にしてください。"
				L"出力はシステムコマンド [[G4:単語1,単語2,...]] を1つだけにしてください。"
				L"解説や他のコマンド（特に G5）は不要です。";
		} else {
			prompt = L"Invent about " + to_mstrW(nWords)
				+ L" words for a skeleton crossword themed \"" + m_pipeline.theme + L"\". "
				L"Do not use Kanji; use kana, katakana, or English words only. "
				L"If the theme is English, use English words. "
				L"Output exactly one system command [[G4:word1,word2,...]]. "
				L"No commentary and no other commands (especially no G5).";
		}
		break;
	}
	default:
		return;
	}
	AskQuestion(prompt.c_str(), FALSE);
}

void MAIHelper::OnPipelineCommandResult(BOOL success, INT gNumber, INT clueCount) {
	if (m_pipeline.userCancelled)
		return;

	// 配置フォローアップ: パイプライン Idle のまま G2 が成功したらカギ／二重マスへ
	if ((m_pipeline.state == ThemePipelineState::Idle ||
	     m_pipeline.state == ThemePipelineState::Done) &&
	    m_pipeline.placeFollowup && gNumber == 2)
	{
		if (!success) {
			m_pipeline.placeFollowup = FALSE;
			m_pipeline.placeWantClues = FALSE;
			m_pipeline.placeWantHardClues = FALSE;
			m_pipeline.placeWantMark = FALSE;
			AddLine(XgIsUserJapanese()
				? L"[システム] 補完に失敗したため、カギ／二重マスの続きは中止します。"
				: L"[System] Complete failed; skipping clues/double-frame follow-up.");
			return;
		}
		if (m_pipeline.placeWantClues) {
			m_pipeline.state = ThemePipelineState::ClueRegen;
			m_pipeline.clueCommandsApplied = 0;
			AddLine(XgIsUserJapanese()
				? (m_pipeline.placeWantHardClues
					? L"[システム] 補完できました。難解なカギを付けます…"
					: L"[システム] 補完できました。カギを付けます…")
				: L"[System] Board completed. Generating clues…");
			KickNextPipelineStep();
			return;
		}
		if (m_pipeline.placeWantMark) {
			m_pipeline.wantMark = TRUE;
			m_pipeline.state = ThemePipelineState::MarkDictSet;
			AddLine(XgIsUserJapanese()
				? L"[システム] 補完できました。二重マスを設定します…"
				: L"[System] Board completed. Setting double-frame word…");
			KickNextPipelineStep();
			return;
		}
		m_pipeline.placeFollowup = FALSE;
		return;
	}

	if (m_pipeline.state == ThemePipelineState::Idle ||
		m_pipeline.state == ThemePipelineState::Done)
		return;

	switch (m_pipeline.state) {
	case ThemePipelineState::ThemeSet:
		if (success && gNumber == 6) {
			m_pipeline.state = ThemePipelineState::Generate;
			if (XgIsUserJapanese())
				AddLine(L"[システム] テーマタグを設定しました。盤面生成に進みます。");
			else
				AddLine(L"[System] Theme tags set. Proceeding to board generation.");
			KickNextPipelineStep();
		} else if (!success && gNumber == 6) {
			FailPipeline(L"テーマタグの設定に失敗しました。",
			             L"Failed to set theme tags.");
		}
		break;

	case ThemePipelineState::Generate:
		if (success && (gNumber == 1 || gNumber == 2 || gNumber == 3 || gNumber == 4)) {
			m_pipeline.generateRetries = 0;
			m_pipeline.state = ThemePipelineState::ClueRegen;
			m_pipeline.clueCommandsApplied = 0; // 初回のみリセット
			if (XgIsUserJapanese())
				AddLine(L"[システム] 盤面の準備ができました。カギをテーマに合わせて再生成します。");
			else
				AddLine(L"[System] Board ready. Regenerating clues for the theme.");
			KickNextPipelineStep();
		} else if (gNumber == 1 || gNumber == 2 || gNumber == 3 || gNumber == 4 || gNumber == 0) {
			++m_pipeline.generateRetries;
			if (m_pipeline.generateRetries > m_pipeline.maxGenerateRetries) {
				FailPipeline(L"盤面生成に繰り返し失敗しました。",
				             L"Board generation failed repeatedly.");
			} else {
				if (XgIsUserJapanese())
					AddLine(L"[システム] 生成に失敗しました。別の方法を再提案します。");
				else
					AddLine(L"[System] Generation failed. Asking for another approach.");
				KickNextPipelineStep();
			}
		}
		break;

	case ThemePipelineState::ClueRegen:
		if (success && gNumber == -1) {
			const INT n = (clueCount > 0) ? clueCount : 1;
			m_pipeline.clueCommandsApplied += n;
			const INT totalClues = INT(m_hMainWnd.m_vHorzInfo.size() + m_hMainWnd.m_vVertInfo.size());
			// 全件、または1応答で十分な数が来たら次へ。足りなければ残りを再依頼。
			const BOOL enough = (totalClues > 0 && m_pipeline.clueCommandsApplied >= totalClues)
				|| (m_pipeline.clueCommandsApplied >= 3 && clueCount >= 3 && totalClues <= 0);
			if (enough || (totalClues > 0 && m_pipeline.clueCommandsApplied >= (std::max)(3, totalClues * 2 / 3))) {
				// 2/3 以上入っていれば先へ進む（完全一致を待ち続けて停止しない）
				if (m_pipeline.wantNumCro) {
					m_pipeline.state = ThemePipelineState::NumCro;
					if (XgIsUserJapanese())
						AddLine(L"[システム] カギを反映しました。ナンクロ化に進みます。");
					else
						AddLine(L"[System] Clues applied. Proceeding to NumCro conversion.");
					KickNextPipelineStep();
				} else if (m_pipeline.wantSkeleton && !m_pipeline.wantMark) {
					if (XgIsUserJapanese())
						AddLine(L"[システム] カギの更新を反映しました。");
					else
						AddLine(L"[System] Clue updates applied.");
					CompletePipeline();
				} else if (m_pipeline.placeFollowup && !m_pipeline.placeWantMark) {
					if (XgIsUserJapanese())
						AddLine(L"[システム] カギの更新を反映しました。");
					else
						AddLine(L"[System] Clue updates applied.");
					CompletePipeline();
				} else {
					m_pipeline.state = ThemePipelineState::MarkDictSet;
					if (XgIsUserJapanese())
						AddLine(L"[システム] カギの更新を反映しました。二重マス単語の選択に進みます。");
					else
						AddLine(L"[System] Clue updates applied. Proceeding to double-frame selection.");
					KickNextPipelineStep();
				}
			} else {
				// 未達: 同じ状態のまま再プロンプト（カウンタは維持）
				if (XgIsUserJapanese())
					AddLine(L"[システム] カギが一部だけ更新されました。残りを依頼します…");
				else
					AddLine(L"[System] Only some clues updated. Requesting the rest…");
				KickNextPipelineStep();
			}
		}
		break;

	case ThemePipelineState::MarkSelect:
		if ((success && gNumber == 5) || (!success && gNumber == 5 && m_pipeline.allowNoMark)) {
			if (!success && gNumber == 5) {
				if (XgIsUserJapanese())
					AddLine(L"[システム] 二重マスはスキップします。");
				else
					AddLine(L"[System] Skipping double-frame selection.");
			}
			// 二重マスの後は完了（Verify で AI 待ちして保存が落ちないようにする）
			if (XgIsUserJapanese())
				AddLine(L"[システム] 二重マス処理が終わりました。");
			else
				AddLine(L"[System] Double-frame step finished.");
			CompletePipeline();
		}
		break;

	case ThemePipelineState::Verify:
		if (success || gNumber == 0) {
			CompletePipeline();
		}
		break;

	case ThemePipelineState::NumCro:
		if (success && gNumber == 7) {
			// ナンクロ化のあと、テーマに沿った二重マスを設定する
			m_pipeline.state = ThemePipelineState::MarkDictSet;
			if (XgIsUserJapanese())
				AddLine(L"[システム] ナンクロ化しました。テーマに合う二重マス単語を選びます。");
			else
				AddLine(L"[System] Converted to NumCro. Selecting a theme-matching double-frame word.");
			KickNextPipelineStep();
		} else if (!success && gNumber == 7) {
			FailPipeline(L"ナンクロ化に失敗しました。", L"Failed to enable NumCro mode.");
		}
		break;

	case ThemePipelineState::SkeletonGen:
		if (success && gNumber == 4) {
			m_pipeline.generateRetries = 0;
			m_pipeline.clueCommandsApplied = 0;
			m_pipeline.state = ThemePipelineState::ClueRegen;
			if (XgIsUserJapanese())
				AddLine(L"[システム] スケルトン盤面ができました。カギを再生成します。");
			else
				AddLine(L"[System] Skeleton board ready. Regenerating clues.");
			KickNextPipelineStep();
		} else if (gNumber == 4) {
			++m_pipeline.generateRetries;
			if (m_pipeline.generateRetries > m_pipeline.maxGenerateRetries) {
				FailPipeline(L"スケルトン生成に繰り返し失敗しました。",
				             L"Skeleton generation failed repeatedly.");
			} else {
				if (XgIsUserJapanese())
					AddLine(L"[システム] スケルトン生成に失敗しました。単語リストを再提案します。");
				else
					AddLine(L"[System] Skeleton generation failed. Asking for another word list.");
				KickNextPipelineStep();
			}
		}
		break;

	default:
		break;
	}
}

// ===========================================================================
// GUI (任意)。MAIHELPER_NO_GUI を定義するとこの部分は丸ごと除外される。
// ===========================================================================
#ifndef MAIHELPER_NO_GUI

static PCWSTR const MAIHELPER_PROP_THIS = L"MAIHelper.this";
static const INT g_nFontPointSizeMin = 8;
static const INT g_nFontPointSizeMax = 36;

static WNDPROC g_fnOldEdt1WndProc = nullptr;
static WNDPROC g_fnOldLst1WndProc = nullptr;

// 指定フォントから「ダイアログ基準単位」を求める、ダイアログマネージャが内部で
// 使っているのと同じ古典的な計算式（DIALOGEXの座標系(DU)をpxへ変換するために使う）
static void ComputeDialogBaseUnits(HFONT hFont, LONG &baseUnitX, LONG &baseUnitY) {
	HDC hdc = GetDC(nullptr);
	HFONT hFontOld = (HFONT)SelectObject(hdc, hFont);

	TEXTMETRICW tm;
	GetTextMetricsW(hdc, &tm);

	SIZE size;
	static const WCHAR s_szAlphabet[] =
		L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
	GetTextExtentPointW(hdc, s_szAlphabet, 52, &size);

	baseUnitX = (size.cx / 26 + 1) / 2;
	baseUnitY = tm.tmHeight;

	SelectObject(hdc, hFontOld);
	ReleaseDC(nullptr, hdc);
}

static inline int DuToPixelX(LONG du, LONG baseUnitX) { return MulDiv((int)du, (int)baseUnitX, 4); }
static inline int DuToPixelY(LONG du, LONG baseUnitY) { return MulDiv((int)du, (int)baseUnitY, 8); }

// オーナーウィンドウの中央に配置する（DS_CENTER相当）
static void CenterOnOwner(HWND hwnd, HWND hwndOwner) {
	RECT rcOwner, rcWnd;
	if (!hwndOwner || !GetWindowRect(hwndOwner, &rcOwner))
		GetWindowRect(GetDesktopWindow(), &rcOwner);
	GetWindowRect(hwnd, &rcWnd);

	int cx = rcWnd.right - rcWnd.left;
	int cy = rcWnd.bottom - rcWnd.top;
	int x = rcOwner.left + ((rcOwner.right - rcOwner.left) - cx) / 2;
	int y = rcOwner.top + ((rcOwner.bottom - rcOwner.top) - cy) / 2;

	SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// エディットコントロールの全文を、長さの上限なしに取得する。
static MStringW GetEditTextDynamic(HWND hwndEdit) {
	int cch = GetWindowTextLengthW(hwndEdit);
	if (cch <= 0)
		return MStringW();

	std::vector<WCHAR> buf((size_t)cch + 1, L'\0');
	int cchCopied = GetWindowTextW(hwndEdit, buf.data(), cch + 1);
	if (cchCopied <= 0)
		return MStringW();
	buf[(size_t)cchCopied] = 0;
	return MStringW(buf.data());
}

// edt1のテキストを置き換え、キャレットを末尾に移動する
static void SetEdt1Text(HWND hwndEdit, const MStringW& text) {
	SetWindowTextW(hwndEdit, text.c_str());
	SendMessageW(hwndEdit, EM_SETSEL, (WPARAM)text.size(), (LPARAM)text.size());
}

// IMEの変換中（未確定文字列がある）かどうかを調べる。
// 変換中に↑↓を履歴呼び出しへ横取りすると、変換候補選択と衝突してしまうため。
static bool IsImeComposing(HWND hwnd) {
	HIMC hIMC = ImmGetContext(hwnd);
	if (!hIMC)
		return false;
	LONG cbLen = ImmGetCompositionStringW(hIMC, GCS_COMPSTR, nullptr, 0);
	ImmReleaseContext(hwnd, hIMC);
	return cbLen > 0;
}

// 編集コントロールのフォントを IME 未確定文字列にも反映する。
// WM_SETFONT だけでは変換中の文字が別フォント（大きく見える等）になることがある。
static void SyncEditImeFont(HWND hwndEdit, HFONT hFont) {
	if (!hwndEdit || !hFont)
		return;
	HIMC hIMC = ImmGetContext(hwndEdit);
	if (!hIMC)
		return;
	LOGFONTW lf = {};
	if (GetObjectW(hFont, sizeof(lf), &lf) == sizeof(lf)) {
		// 日本語入力向け。ANSI 固定だと未確定表示が崩れることがある。
		if (lf.lfCharSet == ANSI_CHARSET)
			lf.lfCharSet = DEFAULT_CHARSET;
		ImmSetCompositionFontW(hIMC, &lf);
	}
	ImmReleaseContext(hwndEdit, hIMC);
}

// LOGFONTのlfHeightからポイント数を求める（範囲内に丸める）
static int PointSizeFromLogFont(HWND hwnd, const LOGFONTW& lf) {
	HDC hdc = GetDC(hwnd);
	int dpi = GetDeviceCaps(hdc, LOGPIXELSY);
	ReleaseDC(hwnd, hdc);
	int pt = MulDiv(lf.lfHeight < 0 ? -lf.lfHeight : lf.lfHeight, 72, dpi ? dpi : 96);
	if (pt < g_nFontPointSizeMin)
		pt = g_nFontPointSizeMin;
	if (pt > g_nFontPointSizeMax)
		pt = g_nFontPointSizeMax;
	return pt;
}

// m_lfAIHelper（書体・太さなど）と指定ポイント数からフォントを作る（呼び出し側でDeleteObjectすること）
HFONT MAIHelper::CreateFont_(HWND hwnd, int nPointSize) {
	LOGFONTW lf = m_hMainWnd.m_lfAIHelper;

	HDC hdc = GetDC(hwnd);
	lf.lfHeight = -MulDiv(nPointSize, GetDeviceCaps(hdc, LOGPIXELSY), 72);
	lf.lfWidth = 0;
	ReleaseDC(hwnd, hdc);

	return CreateFontIndirectW(&lf);
}

// lst1に1行追記する（末尾までスクロールする）。
void MAIHelper::AppendToList(const MStringW& line) {
	HWND hLst1 = GetDlgItem(m_hwnd, lst1);
	if (!hLst1)
		return;

	// 既存のテキストの末尾にキャレットを置き、必要なら改行を付けてから追記する
	int cchExisting = GetWindowTextLengthW(hLst1);
	SendMessageW(hLst1, EM_SETSEL, (WPARAM)cchExisting, (LPARAM)cchExisting);

	MStringW insert;
	if (cchExisting > 0)
		insert += L"\r\n";
	insert += line;

	SendMessageW(hLst1, EM_REPLACESEL, FALSE, (LPARAM)insert.c_str());
	SendMessageW(hLst1, EM_SCROLLCARET, 0, 0);
}

// 送信履歴に新しい入力を追加し、履歴位置を末尾（編集中）に戻す
void MAIHelper::AddToHistory(const MStringW& text) {
	if (text.empty())
		return;

	// 直前の履歴と同じ内容なら重複追加しない
	if (m_history.empty() || m_history[m_history.size() - 1] != text)
		m_history.push_back(text);

	m_nHistoryIndex = m_history.size();
	m_historyPending.clear();
}

// 上矢印キー：一つ古い履歴へ
void MAIHelper::HistoryGoBack(HWND hwndEdit) {
	if (m_history.empty() || m_nHistoryIndex == 0)
		return;

	if (m_nHistoryIndex == m_history.size())
		m_historyPending = GetEditTextDynamic(hwndEdit); // 編集中の文字列を退避

	--m_nHistoryIndex;
	SetEdt1Text(hwndEdit, m_history[m_nHistoryIndex]);
}

// 下矢印キー：一つ新しい履歴へ（末尾まで来たら退避しておいた編集中の文字列に戻す）
void MAIHelper::HistoryGoForward(HWND hwndEdit) {
	if (m_nHistoryIndex >= m_history.size())
		return;

	++m_nHistoryIndex;
	if (m_nHistoryIndex == m_history.size())
		SetEdt1Text(hwndEdit, m_historyPending);
	else
		SetEdt1Text(hwndEdit, m_history[m_nHistoryIndex]);
}

// edt1 用サブクラスウィンドウプロシージャ（↑↓キーで送信履歴を辿る / 複数行貼り付け時は改行を除去）
LRESULT CALLBACK MAIHelper::Edt1Proc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	MAIHelper* self = (MAIHelper*)GetPropW(hwnd, MAIHELPER_PROP_THIS);
	if (self && self->m_bDocked) {
		if (uMsg == WM_GETDLGCODE)
			return CallWindowProcW(g_fnOldEdt1WndProc, hwnd, uMsg, wParam, lParam) | DLGC_WANTTAB;
		if (uMsg == WM_CHAR && wParam == L'\t')
			return 0;
		if (uMsg == WM_KEYDOWN && wParam == VK_TAB) {
			self->MoveTabFocus(hwnd, ::GetAsyncKeyState(VK_SHIFT) < 0);
			return 0;
		}
		if (uMsg == WM_KEYDOWN && wParam == VK_F6) {
			::SendMessageW(xg_hMainWnd, WM_COMMAND,
				(::GetAsyncKeyState(VK_SHIFT) < 0) ? ID_PANEPREV : ID_PANENEXT, 0);
			return 0;
		}
	}
	if (self && uMsg == WM_MOUSEWHEEL && GetKeyState(VK_CONTROL) < 0) { // Ctrl+ホイールでズーム
		short zDelta = GET_WHEEL_DELTA_WPARAM(wParam);
		self->OnZoom((zDelta > 0) ? +1 : -1);
		return 0;
	}
	if (self && uMsg == WM_KEYDOWN && (wParam == VK_UP || wParam == VK_DOWN)) {
		// IME変換中は候補選択を優先させ、履歴呼び出しは行わない
		if (!IsImeComposing(hwnd)) {
			if (wParam == VK_UP)
				self->HistoryGoBack(hwnd);
			else
				self->HistoryGoForward(hwnd);
			return 0;
		}
	}
	// フォーカス取得時・変換開始時に未確定文字列のフォントを入力欄に合わせる
	if (self && self->m_hFont &&
		(uMsg == WM_SETFOCUS || uMsg == WM_IME_STARTCOMPOSITION))
	{
		SyncEditImeFont(hwnd, self->m_hFont);
	}
	// 複数行テキストの貼り付けを許可し、改行(\r/\n)は削除して1行にまとめる。
	// 単一行EDITでもクリップボード全文を挿入できるようにする。
	if (uMsg == WM_PASTE) {
		MStringW clip = XgGetClipboardUnicodeText(hwnd);
		if (!clip.empty()) {
			MStringW flat;
			flat.reserve(clip.size());
			for (wchar_t ch : clip) {
				if (ch != L'\r' && ch != L'\n')
					flat += ch;
			}
			if (!flat.empty())
				SendMessageW(hwnd, EM_REPLACESEL, TRUE, (LPARAM)flat.c_str());
			return 0;
		}
		// クリップボードが空／取得失敗時は既定の貼り付け処理へ
	}
	return CallWindowProcW(g_fnOldEdt1WndProc, hwnd, uMsg, wParam, lParam);
}

// lst1 の非クライアント領域の枠線（5px、角は黒で少し丸める）。
static const INT LST1_BORDER_WIDTH = 5;

static void PaintLst1Border(HWND hwnd) {
	HDC hdc = ::GetWindowDC(hwnd);
	if (!hdc)
		return;
	RECT rcWin;
	::GetWindowRect(hwnd, &rcWin);
	const INT cx = rcWin.right - rcWin.left;
	const INT cy = rcWin.bottom - rcWin.top;
	const INT b = LST1_BORDER_WIDTH;

	HBRUSH hbrWhite = (HBRUSH)::GetStockObject(WHITE_BRUSH);
	const RECT bands[4] = {
		{ 0, 0, cx, b },            // 上
		{ 0, cy - b, cx, cy },      // 下
		{ 0, b, b, cy - b },        // 左
		{ cx - b, b, cx, cy - b },  // 右
	};
	for (const RECT& rc : bands)
		::FillRect(hdc, &rc, hbrWhite);

	// 黒で囲む。
	::SelectObject(hdc, GetStockBrush(NULL_BRUSH));
	::SelectObject(hdc, GetStockPen(BLACK_PEN));
	::Rectangle(hdc, 0, 0, cx, cy);
	::Rectangle(hdc, 1, 1, cx - 1, cy - 1);

	// 四隅の白い部分を黒で少し丸める。
	const COLORREF black = RGB(0, 0, 0);
	const POINT corner[] = { {2, 2}, {3, 2}, {2, 3} };
	for (const POINT& pt : corner) {
		::SetPixelV(hdc, pt.x,          pt.y,          black); // 左上
		::SetPixelV(hdc, cx - 1 - pt.x, pt.y,          black); // 右上
		::SetPixelV(hdc, pt.x,          cy - 1 - pt.y, black); // 左下
		::SetPixelV(hdc, cx - 1 - pt.x, cy - 1 - pt.y, black); // 右下
	}

	::ReleaseDC(hwnd, hdc);
}

// lst1 用サブクラスウィンドウプロシージャ（Ctrl+A / Ctrl+C、Ctrl+ホイールでズーム）
LRESULT CALLBACK MAIHelper::Lst1Proc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	MAIHelper* self = (MAIHelper*)GetPropW(hwnd, MAIHELPER_PROP_THIS);
	switch (uMsg) {
	case WM_KEYDOWN:
		if (GetFocus() != hwnd || GetKeyState(VK_CONTROL) >= 0)
			break;
		if (wParam == 'A') { // Ctrl+A
			SendMessageW(hwnd, EM_SETSEL, 0, -1);
			return 0;
		}
		if (wParam == 'C') { // Ctrl+C
			DWORD dwStart = 0, dwEnd = 0;
			SendMessageW(hwnd, EM_GETSEL, (WPARAM)&dwStart, (LPARAM)&dwEnd);
			if (dwStart != dwEnd) // 選択範囲がなければ何もしない
				SendMessageW(hwnd, WM_COPY, 0, 0);
			return 0;
		}
		break;

	case WM_MOUSEWHEEL: // Ctrl+ホイールでフォントサイズを変更する（ズーム）
		if (self && GetKeyState(VK_CONTROL) < 0) {
			short zDelta = GET_WHEEL_DELTA_WPARAM(wParam);
			self->OnZoom((zDelta > 0) ? +1 : -1);
			return 0;
		}
		break;

	case WM_NCCALCSIZE: // 非クライアント領域に3pxの枠線の分を確保する
		{
			// 先に3px縮めてから既定処理へ渡すと、スクロールバーも内側に配置される。
			RECT* prc = (wParam ? &((NCCALCSIZE_PARAMS*)lParam)->rgrc[0] : (RECT*)lParam);
			::InflateRect(prc, -LST1_BORDER_WIDTH, -LST1_BORDER_WIDTH);
		}
		break;

	case WM_NCPAINT: // 3pxの白い枠線を描き、角を少し黒で丸める
		{
			LRESULT lres = CallWindowProcW(g_fnOldLst1WndProc, hwnd, uMsg, wParam, lParam);
			PaintLst1Border(hwnd);
			return lres;
		}
	}
	return CallWindowProcW(g_fnOldLst1WndProc, hwnd, uMsg, wParam, lParam);
}

// Ctrl+ホイールによるズーム。フォントを変更し、レイアウトも再計算する。
// 新しいサイズは m_lfAIHelper.lfHeight にも書き戻すので、アプリの設定として保存される。
void MAIHelper::OnZoom(int nDelta) {
	if (!m_hwnd)
		return;

	int nNewSize = m_nFontPointSize + nDelta;
	if (nNewSize < g_nFontPointSizeMin)
		nNewSize = g_nFontPointSizeMin;
	if (nNewSize > g_nFontPointSizeMax)
		nNewSize = g_nFontPointSizeMax;
	if (nNewSize == m_nFontPointSize)
		return;

	HFONT hNewFont = CreateFont_(m_hwnd, nNewSize);
	if (!hNewFont)
		return;

	m_nFontPointSize = nNewSize;
	{
		HDC hdc = GetDC(m_hwnd);
		m_hMainWnd.m_lfAIHelper.lfHeight = -MulDiv(nNewSize, GetDeviceCaps(hdc, LOGPIXELSY), 72);
		m_hMainWnd.m_lfAIHelper.lfWidth = 0;
		ReleaseDC(m_hwnd, hdc);
	}

	const int ids[] = { lst1, stc2, edt1, IDOK };
	for (int id : ids) {
		if (HWND hCtl = GetDlgItem(m_hwnd, id))
			SendMessageW(hCtl, WM_SETFONT, (WPARAM)hNewFont, FALSE);
	}
	if (HWND hEdt = GetDlgItem(m_hwnd, edt1))
		SyncEditImeFont(hEdt, hNewFont);

	HFONT hFontOld = m_hFont;
	m_hFont = hNewFont;
	if (hFontOld)
		DeleteObject(hFontOld);

	// 新しいフォントに合わせて、各コントロールの位置とサイズを計算し直す。
	ApplyLayout(m_hwnd);
	InvalidateRect(m_hwnd, nullptr, TRUE);
	// 次の２つはスタティックコントロールなので再描画が必要。
	InvalidateRect(GetDlgItem(m_hwnd, stc1), nullptr, TRUE);
	InvalidateRect(GetDlgItem(m_hwnd, stc2), nullptr, TRUE);
}

// 現在のフォント(m_hFont)の基準単位から、各コントロールを配置する。
// リソース(283x93 DU)と同じ並びで、lst1が伸縮し、下の入力欄は下端に追従する。
//   stc1  5,5,20,20 / lst1 35,7,240,60 / stc2 5,72,50,10
//   edt1 60,72,145,14 / IDOK 215,72,60,14 （右余白8・下余白7・入力行上ギャップ5）
// ドッキング時は上端にヘッダー分の余白を取る。起動時・リサイズ時・ズーム時に呼ぶ。
void MAIHelper::ApplyLayout(HWND hwnd) {
	LONG baseUnitX, baseUnitY;
	ComputeDialogBaseUnits(m_hFont, baseUnitX, baseUnitY);
	auto X = [baseUnitX](LONG du) { return DuToPixelX(du, baseUnitX); };
	auto Y = [baseUnitY](LONG du) { return DuToPixelY(du, baseUnitY); };

	RECT rcClient;
	GetClientRect(hwnd, &rcClient);
	const int W = rcClient.right, H = rcClient.bottom;
	const int yTop = m_bDocked ? XG_AIHELPER_DOCK_HEADER_HEIGHT : 0;

	int cxFairy = X(20), cyFairy = Y(20);
	if (m_hbmFairy) {
		BITMAP bm = { 0 };
		GetObjectW(m_hbmFairy, sizeof(bm), &bm);
		cxFairy = bm.bmWidth;
		cyFairy = bm.bmHeight;
	}

	// リソース: IDOK 右端 = 215+60 = 275 → 右余白 283-275 = 8
	//           行 y = 72、高さ 14 → 下余白 93-86 = 7 → yRow = H - 21
	const int xOK = W - X(68);           // 右余白8 + ボタン幅60
	const int yRow = H - Y(21);          // 下余白7 + 行高14
	const int xEdt = X(60);              // リソース edt1.x
	int cxEdt = xOK - X(10) - xEdt;      // ボタン手前の隙間10（215-205）
	if (cxEdt < X(20))
		cxEdt = X(20);
	// lst1: 上端 yTop+7、下端は入力行の5 DU上（リソース: 67 → 72）
	int cyLst = yRow - Y(5) - (yTop + Y(7));
	if (cyLst < Y(10))
		cyLst = Y(10);
	int cxLst = W - X(8);                // 右余白8（リソース: 35+240=275）
	if (cxLst < X(10))
		cxLst = X(10);

	// ドッキング時はヘッダー右側にフロート/閉じるボタンを置く。
	if (m_bDocked && m_hwndDockFloatButton && m_hwndDockCloseButton) {
		const int btnSize = XG_AIHELPER_DOCK_HEADER_HEIGHT - 4;
		const int yBtn = 2;
		::MoveWindow(m_hwndDockCloseButton, W - btnSize - 2, yBtn, btnSize, btnSize, TRUE);
		::MoveWindow(m_hwndDockFloatButton, W - btnSize * 2 - 4, yBtn, btnSize, btnSize, TRUE);
	}

	struct ITEM { int id, x, y, cx, cy; };
	const ITEM items[] = {
		{ stc1, X(5),  yTop + Y(5),  cxFairy, cyFairy },
		{ lst1, X(35), yTop + Y(5),  cxLst - X(35), cyLst },
		{ stc2, X(5),  yRow,         X(50), Y(10) },  // ラベルは入力行と同じ y
		{ edt1, xEdt,  yRow,         cxEdt, Y(14) },
		{ IDOK, xOK,   yRow,         X(60), Y(14) },
	};

	HDWP hdwp = BeginDeferWindowPos((int)(sizeof(items) / sizeof(items[0])));
	for (const ITEM& item : items) {
		HWND hCtl = GetDlgItem(hwnd, item.id);
		if (!hCtl || !hdwp)
			continue;
		hdwp = DeferWindowPos(hdwp, hCtl, nullptr, item.x, item.y, item.cx, item.cy,
			SWP_NOZORDER | SWP_NOACTIVATE);
	}
	if (hdwp)
		EndDeferWindowPos(hdwp);
}

// IDD_AIHELPERCONSOLE から作られた子コントロールを、ユーザー指定フォント
// (m_lfAIHelper)に合わせて初期化する。フォントサイズは m_lfAIHelper.lfHeight が基準。
// リソースの座標はテンプレートのフォント基準なので使わず、配置は ApplyLayout が行う。
void MAIHelper::InitControls(HWND hwnd) {
	m_nFontPointSize = PointSizeFromLogFont(hwnd, m_hMainWnd.m_lfAIHelper);
	m_hFont = CreateFont_(hwnd, m_nFontPointSize);

	// イメージを読み込み、セットする
	m_hbmFairy = LoadBitmapW(m_hInst, MAKEINTRESOURCEW(4));
	if (m_hbmFairy)
		SendDlgItemMessageW(hwnd, stc1, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)m_hbmFairy);

	// フォントを設定する(stc1はイメージなので不要)
	const int ids[] = { lst1, stc2, edt1, IDOK };
	for (int id : ids) {
		if (HWND hCtl = GetDlgItem(hwnd, id))
			SendMessageW(hCtl, WM_SETFONT, (WPARAM)m_hFont, FALSE);
	}
	// 入力欄の IME 未確定文字列を同じフォントに揃える
	if (HWND hEdt = GetDlgItem(hwnd, edt1))
		SyncEditImeFont(hEdt, m_hFont);

	// クライアント領域が283x93DU(現在のフォント基準)になるよう、ウィンドウ全体をリサイズする
	LONG baseUnitX, baseUnitY;
	ComputeDialogBaseUnits(m_hFont, baseUnitX, baseUnitY);
	RECT rc = { 0, 0, DuToPixelX(283, baseUnitX), DuToPixelY(93, baseUnitY) };
	AdjustWindowRectEx(&rc, (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), FALSE,
		(DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
	SetWindowPos(hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
		SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

	ApplyLayout(hwnd);
}

// WM_INITDIALOG
BOOL MAIHelper::OnInitDialog(HWND hwnd) {
	m_hwnd = hwnd;          // AddLineがlst1へ書けるよう、先に設定する
	m_bGuiReady = false;

	// IDD_AIHELPERCONSOLE の子コントロールをフォント設定に合わせて初期化する
	InitControls(hwnd);

	// Subclassing lst1 (for Ctrl+A / Ctrl+C / ズーム)
	HWND hLst1 = GetDlgItem(hwnd, lst1);
	SetPropW(hLst1, MAIHELPER_PROP_THIS, (HANDLE)this);
	g_fnOldLst1WndProc = (WNDPROC)SetWindowLongPtrW(hLst1, GWLP_WNDPROC, (LONG_PTR)Lst1Proc);

	// 標準の枠線を外し、Lst1Procの非クライアント処理(白3px枠)に置き換える。
	::SetWindowLongPtrW(hLst1, GWL_STYLE, ::GetWindowLongPtrW(hLst1, GWL_STYLE) & ~(LONG_PTR)WS_BORDER);
	::SetWindowLongPtrW(hLst1, GWL_EXSTYLE, ::GetWindowLongPtrW(hLst1, GWL_EXSTYLE) & ~(LONG_PTR)(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE));
	::SetWindowPos(hLst1, nullptr, 0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

	// Subclassing edt1 (for ↑↓による送信履歴の呼び出し / ドッキング時 Tab)
	HWND hEdt1 = GetDlgItem(hwnd, edt1);
	SetPropW(hEdt1, MAIHELPER_PROP_THIS, (HANDLE)this);
	g_fnOldEdt1WndProc = (WNDPROC)SetWindowLongPtrW(hEdt1, GWLP_WNDPROC, (LONG_PTR)Edt1Proc);

	// IDOK もドッキング時の Tab 巡回に参加させる。
	if (HWND hOk = GetDlgItem(hwnd, IDOK))
		::SetWindowSubclass(hOk, OkButtonProc, 3, DWORD_PTR(this));

	// デフォルトの文字数上限（約64KB）を撤廃し、ログが長く伸びても追記できるようにする
	SendMessageW(hLst1, EM_SETLIMITTEXT, 0, 0);

	SetFocus(hEdt1);

	m_history.clear();
	m_nHistoryIndex = 0;
	m_historyPending.clear();

	// ウィンドウを開くと同時に通信を開始し、閉じるまで使い回す。
	// 出力行はこのウィンドウへ WM_APP_AI_LINE としてポストされる。
	AddLine(XgIsUserJapanese() ? L"[システム] AI ヘルパーを起動しています..." : L"[System] Starting the AI helper...");
	Start(hwnd);

	// 前回の位置・サイズが保存されていれば、それを尊重して復元する。
	// （CW_USEDEFAULTのままだとMoveWindowには渡せないため、保存値がある場合のみ移動する）
	m_bGuiReady = true;
	if (m_nX != CW_USEDEFAULT && m_nY != CW_USEDEFAULT &&
		m_nCX != CW_USEDEFAULT && m_nCY != CW_USEDEFAULT)
	{
		MoveWindow(hwnd, m_nX, m_nY, m_nCX, m_nCY, TRUE);
		PostMessageW(hwnd, DM_REPOSITION, 0, 0);
	}

	return FALSE;
}

// 通常状態(最大化・最小化でない)のウィンドウ矩形を記録する。
static void RememberRect(HWND hwnd, INT& x, INT& y, INT& cx, INT& cy) {
	if (!hwnd || IsZoomed(hwnd) || IsIconic(hwnd))
		return;
	RECT rc;
	GetWindowRect(hwnd, &rc);
	x = rc.left;
	y = rc.top;
	cx = rc.right - rc.left;
	cy = rc.bottom - rc.top;
}

// WM_MOVE
void MAIHelper::OnMove(HWND hwnd) {
	if (!m_bGuiReady || m_bDocked)
		return;

	RememberRect(hwnd, m_nX, m_nY, m_nCX, m_nCY);
}

// WM_SIZE
void MAIHelper::OnSize(HWND hwnd) {
	if (!m_bGuiReady)
		return;

	// サイズに合わせてダイアログ項目のレイアウト修正。
	ApplyLayout(hwnd);

	// ドッキング中はフローティング用の位置・サイズを上書きしない。
	if (!m_bDocked)
		RememberRect(hwnd, m_nX, m_nY, m_nCX, m_nCY);
}

// IDOK（Enterボタン）
void MAIHelper::OnOK(HWND hwnd) {
	MStringW text = GetEditTextDynamic(GetDlgItem(hwnd, edt1));
	if (!text.empty()) {
		AskQuestion(text.c_str());
		AddToHistory(text);
		SetDlgItemTextW(hwnd, edt1, L"");
	}
}

// WM_DESTROY
void MAIHelper::OnDestroy() {
	Stop();
	m_bGuiReady = false;
	DestroyDockPreview();
	DestroyDockControls();
	m_hwnd = nullptr;
	m_outputBuffer.clear();

	// 送信履歴もクリアする
	m_history.clear();
	m_nHistoryIndex = 0;
	m_historyPending.clear();

	if (m_hFont) {
		DeleteObject(m_hFont);
		m_hFont = nullptr;
	}
	if (m_hbmFairy) {
		DeleteObject(m_hbmFairy);
		m_hbmFairy = nullptr;
	}

	// ドッキング中に破棄されたらメインのレイアウトを更新する。
	if (m_bDocked && m_hwndOwner && ::IsWindow(m_hwndOwner))
		::PostMessageW(m_hwndOwner, WM_SIZE, 0, 0);

	::SetForegroundWindow(xg_hMainWnd);

	// ツールバーUIを更新。
	::PostMessageW(m_hwndOwner, WM_COMMAND, 0, 0);
}

// ---------------------------------------------------------------------------
// ドッキング（上/下）
// ---------------------------------------------------------------------------

namespace {
enum XG_AIHELPER_DOCK_TEXT {
	XG_AIHELPER_DOCK_TEXT_RESTORE, XG_AIHELPER_DOCK_TEXT_CLOSE,
	XG_AIHELPER_DOCK_TEXT_RESTORE_MENU, XG_AIHELPER_DOCK_TEXT_CLOSE_MENU,
	XG_AIHELPER_DOCK_TEXT_DOCK_TOP, XG_AIHELPER_DOCK_TEXT_DOCK_BOTTOM,
};
static LPCWSTR XgAIHelperDockText(XG_AIHELPER_DOCK_TEXT kind) {
	const bool ja = XgIsUserJapanese();
	switch (kind) {
	case XG_AIHELPER_DOCK_TEXT_RESTORE:      return ja ? L"ウィンドウに戻す" : L"Restore to window";
	case XG_AIHELPER_DOCK_TEXT_CLOSE:        return ja ? L"閉じる" : L"Close";
	case XG_AIHELPER_DOCK_TEXT_RESTORE_MENU: return ja ? L"ウィンドウに戻す(&W)" : L"Restore to &window";
	case XG_AIHELPER_DOCK_TEXT_CLOSE_MENU:   return ja ? L"閉じる(&C)" : L"&Close";
	case XG_AIHELPER_DOCK_TEXT_DOCK_TOP:     return ja ? L"上にドッキング(&T)" : L"Dock to &top";
	case XG_AIHELPER_DOCK_TEXT_DOCK_BOTTOM:  return ja ? L"下にドッキング(&B)" : L"Dock to &bottom";
	}
	return L"";
}

static constexpr LPCWSTR XG_AIHELPER_DOCK_PREVIEW_CLASS = L"XgAIHelperDockPreview";

static LRESULT CALLBACK XgAIHelperDockPreviewWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	switch (uMsg) {
	case WM_ERASEBKGND:
		return TRUE;
	case WM_PAINT:
		{
			PAINTSTRUCT ps;
			HDC hdc = ::BeginPaint(hwnd, &ps);
			RECT rc;
			::GetClientRect(hwnd, &rc);
			HBRUSH hCheckerBrush = XgCreateCheckerBrush(2, RGB(64, 64, 64), RGB(200, 200, 200));
			::FillRect(hdc, &rc, hCheckerBrush);
			::DeleteObject(hCheckerBrush);
			::InflateRect(&rc, -5, -5);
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
} // namespace

BOOL MAIHelper::CreateDockControls(HWND hwnd) {
	if (m_hwndDockFloatButton || m_hwndDockCloseButton)
		return TRUE;

	m_hwndDockFloatButton = ::CreateWindowExW(0, L"BUTTON", L"↗",
		WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
		0, 0, 0, 0, hwnd, HMENU(XG_AIHELPER_DOCK_FLOAT_ID), m_hInst, nullptr);
	m_hwndDockCloseButton = ::CreateWindowExW(0, L"BUTTON", L"×",
		WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
		0, 0, 0, 0, hwnd, HMENU(XG_AIHELPER_DOCK_CLOSE_ID), m_hInst, nullptr);
	m_hwndDockSplitter = ::CreateWindowExW(0, L"STATIC", nullptr,
		WS_CHILD | WS_VISIBLE | SS_WHITERECT | SS_NOTIFY,
		0, 0, 0, 0, m_hwndOwner, nullptr, m_hInst, nullptr);
	if (!m_hwndDockFloatButton || !m_hwndDockCloseButton || !m_hwndDockSplitter ||
		!::SetWindowSubclass(m_hwndDockSplitter, DockSplitterProc, 1, DWORD_PTR(this))) {
		DestroyDockControls();
		return FALSE;
	}
	::SetWindowSubclass(m_hwndDockFloatButton, DockButtonProc, 2, DWORD_PTR(this));
	::SetWindowSubclass(m_hwndDockCloseButton, DockButtonProc, 2, DWORD_PTR(this));
	CreateDockTooltip(hwnd);

	HFONT hFont = HFONT(::GetStockObject(DEFAULT_GUI_FONT));
	::SendMessageW(m_hwndDockFloatButton, WM_SETFONT, WPARAM(hFont), TRUE);
	::SendMessageW(m_hwndDockCloseButton, WM_SETFONT, WPARAM(hFont), TRUE);
	return TRUE;
}

void MAIHelper::DestroyDockControls() {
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

BOOL MAIHelper::CreateDockTooltip(HWND hwnd) {
	if (m_hwndDockTooltip)
		return TRUE;
	m_hwndDockTooltip = ::CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
		WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
		CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
		hwnd, nullptr, m_hInst, nullptr);
	if (!m_hwndDockTooltip)
		return FALSE;

	m_strDockFloatTip = XgAIHelperDockText(XG_AIHELPER_DOCK_TEXT_RESTORE);
	m_strDockCloseTip = XgAIHelperDockText(XG_AIHELPER_DOCK_TEXT_CLOSE);

	auto addTool = [&](HWND hwndBtn, MStringW& text) {
		TOOLINFOW ti = { sizeof(ti) };
		ti.uFlags = TTF_IDISHWND;
		ti.hwnd = hwnd;
		ti.uId = UINT_PTR(hwndBtn);
		ti.lpszText = const_cast<LPWSTR>(text.c_str());
		::SendMessageW(m_hwndDockTooltip, TTM_ADDTOOLW, 0, LPARAM(&ti));
	};
	addTool(m_hwndDockFloatButton, m_strDockFloatTip);
	addTool(m_hwndDockCloseButton, m_strDockCloseTip);
	return TRUE;
}

LRESULT CALLBACK MAIHelper::DockButtonProc(HWND hwnd, UINT uMsg, WPARAM wParam,
	LPARAM lParam, UINT_PTR id, DWORD_PTR refData)
{
	auto self = reinterpret_cast<MAIHelper*>(refData);
	switch (uMsg) {
	case WM_GETDLGCODE:
		// IsDialogMessage が Tab を先に処理しないよう、こちらで受け取る。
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

LRESULT CALLBACK MAIHelper::OkButtonProc(HWND hwnd, UINT uMsg, WPARAM wParam,
	LPARAM lParam, UINT_PTR id, DWORD_PTR refData)
{
	auto self = reinterpret_cast<MAIHelper*>(refData);
	switch (uMsg) {
	case WM_GETDLGCODE:
		if (self && self->m_bDocked)
			return ::DefSubclassProc(hwnd, uMsg, wParam, lParam) | DLGC_WANTTAB;
		break;
	case WM_CHAR:
		if (self && self->m_bDocked && wParam == L'\t')
			return 0;
		break;
	case WM_KEYDOWN:
		if (self && self->m_bDocked && wParam == VK_TAB) {
			self->MoveTabFocus(hwnd, ::GetAsyncKeyState(VK_SHIFT) < 0);
			return 0;
		}
		if (self && wParam == VK_F6) {
			::SendMessageW(xg_hMainWnd, WM_COMMAND,
				(::GetAsyncKeyState(VK_SHIFT) < 0) ? ID_PANEPREV : ID_PANENEXT, 0);
			return 0;
		}
		break;
	case WM_NCDESTROY:
		::RemoveWindowSubclass(hwnd, OkButtonProc, id);
		break;
	}
	return ::DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

void MAIHelper::GetTabOrder(std::vector<HWND>& order) const {
	// 内容コントロールのみ（ヘッダーのフロート／閉じるはマウス・メニュー操作用）。
	order.clear();
	auto add = [&order](HWND hwndCtrl) {
		if (hwndCtrl && ::IsWindow(hwndCtrl) && ::IsWindowVisible(hwndCtrl) &&
			::IsWindowEnabled(hwndCtrl))
			order.push_back(hwndCtrl);
	};
	if (m_hwnd) {
		add(::GetDlgItem(m_hwnd, edt1));
		add(::GetDlgItem(m_hwnd, IDOK));
	}
}

void MAIHelper::MoveTabFocus(HWND hwndCur, BOOL bBack) {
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
		// ドッキング中は端から次／前のドッキングペインへ。
		// フローティングの他ウィンドウには移動しない。
		if (m_bDocked &&
			((!bBack && cur == n - 1) || (bBack && cur == 0)))
		{
			::SendMessageW(xg_hMainWnd, XGWM_CYCLE_DOCKED_FOCUS, bBack ? 1 : 0, 0);
			return;
		}
		index = bBack ? ((cur + n - 1) % n) : ((cur + 1) % n);
	}
	HWND hwndNext = order[index];
	if (hwndNext == hwndCur)
		return;
	if (hwndNext == ::GetDlgItem(m_hwnd, edt1))
		::SendMessageW(hwndNext, EM_SETSEL, 0, -1);
	::SetFocus(hwndNext);
}

BOOL MAIHelper::FocusEdge(BOOL bLast) {
	// 順方向は入力欄、逆方向は送信。失敗時は候補を順に試しフォーカス消失を防ぐ。
	if (!m_hwnd || !::IsWindow(m_hwnd))
		return FALSE;
	std::vector<HWND> order;
	GetTabOrder(order);
	if (order.empty())
		return FALSE;
	if (!::IsWindowVisible(m_hwnd))
		::ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
	if (!m_bDocked)
		::SetForegroundWindow(m_hwnd);

	const size_t n = order.size();
	for (size_t k = 0; k < n; ++k) {
		const size_t idx = bLast ? (n - 1 - k) : k;
		HWND hwndTarget = order[idx];
		if (!hwndTarget || !::IsWindow(hwndTarget))
			continue;
		if (hwndTarget == ::GetDlgItem(m_hwnd, edt1))
			::SendMessageW(hwndTarget, EM_SETSEL, 0, -1);
		::SetFocus(hwndTarget);
		if (::GetFocus() == hwndTarget)
			return TRUE;
	}
	if (!m_bDocked)
		::SetForegroundWindow(m_hwnd);
	::SetFocus(m_hwnd);
	return ::GetFocus() == m_hwnd;
}

void MAIHelper::DrawDockButton(const DRAWITEMSTRUCT* pdis) {
	const BOOL bClose = (pdis->CtlID == UINT(XG_AIHELPER_DOCK_CLOSE_ID));
	const BOOL bHot = (m_hwndDockHot == pdis->hwndItem);
	const BOOL bPressed = !!(pdis->itemState & ODS_SELECTED);
	HDC hdc = pdis->hDC;
	RECT rc = pdis->rcItem;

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

	if ((pdis->itemState & ODS_FOCUS) && !(pdis->itemState & ODS_NOFOCUSRECT)) {
		RECT rcFocus = pdis->rcItem;
		::InflateRect(&rcFocus, -3, -3);
		::DrawFocusRect(hdc, &rcFocus);
	}
}

void MAIHelper::ShowDockContextMenu(INT x, INT y) {
	HMENU hMenu = ::CreatePopupMenu();
	if (!hMenu)
		return;
	::AppendMenuW(hMenu, MF_STRING, XG_AIHELPER_DOCK_FLOAT_ID, XgAIHelperDockText(XG_AIHELPER_DOCK_TEXT_RESTORE_MENU));
	::AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	::AppendMenuW(hMenu, MF_STRING, XG_AIHELPER_DOCK_CLOSE_ID, XgAIHelperDockText(XG_AIHELPER_DOCK_TEXT_CLOSE_MENU));

	const UINT nCmd = ::TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_RETURNCMD,
		x, y, 0, m_hwnd, nullptr);
	::DestroyMenu(hMenu);
	::PostMessageW(m_hwnd, WM_NULL, 0, 0);
	if (nCmd)
		::PostMessageW(m_hwnd, WM_COMMAND, nCmd, 0);
}

void MAIHelper::UpdateSystemMenu() {
	if (!m_hwnd || m_bDocked)
		return;
	HMENU hSysMenu = ::GetSystemMenu(m_hwnd, FALSE);
	if (!hSysMenu)
		return;

	const UINT uEnable = (m_hwndOwner && ::IsWindow(m_hwndOwner)) ? MF_ENABLED : MF_GRAYED;
	if (::GetMenuState(hSysMenu, XG_AIHELPER_SC_DOCK_TOP, MF_BYCOMMAND) == UINT(-1)) {
		::InsertMenuW(hSysMenu, SC_CLOSE, MF_BYCOMMAND | MF_STRING | uEnable,
			XG_AIHELPER_SC_DOCK_TOP, XgAIHelperDockText(XG_AIHELPER_DOCK_TEXT_DOCK_TOP));
		::InsertMenuW(hSysMenu, SC_CLOSE, MF_BYCOMMAND | MF_STRING | uEnable,
			XG_AIHELPER_SC_DOCK_BOTTOM, XgAIHelperDockText(XG_AIHELPER_DOCK_TEXT_DOCK_BOTTOM));
		::InsertMenuW(hSysMenu, SC_CLOSE, MF_BYCOMMAND | MF_SEPARATOR, 0, nullptr);
	} else {
		::EnableMenuItem(hSysMenu, XG_AIHELPER_SC_DOCK_TOP, MF_BYCOMMAND | uEnable);
		::EnableMenuItem(hSysMenu, XG_AIHELPER_SC_DOCK_BOTTOM, MF_BYCOMMAND | uEnable);
	}
}

// メインウィンドウの「コンテンツ領域」(ツールバー下〜ステータスバー上)を
// オーナークライアント座標で返す。OnSize と同じ基準。
static void GetMainContentRect(const MMainWnd& main, HWND hwndOwner, RECT& rcContent) {
	::GetClientRect(hwndOwner, &rcContent);
	if (main.m_bShowToolBar && main.m_hToolBar && ::IsWindow(main.m_hToolBar)) {
		RECT rcTB;
		::GetWindowRect(main.m_hToolBar, &rcTB);
		rcContent.top += (rcTB.bottom - rcTB.top);
	}
	if (main.m_bShowStatusBar && main.m_hStatusBar && ::IsWindow(main.m_hStatusBar)) {
		RECT rcSB;
		::GetWindowRect(main.m_hStatusBar, &rcSB);
		rcContent.bottom -= (rcSB.bottom - rcSB.top);
	}
	if (rcContent.bottom < rcContent.top)
		rcContent.bottom = rcContent.top;
}

void MAIHelper::PaintDockHeader(HWND hwnd) {
	PAINTSTRUCT ps;
	HDC hdc = ::BeginPaint(hwnd, &ps);
	RECT rcClient;
	::GetClientRect(hwnd, &rcClient);
	// ダイアログ相当の背景色でクライアント全体を塗り、未描画領域のゴミを消す。
	::FillRect(hdc, &ps.rcPaint, ::GetSysColorBrush(COLOR_BTNFACE));
	if (m_bDocked && ps.rcPaint.top < XG_AIHELPER_DOCK_HEADER_HEIGHT) {
		RECT rcHeader = { 0, 0, rcClient.right, XG_AIHELPER_DOCK_HEADER_HEIGHT };
		::FillRect(hdc, &rcHeader, ::GetSysColorBrush(COLOR_BTNFACE));
		// ヘッダー下端に薄い区切り線。
		HPEN hPen = ::CreatePen(PS_SOLID, 1, ::GetSysColor(COLOR_3DSHADOW));
		HGDIOBJ hOld = ::SelectObject(hdc, hPen);
		::MoveToEx(hdc, 0, XG_AIHELPER_DOCK_HEADER_HEIGHT - 1, nullptr);
		::LineTo(hdc, rcClient.right, XG_AIHELPER_DOCK_HEADER_HEIGHT - 1);
		::SelectObject(hdc, hOld);
		::DeleteObject(hPen);
		::SetBkMode(hdc, TRANSPARENT);
		::SetTextColor(hdc, ::GetSysColor(COLOR_BTNTEXT));
		rcHeader.left = 8;
		rcHeader.right -= 60;
		const WCHAR* title = XgIsUserJapanese() ? L"AI ヘルパー コンソール" : L"AI Helper Console";
		::DrawTextW(hdc, title, -1, &rcHeader, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
	}
	::EndPaint(hwnd, &ps);
}

void MAIHelper::ResizeDockedPane(HWND hwndSplitter, LPARAM lParam) {
	POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
	::MapWindowPoints(hwndSplitter, m_hwndOwner, &pt, 1);
	RECT rcContent;
	GetMainContentRect(m_hMainWnd, m_hwndOwner, rcContent);
	const INT contentH = rcContent.bottom - rcContent.top;
	const INT maxHeight = (std::max)(XG_AIHELPER_DOCK_MIN_HEIGHT, (std::min)(4096,
		contentH - 128 - XG_AIHELPER_DOCK_SPLITTER_HEIGHT));
	const INT splitterY = pt.y - m_nSplitterDragOffset;
	const INT proposedHeight = m_bDockTop
		? INT(splitterY - rcContent.top)
		: INT(rcContent.bottom - splitterY - XG_AIHELPER_DOCK_SPLITTER_HEIGHT);
	m_nDockHeight = (std::max)(XG_AIHELPER_DOCK_MIN_HEIGHT, (std::min)(maxHeight, proposedHeight));
	::SendMessageW(m_hwndOwner, WM_SIZE, 0, 0);
}

LRESULT CALLBACK MAIHelper::DockSplitterProc(HWND hwnd, UINT uMsg, WPARAM wParam,
	LPARAM lParam, UINT_PTR id, DWORD_PTR refData)
{
	auto self = reinterpret_cast<MAIHelper*>(refData);
	switch (uMsg) {
	case WM_SETCURSOR:
		::SetCursor(::LoadCursorW(nullptr, IDC_SIZENS));
		return TRUE;
	case WM_LBUTTONDOWN:
		self->m_nSplitterDragOffset = GET_Y_LPARAM(lParam);
		self->m_bDockHeightDrag = TRUE;
		::SetCapture(hwnd);
		return 0;
	case WM_MOUSEMOVE:
		if (self->m_bDockHeightDrag) {
			self->ResizeDockedPane(hwnd, lParam);
			return 0;
		}
		break;
	case WM_LBUTTONUP:
		if (self->m_bDockHeightDrag) {
			self->ResizeDockedPane(hwnd, lParam);
			self->m_bDockHeightDrag = FALSE;
			::ReleaseCapture();
			return 0;
		}
		break;
	case WM_CANCELMODE:
		if (::GetCapture() == hwnd)
			::ReleaseCapture();
		self->m_bDockHeightDrag = FALSE;
		break;
	case WM_CAPTURECHANGED:
		self->m_bDockHeightDrag = FALSE;
		break;
	case WM_NCDESTROY:
		::RemoveWindowSubclass(hwnd, DockSplitterProc, id);
		break;
	}
	return ::DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

// 指定スタイルでの「外寸高さ - 客領域高さ」を返す。
static INT XgGetFrameExtraHeight(DWORD style, DWORD exStyle) {
	RECT rc = { 0, 0, 100, 100 };
	::AdjustWindowRectEx(&rc, style, FALSE, exStyle);
	return INT(rc.bottom - rc.top) - 100;
}

// フローティング時の外寸高さを、同じ中身の高さになるドッキング時の外寸高さに変換する。
// フローティングはタイトルバーと太枠、ドッキングは疑似ヘッダーと細い枠なので、
// 外寸をそのまま引き継ぐと中身の高さが変わってしまう。
static INT XgFloatToDockHeight(INT nFloatOuterHeight) {
	const INT floatExtra = XgGetFrameExtraHeight(
		WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, WS_EX_TOOLWINDOW);
	const INT dockExtra = XgGetFrameExtraHeight(WS_CHILD | WS_BORDER, 0);
	return nFloatOuterHeight - floatExtra + XG_AIHELPER_DOCK_HEADER_HEIGHT + dockExtra;
}

// ドッキング時の外寸高さを、同じ中身の高さになるフローティング時の外寸高さに変換する。
static INT XgDockToFloatHeight(INT nDockOuterHeight) {
	const INT floatExtra = XgGetFrameExtraHeight(
		WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, WS_EX_TOOLWINDOW);
	const INT dockExtra = XgGetFrameExtraHeight(WS_CHILD | WS_BORDER, 0);
	return nDockOuterHeight - dockExtra - XG_AIHELPER_DOCK_HEADER_HEIGHT + floatExtra;
}

INT MAIHelper::GetDockHeightFor(INT nFloatHeight) const {
	HWND hwndBase = m_hwndOwner;
	if (!hwndBase || !::IsWindow(hwndBase))
		return (std::max)(XG_AIHELPER_DOCK_MIN_HEIGHT, nFloatHeight);
	RECT rcContent;
	GetMainContentRect(m_hMainWnd, hwndBase, rcContent);
	const INT maxHeight = (std::max)(XG_AIHELPER_DOCK_MIN_HEIGHT,
		INT(rcContent.bottom - rcContent.top) - 128 - XG_AIHELPER_DOCK_SPLITTER_HEIGHT);
	return (std::max)(XG_AIHELPER_DOCK_MIN_HEIGHT, (std::min)(maxHeight, nFloatHeight));
}

INT MAIHelper::GetDockCandidate(const RECT& rcWindow, RECT& rcPreview) const {
	if (!m_hwndOwner || !::IsWindow(m_hwndOwner))
		return 0;

	// OnSize と同じコンテンツ領域を基準にする。
	// ヒントが左右ドック済みなら、ヒント側を除いた残り幅にプレビューを合わせる
	// （OnSize はヒント全高を優先し、AI は残り幅に収める）。
	RECT rcContentClient;
	GetMainContentRect(m_hMainWnd, m_hwndOwner, rcContentClient);
	if (m_hMainWnd.m_hCluesWnd && ::IsWindow(m_hMainWnd.m_hCluesWnd) &&
		m_hMainWnd.m_hCluesWnd.m_bDocked)
	{
		const INT availW = rcContentClient.right - rcContentClient.left;
		const INT splitterWidth = (std::min)(XG_CLUES_DOCK_SPLITTER_WIDTH,
			(std::max)(0, availW - 128));
		const INT dockWidth = (std::min)(m_hMainWnd.m_hCluesWnd.m_nDockWidth,
			(std::max)(0, availW - 128 - splitterWidth));
		if (m_hMainWnd.m_hCluesWnd.m_bDockLeft) {
			rcContentClient.left += dockWidth + splitterWidth;
		} else {
			rcContentClient.right -= dockWidth + splitterWidth;
		}
		if (rcContentClient.right < rcContentClient.left)
			rcContentClient.right = rcContentClient.left;
	}
	RECT rcContent = rcContentClient;
	::MapWindowPoints(m_hwndOwner, nullptr, (LPPOINT)&rcContent, 2);

	const INT contentH = rcContent.bottom - rcContent.top;
	const INT contentW = rcContent.right - rcContent.left;
	if (contentH <= 0 || contentW <= 0)
		return 0;
	const INT heightMax = (std::max)(0, contentH - 128 - XG_AIHELPER_DOCK_SPLITTER_HEIGHT);
	const INT height = (std::min)(GetDockHeightFor(XgFloatToDockHeight(INT(rcWindow.bottom - rcWindow.top))), heightMax);
	if (height <= 0)
		return 0;

	POINT pt;
	if (!::GetCursorPos(&pt))
		return 0;
	// 左右はプレビュー対象領域内（またはオーナー枠内）で判定。
	RECT rcOwnerScreen;
	::GetWindowRect(m_hwndOwner, &rcOwnerScreen);
	if (pt.x < rcOwnerScreen.left || pt.x > rcOwnerScreen.right)
		return 0;
	// ヒント側の帯にいるときは候補にしない（実際のドック先ではない）。
	if (pt.x < rcContent.left || pt.x > rcContent.right)
		return 0;

	INT dpi = 96;
	if (HDC hdc = ::GetDC(nullptr)) {
		dpi = ::GetDeviceCaps(hdc, LOGPIXELSY);
		::ReleaseDC(nullptr, hdc);
	}
	const INT band = (std::min)(::MulDiv(XG_AIHELPER_DOCK_SNAP_BAND, dpi, 96), contentH / 2);

	rcPreview = rcContent;
	// 上端吸着: コンテンツ上端から band 内、またはオーナー上辺より上でもオーナー内なら上。
	if (pt.y >= rcOwnerScreen.top && pt.y <= rcContent.top + band) {
		rcPreview.bottom = rcPreview.top + height;
		return -1; // top
	}
	// 下端吸着。
	if (pt.y <= rcOwnerScreen.bottom && pt.y >= rcContent.bottom - band) {
		rcPreview.top = rcPreview.bottom - height;
		return 1; // bottom
	}
	return 0;
}

BOOL MAIHelper::DrawDockPreview(const RECT& rcPreview) {
	WNDCLASSW wc = {};
	if (!::GetClassInfoW(m_hInst ? m_hInst : xg_hInstance, XG_AIHELPER_DOCK_PREVIEW_CLASS, &wc)) {
		wc.lpfnWndProc = XgAIHelperDockPreviewWndProc;
		wc.hInstance = m_hInst ? m_hInst : xg_hInstance;
		wc.hbrBackground = HBRUSH(::GetStockObject(BLACK_BRUSH));
		wc.lpszClassName = XG_AIHELPER_DOCK_PREVIEW_CLASS;
		if (!::RegisterClassW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
			return FALSE;
	}

	if (!m_hwndDockPreview) {
		m_hwndDockPreview = ::CreateWindowExW(
			WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
			XG_AIHELPER_DOCK_PREVIEW_CLASS, nullptr, WS_POPUP,
			rcPreview.left, rcPreview.top,
			rcPreview.right - rcPreview.left, rcPreview.bottom - rcPreview.top,
			m_hwnd, nullptr, m_hInst ? m_hInst : xg_hInstance, nullptr);
		if (!m_hwndDockPreview)
			return FALSE;
		if (!::SetLayeredWindowAttributes(m_hwndDockPreview, RGB(0, 0, 0), 0, LWA_COLORKEY)) {
			::DestroyWindow(m_hwndDockPreview);
			m_hwndDockPreview = nullptr;
			return FALSE;
		}
	}

	const BOOL positioned = ::SetWindowPos(m_hwndDockPreview, HWND_TOPMOST,
		rcPreview.left, rcPreview.top,
		rcPreview.right - rcPreview.left, rcPreview.bottom - rcPreview.top,
		SWP_NOACTIVATE | SWP_SHOWWINDOW);
	if (positioned)
		::InvalidateRect(m_hwndDockPreview, nullptr, TRUE);
	else
		::ShowWindow(m_hwndDockPreview, SW_HIDE);
	return positioned;
}

void MAIHelper::UpdateDockPreview(const RECT& rcWindow) {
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

void MAIHelper::DestroyDockPreview() {
	if (m_hwndDockPreview)
		::ShowWindow(m_hwndDockPreview, SW_HIDE);
	m_bDockPreviewVisible = FALSE;
}

BOOL MAIHelper::SetDocked(BOOL bDocked) {
	if (!m_hwnd || !!m_bDocked == !!bDocked)
		return TRUE;

	// 切替でフォーカスを持つボタンが破棄されることがあるので、覚えておく。
	const HWND hwndFocusOld = ::GetFocus();
	const BOOL bHadFocus = (hwndFocusOld &&
		(hwndFocusOld == m_hwnd || ::IsChild(m_hwnd, hwndFocusOld)));

	DestroyDockPreview();
	RECT rc;
	::GetWindowRect(m_hwnd, &rc);
	const LONG_PTR oldStyle = ::GetWindowLongPtrW(m_hwnd, GWL_STYLE);

	if (bDocked) {
		m_nX = rc.left;
		m_nY = rc.top;
		m_nCX = rc.right - rc.left;
		m_nCY = rc.bottom - rc.top;
		// 中身の高さを保ったままドッキング高さにする。
		m_nDockHeight = GetDockHeightFor(XgFloatToDockHeight(m_nCY));
		::SetWindowLongPtrW(m_hwnd, GWLP_HWNDPARENT, 0);
		::SetWindowLongPtrW(m_hwnd, GWL_STYLE,
			(oldStyle & ~(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | DS_MODALFRAME | DS_ABSALIGN)) |
			WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_BORDER);
		::SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE,
			::GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE) & ~(WS_EX_TOOLWINDOW | WS_EX_DLGMODALFRAME));
		::SetParent(m_hwnd, m_hwndOwner);
		m_bDocked = TRUE;
		if (!CreateDockControls(m_hwnd)) {
			SetDocked(FALSE);
			return FALSE;
		}
		::SetWindowPos(m_hwnd, nullptr, 0, 0, 0, m_nDockHeight,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOMOVE);
		if (m_hwndOwner && ::IsWindow(m_hwndOwner))
			::PostMessageW(m_hwndOwner, WM_SIZE, 0, 0);
	} else {
		// 横幅はドッキング中のコンテンツ全幅を使わない。
		// ドッキング時に保存したフローティング幅(m_nCX)を復元する。
		// 高さはスプリッタで調整したドック高さを、中身の高さを保ったまま引き継ぐ。
		if (m_nCX == CW_USEDEFAULT || m_nCX < 280)
			m_nCX = 480;
		m_nCY = (std::max)(XG_AIHELPER_DOCK_MIN_HEIGHT,
			XgDockToFloatHeight(INT(rc.bottom - rc.top)));
		DestroyDockControls();
		m_bDocked = FALSE;
		::SetWindowLongPtrW(m_hwnd, GWL_STYLE,
			(oldStyle & ~(WS_CHILD | WS_BORDER)) |
			WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN | WS_CLIPSIBLINGS);
		::SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE,
			::GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW);
		::SetParent(m_hwnd, nullptr);
		::SetWindowLongPtrW(m_hwnd, GWLP_HWNDPARENT, LONG_PTR(m_hwndOwner));
		{
			RECT rcFloat = { m_nX, m_nY, m_nX + m_nCX, m_nY + m_nCY };
			MONITORINFO mi = { sizeof(mi) };
			if (::GetMonitorInfoW(::MonitorFromRect(&rcFloat, MONITOR_DEFAULTTONEAREST), &mi)) {
				const RECT& rcWork = mi.rcWork;
				const INT workW = rcWork.right - rcWork.left;
				const INT workH = rcWork.bottom - rcWork.top;
				// 作業領域全体に広がらないよう、幅は作業領域の 2/3 までに抑える。
				const INT maxFloatW = (std::max)(280, workW * 2 / 3);
				m_nCX = (std::min)(m_nCX, maxFloatW);
				m_nCY = (std::min)(m_nCY, workH);
				if (m_nX == CW_USEDEFAULT) m_nX = rcWork.left + 40;
				if (m_nY == CW_USEDEFAULT) m_nY = rcWork.top + 40;
				m_nX = (std::max)(INT(rcWork.left), (std::min)(m_nX, INT(rcWork.right) - m_nCX));
				m_nY = (std::max)(INT(rcWork.top), (std::min)(m_nY, INT(rcWork.bottom) - m_nCY));
			}
		}
		::SetWindowPos(m_hwnd, nullptr, m_nX, m_nY, m_nCX, m_nCY,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
		UpdateSystemMenu();
		if (m_hwndOwner && ::IsWindow(m_hwndOwner))
			::PostMessageW(m_hwndOwner, WM_SIZE, 0, 0);
	}
	ApplyLayout(m_hwnd);
	::InvalidateRect(m_hwnd, nullptr, TRUE);

	// フォーカスが失われていれば戻す。元のコントロールが無ければ入力欄へ。
	if (bHadFocus && m_hwnd && ::IsWindow(m_hwnd)) {
		const HWND hwndNow = ::GetFocus();
		if (!hwndNow || (hwndNow != m_hwnd && !::IsChild(m_hwnd, hwndNow))) {
			if (hwndFocusOld && ::IsWindow(hwndFocusOld) &&
				(hwndFocusOld == m_hwnd || ::IsChild(m_hwnd, hwndFocusOld)))
			{
				::SetFocus(hwndFocusOld);
			} else {
				FocusEdge(FALSE);
			}
		}
	}
	return TRUE;
}

INT_PTR CALLBACK MAIHelper::DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
	if (uMsg == WM_INITDIALOG) // CreateDialogParamWのlParamでthisが渡される
		SetWindowLongPtrW(hwnd, DWLP_USER, lParam);
	MAIHelper* self = (MAIHelper*)GetWindowLongPtrW(hwnd, DWLP_USER);
	if (!self)
		return 0;

	switch (uMsg) {
	case WM_INITDIALOG:
		return self->OnInitDialog(hwnd);

	case WM_COMMAND:
		switch (LOWORD(wParam)) {
		case IDOK:
			self->OnOK(hwnd);
			break;
		case IDCANCEL: // Escキー
			self->CloseGUI();
			break;
		case XG_AIHELPER_DOCK_FLOAT_ID:
			self->SetDocked(FALSE);
			break;
		case XG_AIHELPER_DOCK_CLOSE_ID:
			self->CloseGUI();
			break;
		}
		return 0;

	case WM_MOVE:
		self->OnMove(hwnd);
		return 0;

	case WM_SIZE:
		self->OnSize(hwnd);
		return 0;

	case WM_DESTROY:
		self->OnDestroy();
		return 0;

	case WM_CLOSE:
		self->CloseGUI();
#ifdef HELPER_STANDALONE
		PostQuitMessage(0);
#endif
		return TRUE;

	case WM_GETMINMAXINFO:
		{
			LPMINMAXINFO lpmmi = (LPMINMAXINFO)lParam;
			lpmmi->ptMinTrackSize.x = 200;
			lpmmi->ptMinTrackSize.y = XG_AIHELPER_DOCK_MIN_HEIGHT;
		}
		return 0;

	case WM_MOUSEWHEEL:
		if (GetKeyState(VK_CONTROL) < 0) {
			short zDelta = GET_WHEEL_DELTA_WPARAM(wParam);
			self->OnZoom((zDelta > 0) ? +1 : -1);
			SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, 0);
			return TRUE;
		}
		return 0;

	case WM_APP_AI_LINE:
		self->OnLineMessage(lParam, wParam);
		return TRUE;

	case WM_CTLCOLORSTATIC: // lst1（読み取り専用）は黒背景・白文字
	case WM_CTLCOLOREDIT:
		if ((HWND)lParam == ::GetDlgItem(hwnd, lst1)) {
			HDC hdc = (HDC)wParam;
			::SetTextColor(hdc, RGB(255, 255, 255));
			::SetBkColor(hdc, RGB(0, 0, 0));
			return (INT_PTR)::GetStockObject(BLACK_BRUSH);
		}
		break;

	case WM_DRAWITEM:
		if (wParam == XG_AIHELPER_DOCK_FLOAT_ID || wParam == XG_AIHELPER_DOCK_CLOSE_ID) {
			self->DrawDockButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
			return TRUE;
		}
		break;

	case WM_PAINT:
		if (self->m_bDocked) {
			self->PaintDockHeader(hwnd);
			// BeginPaint/EndPaint 済み。子コントロールは各自描画する。
			return TRUE;
		}
		break;

	case WM_ERASEBKGND:
		if (self->m_bDocked)
			return TRUE;
		break;

	case WM_NCHITTEST:
		if (self->m_bDocked) {
			POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			::ScreenToClient(hwnd, &pt);
			RECT rcClient;
			::GetClientRect(hwnd, &rcClient);
			if (pt.y >= 0 && pt.y < XG_AIHELPER_DOCK_HEADER_HEIGHT &&
				pt.x >= 0 && pt.x < rcClient.right - 58)
			{
				::SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, HTCAPTION);
				return TRUE;
			}
		}
		break;

	case WM_NCLBUTTONDOWN:
		if (self->m_bDocked && wParam == HTCAPTION) {
			RECT rcDocked;
			::GetWindowRect(hwnd, &rcDocked);
			const INT cursorX = GET_X_LPARAM(lParam);
			const INT cursorY = GET_Y_LPARAM(lParam);
			if (!self->SetDocked(FALSE))
				return 0;
			const INT frame = ::GetSystemMetrics(SM_CXSIZEFRAME);
			const INT maxOffset = (std::max)(frame, self->m_nCX - frame -
				::GetSystemMetrics(SM_CXSMSIZE));
			const INT offsetX = (std::max)(frame, (std::min)(maxOffset,
				INT(cursorX - rcDocked.left)));
			const INT offsetY = ::GetSystemMetrics(SM_CYSIZEFRAME) +
				::GetSystemMetrics(SM_CYSMCAPTION) / 2;
			::SetWindowPos(hwnd, nullptr, cursorX - offsetX, cursorY - offsetY, 0, 0,
				SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
			self->m_bTitleDrag = TRUE;
			return ::DefWindowProcW(hwnd, uMsg, wParam, lParam);
		}
		if (!self->m_bDocked && wParam == HTCAPTION)
			self->m_bTitleDrag = TRUE;
		break;

	case WM_NCLBUTTONDBLCLK:
		if (wParam == HTCAPTION) {
			self->SetDocked(!self->m_bDocked);
			return 0;
		}
		break;

	case WM_NCRBUTTONUP:
		if (self->m_bDocked && wParam == HTCAPTION) {
			self->ShowDockContextMenu(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
			return 0;
		}
		break;

	case WM_MOVING:
		if (self->m_bTitleDrag && !self->m_bDocked && self->m_hwndOwner)
			self->UpdateDockPreview(*reinterpret_cast<const RECT*>(lParam));
		break;

	case WM_EXITSIZEMOVE:
		if (self->m_bTitleDrag && !self->m_bDocked && self->m_hwndOwner) {
			self->m_bTitleDrag = FALSE;
			self->DestroyDockPreview();
			RECT rcWnd, rcPreview;
			::GetWindowRect(hwnd, &rcWnd);
			const INT candidate = self->GetDockCandidate(rcWnd, rcPreview);
			if (candidate) {
				self->m_bDockTop = (candidate < 0);
				self->SetDocked(TRUE);
			} else {
				self->m_nX = rcWnd.left;
				self->m_nY = rcWnd.top;
				self->m_nCX = rcWnd.right - rcWnd.left;
				self->m_nCY = rcWnd.bottom - rcWnd.top;
			}
			return 0;
		}
		self->m_bTitleDrag = FALSE;
		self->DestroyDockPreview();
		break;

	case WM_SYSCOMMAND:
		switch (wParam & 0xFFF0) {
		case XG_AIHELPER_SC_DOCK_TOP:
		case XG_AIHELPER_SC_DOCK_BOTTOM:
			if (!self->m_bDocked && self->m_hwndOwner) {
				self->m_bDockTop = ((wParam & 0xFFF0) == XG_AIHELPER_SC_DOCK_TOP);
				self->SetDocked(TRUE);
			}
			return 0;
		}
		break;
	}
	return 0;
}

// AIヘルパーのウィンドウを開く。
BOOL MAIHelper::OpenGUI(HWND hwndOwner) {
	if (m_initialQuestion.empty())
		m_initialQuestion = MakeInitialQuestion();

	m_hwndOwner = hwndOwner;

	if (m_hwnd) {
		if (!m_bDocked)
			SetForegroundWindow(m_hwnd);
		else if (m_hwndOwner)
			::SetFocus(m_hwnd);
		return TRUE;
	}

	// DIALOGリソース IDD_AIHELPERCONSOLE からモードレスで作成する。
	// WM_INITDIALOG は作成中に DialogProc へ送られる(OnInitDialog)。
	const BOOL wantDocked = m_bDocked;
	m_bDocked = FALSE; // いったんフローティングで作成し、必要なら後でドッキングする。

	HWND hwnd = CreateDialogParamW(m_hInst, MAKEINTRESOURCEW(IDD_AIHELPERCONSOLE),
		hwndOwner, DialogProc, (LPARAM)this);
	if (!hwnd)
		return FALSE;

	// 中央揃え。前回の位置・サイズが保存されている場合はそれを尊重し、
	// ここでの中央寄せは初回起動時（保存値が無い場合）のみ行う。
	if (m_nX == CW_USEDEFAULT || m_nY == CW_USEDEFAULT ||
		m_nCX == CW_USEDEFAULT || m_nCY == CW_USEDEFAULT)
	{
		CenterOnOwner(hwnd, hwndOwner);
	} else if (m_nX != CW_USEDEFAULT && m_nY != CW_USEDEFAULT &&
		m_nCX != CW_USEDEFAULT && m_nCY != CW_USEDEFAULT)
	{
		::MoveWindow(hwnd, m_nX, m_nY, m_nCX, m_nCY, TRUE);
	}

	UpdateSystemMenu();

	if (wantDocked && hwndOwner) {
		SetDocked(TRUE);
	} else {
		PostMessageW(hwnd, DM_REPOSITION, 0, 0);
		ShowWindow(hwnd, SW_SHOWNOACTIVATE);
		UpdateWindow(hwnd);
	}

	return TRUE;
}

// AIヘルパーのウィンドウを閉じる。
void MAIHelper::CloseGUI(BOOL bRestoreFocus) {
	if (!m_hwnd)
		return;
	HWND hwnd = m_hwnd;
	const BOOL wasDocked = m_bDocked;
	HWND hwndOwner = m_hwndOwner;
	const HWND hwndFocus = ::GetFocus();
	const BOOL bHadFocus = (bRestoreFocus && hwndFocus &&
		(hwndFocus == hwnd || ::IsChild(hwnd, hwndFocus)));
	Stop();
	DestroyWindow(hwnd); // WM_DESTROY → OnDestroy
	if (wasDocked && hwndOwner && ::IsWindow(hwndOwner))
		::PostMessageW(hwndOwner, WM_SIZE, 0, 0);
	// ドッキング中の子が消えるとフォーカスがNULLになるので、オーナーへ戻す。
	if (bHadFocus && hwndOwner && ::IsWindow(hwndOwner) && !::GetFocus())
		::SetFocus(hwndOwner);
}

#endif // !MAIHELPER_NO_GUI
