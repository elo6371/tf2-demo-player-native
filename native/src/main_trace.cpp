// T76 (2026-10-29): moved verbatim out of main.cpp's anonymous namespace
// (main.cpp:236-318 before the move). Only the surrounding namespace changed:
// the bodies, the comments and the trace text are the shipped bytes.

// TEMP DIAGNOSTIC -- entity-material wiring regression, 2026-10-09.
// The process leaves with 0xC0000409 a fraction of a second after the main loop
// starts advancing ticks. The metrics file's last line cannot say where, and the
// exception is a fast-fail, so no filter that runs after the fact can. These
// checkpoints can: every line is flushed as it is written, so the last line in
// the file names the phase the process died in. Nothing opens the file unless
// TF2_NATIVE_TRACE names one, so every other run is byte-for-byte unaffected.

#include <Windows.h>
#include <share.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <optional>
#include <filesystem>

#include "feature_flags.h"
#include "main_internal.h"

namespace tf2::native::main_internal {
namespace {

std::FILE* g_traceFile = nullptr;
std::mutex g_traceMutex;
LARGE_INTEGER g_traceFrequency{};
LARGE_INTEGER g_traceOrigin{};
bool g_crashHandlerInstalled = false;

bool isHeadlessInvocation() {
  const wchar_t* cmd = GetCommandLineW();
  if (!cmd) return false;
  return std::wcsstr(cmd, L"--hidden-window") != nullptr
      || std::wcsstr(cmd, L"--capture-frame") != nullptr
      || std::wcsstr(cmd, L"--capture-sequence") != nullptr;
}

using MiniDumpWriteDumpFn = BOOL (WINAPI*)(HANDLE, DWORD, HANDLE, DWORD, void*, void*, void*);

void writeCrashReportAndPrompt(const char* kind, LPEXCEPTION_POINTERS info) {
  static volatile LONG s_handling = 0;
  if (InterlockedCompareExchange(&s_handling, 1, 0) != 0) return;

  wchar_t exePath[MAX_PATH]{};
  GetModuleFileNameW(nullptr, exePath, MAX_PATH);
  std::filesystem::path crashDir = std::filesystem::path(exePath).parent_path() / L"crash_dumps";
  std::error_code ec;
  std::filesystem::create_directories(crashDir, ec);

  SYSTEMTIME st{};
  GetLocalTime(&st);
  wchar_t stem[96]{};
  _snwprintf_s(stem, _TRUNCATE, L"crash_%04u%02u%02u_%02u%02u%02u_%lu",
    st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
    static_cast<unsigned long>(GetCurrentProcessId()));
  const std::filesystem::path txtPath = crashDir / (std::wstring(stem) + L".txt");
  const std::filesystem::path dmpPath = crashDir / (std::wstring(stem) + L".dmp");

  DWORD exCode = 0;
  const void* faultAddr = nullptr;
  if (info != nullptr && info->ExceptionRecord != nullptr) {
    exCode = info->ExceptionRecord->ExceptionCode;
    faultAddr = info->ExceptionRecord->ExceptionAddress;
  }

  std::FILE* report = _wfsopen(txtPath.c_str(), L"w", _SH_DENYNO);
  if (report != nullptr) {
    std::fprintf(report, "TF2 Demo Player Native Crash Report\n");
    std::fprintf(report, "Kind: %s\nExceptionCode: 0x%08lX\nFaultAddress: %p\n",
      kind ? kind : "unknown", static_cast<unsigned long>(exCode), faultAddr);
    std::fprintf(report, "PlaybackTick: %d  Enabled: %d\n",
      static_cast<int>(g_playback.tick), g_playback.enabled ? 1 : 0);
    if (faultAddr != nullptr) {
      HMODULE module = nullptr;
      char moduleName[MAX_PATH]{};
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
              | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(faultAddr), &module) && module != nullptr) {
        GetModuleFileNameA(module, moduleName, MAX_PATH);
        const unsigned long long offset =
          reinterpret_cast<unsigned long long>(faultAddr) - reinterpret_cast<unsigned long long>(module);
        std::fprintf(report, "Module: %s + 0x%llX\n", moduleName, offset);
      }
    }
    void* frames[32]{};
    const USHORT count = CaptureStackBackTrace(0, 32, frames, nullptr);
    std::fprintf(report, "StackFrames (%u):\n", static_cast<unsigned>(count));
    for (USHORT i = 0; i < count; ++i) {
      HMODULE mod = nullptr;
      char modName[MAX_PATH]{};
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
              | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCSTR>(frames[i]), &mod) && mod != nullptr) {
        GetModuleFileNameA(mod, modName, MAX_PATH);
        const unsigned long long off =
          reinterpret_cast<unsigned long long>(frames[i]) - reinterpret_cast<unsigned long long>(mod);
        std::fprintf(report, "  #%02u %p %s + 0x%llX\n", static_cast<unsigned>(i), frames[i], modName, off);
      } else {
        std::fprintf(report, "  #%02u %p\n", static_cast<unsigned>(i), frames[i]);
      }
    }
    std::fflush(report);
    std::fclose(report);
  }

  // Dynamically load DbgHelp so deployment never fails if the DLL is absent.
  bool wroteDump = false;
  if (HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll")) {
    auto writeDump = reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (writeDump != nullptr) {
      HANDLE file = CreateFileW(dmpPath.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file != INVALID_HANDLE_VALUE) {
        struct { DWORD ThreadId; LPEXCEPTION_POINTERS ExceptionPointers; BOOL ClientPointers; } exInfo{
          GetCurrentThreadId(), info, FALSE};
        wroteDump = writeDump(GetCurrentProcess(), GetCurrentProcessId(), file,
          0x00000002u /* MiniDumpWithDataSegs */, info ? &exInfo : nullptr, nullptr, nullptr) != FALSE;
        CloseHandle(file);
      }
    }
    FreeLibrary(dbghelp);
  }

  if (info != nullptr && info->ExceptionRecord != nullptr) {
    traceFmt("UNHANDLED 0x%08lX address=%p tick=%d dump=%d",
      static_cast<unsigned long>(exCode), faultAddr, static_cast<int>(g_playback.tick), wroteDump ? 1 : 0);
  } else {
    traceFmt("CRASH kind=%s tick=%d dump=%d", kind ? kind : "unknown",
      static_cast<int>(g_playback.tick), wroteDump ? 1 : 0);
  }

  if (!isHeadlessInvocation()) {
    wchar_t msg[1024]{};
    _snwprintf_s(msg, _TRUNCATE,
      L"\u7a0b\u5e8f\u53d1\u751f\u5f02\u5e38\uff080x%08lX\uff09\uff0c\u5df2\u4fdd\u5b58\u8bca\u65ad\u6587\u4ef6\uff1a\n%s\n%s",
      static_cast<unsigned long>(exCode),
      txtPath.c_str(),
      wroteDump ? dmpPath.c_str() : L"(minidump \u672a\u751f\u6210)");
    MessageBoxW(nullptr, msg, L"TF2 Demo Player Native - \u5d29\u6e83\u62a5\u544a", MB_OK | MB_ICONERROR);
  }
}

