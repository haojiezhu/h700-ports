#pragma once

#include <MSL_C++/include/functional.hpp>

namespace galaxy::compat {
// Petari's array algorithms pass each element's address to the callback.
template<class T, class Function>
Function for_each_array(T* first, T* last, Function function) {
    for (; first != last; ++first) function(first);
    return function;
}
template<class T, class Predicate>
T* find_if_array(T* first, T* last, Predicate predicate) {
    for (; first != last && !predicate(first); ++first) {}
    return first;
}
} // namespace galaxy::compat
