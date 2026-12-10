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

Picked pickedOf(const std::vector<PickFile>& files, const std::vector<bool>& on) {
    Picked out;
    for (size_t i = 0; i < files.size() && i < on.size(); i++) {
        if (!on[i]) continue;
        out.files++;
        out.bytes += files[i].size;
        if (files[i].package) out.packages += files[i].size;
    }
    return out;
}

Disks disksFor(const Picked& picked, uint64_t committed, const Space& space, bool stream) {
    Disks out;
    const uint64_t card = space.card > committed ? space.card - committed : 0;
    const uint64_t written = stream ? picked.bytes - picked.packages : picked.bytes;
    out.download = card >= written;
    if (!out.download) out.downloadMissing = written - card;
    out.asked = out.download && picked.packages > 0;
    if (!out.asked) return out;
    const uint64_t left = card - written, onCard = picked.packages + (stream ? kInternalMargin : 0);
    out.card = left >= onCard;
    if (!out.card) out.cardMissing = onCard - left;
    if (space.hasInternal) {
        const uint64_t need = picked.packages + kInternalMargin;
        out.internal = space.internal >= need;
        if (!out.internal) out.internalMissing = need - space.internal;
    }
    return out;
}

bool placeFor(const Disks& disks, Where wanted, Where& place) {
    if (!disks.asked || (!disks.card && !disks.internal)) return false;
    const bool there = wanted == Where::Card ? disks.card : disks.internal;
    place = there ? wanted : wanted == Where::Card ? Where::Internal : Where::Card;
    return true;
}

InstallPlan installPlan(uint64_t size, bool cardKnown, const Space& space, const Where* chosen) {
    const bool onCard = !cardKnown || space.card >= size;
    const bool onInternal = space.hasInternal && space.internal >= kInternalMargin &&
                            space.internal - kInternalMargin >= size;
    const auto fitsOn = [&](Where where) { return where == Where::Card ? onCard : onInternal; };
    if (chosen) {
        const Where other = *chosen == Where::Card ? Where::Internal : Where::Card;
        if (fitsOn(*chosen)) return {InstallStep::Install, *chosen};
        return fitsOn(other) ? InstallPlan{InstallStep::OfferOther, other} : InstallPlan{InstallStep::NoSpace, *chosen};
    }
    if (onCard && onInternal) return {InstallStep::Ask, Where::Card};
    if (onCard) return {InstallStep::Install, Where::Card};
    if (onInternal) return {InstallStep::Install, Where::Internal};
    return {InstallStep::NoSpace, Where::Card};
}

bool matches(const Entry& entry, const std::string& search) {
    return search.empty() || entry.key.find(search) != std::string::npos;
}

bool fewSources(const Mark& mark, int limit) {
    if (limit <= 0 || mark.installed || mark.queued) return false;
    if (mark.seeders >= 0) return mark.seeders <= limit;
    return mark.peers == 0;
}

Arranged arrange(const Catalog& catalog, const std::vector<Mark>& marks, const Query& query) {
    Arranged out;
    const std::string search = fold(query.search);
    const auto markOf = [&](size_t i) { return i < marks.size() ? marks[i] : Mark{}; };
    for (size_t i = 0; i < catalog.entries.size(); i++) {
        if (!matches(catalog.entries[i], search)) continue;
        if (query.hideFew > 0) {
            const Mark mark = markOf(i);
            if (fewSources(mark, query.hideFew)) {
                if (!mark.spared) {
                    out.fewHidden++;
                    continue;
                }
                out.spared++;
            }
        }
        if (query.fitsOnly) {
            const Mark mark = markOf(i);
            if (mark.fit == Fit::Unknown) out.noSize++;
            // What is installed takes no more room: it stays.
            if (!mark.installed && !fits(mark.fit)) continue;
        }
        if (query.onlySourced) {
            const Mark mark = markOf(i);
            // Installed and queued games stay: their files are here or on the way.
            if (!mark.sourced && !mark.installed && !mark.queued) continue;
        }
        if (query.updatesOnly && !markOf(i).update) continue;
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
        // Titles equal but for case and accents share a rank: they stay in the catalog's order.
        for (size_t i : out.order) key[i] = UINT32_MAX - catalog.entries[i].rank;
        break;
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
    case Sort::SourcesMost:
        for (size_t i : out.order) {
            const int seeders = markOf(i).seeders;
            key[i] = seeders < 0 ? last : last - 1 - static_cast<uint64_t>(seeders);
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
        if (entryKey(catalog.entries[arranged.order[position]]) == selectedId) return {position / perPage, position};
    const Page there = pageAt(arranged.order.size(), perPage, page);
    return {there.page, there.first};
}

size_t shotStep(size_t at, size_t count, int direction) {
    if (count == 0) return 0;
    at = std::min(at, count - 1);
    if (direction < 0) return at > 0 ? at - 1 : at;
    if (direction > 0) return at + 1 < count ? at + 1 : at;
    return at;
}

ShotWindow shotWindow(size_t at, size_t count) {
    if (count == 0) return {};
    at = std::min(at, count - 1);
    const size_t first = at > 0 ? at - 1 : 0, last = std::min(at + 1, count - 1);
    return {first, last - first + 1};
}

}  // namespace library
