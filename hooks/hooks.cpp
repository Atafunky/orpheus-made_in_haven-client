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

// Platform independent half of the hooking layer: the registry of hook sets and
// the logging sink. The platform backend (win32_hook.cpp on Windows) implements
// the LibraryHooks statics that actually touch modules.

#include "hooks_internal.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace
{
std::mutex g_LogMutex;
HookLogCallback g_LogCallback;
HookLogLevel g_MinLogLevel = HookLogLevel_Warning;

std::string FormatMessage(const char *format, va_list args)
{
  if(format == NULL)
    return std::string();

  va_list copy;
  va_copy(copy, args);
  const int length = vsnprintf(NULL, 0, format, copy);
  va_end(copy);

  if(length <= 0)
    return std::string(format);

  std::string message(size_t(length) + 1, '\0');
  vsnprintf(message.data(), message.size(), format, args);
  message.resize(size_t(length));
  return message;
}
}

namespace hooks_detail
{
bool LogEnabled(HookLogLevel level)
{
  std::lock_guard<std::mutex> lock(g_LogMutex);
  return level >= g_MinLogLevel;
}

void Log(HookLogLevel level, const char *format, ...)
{
  HookLogCallback callback;
  {
    std::lock_guard<std::mutex> lock(g_LogMutex);
    if(level < g_MinLogLevel)
      return;
    callback = g_LogCallback;
  }

  // Formatting and delivery happen without the lock so a callback can call
  // back into the hooking API (including SetLogCallback) without deadlocking.
  va_list args;
  va_start(args, format);
  const std::string message = FormatMessage(format, args);
  va_end(args);

  if(callback)
    callback(level, message.c_str());
  else
    PlatformDebugOutput(message.c_str());
}
}

std::vector<LibraryHook *> &LibraryHook::RegisteredHooks()
{
  // Function local static: constructed on first use and outlives every global
  // hook set, so hook set destructors at process shutdown are still safe.
  static std::vector<LibraryHook *> hooks;
  return hooks;
}

LibraryHook::LibraryHook()
{
  RegisteredHooks().push_back(this);
}

LibraryHook::~LibraryHook()
{
  std::vector<LibraryHook *> &hooks = RegisteredHooks();
  hooks.erase(std::remove(hooks.begin(), hooks.end(), this), hooks.end());
}

void LibraryHooks::RegisterHooks()
{
  // A hook set must not recursively trigger a second registration; that would
  // re-enter the backend while it is already applying hooks.
  static std::atomic<bool> registrationInProgress{false};
  bool expected = false;
  if(!registrationInProgress.compare_exchange_strong(expected, true))
  {
    HOOKS_ERROR("LibraryHooks::RegisterHooks() re-entered, ignoring the nested call");
    return;
  }

  struct RegistrationGuard
  {
    std::atomic<bool> &Flag;
    ~RegistrationGuard() { Flag.store(false); }
  } guard{registrationInProgress};

  BeginHookRegistration();

  // Indexed loop: a hook set that is created while registering would otherwise
  // invalidate an iterator, and a newly created set may still need a chance to
  // register itself.
  std::vector<LibraryHook *> &hooks = LibraryHook::RegisteredHooks();
  for(size_t i = 0; i < hooks.size(); i++)
  {
    if(hooks[i])
      hooks[i]->RegisterHooks();
  }

  EndHookRegistration();
}

void LibraryHooks::RemoveHookCallbacks()
{
  std::vector<LibraryHook *> &hooks = LibraryHook::RegisteredHooks();
  for(size_t i = 0; i < hooks.size(); i++)
  {
    if(hooks[i])
      hooks[i]->RemoveHooks();
  }
}

void LibraryHooks::OptionsUpdated()
{
  std::vector<LibraryHook *> &hooks = LibraryHook::RegisteredHooks();
  for(size_t i = 0; i < hooks.size(); i++)
  {
    if(hooks[i])
      hooks[i]->OptionsUpdated();
  }
}

void LibraryHooks::SetLogCallback(HookLogCallback callback)
{
  std::lock_guard<std::mutex> lock(g_LogMutex);
  g_LogCallback = std::move(callback);
}

void LibraryHooks::SetLogLevel(HookLogLevel minimumLevel)
{
  std::lock_guard<std::mutex> lock(g_LogMutex);
  g_MinLogLevel = minimumLevel;
}
