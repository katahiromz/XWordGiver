// MAIHelper.h --- XWordGiver AI Helper (pure C++ / WinHTTP, optional GUI)
// Author: katahiromz + Grok
// License: MIT
//
// AIHelper.cpp(GUI)と AIHelper2.cpp(WinHTTPクライアント)を1つにまとめたクラス。
//
//  * コア部分(プロバイダー設定・履歴・HTTP通信・プロンプト・コマンド解析)は
//    GUIに一切依存しない。
//  * GUI(AIヘルパー コンソール ウィンドウ)は任意。
//      - コンパイル時: MAIHELPER_NO_GUI を定義するとGUIコードがすべて除外される。
//      - 実行時    : SetUseGUI(FALSE) でGUIを使わずに動作する。
//  * GUIを使わない場合、AIの出力行は SetLineCallback() で登録した関数へ渡される
//    (ワーカースレッドから呼ばれる)。未設定ならconuni経由でコンソールへ出力する。
//    同期的に使いたいなら AskSync() を使う。
//  * 文字列はすべて MStringW (xwg.h) を使う。
#pragma once

#include "xwg.h"
#include "conuni.h"   // コンソール出力(PrintfW等)
#include <windows.h>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#ifndef MAIHELPER_NO_GUI
	#include "MResizable.h"
#endif

#define MAX_PROMPT_TEXT 6000 /* プロンプトの最大長+1 */

// プロンプトの種類。
enum PROMPT_TYPE {
	PROMPT_TYPE_INITIAL = 0,
	PROMPT_TYPE_GENERATE_CLUE,
	PROMPT_TYPE_GENERATE_CLUES_ALL,
	PROMPT_TYPE_EXPLAIN_CLUE,
	PROMPT_TYPE_CHECK_QUALITY_OF_ALL_CLUES,
	PROMPT_TYPE_JUDGE_SEASON,
	PROMPT_TYPE_JUDGE_THEME,
	PROMPT_TYPE_CUSTOM_PROMPT_1,
	PROMPT_TYPE_CUSTOM_PROMPT_2,
	PROMPT_TYPE_MAX,
};

// テーマ付きクロスワード作成パイプラインの状態（アプリ側ステートマシン）。
enum class ThemePipelineState : INT {
	Idle = 0,
	DictSet,     // 盤面生成用の辞書切り替え（アプリが直接実行、AI待ちなし）
	ThemeSet,    // テーマタグ設定待ち
	Generate,    // 盤面生成／補完待ち
	ClueRegen,   // カギ再生成待ち
	MarkSelect,  // 二重マス単語選択待ち
	Verify,      // テーマ適合確認
	NumCro,      // ナンクロ化（完成盤を数字クロスに）
	MarkDictSet, // 二重マス用の辞書切り替え（アプリが直接実行、AI待ちなし）
	SkeletonGen, // スケルトン用単語リスト→G4 待ち（AIが単語を考案）
	Done,
	Failed
};

// パイプラインで切り替える辞書の種類。
enum class PipelineDictKind : INT {
	Current = 0, // 指定なし（現在の辞書を使う）
	Kana,        // カナの辞書
	Kanji,       // 漢字の辞書
	English,     // 英語の辞書
	Japanese,    // 日本語（現在がカナ／漢字／四字熟語ならそのまま、そうでなければカナ）
	Yoji,        // 四字熟語の辞書
};

// パイプライン実行コンテキスト。
struct ThemePipeline {
	ThemePipelineState state = ThemePipelineState::Idle;
	MStringW theme;                  // ユーザーが希望したテーマ（「冬」「猫」など）
	INT      generateRetries = 0;
	INT      maxGenerateRetries = 2;
	BOOL     allowNoMark = TRUE;     // 二重マス候補が無くても完了を許す
	BOOL     wantNumCro = FALSE;     // 完成後にナンクロ化する
	BOOL     wantSave = FALSE;       // 完成後に連番保存する（明示、または繰り返し時）
	BOOL     wantComplete = FALSE;  // 現盤面をテーマタグ付きで G2 補完
	BOOL     userCancelled = FALSE;
	INT      clueCommandsApplied = 0; // ClueRegen 中に適用したカギコマンド数
	INT      wantCols = 0;           // 指定サイズ（0=未指定）
	INT      wantRows = 0;
	INT      repeatTotal = 1;        // 何問作るか（1=1回のみ）
	INT      repeatIndex = 0;        // 現在何問目か（0始まり）
	PipelineDictKind dictKind = PipelineDictKind::Current;     // 盤面生成に使う辞書の種類
	PipelineDictKind markDictKind = PipelineDictKind::Current; // 二重マスに使う辞書の種類
	MStringW boardDictFile;          // 盤面生成に使った辞書のファイル名（繰り返し・終了時に戻す）
	BOOL     wantSkeleton = FALSE;   // スケルトン経路（G4）。辞書不要
	BOOL     wantMark = FALSE;       // 完成後に二重マスを設定する
	INT      wantWordCount = 0;      // スケルトン用の希望単語数（0=未指定→約10）
	// 配置→補完のあとカギ／二重マスへ進む（テーマパイプライン外フォローアップ）
	BOOL     placeFollowup = FALSE;
	BOOL     placeWantClues = FALSE;
	BOOL     placeWantHardClues = FALSE;
	BOOL     placeWantMark = FALSE;
};

