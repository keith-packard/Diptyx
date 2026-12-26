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
// The simulator's FreeRTOS: a task is a thread, a semaphore or a task's notification a
// counter under a condition variable, and a critical section one recursive lock, which is
// all the firmware asks of them.
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "allocation.h"
#include "clock.h"
#include "sim.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

static const auto started = std::chrono::steady_clock::now();
static std::recursive_mutex critical;

void hostEnterCritical(void) { critical.lock(); }
void hostExitCritical(void) { critical.unlock(); }

struct Counter {
    std::mutex lock;
    std::condition_variable changed;
    uint32_t count = 0, max = UINT32_MAX;
    // In the modeled time (--model), the count is kept under the clock's lock, and waits
    // follow its time (host/clock.h): the model threads waiting, and when it was last given.
    void *waiters = nullptr;
    int64_t givenAt = 0;
    bool take(TickType_t wait, bool clear, uint32_t *taken)
    {
        auto ready = [&] { return count > 0; };
        if (Clock::modeled) {
            // The deadline first: the clock's time is read under its lock.
            int64_t deadline = wait == portMAX_DELAY ? INT64_MAX : Clock::now() + (int64_t)wait * 1000;
            std::unique_lock<std::mutex> held = Clock::lock();
            if (!Clock::wait(held, ready, deadline, waiters, givenAt)) return false;
        } else {
            std::unique_lock<std::mutex> guard(lock);
            if (wait == portMAX_DELAY) changed.wait(guard, ready);
            else if (!changed.wait_for(guard, std::chrono::milliseconds(wait), ready)) return false;
        }
        if (taken) *taken = count;
        count = clear ? 0 : count - 1;
        return true;
    }
    void give()
    {
        if (Clock::modeled) {
            std::unique_lock<std::mutex> held = Clock::lock();
            if (count < max) count++;
            givenAt = Clock::give(held, waiters);
            return;
        }
        std::lock_guard<std::mutex> guard(lock);
        if (count < max) count++;
        changed.notify_all();
    }
    uint32_t value()
    {
        if (Clock::modeled) {
            // What the main task sees once the model threads due have run.
            if (Clock::onMainThread()) Clock::catchUp();
            std::unique_lock<std::mutex> held = Clock::lock();
            return count;
        }
        std::lock_guard<std::mutex> guard(lock);
        return count;
    }
};

struct HostTask {
    Counter notified;
    std::thread thread;
};
struct HostSemaphore : Counter {};

static thread_local HostTask *currentTask = nullptr;
static HostTask mainTask;
// The task the simulator's own threads are (Sim::hostThread): none of the firmware's, and
// not the main task, which a thread not made as a task would otherwise be taken for.
static HostTask hostTask;

void Sim::hostThread() { currentTask = &hostTask; }

void vTaskDelay(TickType_t ticks)
{
    if (Clock::modeled) Clock::sleepFor((int64_t)ticks * 1000);
    else std::this_thread::sleep_for(std::chrono::milliseconds(ticks));
}

TickType_t xTaskGetTickCount(void)
{
    if (Clock::modeled) return (TickType_t)(Clock::now() / 1000);
    return (TickType_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
}

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return currentTask ? currentTask : &mainTask; }

// A task's stack and its control block, as ESP-IDF's FreeRTOS takes them from the heap (the
// stack first, as the stack grows down), so the emulated heap (--tlsf) holds them as the
// device's does; the thread's own stack is the host's. Kept, as the firmware's tasks last.
// The C3's task control block is 344 bytes.
void Sim::takeTaskMemory(uint32_t stack)
{
    static const size_t TASK_CONTROL = 344;
    // Chained through the control blocks, so the compiler cannot drop them as unused.
    static void *tasks = nullptr;
    void *stackBlock = malloc(stack);
    void **control = static_cast<void **>(malloc(TASK_CONTROL));
    if (!control) return;
    control[0] = tasks;
    control[1] = stackBlock;
    tasks = control;
}

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t code, const char *, uint32_t stack, void *argument, UBaseType_t,
                                   TaskHandle_t *created, BaseType_t)
{
    Sim::takeTaskMemory(stack);
    // The host's thread and its record, which the device has not.
    Sim::HostMemory host;
    HostTask *task = new HostTask;
    if (created) *created = task;
    // In the modeled time, the task is a model thread from its start, before its creator
    // goes on to give it anything.
    std::mutex startLock;
    std::condition_variable startCv;
    bool joined = false;
    task->thread = std::thread([&, task, code, argument] {
        currentTask = task;
        Clock::joinModel();
        {
            std::lock_guard<std::mutex> g(startLock);
            joined = true;
            startCv.notify_all();
        }
        code(argument);
    });
    {
        std::unique_lock<std::mutex> g(startLock);
        startCv.wait(g, [&] { return joined; });
    }
    task->thread.detach();
    return pdPASS;
}

