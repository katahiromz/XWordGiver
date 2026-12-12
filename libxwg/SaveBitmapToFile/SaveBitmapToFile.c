/* SaveBitmapToFile.c --- loading/saving a bitmap in Win32 C/C++ */
/* Copyright (C) 2019 Katayama Hirofumi MZ <katayama.hirofumi.mz@gmail.com>. */
/* This file is public domain software. */
#include "SaveBitmapToFile.h"
#include <tchar.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BM_MAGIC 0x4D42  /* 'BM' */

typedef struct tagKHMZ_BITMAPINFOEX
{
    BITMAPINFOHEADER bmiHeader;
    RGBQUAD          bmiColors[256];
} KHMZ_BITMAPINFOEX, FAR *LPKHMZ_BITMAPINFOEX;

static BOOL ReadExact(HANDLE file, LPVOID data, DWORD size)
{
    BYTE *cursor = (BYTE *)data;
    while (size)
    {
        DWORD count = 0;
        if (!ReadFile(file, cursor, size, &count, NULL) || !count)
            return FALSE;
        cursor += count;
        size -= count;
    }
    return TRUE;
}

static BOOL WriteExact(HANDLE file, LPCVOID data, DWORD size)
{
    const BYTE *cursor = (const BYTE *)data;
    while (size)
    {
        DWORD count = 0;
        if (!WriteFile(file, cursor, size, &count, NULL) || !count)
            return FALSE;
        cursor += count;
        size -= count;
    }
    return TRUE;
}

static BOOL MakeSiblingTempPath(LPCTSTR filePath, LPTSTR tempPath, DWORD cchTempPath)
{
    if (!filePath || !tempPath || cchTempPath < MAX_PATH)
        return FALSE;
    TCHAR fullPath[MAX_PATH];
    DWORD length = GetFullPathName(filePath, ARRAYSIZE(fullPath), fullPath, NULL);
    if (!length || length >= ARRAYSIZE(fullPath))
        return FALSE;

    LPTSTR separator = _tcsrchr(fullPath, TEXT('\\'));
    if (!separator)
        return FALSE;
    separator[1] = TEXT('\0');
    if (GetTempFileName(fullPath, TEXT("xwg"), 0, tempPath) == 0)
        return FALSE;
    if (_tcslen(tempPath) >= cchTempPath)
    {
        DeleteFile(tempPath);
        return FALSE;
    }
    return TRUE;
}