// ワーカースレッドからウィンドウ(GUIまたは通知先)へ1行を渡すためのメッセージ。
// (LPARAMはnewしたPWSTR。WPARAMが1なら質問のエコー行で、AIの出力ではないので
// コマンド解析の対象にしない。受け取った側で OnLineMessage に両方を渡すこと)
#define WM_APP_AI_LINE  (WM_APP + 1)

class MMainWnd;

class MAIHelper {
public:
	// 1行の出力を受け取るコールバック。
	using LineCallback = std::function<void(const MStringW&)>;

	// プロバイダー接続設定(AIModels.datのPROVIDER_INFO)。
	struct ProviderInfo {
		 MStringW envKey;        // 空ならAPIキー不要(ローカルAI等)
		 MStringW host;
		 WORD     port = 443;
		 MStringW path;
		 bool isOpenAICompat = false;
		 bool isClaude = false;
		 bool isGemini = false;
		 bool useHttps = true;
	};

	struct Session; // 内部用(ワーカースレッドと共有する状態)

	// ---- 設定(旧グローバル変数) ----
	MStringW     m_provider = L"google";
	MStringW     m_model = L"gemini-3.5-flash-lite";
	MStringW     m_initialQuestion;
	MStringListW m_promptMapping;
	HINSTANCE    m_hInst = nullptr;     // GUIで使うリソースのインスタンス
	INT m_nFontPointSize = 11;          // GUIのフォントサイズ(m_lfAIHelper.lfHeightから決まる。Ctrl+ホイールで変更)
	INT m_nX = CW_USEDEFAULT;           // GUIの位置とサイズ
	INT m_nY = CW_USEDEFAULT;
	INT m_nCX = CW_USEDEFAULT;
	INT m_nCY = CW_USEDEFAULT;
	std::unordered_map<MStringW, MStringListW> m_knownModels;
	MStringListW m_knownProviders;

	MMainWnd& m_hMainWnd;
	BOOL& m_bSolved;
	MBoard& m_board;
	MBoard& m_solution;
	MBoardDisplay& m_display;

	MAIHelper(MMainWnd& hMainWnd);
	~MAIHelper();
	MAIHelper(const MAIHelper&) = delete;
	MAIHelper& operator=(const MAIHelper&) = delete;

	//////////////////////////////////////////////////////////////////////
	// コア(GUI非依存)

	// 通信セッションを開始する。AIModels.datを読み込み、履歴を空にする。
	// hwndNotify が指定されると、出力行は WM_APP_AI_LINE としてそのウィンドウへ
	// ポストされる(受け取り側は OnLineMessage を呼ぶ)。nullptr なら
	// SetLineCallback() のコールバックへ直接渡される。
	BOOL Start(HWND hwndNotify = nullptr);
	void Stop();
	bool IsRunning() const;

	// プロバイダー接続設定を AIModels.dat から読み込む。Start が自動的に呼ぶ。
	BOOL LoadProviders();

	void Reset();

	// 出力行を受け取るコールバックを登録する(Startの前に設定すること)。
	void SetLineCallback(LineCallback cb) { m_lineCallback = std::move(cb); }
	// 出力行を conuni (PrintfW) でコンソールへ出力する。
	// GUIなしで動かすとき、コールバック未設定ならこれが自動的に使われる。
	static void ConsoleLineCallback(const MStringW& line);
	void UseConsoleOutput() { SetLineCallback(ConsoleLineCallback); }

