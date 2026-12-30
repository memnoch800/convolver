#define WIN32_LEAN_AND_MEAN
// A stand-in for the Windows MIDI driver: ports from Z:\tmp\midi\ports.txt (one
// name a line), messages from Z:\tmp\midi\in.txt (hex status, data 1, data 2).
#include <windows.h>
#include <stdio.h>
#include <string.h>
typedef void (CALLBACK *CB)(HANDLE, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
static CB cb; static DWORD_PTR inst; static volatile LONG run; static HANDLE th; static int port; static DWORD t0;
static void note(const char* s, int a) { FILE* f = fopen("Z:\\tmp\\midi\\log.txt", "a"); if (f) { fprintf(f, "%s %d\n", s, a); fclose(f); } }
static int ports(int want, char* out) { FILE* f = fopen("Z:\\tmp\\midi\\ports.txt", "r"); char l[64]; int n = 0; if (!f) return 0; while (fgets(l, 64, f)) { l[strcspn(l, "\r\n")] = 0; if (!l[0]) continue; if (n == want && out) { strncpy(out, l, 31); out[31] = 0; } ++n; } fclose(f); return n; }
static DWORD WINAPI loop(void* p) { long at = 0; FILE* f = fopen("Z:\\tmp\\midi\\in.txt", "r"); if (f) { fseek(f, 0, SEEK_END); at = ftell(f); fclose(f); }
  while (run) { f = fopen("Z:\\tmp\\midi\\in.txt", "r"); if (f) { unsigned a, b, c; char l[64]; fseek(f, at, SEEK_SET); while (fgets(l, 64, f)) if (sscanf(l, "%x %d %d", &a, &b, &c) == 3) cb((HANDLE)1, 0x3C3, inst, a | b << 8 | c << 16, GetTickCount() - t0); at = ftell(f); fclose(f); } Sleep(2); } return 0; }
__declspec(dllexport) UINT WINAPI midiInGetNumDevs(void) { return ports(-1, 0); }
__declspec(dllexport) UINT WINAPI midiInGetDevCapsA(UINT_PTR i, void* caps, UINT n) { char name[32] = {0}; if ((int)i >= ports((int)i, name)) return 2; memset(caps, 0, n); memcpy((char*)caps + 8, name, 32); return 0; }
__declspec(dllexport) UINT WINAPI midiInOpen(HANDLE* h, UINT i, DWORD_PTR c, DWORD_PTR in, DWORD flags) { FILE* f = fopen("Z:\\tmp\\midi\\busy", "r"); if (f) { fclose(f); note("open refused", i); return 4; } if (flags != 0x30000) return 10; if ((int)i >= ports(-1, 0)) return 2; cb = (CB)c; inst = in; port = i; *h = (HANDLE)1; note("open", i); return 0; }
__declspec(dllexport) UINT WINAPI midiInStart(HANDLE h) { t0 = GetTickCount(); run = 1; th = CreateThread(0, 0, loop, 0, 0, 0); return 0; }
__declspec(dllexport) UINT WINAPI midiInStop(HANDLE h) { if (run) { run = 0; WaitForSingleObject(th, 1000); CloseHandle(th); } return 0; }
__declspec(dllexport) UINT WINAPI midiInReset(HANDLE h) { return 0; }
__declspec(dllexport) UINT WINAPI midiInClose(HANDLE h) { note("close", port); return 0; }
__declspec(dllexport) UINT WINAPI timeBeginPeriod(UINT p) { return 0; }
__declspec(dllexport) UINT WINAPI timeEndPeriod(UINT p) { return 0; }
__declspec(dllexport) DWORD WINAPI timeGetTime(void) { return GetTickCount(); }