HBITMAP WINAPI LoadBitmapFromFile(LPCTSTR bmp_file)
{
    HANDLE hFile = INVALID_HANDLE_VALUE;
    BITMAPFILEHEADER bf;
    KHMZ_BITMAPINFOEX bmi;
    DWORD cbInfo, cbImage, cbColors = 0;
    LPVOID pvBits = NULL, pvBits2 = NULL;
    HDC hDC = NULL;
    HBITMAP hbm = NULL;
    LARGE_INTEGER fileSize;
    ULONGLONG rowBytes, requiredBytes, height, colorCount;

    /* LoadImage can load a bottom-up bitmap */
    hbm = (HBITMAP)LoadImage(NULL, bmp_file, IMAGE_BITMAP, 0, 0,
        LR_LOADFROMFILE | LR_CREATEDIBSECTION);
    if (hbm)
        return hbm;

    /* Let's load a top-down bitmap */
    hFile = CreateFile(bmp_file, GENERIC_READ, FILE_SHARE_READ, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        /* failed to open the file */
        return NULL;
    }

    if (!GetFileSizeEx(hFile, &fileSize) ||
        fileSize.QuadPart < (LONGLONG)sizeof(BITMAPFILEHEADER) ||
        !ReadExact(hFile, &bf, sizeof(bf)))
        goto cleanup;

    if (bf.bfType != BM_MAGIC || bf.bfReserved1 != 0 || bf.bfReserved2 != 0 ||
        bf.bfOffBits < sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) ||
        bf.bfOffBits > sizeof(BITMAPFILEHEADER) + sizeof(KHMZ_BITMAPINFOEX) ||
        bf.bfSize <= bf.bfOffBits || (ULONGLONG)bf.bfSize > (ULONGLONG)fileSize.QuadPart)
        goto cleanup;

    cbInfo = bf.bfOffBits - sizeof(BITMAPFILEHEADER);
    cbImage = bf.bfSize - bf.bfOffBits;
    ZeroMemory(&bmi, sizeof(bmi));
    if (!ReadExact(hFile, &bmi, cbInfo) ||
        bmi.bmiHeader.biSize < sizeof(BITMAPINFOHEADER) ||
        bmi.bmiHeader.biSize > cbInfo ||
        bmi.bmiHeader.biWidth <= 0 || bmi.bmiHeader.biHeight == 0 ||
        bmi.bmiHeader.biHeight == (LONG)0x80000000 ||
        bmi.bmiHeader.biPlanes != 1 || bmi.bmiHeader.biCompression != BI_RGB)
        goto cleanup;

    switch (bmi.bmiHeader.biBitCount)
    {
    case 1: case 4: case 8: case 16: case 24: case 32:
        break;
    default:
        goto cleanup;
    }

    colorCount = bmi.bmiHeader.biClrUsed;
    if (bmi.bmiHeader.biBitCount <= 8)
    {
        const ULONGLONG maxColors = (ULONGLONG)1 << bmi.bmiHeader.biBitCount;
        if (!colorCount)
            colorCount = maxColors;
        if (colorCount > maxColors)
            goto cleanup;
    }
    else if (colorCount)
    {
        goto cleanup;
    }
    cbColors = (DWORD)(colorCount * sizeof(RGBQUAD));
    if ((ULONGLONG)sizeof(BITMAPFILEHEADER) + bmi.bmiHeader.biSize + cbColors > bf.bfOffBits)
        goto cleanup;

    height = bmi.bmiHeader.biHeight < 0
        ? (ULONGLONG)(-(LONGLONG)bmi.bmiHeader.biHeight)
        : (ULONGLONG)bmi.bmiHeader.biHeight;
    rowBytes = ((((ULONGLONG)bmi.bmiHeader.biWidth * bmi.bmiHeader.biBitCount) + 31) / 32) * 4;
    requiredBytes = rowBytes * height;
    if (!requiredBytes || requiredBytes > cbImage)
        goto cleanup;

    pvBits = HeapAlloc(GetProcessHeap(), 0, cbImage);
    if (!pvBits || !ReadExact(hFile, pvBits, cbImage))
        goto cleanup;

    CloseHandle(hFile);
    hFile = INVALID_HANDLE_VALUE;
    hbm = CreateDIBSection(NULL, (BITMAPINFO*)&bmi, DIB_RGB_COLORS,
                           &pvBits2, NULL, 0);
    if (!hbm)
        goto cleanup;
    hDC = CreateCompatibleDC(NULL);
    if (!hDC || SetDIBits(hDC, hbm, 0, (UINT)height, pvBits,
                          (BITMAPINFO*)&bmi, DIB_RGB_COLORS) != (int)height)
    {
        DeleteObject(hbm);
        hbm = NULL;
    }

cleanup:
    if (hDC)
        DeleteDC(hDC);
    if (hFile != INVALID_HANDLE_VALUE)
        CloseHandle(hFile);
    if (pvBits)
        HeapFree(GetProcessHeap(), 0, pvBits);
    return hbm;
}

