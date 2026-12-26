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

// Private interface shared by the hooking implementation. Not installed.

#pragma once

#include <cstdarg>

#include "hooks.h"

namespace hooks_detail
{
// Returns true if a message of this level would currently be emitted.
bool LogEnabled(HookLogLevel level);

// printf-style logging. Formats lazily: nothing is formatted when the level is
// filtered out.
void Log(HookLogLevel level, const char *format, ...);

// Where messages go when no user callback is installed. Implemented by the
// platform backend, no-op when the platform has no debug output.
void PlatformDebugOutput(const char *message);
}

// Set HOOKS_STRIP_DEBUG_LOGS to compile out the chatty path entirely.
#if defined(HOOKS_STRIP_DEBUG_LOGS)
#define HOOKS_DEBUG(...) ((void)0)
#else
#define HOOKS_DEBUG(...) ::hooks_detail::Log(HookLogLevel_Debug, __VA_ARGS__)
#endif

#define HOOKS_COMMENT(...) ::hooks_detail::Log(HookLogLevel_Comment, __VA_ARGS__)
#define HOOKS_WARN(...) ::hooks_detail::Log(HookLogLevel_Warning, __VA_ARGS__)
#define HOOKS_ERROR(...) ::hooks_detail::Log(HookLogLevel_Error, __VA_ARGS__)
