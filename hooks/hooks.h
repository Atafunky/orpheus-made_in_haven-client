/******************************************************************************
 * The MIT License (MIT)
 *
 * Copyright (c) 2015-2026 Baldur Karlsson
 * Copyright (c) 2014 Crytek
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 ******************************************************************************/

// =============================================================================
// Standalone hook management layer.
//
// This is a dependency-free re-implementation of the hook set management that
// RenderDoc uses (originally `renderdoc/hooks/{hooks.h,hooks.cpp,win32_hook.cpp}`).
// The public interface is deliberately kept close to the original so that hook
// sets written in RenderDoc's style can be reused, but nothing here depends on
// RenderDoc's `common/` or `strings/` libraries: only the C++ standard library
// and, on Windows, the Win32 API.
//
// Structure:
//   hooks.h          - this file, the public interface
//   hooks_internal.h - private logging/utility declarations shared by the .cpp
//   hooks.cpp        - platform independent hook set registry + logging
//   win32_hook.cpp   - Windows import table (IAT) backend
//   hooks_win32.h    - Windows-only extras (manual hooking, load interception)
//
// See hooks/README.md for the workflow and for the differences to RenderDoc.
// =============================================================================

#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

// Export decoration, only needed when the hooking layer is built as its own
// DLL. When it is statically linked (the normal case for an injected overlay)
// both macros stay empty.
#if defined(HOOKS_DLL_EXPORT)
#define HOOKS_API __declspec(dllexport)
#elif defined(HOOKS_DLL_IMPORT)
#define HOOKS_API __declspec(dllimport)
#else
#define HOOKS_API
#endif

// -----------------------------------------------------------------------------
// Logging
// -----------------------------------------------------------------------------

// Severity of a message produced by the hooking implementation itself. These
// are diagnostics about hooking (failed VirtualProtect, an unexpected ordinal,
// ...), not about the API being hooked.
enum HookLogLevel
{
  HookLogLevel_Debug = 0,
  HookLogLevel_Comment,
  HookLogLevel_Warning,
  HookLogLevel_Error,
};

// Receives every log message that is at least as severe as the current
// minimum level. Called with the internal lock NOT held, so it may recursively
// call back into the hooking API. The implementation never keeps the string.
typedef std::function<void(HookLogLevel, const char *)> HookLogCallback;

// -----------------------------------------------------------------------------
// Function hooks
// -----------------------------------------------------------------------------

// Called the first time a registered library has been found loaded and all of
// its registered functions have been hooked. `module` is the HMODULE of the
// library (as void* so this header does not need windows.h), `libraryName` is
// the lower-case name that was passed to RegisterLibraryHook().
typedef std::function<void(void *, const char *)> FunctionLoadCallback;

struct FunctionHook
{
  FunctionHook() : orig(NULL), hook(NULL) {}
  FunctionHook(const char *f, void **o, void *d) : function(f), orig(o), hook(d) {}
  bool operator<(const FunctionHook &h) const { return function < h.function; }

  // Name of the exported function to intercept, e.g. "D3D11CreateDevice".
  std::string function;
  // Optional location that receives the function pointer to call onwards. This
  // is filled in with the real export (never with the hook) once the library
  // is available. May be NULL if the hook does not need to call onwards.
  void **orig;
  // Replacement function that gets called instead.
  void *hook;
};

// == Hooking workflow overview ==
//
// Each subsystem that wants to hook libraries creates a LibraryHook instance.
// Instances register themselves with LibraryHooks from their constructor, so a
// hook set can live in any translation unit and no central list has to be
// edited. Constructing a hook set does nothing else.
//
// Early during process/plugin initialisation the application calls
// LibraryHooks::RegisterHooks(). That calls BeginHookRegistration(), then
// RegisterHooks() on every known LibraryHook, then EndHookRegistration().
//
// Inside LibraryHook::RegisterHooks() a subsystem calls
// LibraryHooks::RegisterLibraryHook() for each library it wants to hook and
// LibraryHooks::RegisterFunctionHook() for each function within that library.
// These are cheap bookkeeping calls and do not patch anything yet. A library
// hook may also register a FunctionLoadCallback that fires the first time the
// library is found loaded and fully hooked.
//
// Once all hook sets are registered the backend applies them:
//   - every library that is already loaded gets its function hooks installed
//     and its original function pointers filled in,
//   - library load callbacks fire exactly once,
//   - the process' module loading functions (LoadLibrary* / GetProcAddress on
//     Windows) are intercepted so that libraries loaded later are hooked as
//     they appear, and any newly discovered library gets the same treatment.
//
// Precedence: a function name is unique within a library, and registering the
// same name again replaces the earlier entry (so RegisterHooks() can be called
// twice safely). When several function names share one original pointer slot
// (aliases), the first name that gets bound fills the slot; later names leave
// an already-filled pointer untouched. Both behaviours are stable, but do not
// rely on registration order for choosing between two different libraries'
// implementations of the same import - the module that provides the import
// defines which hook set is used.
//
// On Windows the backend patches the Import Address Table (IAT) of every
// loaded module. Consequences:
//   - only imports that go through the IAT are intercepted; calls that were
//     turned into direct calls by the linker's whole program optimisation or
//     that never touch the IAT (manually constructed calls, some delay-load
//     stubs until they resolve) are not,
//   - the module that contains this hooking code is deliberately never
//     patched, so that the hook implementations can always call the real
//     Win32 functions directly. Build the hooking code into a DLL, not into
//     the host executable, or the host's own imports of LoadLibrary* and
//     GetProcAddress will not be intercepted either.
//
// Removal/refresh:
//   - RemoveHooks() restores every IAT entry it changed (where the memory is
//     still writable) and calls RemoveHooks() on every hook set. Hook
//     registrations are kept, so Refresh() re-applies them.
//   - Refresh() rescans all modules and re-applies all hooks, which is useful
//     after RemoveHooks() or if the process bypassed the intercepted loaders.

