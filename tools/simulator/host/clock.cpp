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
#include "clock.h"
#include "esp_timer.h"
#include "profile.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <thread>
#include <vector>

namespace Clock {

bool modeled = false;
// The device's CPU time over the host's outside every profiled component: fitted to the
// menus' presses (2026-12-19: 251 ms a move on the device, 26 ms on the host).
double cpuRatio = 9.5;

// Within a profiled component, its own factor: the host model fitted to 8 books on
// 2026-12-14 (ISSUES.md, "The host model"), and for components it did not fit, the nearest
// kind of work's (zip reads as chapter reads, shaping and bidi as text, engravings as
// pictures). The card's own time is the card model's (host/cardModel.cpp); the host's file
// calls are not counted.
static const double SPAN_RATIOS[PROFILE_COUNT] = {
    1,     // card
    101,   // zip
    92,    // font reads
    87,    // glyphs
    173,   // text
    520,   // styles
    123,   // pictures
    123,   // picture sizes
    227,   // visits
    92,    // measuring
    89,    // hyphens
    137,   // lines
    101,   // chapter reads
    322,   // parse
    123,   // engravings
    173,   // shaping
    173,   // bidi
};

// The factor for the time since the clock was last read: the profile's innermost component's,
// where the build has the profile (-DPROFILE=ON), else the one factor.
static double ratioNow()
{
#ifdef DIPTYX_PROFILE
    int c = profileCurrent;
    if (c >= 0 && c < PROFILE_COUNT) return SPAN_RATIOS[c];
#endif
    return cpuRatio;
}

namespace {

const int64_t NEVER = INT64_MAX;

struct ModelThread {
    int64_t local = 0;      // its own time, at or ahead of the clock while it runs
    int64_t wake = NEVER;   // while waiting: when the clock wakes it
    bool running = true;
    std::condition_variable cv;
};
using Waiters = std::vector<ModelThread *>;

std::mutex m;
std::condition_variable settled;   // a model thread stopped running, or an event the main task waits on
int64_t V = 0;                     // the clock
int runningCount = 0;
std::vector<ModelThread *> threads;
std::thread::id mainId;
bool mainKnown = false;
thread_local ModelThread *self = nullptr;

// The main task's CPU time counted so far, and how deep it is in uncounted work.
thread_local int64_t cpuSeen = -1;
thread_local int uncounted = 0;

int64_t threadCpuNs()
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int64_t realUs()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

bool isMain() { return mainKnown && std::this_thread::get_id() == mainId; }

// Wake the model threads the clock has reached, holding the lock.
void wakeDue()
{
    for (ModelThread *t : threads)
        if (!t->running && t->wake <= V) {
            t->running = true;
            runningCount++;
            t->cv.notify_one();
        }
}

int64_t nextWakeLocked()
{
    int64_t next = NEVER;
    for (ModelThread *t : threads)
        if (!t->running) next = std::min(next, t->wake);
    return next;
}

std::atomic<int64_t> accrued{0}, accruals{0};   // for "clock": the host CPU counted, and how often

// The main task's computing since it was last counted, added to the clock.
void accrue()
{
    int64_t cpu = threadCpuNs();
    if (cpuSeen >= 0 && !uncounted) {
        accrued += cpu - cpuSeen;
        accruals++;
        int64_t spent = (int64_t)((cpu - cpuSeen) * ratioNow() / 1000);
        if (spent > 0) {
            std::lock_guard<std::mutex> g(m);
            V += spent;
            wakeDue();
        }
    }
    cpuSeen = cpu;
}

void catchUpLocked(std::unique_lock<std::mutex> &held)
{
    settled.wait(held, [] { return runningCount == 0; });
}

// A model thread waits, holding the lock, until it runs again (woken by the clock at wake,
// or by an event).
void block(std::unique_lock<std::mutex> &held, int64_t wake)
{
    self->wake = wake;
    self->running = false;
    runningCount--;
    settled.notify_all();
    wakeDue();   // the clock may be there already
    self->cv.wait(held, [] { return self->running; });
    self->wake = NEVER;
}

void sleepUntilLocked(std::unique_lock<std::mutex> &held, int64_t t)
{
    if (V < t) block(held, t);
    self->local = std::max(self->local, t);
}

}

void setMainThread()
{
    mainId = std::this_thread::get_id();
    mainKnown = true;
    cpuSeen = threadCpuNs();
}

bool onMainThread() { return isMain(); }
bool onModelThread() { return self != nullptr; }

void joinModel()
{
    if (!modeled || self) return;
    std::lock_guard<std::mutex> g(m);
    self = new ModelThread;
    self->local = V;
    threads.push_back(self);
    runningCount++;
}

int64_t now()
{
    if (!modeled) return realUs();
    if (self) return self->local;
    if (isMain()) accrue();
    std::lock_guard<std::mutex> g(m);
    return V;
}

void spend(int64_t us)
{
    if (!modeled || us <= 0) return;
    if (self) {
        self->local += us;
        return;
    }
    if (!isMain()) return;
    accrue();
    std::lock_guard<std::mutex> g(m);
    V += us;
    wakeDue();
}

Uncounted::Uncounted()
{
    if (modeled && isMain()) {
        if (!uncounted) accrue();
        uncounted++;
    }
}

Uncounted::~Uncounted()
{
    if (modeled && isMain() && !--uncounted) cpuSeen = threadCpuNs();
}

void sleepFor(int64_t us)
{
    if (!modeled) {
        std::this_thread::sleep_for(std::chrono::microseconds(us));
        return;
    }
    if (self) {
        std::unique_lock<std::mutex> held(m);
        sleepUntilLocked(held, self->local + us);
        return;
    }
    if (isMain()) idleUntil(now() + us);
}

void idleUntil(int64_t at)
{
    if (!modeled) return;
    if (isMain()) accrue();
    std::unique_lock<std::mutex> held(m);
    // Through each model thread's wake on the way, so each runs at its time.
    for (;;) {
        catchUpLocked(held);
        int64_t next = std::min(nextWakeLocked(), at);
        if (next <= V) {
            if (at <= V) break;
            // A thread due now that has not run yet: let it.
            wakeDue();
            continue;
        }
        V = next;
        wakeDue();
        if (next == at) {
            catchUpLocked(held);
            break;
        }
    }
    if (isMain()) cpuSeen = threadCpuNs();
}

std::string stats()
{
    char s[160];
    snprintf(s, sizeof s, "clock: %lld us, host cpu counted %lld us in %lld accruals, main thread cpu %lld us", (long long)V,
             (long long)(accrued / 1000), (long long)accruals.load(), (long long)(threadCpuNs() / 1000));
    return s;
}

int64_t nextWake()
{
    std::lock_guard<std::mutex> g(m);
    return nextWakeLocked();
}

void catchUp()
{
    if (!modeled) return;
    if (isMain()) accrue();
    std::unique_lock<std::mutex> held(m);
    catchUpLocked(held);
    if (isMain()) cpuSeen = threadCpuNs();
}

std::unique_lock<std::mutex> lock()
{
    if (isMain()) accrue();
    return std::unique_lock<std::mutex>(m);
}

bool wait(std::unique_lock<std::mutex> &held, const std::function<bool()> &ready, int64_t deadline, void *&waiters,
          const int64_t &givenAt)
{
    if (self) {
        // A model thread: waits for the event or its deadline, and its time comes up to the
        // event's.
        if (!waiters) waiters = new Waiters;
        Waiters &list = *static_cast<Waiters *>(waiters);
        while (!ready()) {
            if (deadline != NEVER && self->local >= deadline) return false;
            list.push_back(self);
            block(held, deadline);
            list.erase(std::remove(list.begin(), list.end(), self), list.end());
            // It goes on from the deadline it woke at, or the event's time (below): the clock
            // may have gone past either, by as much as the main task's computing between its
            // calls to it, and the device's display task runs on its own core meanwhile. Waits
            // ran late by that much (a 36-frame refresh 510 ms where it takes 377).
            if (!ready()) self->local = std::max(self->local, std::min(V, deadline));
        }
        self->local = std::max(self->local, givenAt);
        return true;
    }
    if (isMain()) {
        // The main task: waiting is idle time, through the model threads' wakes, until the
        // event or the deadline.
        for (;;) {
            catchUpLocked(held);
            if (ready()) {
                cpuSeen = threadCpuNs();
                return true;
            }
            if (V >= deadline) {
                cpuSeen = threadCpuNs();
                return false;
            }
            int64_t next = std::min(nextWakeLocked(), deadline);
            if (next == NEVER) {
                // Only another thread outside the model (the console's reader) can end this.
                settled.wait_for(held, std::chrono::milliseconds(100));
                continue;
            }
            V = std::max(V, next);
            wakeDue();
        }
    }
    // Another thread (the console's reader, the window): it waits in the computer's time.
    while (!ready()) {
        if (deadline != NEVER && V >= deadline) return false;
        settled.wait_for(held, std::chrono::milliseconds(10));
    }
    return true;
}

int64_t give(std::unique_lock<std::mutex> &held, void *&waiters)
{
    int64_t at = V;
    if (self) {
        // Given at the model thread's own time, once the clock is there.
        sleepUntilLocked(held, self->local);
        at = self->local;
    }
    if (waiters)
        for (ModelThread *t : *static_cast<Waiters *>(waiters))
            if (!t->running) {
                t->running = true;
                runningCount++;
                t->cv.notify_one();
            }
    settled.notify_all();
    return at;
}

}

extern "C" int64_t esp_timer_get_time(void) { return Clock::now(); }