	// 質問を非同期に送る(加工なし)。
	// echo が空でなければ、この質問の順番が来た時点(先行する質問の回答が出力された後)に
	// その行を出力する。
	void Ask(const MStringW& text, const MStringW& echo = MStringW());
	// 質問を送って回答を待つ(履歴は共有される)。GUIなしのツール向け。
	bool AskSync(const MStringW& text, MStringW& answer, MStringW& err);
	// 現在のプロバイダーの会話履歴を消す。
	void ResetHistory();

	// 入力欄からの質問を処理する。...
	// bAllowCommands が FALSE なら、text 内の「[[An:XXX]]」をシステムコマンドとして
	// 扱わず、そのままAIへの質問として送る(プロンプトのテンプレート用)。
	void AskQuestion(PCWSTR text, BOOL bAllowCommands = TRUE);

	// 1行を出力する(GUIのリスト、およびコールバック)。(*...*)タグは除去される。
	void AddLine(const MStringW& line);
	// WM_APP_AI_LINE を受け取ったときの処理(lParamを引き取って解放する)。
	void OnLineMessage(LPARAM lParam, WPARAM wParam = 0);
	// 溜まった出力に含まれるシステムコマンドを今すぐ実行する。
	void FlushOutput();

	// AIModels.datの情報。
	BOOL GetAIModels(PCWSTR provider, MStringListW& models);
	BOOL GetAIProviders(MStringListW& providers);

	//////////////////////////////////////////////////////////////////////
	// プロンプト

	static MStringW GetPromptName(PROMPT_TYPE iPrompt);
	MStringW GetPromptString(PROMPT_TYPE iPrompt, const MStringW& clue_name) const;
	void SetPromptString(PROMPT_TYPE iPrompt, const MStringW& str);
	static void ResetPrompts(MStringListW& prompt_mapping);
	static MStringW GetClueName(INT nNumber, BOOL bDown);

	// 初期質問、盤面の状態報告。
	MStringW MakeInitialQuestion() const;
	MStringW GetAIStatus();
	MStringW GetAIPreText();

	// 「[[An:XXX]]」形式のシステムコマンドを解析して盤面・カギに反映する。
	// 1行に複数のコマンドがあってもすべて順に実行する。
	// pnExecuted / pnFailed が非nullなら、実行を試みた件数と失敗した件数を返す。
	void ParseAndApplyCommands(PCWSTR pszLine, INT* pnExecuted = nullptr, INT* pnFailed = nullptr);

	//////////////////////////////////////////////////////////////////////
	// アプリ向けの操作(GUIが有効ならウィンドウを開き、無効なら直接送る)

	BOOL GenerateClue(INT nNumber, BOOL bDown);
	void RegenerateCluesAll();
	BOOL ExplainClue(INT nNumber, BOOL bDown);
	void CheckQualityOfAllClues();
	void JudgeSeason();
	void JudgeTheme();
	void CustomPrompt(INT type, const MStringW& clue_name);

	//////////////////////////////////////////////////////////////////////
	// テーマパイプライン（任意テーマの多段階生成）

	// テーマ付き作成を開始する（例: theme = L"冬"）。既に動作中なら再開始する。
	// wantCols/wantRows がともに有効範囲なら G1 でそのサイズを使う（0=未指定）。
	// wantSave が TRUE なら完成後に NumberingSave する。
	// repeatCount>1 なら同じ設定で繰り返し（各回の破棄前に必ず保存）。
	// dictKind は盤面生成前に切り替える辞書、markDictKind は二重マス設定前に切り替える辞書
	// （Current なら切り替えず、現在の辞書を使う）。
	BOOL StartThemePipeline(const MStringW& theme, INT wantCols = 0, INT wantRows = 0,
	                        BOOL wantSave = FALSE, INT repeatCount = 1,
	                        PipelineDictKind dictKind = PipelineDictKind::Current,
	                        PipelineDictKind markDictKind = PipelineDictKind::Current,
	                        BOOL wantComplete = FALSE);
	// スケルトン経路: AIが単語考案→G4→必要なら公式候補から二重マス。
	BOOL StartSkeletonPipeline(const MStringW& theme, INT wantWordCount = 0,
	                           BOOL wantMark = FALSE, BOOL wantSave = FALSE,
	                           INT repeatCount = 1,
	                           PipelineDictKind markDictKind = PipelineDictKind::Current);
	// ユーザー中止。
	void CancelThemePipeline();
	// パイプラインが Idle / Done / Failed 以外なら TRUE。
	BOOL IsPipelineActive() const;
	// コマンド適用結果を通知する。
	// gNumber: GenerateByAI の番号 (0..6)。カギコマンドなら -1。
	// clueCount: カギをまとめて適用した件数（gNumber==-1 のとき有効）。
	// 生成完了は MMainWnd 側の成功パスからも呼ぶこと。
	void OnPipelineCommandResult(BOOL success, INT gNumber, INT clueCount = 0);
	// GetAIStatus 用の1行（状態が Idle なら空）。
	MStringW GetPipelineStatusText() const;

