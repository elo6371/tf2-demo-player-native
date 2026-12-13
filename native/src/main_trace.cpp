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

#include "feature_flags.h"
#include "main_internal.h"

namespace tf2::native::main_internal {
namespace {

std::FILE* g_traceFile = nullptr;
std::mutex g_traceMutex;
LARGE_INTEGER g_traceFrequency{};
LARGE_INTEGER g_traceOrigin{};

}  // namespace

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
  std::set_terminate([]() {
    traceCheckpoint("TERMINATE (a C++ exception left main)");
    std::abort();
  });
  // A fast-fail is not catchable, but a stack-cookie failure or a plain access
  // violation reaches this filter before the process dies, and the code is what
  // separates "our buffer was overrun" from "the heap was corrupted".
  SetUnhandledExceptionFilter([](LPEXCEPTION_POINTERS info) -> LONG {
    traceFmt("UNHANDLED 0x%08lX",
      static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode));
    // E11 TEMP: the access violation has to name its own instruction. A bare
    // "0xC0000005" cannot separate windowscodecs.dll from our HUD draw, and the
    // module + offset is enough to resolve a line in the PDB.
    const void* address = info->ExceptionRecord->ExceptionAddress;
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
    return EXCEPTION_EXECUTE_HANDLER;
  });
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
