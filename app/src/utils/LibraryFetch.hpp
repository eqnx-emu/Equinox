//
//  LibraryFetch.hpp
//  Equinox
//
//  Where the details of a game of the library page stand, as the mark on its
//  cover and its row says: its sources asked of the trackers, and what else is
//  fetched for it in the background. One state per side, then one for both.
//

#pragma once

namespace library {

enum class FetchState {
    Unknown,  // not asked (yet), or not on the page
    Busy,     // being fetched: "…"
    Ready,    // here
    Failed,   // asked, and nothing came: no mark
};

// Busy when either is; else Ready when either is; else Failed when either
// is; else Unknown.
constexpr FetchState combined(FetchState a, FetchState b) {
    if (a == FetchState::Busy || b == FetchState::Busy) return FetchState::Busy;
    if (a == FetchState::Ready || b == FetchState::Ready) return FetchState::Ready;
    if (a == FetchState::Failed || b == FetchState::Failed) return FetchState::Failed;
    return FetchState::Unknown;
}

}  // namespace library