	ThemePipeline m_pipeline;

	//////////////////////////////////////////////////////////////////////
	// GUI(任意)

	void SetUseGUI(BOOL bUse) { m_bUseGUI = bUse; }
	BOOL GetUseGUI() const { return m_bUseGUI; }
#ifndef MAIHELPER_NO_GUI
	BOOL OpenGUI(HWND hwndOwner);   // 開く(既に開いていれば前面に出す)
	// bRestoreFocus: AIヘルパー内にフォーカスがあった場合、閉じた後にオーナーへフォーカスを戻す。
	void CloseGUI(BOOL bRestoreFocus = TRUE);
	HWND GetWindow() const { return m_hwnd; }
	// メインウィンドウへの上下ドッキング。
	BOOL SetDocked(BOOL bDocked);
	// Tab 巡回用: 先頭(bLast=FALSE)または末尾(bLast=TRUE)のコントロールへフォーカス。
	BOOL FocusEdge(BOOL bLast);
	BOOL m_bDocked = FALSE;
	BOOL m_bDockTop = FALSE;          // TRUE=上、FALSE=下
	INT  m_nDockHeight = 200;         // ドッキング時の高さ
	HWND m_hwndDockSplitter = nullptr;
	HWND m_hwndOwner = nullptr;
#else
	HWND GetWindow() const { return nullptr; }
	BOOL FocusEdge(BOOL /*bLast*/) { return FALSE; }
#endif

private:
	BOOL EnsureReady();
	MStringW GetAIStatus_ja();
	MStringW GetAIStatus_en();
	void ScheduleFlush();
	static void CALLBACK FlushTimerProc(HWND, UINT, UINT_PTR, DWORD);

	// テーマパイプライン内部
	void KickNextPipelineStep();
	void FailPipeline(const MStringW& reasonJa, const MStringW& reasonEn);
	void CompletePipeline(); // Done → 必要なら連番保存 → Idle
	static BOOL TryExtractThemeRequest(const MStringW& userText, MStringW& outTheme);
	static BOOL IsCancelRequest(const MStringW& userText);
	// 「10x10」「10×10」「サイズ 12*12」などから列・行を取る。成功時 TRUE。
	static BOOL TryParseBoardSize(const MStringW& text, INT& outCols, INT& outRows);
	// 「3つ」「5問」「3回」などから繰り返し回数を取る（1〜20）。取れなければ 1。
	static INT TryParseRepeatCount(const MStringW& text);
	// 「10個」「8語」などから単語数を取る。取れなければ 0。
	static INT TryParseWordCount(const MStringW& text);
	// スケルトン作成依頼なら TRUE。テーマ・二重マス希望・単語数を返す。
	static BOOL TryExtractSkeletonRequest(const MStringW& userText, MStringW& outTheme,
	                                      BOOL& outWantMark, INT& outWordCount);
	// 「漢字のクロスワード」「カナのナンクロ」「英語のクロスワード」「四字熟語の二重マス」などから
	// 辞書の種類を取り出す。text からは辞書指定の部分が取り除かれる（テーマ抽出に渡せる）。
	// [[P:START:テーマ;DICT=kanji;MARKDICT=yoji]] の形式も受け付ける。取れたら TRUE。
	static BOOL TryParseDictRequest(MStringW& text, PipelineDictKind& boardKind, PipelineDictKind& markKind);
	// 種類に合う辞書へ切り替える（見つからなければ現在の辞書のまま FALSE）。
	BOOL ApplyPipelineDict(PipelineDictKind kind, BOOL bForMark);
	// 盤面生成に使った辞書へ戻す。
	void RestoreBoardDict();

