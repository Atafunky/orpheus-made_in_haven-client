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

// Windows-only extensions to the hooking layer. Kept in a separate header so
// that hooks.h stays free of windows.h and can be shared with other platforms.

#pragma once

#include "hooks.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <string>

// Stop scanning all modules automatically. After calling this, only modules
// passed to Win32_ManualHookModule() are processed, which is useful for hosts
// that manage injection/loading themselves.
HOOKS_API void Win32_RegisterManualModuleHooking();

// Called before the real LoadLibrary* is invoked. Returning a non-null module
// makes the hook use that module as the result and skips the automatic rescan
// for that load. Return null to let the real load proceed normally.
HOOKS_API void Win32_InterceptLibraryLoads(
    std::function<HMODULE(const std::string &libraryName, HANDLE fileHandle, DWORD flags)> callback);

// Immediately hook `module`, which is assumed to have been loaded without the
// intercepted LoadLibrary path (e.g. by the loader itself or by a custom
// loader). Also binds the hook set that is registered under `modName`, if any,
// and fires its pending load callbacks.
HOOKS_API void Win32_ManualHookModule(std::string modName, HMODULE module);

#endif    // _WIN32