BaseType_t xTaskCreate(TaskFunction_t code, const char *name, uint32_t stack, void *argument, UBaseType_t priority,
                       TaskHandle_t *created)
{
    return xTaskCreatePinnedToCore(code, name, stack, argument, priority, created, 0);
}

// A task deleting itself ends its thread; the host's tasks are never deleted by others.
void vTaskDelete(TaskHandle_t task)
{
    if (!task || task == currentTask) {
        while (true) std::this_thread::sleep_for(std::chrono::hours(1));
    }
}

BaseType_t xTaskNotifyGive(TaskHandle_t task)
{
    (task ? task : &mainTask)->notified.give();
    return pdPASS;
}

void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *) { xTaskNotifyGive(task); }

uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait)
{
    uint32_t taken = 0;
    static_cast<HostTask *>(xTaskGetCurrentTaskHandle())->notified.take(wait, clear, &taken);
    return taken;
}

// The device's FreeRTOS makes its semaphores and queues from the heap, outside the firmware's
// pools (allocation.h): so do these, which the pools otherwise held a block of in whatever
// mode first made one (the main loop's wait, made at its first wake).
SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    Memory::OutsidePools outside;
    Sim::HostMemory host;
    HostSemaphore *s = new HostSemaphore;
    s->max = 1;
    return s;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    HostSemaphore *s = xSemaphoreCreateBinary();
    s->count = 1;
    return s;
}

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial)
{
    Memory::OutsidePools outside;
    Sim::HostMemory host;
    HostSemaphore *s = new HostSemaphore;
    s->max = max;
    s->count = initial;
    return s;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait) { return s->take(wait, false, nullptr) ? pdTRUE : pdFALSE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    s->give();
    return pdTRUE;
}
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t s, BaseType_t *) { return xSemaphoreGive(s); }
void vSemaphoreDelete(SemaphoreHandle_t s) { delete s; }
UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t s) { return s->value(); }
UBaseType_t uxTaskPriorityGet(TaskHandle_t) { return 1; }

struct HostQueue {
    std::mutex lock;
    std::condition_variable changed;
    std::deque<std::vector<uint8_t>> items;
    uint32_t length, itemSize;
};

QueueHandle_t xQueueCreate(uint32_t length, uint32_t itemSize)
{
    Memory::OutsidePools outside;
    Sim::HostMemory host;
    HostQueue *q = new HostQueue;
    q->length = length;
    q->itemSize = itemSize;
    return q;
}

int xQueueSend(QueueHandle_t q, const void *item, TickType_t)
{
    std::lock_guard<std::mutex> guard(q->lock);
    if (q->items.size() >= q->length) return pdFALSE;
    const uint8_t *bytes = static_cast<const uint8_t *>(item);
    q->items.emplace_back(bytes, bytes + q->itemSize);
    q->changed.notify_all();
    return pdTRUE;
}

int xQueueReceive(QueueHandle_t q, void *item, TickType_t wait)
{
    std::unique_lock<std::mutex> guard(q->lock);
    auto ready = [&] { return !q->items.empty(); };
    if (wait == portMAX_DELAY) q->changed.wait(guard, ready);
    else if (!q->changed.wait_for(guard, std::chrono::milliseconds(wait), ready)) return pdFALSE;
    memcpy(item, q->items.front().data(), q->itemSize);
    q->items.pop_front();
    return pdTRUE;
}

int xQueueReset(QueueHandle_t q)
{
    std::lock_guard<std::mutex> guard(q->lock);
    q->items.clear();
    return pdTRUE;
}

uint32_t uxQueueMessagesWaiting(QueueHandle_t q)
{
    std::lock_guard<std::mutex> guard(q->lock);
    return q->items.size();
}

void vQueueDelete(QueueHandle_t q) { delete q; }
