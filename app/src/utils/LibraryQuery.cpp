//
//  LibraryQuery.cpp
//  Equinox
//

#include "LibraryQuery.hpp"

#include <algorithm>

namespace library {

Fitting fitOf(uint64_t size, uint64_t toDownload, uint64_t committed, const Space& space) {
    Fitting result;
    if (size == 0) return result;
    const uint64_t card = space.card > committed ? space.card - committed : 0;
    if (card < toDownload) {
        result.fit = Fit::No;
        result.missing = toDownload - card;
        return result;
    }
    const bool onCard = card - toDownload >= size;
    const bool onInternal = space.hasInternal && space.internal >= kInternalMargin &&
                            space.internal - kInternalMargin >= size;
    result.fit = onCard && onInternal ? Fit::Both
                 : onCard             ? Fit::CardOnly
                 : onInternal         ? Fit::InternalOnly
                                      : Fit::DownloadOnly;
    return result;
}

bool matches(const Entry& entry, const std::string& search) {
    if (search.empty()) return true;
    const auto has = [&](const std::string& text) { return fold(text).find(search) != std::string::npos; };
    return has(entry.title) || has(entry.developer) || has(entry.publisher) ||
           std::any_of(entry.genre.begin(), entry.genre.end(), has);
}

Arranged arrange(const Catalog& catalog, const std::vector<Mark>& marks, const Query& query) {
    Arranged out;
    const std::string search = fold(query.search);
    const auto markOf = [&](size_t i) { return i < marks.size() ? marks[i] : Mark{}; };
    for (size_t i = 0; i < catalog.entries.size(); i++) {
        if (!matches(catalog.entries[i], search)) continue;
        if (query.fitsOnly) {
            const Mark mark = markOf(i);
            if (mark.fit == Fit::Unknown) out.noSize++;
            // What is installed takes no more room: it stays.
            if (!mark.installed && !fits(mark.fit)) continue;
        }
        out.order.push_back(i);
    }
    // The catalog is in title order already: a stable sort keeps it among equals.
    // Each key is "smaller comes first"; absent values get the largest.
    std::vector<uint64_t> key(catalog.entries.size(), 0);
    const uint64_t last = UINT64_MAX;
    switch (query.sort) {
    case Sort::TitleAz:
        return out;
    case Sort::TitleZa:
        std::reverse(out.order.begin(), out.order.end());
        // Titles equal but for case and accents: back in the catalog's order.
        std::stable_sort(out.order.begin(), out.order.end(), [&](size_t a, size_t b) {
            return fold(catalog.entries[a].title) > fold(catalog.entries[b].title);
        });
        return out;
    case Sort::YearNew:
    case Sort::YearOld:
        for (size_t i : out.order) {
            const int year = catalog.entries[i].year;
            key[i] = year == 0 ? last : query.sort == Sort::YearNew ? static_cast<uint64_t>(3000 - year) : year;
        }
        break;
    case Sort::SizeBig:
    case Sort::SizeSmall:
        for (size_t i : out.order) {
            const uint64_t size = catalog.entries[i].bytes;
            key[i] = size == 0 ? last : query.sort == Sort::SizeBig ? last - 1 - size : size;
        }
        break;
    case Sort::InstalledLast:
    case Sort::InstalledFirst:
        for (size_t i : out.order) key[i] = markOf(i).installed == (query.sort == Sort::InstalledLast);
        break;
    case Sort::FitsFirst:
        for (size_t i : out.order) {
            const Mark mark = markOf(i);
            key[i] = fits(mark.fit) ? 0 : mark.fit == Fit::DownloadOnly ? 1 : mark.fit == Fit::No ? 2
                     : mark.installed || mark.fit == Fit::NotNeeded ? 4 : 3;
        }
        break;
    }
    std::stable_sort(out.order.begin(), out.order.end(), [&](size_t a, size_t b) { return key[a] < key[b]; });
    return out;
}

Page pageAt(size_t items, size_t perPage, size_t page) {
    Page out;
    if (perPage == 0 || items == 0) return out;
    out.pages = (items + perPage - 1) / perPage;
    out.page = std::min(page, out.pages - 1);
    out.first = out.page * perPage;
    out.count = std::min(perPage, items - out.first);
    return out;
}

Place placeAfter(const Catalog& catalog, const Arranged& arranged, const std::string& selectedId,
                 size_t perPage, size_t page, bool reset) {
    if (reset || perPage == 0) return {};
    for (size_t position = 0; position < arranged.order.size(); position++)
        if (catalog.entries[arranged.order[position]].id == selectedId) return {position / perPage, position};
    const Page there = pageAt(arranged.order.size(), perPage, page);
    return {there.page, there.first};
}

}  // namespace library
