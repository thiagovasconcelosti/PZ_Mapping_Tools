// MSVC 14.50+ removed stdext::make_checked_array_iterator, still used by the
// Qt 5.14 headers (qvector.h, qlist.h). Forced-included by compilar.ps1 only
// for those compilers.
#pragma once
#if defined(_MSC_VER) && defined(__cplusplus) && _MSC_VER >= 1950
#include <cstddef>
namespace stdext {
template <class T>
inline T *make_checked_array_iterator(T *ptr, std::size_t, std::size_t = 0) { return ptr; }
template <class T>
inline T make_unchecked_array_iterator(T ptr) { return ptr; }
}
#endif
