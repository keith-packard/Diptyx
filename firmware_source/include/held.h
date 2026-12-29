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

// A value an object holds only while it needs it, in a block of its own: so that a large value
// used now and then (a float being gathered, a first letter's style) neither makes its holder
// one large block, which a pool broken into small free pieces cannot give, nor takes its room
// while it is not used. Copying copies the value; moving moves the block.

#pragma once

#include <memory>

template <class T> class Held
{
public:
  Held() = default;
  Held(const Held &other) : value(other.value ? new T(*other.value) : nullptr) {}
  Held(Held &&) noexcept = default;
  Held &operator=(const Held &other)
  {
    if (this != &other) value.reset(other.value ? new T(*other.value) : nullptr);
    return *this;
  }
  Held &operator=(Held &&) noexcept = default;

  explicit operator bool() const { return bool(value); }
  T &operator*() const { return *value; }
  T *operator->() const { return value.get(); }
  // The value, made (as T()) if there is none.
  T &make()
  {
    if (!value) value.reset(new T());
    return *value;
  }
  // The value made anew as T().
  T &fresh()
  {
    if (value) *value = T();
    else value.reset(new T());
    return *value;
  }
  void clear() { value.reset(); }

private:
  std::unique_ptr<T> value;
};
