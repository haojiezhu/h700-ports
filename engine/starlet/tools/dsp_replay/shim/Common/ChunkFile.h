// State saving is not used by the replayer.
#pragma once
#include <cstddef>
class PointerWrap {
public:
  template <class T> void Do(T&) {}
  template <class T> void DoArray(T*, std::size_t) {}
  template <class T, std::size_t N> void DoArray(T (&)[N]) {}
  template <class T> void DoArray(T&) {}
  bool IsReadMode() const { return false; }
};