LONG WINAPI globalUnhandledExceptionFilter(LPEXCEPTION_POINTERS info) {
  if (info != nullptr && info->ExceptionRecord != nullptr) {
    const void* address = info->ExceptionRecord->ExceptionAddress;
    traceFmt("UNHANDLED 0x%08lX",
      static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode));
    traceFmt("UNHANDLED address=%p", const_cast<void*>(address));
    HMODULE module = nullptr;
    char moduleName[MAX_PATH] = {0};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
            | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          static_cast<LPCSTR>(address), &module) && module != nullptr) {
      GetModuleFileNameA(module, moduleName, MAX_PATH);
      const unsigned long long base = reinterpret_cast<unsigned long long>(module);
      const unsigned long long at = reinterpret_cast<unsigned long long>(address);
      traceFmt("UNHANDLED module=%s offset=0x%llX", moduleName, at - base);
    }
    if (info->ExceptionRecord->NumberParameters >= 2) {
      traceFmt("UNHANDLED av mode=%llu target=%p",
        static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[0]),
        reinterpret_cast<void*>(info->ExceptionRecord->ExceptionInformation[1]));
    }
  }
  writeCrashReportAndPrompt("SEH", info);
  return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

void installCrashHandler() {
  if (g_crashHandlerInstalled) return;
  g_crashHandlerInstalled = true;
  std::set_terminate([]() {
    traceCheckpoint("TERMINATE (a C++ exception left main)");
    writeCrashReportAndPrompt("std::terminate", nullptr);
    std::abort();
  });
  SetUnhandledExceptionFilter(globalUnhandledExceptionFilter);
}

