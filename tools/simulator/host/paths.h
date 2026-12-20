/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <string>

// The host's folders the firmware's paths name (host/paths.cpp).
namespace Paths {
extern std::string card, state, assets, collections;
// A firmware path's host path to read: the card's file, else the installed collections'
// (as if on the card), else the computer's font of that name in the fonts folder.
std::string map(const char *path);
// A firmware path's host path to write or remove: always the card's own.
std::string mapWrite(const char *path);
// Card paths looked up (opened, statted, listed, as each costs the device a search of the
// folder on the card), for the "heap" command's count of a book's lookups.
extern long cardLookups;
// A path under the card, after /sdcard (or /fat), or null.
const char *onCard(const char *path);
// The installed collections' folder standing for a card folder, or "" if none.
std::string sharedFolder(const char *path);
// Fill in the card and settings folders not given, by the system's conventions, and make them.
void useDefaults();
// The environment's DUODECIMO_NAME, else DIPTYX_NAME as the simulator was first named, or
// null if neither is set (NAME given without its prefix, as "CARD_TRACE").
const char *environment(const char *name);
}
struct stat;
int hostStat(const char *path, struct stat *st);