class HOOKS_API LibraryHooks
{
public:
  // Iterates over all registered LibraryHook instances and lets them register
  // their libraries/functions, then applies everything. Call once, usually
  // from DllMain(DLL_PROCESS_ATTACH) or from the plugin's initialisation.
  static void RegisterHooks();

  // Lets hook sets re-read their configuration. The hooking layer itself does
  // not use this; it only forwards to LibraryHook::OptionsUpdated().
  static void OptionsUpdated();

  // Calls LibraryHook::RemoveHooks() on every registered hook set. Does not
  // restore the IAT, use RemoveHooks() for that.
  static void RemoveHookCallbacks();

  // Platform specific initialisation for platforms where some hooks cannot be
  // avoided during replay. No-op on Windows, kept for interface parity.
  static void ReplayInitialise();

  // Restores every patched IAT entry and calls RemoveHooks() on every hook
  // set. Registrations are not discarded, so Refresh() re-installs the hooks.
  static void RemoveHooks();

  // Rescans all loaded modules and re-applies every registered hook.
  static void Refresh();

  // Ignore this library - i.e. do not hook any calls it makes. Useful when a
  // library is known to call into hooked APIs but should be treated as a black
  // box. Must be called before the library is scanned to have an effect.
  static void IgnoreLibrary(const char *libraryName);

  // Register a library for hooking, with an optional callback that fires the
  // first time the library has been loaded and all functions in it hooked.
  static void RegisterLibraryHook(const char *libraryName, FunctionLoadCallback loadedCallback);

  // Register a function to be hooked, and an optional location of where to
  // store the original onward function pointer.
  static void RegisterFunctionHook(const char *libraryName, const FunctionHook &hook);

  // Detect if an identifier is present in the current process - used as a
  // marker to indicate replay-type programs (scans all modules' exports).
  static bool Detect(const char *identifier);

  // Replace the destination of the hooking layer's own diagnostics. Passing an
  // empty function restores the default, which writes to the debugger output.
  static void SetLogCallback(HookLogCallback callback);

  // Messages below this level are dropped. Default is HookLogLevel_Warning.
  static void SetLogLevel(HookLogLevel minimumLevel);

private:
  static void BeginHookRegistration();
  static void EndHookRegistration();
};

// Defines the interface that a library hooking class implements. Instances
// auto-register themselves in the constructor; the virtual destructor removes
// them again so that short-lived hook sets do not leave dangling entries.
struct HOOKS_API LibraryHook
{
  LibraryHook();
  virtual ~LibraryHook();
  virtual void RegisterHooks() = 0;
  virtual void OptionsUpdated() {}
  virtual void RemoveHooks() {}

private:
  friend class LibraryHooks;

  static std::vector<LibraryHook *> &RegisteredHooks();
};

template<typename FuncType>
class HookedFunction
{
public:
  HookedFunction() { orig_funcptr = NULL; }
  ~HookedFunction() {}

  // Returns the real function pointer once it has been filled in, or NULL
  // before the hooked library has been discovered.
  FuncType operator()() { return (FuncType)orig_funcptr; }

  void SetFuncPtr(void *ptr) { orig_funcptr = ptr; }

  void Register(const char *module_name, const char *function, void *destination_function_ptr)
  {
    LibraryHooks::RegisterFunctionHook(
        module_name, FunctionHook(function, &orig_funcptr, destination_function_ptr));
  }

private:
  void *orig_funcptr;
};

// While an instance of this is alive, the loader interception passes calls
// through without redirecting them. Use it around a GetProcAddress() call when
// you explicitly want the real export instead of a hook.
struct HOOKS_API ScopedSuppressHooking
{
  ScopedSuppressHooking();
  ~ScopedSuppressHooking();

  ScopedSuppressHooking(const ScopedSuppressHooking &) = delete;
  ScopedSuppressHooking &operator=(const ScopedSuppressHooking &) = delete;

private:
  int m_PreviousCount;
};