	BOOL                      m_bUseGUI = TRUE;
	std::shared_ptr<Session>  m_session;
	LineCallback              m_lineCallback;
	std::unordered_map<MStringW, ProviderInfo> m_providers;
	MStringW                  m_outputBuffer;
	UINT_PTR                  m_timerId = 0;

#ifndef MAIHELPER_NO_GUI
	HWND         m_hwnd = nullptr;
	bool         m_bGuiReady = false;   // OnInitDialog完了後にtrue
	HFONT        m_hFont = nullptr;
	HBITMAP      m_hbmFairy = nullptr;
	MStringListW m_history;         // 送信履歴(↑↓キーで辿る)
	size_t       m_nHistoryIndex = 0;
	MStringW     m_historyPending;

	// ドッキング用
	BOOL         m_bTitleDrag = FALSE;
	BOOL         m_bDockHeightDrag = FALSE;
	INT          m_nSplitterDragOffset = 0;
	HWND         m_hwndDockPreview = nullptr;
	BOOL         m_bDockPreviewVisible = FALSE;
	RECT         m_rcDockPreview = {};
	HWND         m_hwndDockFloatButton = nullptr;
	HWND         m_hwndDockCloseButton = nullptr;
	HWND         m_hwndDockTooltip = nullptr;
	HWND         m_hwndDockHot = nullptr;
	MStringW     m_strDockFloatTip;
	MStringW     m_strDockCloseTip;

	static LRESULT CALLBACK Edt1Proc(HWND, UINT, WPARAM, LPARAM);
	static LRESULT CALLBACK Lst1Proc(HWND, UINT, WPARAM, LPARAM);
	static INT_PTR CALLBACK DialogProc(HWND, UINT, WPARAM, LPARAM);
	static LRESULT CALLBACK DockButtonProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
	static LRESULT CALLBACK DockSplitterProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

	void InitControls(HWND hwnd);
	void ApplyLayout(HWND hwnd);
	HFONT CreateFont_(HWND hwnd, int nPointSize);
	void OnZoom(int nDelta);
	BOOL OnInitDialog(HWND hwnd);
	void OnMove(HWND hwnd);
	void OnSize(HWND hwnd);
	void OnOK(HWND hwnd);
	void OnDestroy();
	void AddToHistory(const MStringW& text);
	void HistoryGoBack(HWND hwndEdit);
	void HistoryGoForward(HWND hwndEdit);
	void AppendToList(const MStringW& line);

	BOOL CreateDockControls(HWND hwnd);
	void DestroyDockControls();
	BOOL CreateDockTooltip(HWND hwnd);
	void DrawDockButton(const DRAWITEMSTRUCT* pdis);
	void ShowDockContextMenu(INT x, INT y);
	void UpdateSystemMenu();
	void PaintDockHeader(HWND hwnd);
	void ResizeDockedPane(HWND hwndSplitter, LPARAM lParam);
	INT  GetDockHeightFor(INT nFloatHeight) const;
	INT  GetDockCandidate(const RECT& rcWindow, RECT& rcPreview) const;
	BOOL DrawDockPreview(const RECT& rcPreview);
	void UpdateDockPreview(const RECT& rcWindow);
	void DestroyDockPreview();
	void GetTabOrder(std::vector<HWND>& order) const;
	void MoveTabFocus(HWND hwndCur, BOOL bBack);
	static LRESULT CALLBACK OkButtonProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
#endif
};

// ドッキング定数（MMainWnd::OnSize からも参照）
#ifndef MAIHELPER_NO_GUI
constexpr INT XG_AIHELPER_DOCK_HEADER_HEIGHT = 28;
constexpr INT XG_AIHELPER_DOCK_SPLITTER_HEIGHT = 6;
constexpr INT XG_AIHELPER_DOCK_MIN_HEIGHT = 150;
constexpr INT XG_AIHELPER_DOCK_DEFAULT_HEIGHT = 200;
constexpr INT XG_AIHELPER_DOCK_SNAP_BAND = XG_AIHELPER_DOCK_MIN_HEIGHT;
constexpr INT XG_AIHELPER_DOCK_FLOAT_ID = 6101;
constexpr INT XG_AIHELPER_DOCK_CLOSE_ID = 6102;
// システムメニューのドッキング用コマンド(下位4ビットは0、0xF000未満)。
constexpr UINT XG_AIHELPER_SC_DOCK_TOP = 0x0F30;
constexpr UINT XG_AIHELPER_SC_DOCK_BOTTOM = 0x0F40;
#endif