bool traceActive() {
  return g_traceFile != nullptr && g_traceFrequency.QuadPart > 0;
}

double traceNowMs() {
  if (g_traceFrequency.QuadPart <= 0) return 0.0;
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  return 1000.0 * static_cast<double>(now.QuadPart - g_traceOrigin.QuadPart)
    / static_cast<double>(g_traceFrequency.QuadPart);
}

void traceCheckpoint(const char* what) {
  if (!g_traceFile) return;
  std::lock_guard<std::mutex> lock(g_traceMutex);
  std::fprintf(g_traceFile, "%.1f %s\n", traceNowMs(), what);
  std::fflush(g_traceFile);
}

// The format string is NOT checked by the compiler. `_Printf_format_string_` was
// tried here and is inert for a user-defined variadic function: under /W4 a probe
// with `%d` fed a `const char*` produced no C4477, while the CRT's own printf did.
// Only /analyze acts on the annotation, and that is a project-wide flag rather than
// a local one. So a mismatch between this format and its arguments compiles
// silently -- one did: `%zu` fed a `uint32_t` printed uninitialised register bits as
// a bone count. Cast the argument to the type the conversion asks for, and do not
// trust the compiler to catch it.
void traceFmt(const char* format, ...) {
  if (!g_traceFile) return;
  // 192 was enough while every line was a handful of counters. A witness line
  // names a model path, and TF2 model paths run past 60 characters, so the
  // reading was being silently truncated mid-field -- the worst shape for a
  // diagnostic: it looks like it answered.
  //
  // T21: 512 then did the same thing to the per-face trace. That line carries
  // two VTF paths, a tile rectangle, an atlas uv, three sampled texels and four
  // depths; measured on pl_odyssey it needs 540-odd bytes and lost its tail
  // (`depthMatch`, `frameRaw`) without saying so, so a point was being compared
  // with no depth verdict and read as "this face". The size is now generous and
  // the truncation that remains is written down instead of hidden: a line that
  // cannot be trusted says it cannot be trusted.
  char buffer[2048];
  va_list args;
  va_start(args, format);
  const int written = std::vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  if (written < 0) return;
  if (static_cast<std::size_t>(written) >= sizeof(buffer)) {
    static const char kTail[] = "...[TRUNCATED]";
    std::memcpy(buffer + sizeof(buffer) - sizeof(kTail), kTail, sizeof(kTail));
  }
  traceCheckpoint(buffer);
}

void openTrace() {
  // G-3 (B0): the path comes from the one switch table instead of a second
  // direct Win32 read here. The table keeps the Win32 call rather than
  // getenv/fopen, so the steady build keeps its one pre-existing warning and no
  // more: a diagnostic channel that adds noise to every build is a diagnostic
  // channel people turn off.
  const std::optional<std::wstring> tracePath = flags::Wide("TRACE");
  if (!tracePath.has_value()) return;
  // MAX_PATH was the old buffer's whole capacity. A longer value never reached
  // _wfopen_s in a defined state; it is now refused instead of read out of an
  // unwritten buffer.
  if (tracePath->size() >= MAX_PATH) return;
  wchar_t path[MAX_PATH]{};
  std::memcpy(path, tracePath->c_str(), (tracePath->size() + 1) * sizeof(wchar_t));
  g_traceFile = _wfsopen(path, L"w", _SH_DENYNO);
  if (!g_traceFile) return;
  QueryPerformanceFrequency(&g_traceFrequency);
  QueryPerformanceCounter(&g_traceOrigin);
  installCrashHandler();
  traceCheckpoint("trace open");
  // G-3 (B0): every switch this process can read from the environment, once, in
  // table order, with the raw value and where it came from. These lines exist
  // only while a trace is armed: a default run writes nothing here, so no other
  // run changes.
  flags::ForEachFlag([](const flags::Entry& entry, const std::optional<std::string>& raw) {
    traceFmt("flag %s raw=%s source=%s", entry.name, raw.has_value() ? raw->c_str() : "<unset>",
      raw.has_value() ? "env" : "default");
  });
}

}  // namespace tf2::native::main_internal
