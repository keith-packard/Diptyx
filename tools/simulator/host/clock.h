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
// The device's time, modeled (--model): the firmware's clock (esp_timer_get_time) and every
// wait follow a virtual clock instead of the computer's, so the simulator says how long the
// device takes, and the firmware's decisions by the clock (presses coming while the panels
// update, drafts finished a second after the last, the panels powered down) come out as the
// device's do.
//
// The main task's computing advances the clock by its host CPU time times a factor, its card
// operations by their modeled costs (host/paths.cpp), and its waits by as long as what it
// waits for takes. The model threads (the display task, whose transfers and refreshes the
// panels' model times, and the press injector) each keep a time of their own, at or ahead of
// the clock, and wait for the clock to reach it before anything another thread could see.
// Semaphores, notifications, and their waits are all under the clock's one lock (host/
// freertos.cpp). Without --model, the clock is the computer's and nothing is modeled.
#pragma once
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace Clock {

extern bool modeled;
// The device's CPU time over the host's, for the main task outside the profile's components
// (--cpu-ratio); within one, the component's own (host/clock.cpp), with -DPROFILE=ON.
extern double cpuRatio;

// The thread that is the firmware's main task, and the threads that are model threads.
void setMainThread();
bool onMainThread();
void joinModel();
bool onModelThread();

// Microseconds, as esp_timer_get_time gives them: the clock, or a model thread's own time.
int64_t now();
// This thread spends modeled time: a card operation, a transfer to a panel.
void spend(int64_t us);
// The main task's computing is not counted while one is held: the simulator's own work (its
// log, its pictures, the host's file calls, whose device cost is spent instead).
struct Uncounted {
    Uncounted();
    ~Uncounted();
};

// A model thread waits until the clock reaches its own time plus us (vTaskDelay); the main
// task, so waiting, is idle that long.
void sleepFor(int64_t us);
// The main task, idle, lets the clock run to at, and waits for the model threads due by then.
void idleUntil(int64_t at);
// The earliest time a model thread waits for, or INT64_MAX.
int64_t nextWake();
// The clock's time, the host CPU it has counted and how often, and the thread's CPU ("clock").
std::string stats();
// The main task waits until every model thread due by now has run and waits again.
void catchUp();

// Events (a semaphore's count, a task's notification) are kept under this lock.
std::unique_lock<std::mutex> lock();
// Wait, holding the lock, until ready() or the clock reaches deadline (INT64_MAX for none);
// waiters is the event's list of model threads waiting on it, and givenAt the time it was
// last given, which a model thread's own time is brought up to. Returns ready()'s answer.
bool wait(std::unique_lock<std::mutex> &held, const std::function<bool()> &ready, int64_t deadline,
          void *&waiters, const int64_t &givenAt);
// The event was given, holding the lock: its waiters run again. Returns the giver's time,
// which a model thread first waits for the clock to reach.
int64_t give(std::unique_lock<std::mutex> &held, void *&waiters);

}
