//
//  RowCursor.hpp
//  Equinox
//
//  Where the cursor of a list can rest when some of its rows are titles, the
//  grey group names that the cursor passes over. Kept apart from the list so
//  it can be tested without the UI.
//

#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>

namespace list_cursor {

// The row nearest to `index` (clamped into the list) that is not a title. It looks the way
// of `direction` first, then the other way when only titles are that way. `index` itself
// when every row is a title, or when there are no rows.
inline std::size_t nearestRow(std::size_t count, std::size_t index, int direction,
                             const std::function<bool(std::size_t)>& isTitle) {
    if (count == 0)
        return 0;
    if (index >= count)
        index = count - 1;
    if (!isTitle)
        return index;
    const long step = direction < 0 ? -1 : 1;
    for (long turn : {step, -step}) {
        for (long i = static_cast<long>(index); i >= 0 && i < static_cast<long>(count); i += turn) {
            if (!isTitle(static_cast<std::size_t>(i)))
                return static_cast<std::size_t>(i);
        }
    }
    return index;
}

} // namespace list_cursor
