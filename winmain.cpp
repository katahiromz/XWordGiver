// winmain.cpp --- クロスワード ギバー。

#include "xwg.h"
#include "gui/MMainWnd.h"

INT XWordGiver_Main2(HINSTANCE hInstance, INT argc, LPWSTR* wargv) {
	HRESULT hr = XgInitialize();
	if (FAILED(hr)) {
		MessageBoxA(nullptr, "XgInitialize failed.", nullptr, MB_ICONERROR);
		return FALSE;
	}
	struct MAutoXgUninitialize {
		~MAutoXgUninitialize() {
			XgUninitialize();
		}
	};
	MAutoXgUninitialize auto_uninit;

	MMainWnd hwnd(argc, wargv);
	if (!hwnd.InitInstance(hInstance))
		return 1;

	return hwnd.Run();
}

INT XWordGiver_Main(HINSTANCE hInstance, INT argc, LPWSTR* wargv) {
	INT ret = XWordGiver_Main2(hInstance, argc, wargv);

#ifndef NDEBUG
	// Detect handle leaks
	HANDLE hProcess = ::GetCurrentProcess();
	WCHAR text[256];
	StringCchPrintfW(text, _countof(text),
		             L"# of GUI Objects: %ld\n", ::GetGuiResources(hProcess, GR_GDIOBJECTS));
	OutputDebugStringW(text);
	fputws(text, stdout);
	StringCchPrintfW(text, _countof(text),
		             L"# of User Objects: %ld\n", ::GetGuiResources(hProcess, GR_USEROBJECTS));
	OutputDebugStringW(text);
	fputws(text, stdout);
#endif

	return ret;
}

INT WINAPI
WinMain(HINSTANCE   hInstance,
        HINSTANCE   hPrevInstance,
        LPSTR       lpCmdLine,
        INT         nCmdShow)
{
#if defined(_MSC_VER) && !defined(NDEBUG)
	XgEnableMemoryLeakDetection();
#endif
	INT argc;
	LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
	INT ret = XWordGiver_Main(hInstance, argc, wargv);
	LocalFree(wargv);
	return ret;
}