/* save the bitmap to a BMP/DIB file */
BOOL WINAPI SaveBitmapToFile(LPCTSTR bmp_file, HBITMAP hbm)
{
    BOOL fOK = FALSE;
    BITMAPFILEHEADER bf;
    KHMZ_BITMAPINFOEX bmi;
    BITMAPINFOHEADER *pbmih;
    DWORD cb, cbColors, cbInfo;
    HDC hDC = NULL;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    LPVOID pBits = NULL;
    BITMAP bm;
    TCHAR tempPath[MAX_PATH];
    BOOL hasTempFile = FALSE;
    ULONGLONG imageSize, fileSize;

    /* verify the bitmap */
    if (!hbm || !GetObject(hbm, sizeof(BITMAP), &bm) ||
        bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        (bm.bmBitsPixel != 1 && bm.bmBitsPixel != 4 && bm.bmBitsPixel != 8 &&
         bm.bmBitsPixel != 16 && bm.bmBitsPixel != 24 && bm.bmBitsPixel != 32))
        return FALSE;

    ZeroMemory(&bmi, sizeof(bmi));
    pbmih = &bmi.bmiHeader;
    pbmih->biSize             = sizeof(BITMAPINFOHEADER);
    pbmih->biWidth            = bm.bmWidth;
    pbmih->biHeight           = bm.bmHeight;
    pbmih->biPlanes           = 1;
    pbmih->biBitCount         = bm.bmBitsPixel;
    pbmih->biCompression      = BI_RGB;
    imageSize = (ULONGLONG)bm.bmWidthBytes * (ULONGLONG)bm.bmHeight;
    if (!imageSize || imageSize > MAXDWORD)
        return FALSE;
    pbmih->biSizeImage = (DWORD)imageSize;

    /* size of color table */
    if (bm.bmBitsPixel <= 8)
        cbColors = (DWORD)((1ULL << bm.bmBitsPixel) * sizeof(RGBQUAD));
    else
        cbColors = 0;

    cbInfo = sizeof(BITMAPINFOHEADER) + cbColors;
    fileSize = (ULONGLONG)sizeof(BITMAPFILEHEADER) + cbInfo + imageSize;
    if (fileSize > MAXDWORD)
        return FALSE;
    bf.bfType = BM_MAGIC;
    bf.bfReserved1 = 0;
    bf.bfReserved2 = 0;
    cb = sizeof(BITMAPFILEHEADER) + cbInfo;
    bf.bfOffBits = cb;
    bf.bfSize = (DWORD)fileSize;

    /* allocate the bits */
    pBits = HeapAlloc(GetProcessHeap(), 0, pbmih->biSizeImage);
    if (!pBits)
        goto cleanup;

    /* create a DC */
    hDC = CreateCompatibleDC(NULL);
    if (!hDC)
        goto cleanup;

    /* get the bits */
    if (GetDIBits(hDC, hbm, 0, (UINT)bm.bmHeight, pBits, (BITMAPINFO *)&bmi,
                  DIB_RGB_COLORS) != bm.bmHeight)
        goto cleanup;

    if (!MakeSiblingTempPath(bmp_file, tempPath, ARRAYSIZE(tempPath)))
        goto cleanup;
    hasTempFile = TRUE;
    hFile = CreateFile(tempPath, GENERIC_WRITE, 0, NULL,
                       TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL |
                       FILE_FLAG_WRITE_THROUGH, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        goto cleanup;

    fOK = WriteExact(hFile, &bf, sizeof(bf)) &&
          WriteExact(hFile, &bmi, cbInfo) &&
          WriteExact(hFile, pBits, pbmih->biSizeImage);
    if (!CloseHandle(hFile))
        fOK = FALSE;
    hFile = INVALID_HANDLE_VALUE;
    if (fOK)
        fOK = MoveFileEx(tempPath, bmp_file, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);

cleanup:
    if (hFile != INVALID_HANDLE_VALUE)
        CloseHandle(hFile);
    if (hasTempFile && !fOK)
        DeleteFile(tempPath);
    /* delete the DC */
    if (hDC)
        DeleteDC(hDC);

    /* clean up */
    if (pBits)
        HeapFree(GetProcessHeap(), 0, pBits);

    return fOK;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
