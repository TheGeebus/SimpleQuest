// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#if !UE_BUILD_SHIPPING

#include "Utilities/SimpleCoreLog.h"

/** Print DisplayString to the log and also to the screen (in Color) for Duration (in seconds). Key = -1 means every call prints to the screen separately. */
#define LOG_IT(Key, Duration, Color, DisplayString, ...) \
do { \
const FString SQDebugMsg = FString::Printf(TEXT("[%s] : ") DisplayString, UTF8_TO_TCHAR(__FUNCTION__) __VA_OPT__(,) __VA_ARGS__); \
UE_LOG(LogSimpleCore, Warning, TEXT("%s"), *SQDebugMsg); \
if (GEngine) GEngine->AddOnScreenDebugMessage(Key, Duration, Color, SQDebugMsg); \
} while(0)

#else

#define LOG_IT(Key, Duration, Color, DisplayString, ...) do {} while (0)

#endif

/** Print DisplayString to the log and also to the screen (in Color) for 3 seconds */
#define LOG_IT_BABY(Color, DisplayString, ...) \
LOG_IT(-1, 3.f, Color, DisplayString __VA_OPT__(,) __VA_ARGS__)

/**
 * Print DisplayString to the log and to the screen (in Color) for 3 seconds, replacing this line's prior message from the same PIE world.
 * Fine to call every tick: the screen keeps one message per line in each PIE world, and the log records every call. Instances in the
 * same world share that message. Use LOG_IT_KEYED_OBJECT or LOG_IT_KEYED_THIS to give each its own.
 */
#define LOG_IT_KEYED(Color, DisplayString, ...) \
LOG_IT((int32)HashCombine(GetTypeHash(FString(TEXT(__FILE__))), __LINE__, UE::GetPlayInEditorID()), 3.f, Color, DisplayString __VA_OPT__(,) __VA_ARGS__)

/**
 * Print DisplayString to the log and to the screen (in Color) for 3 seconds, replacing this line's prior message from the ObjectPtr.
 * Fine to call every tick: the screen keeps one message per instance, and the log records every call.
 */
#define LOG_IT_KEYED_OBJECT(ObjectPtr, Color, DisplayString, ...) \
LOG_IT((int32)PointerHash(ObjectPtr, HashCombine(GetTypeHash(FString(TEXT(__FILE__))), __LINE__)), 3.f, Color, DisplayString __VA_OPT__(,) __VA_ARGS__) 

/**
 * Print DisplayString to the log and to the screen (in Color) for 3 seconds, replacing this line's prior message from this object, so
 * each instance gets its own message. Fine to call every tick: the screen keeps one message per instance, and the log records every call.
 * 
 * Member functions only, since free and static functions have no `this`.
 */
#define LOG_IT_KEYED_THIS(Color, DisplayString, ...) \
LOG_IT_KEYED_OBJECT(this, Color, DisplayString __VA_OPT__(,) __VA_ARGS__)

/** Print DisplayString to the log and also to the screen (in Color) for the rest of the session (probably) */
#define LOG_IT_FOREVER(Color, DisplayString, ...) \
LOG_IT(-1, 999999.f, Color, DisplayString __VA_OPT__(,) __VA_ARGS__)