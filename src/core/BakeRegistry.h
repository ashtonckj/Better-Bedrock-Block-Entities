#pragma once

#include "core/Model.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Decides which block entities are part of the terrain mesh and which are still drawn the vanilla way.
//
// The main thread owns the records; chunk mesher threads look up parts by position and report what they put in a mesh.
// A mesh is built some frames before it is drawn, so the switch between the two renderers happens when the game puts
// that mesh on screen. Until then the block entity keeps the look it has.

namespace bbbe::core {

struct PosHash {
    std::size_t operator()(Pos const& p) const noexcept {
        auto h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) * 0x9E3779B97F4A7C15ull;
        h      = (h ^ static_cast<std::uint32_t>(p.z)) * 0xC2B2AE3D27D4EB4Full;
        h      = (h ^ static_cast<std::uint32_t>(p.y)) * 0x165667B19E3779F9ull;
        return static_cast<std::size_t>(h ^ (h >> 32));
    }
};

[[nodiscard]] inline Pos subChunkOf(Pos const& block) { return {block.x >> 4, block.y >> 4, block.z >> 4}; }

// Where a texture landed in the terrain atlas.
struct AtlasRect {
    float         u0{}, v0{}, u1{}, v1{};
    std::uint16_t pbrHandle{};
};

// One block's share of a baked model. Immutable once published, except for the atomics.
struct Part {
    Pos                                pos;
    void const*                        block{}; // the block permutation this was made for
    Shape                              shape;
    std::array<AtlasRect, MaxTextures> textures; // as many as the model has
    bool keepsTerrain{}; // the block has terrain of its own next to the model, like the posts of a bell

    std::atomic<bool>          wanted{true};
    std::atomic<std::int64_t>  bakedAt{0};  // ms, 0 while the latest build does not contain it
    std::atomic<std::uint64_t> onScreen{0}; // the build being drawn that contains it, 0 for none
};

using PartPtr = std::shared_ptr<Part>;

struct ActorState {
    void const*   actor{};
    Pos           pos;
    void const*   block{};
    void const*   paired{};
    bool          animating{};
    std::uint64_t variant{}; // everything else its look depends on, such as a color
    bool          retry{};   // if it had no parts so far, something may have changed about that
    std::int64_t  holdMs{};  // replaces Settings::holdMs for motions too short to wait that long, 0 for not
};

struct RebuildRequest {
    Pos  subChunk; // in sub-chunk coordinates
    bool urgent{};
};

struct Settings {
    std::int64_t holdMs{750};      // longest wait for a mesh update before drawing over the outdated one
    std::int64_t fallbackMs{3000}; // used instead of the on-screen reports if the game never sends any
    std::int64_t retryMs{3000};
    std::int64_t reconsiderMs{5000};
    int          maxAttempts{5};
    bool         gentle{}; // no rebuild is urgent
    std::int64_t forgetMs{300000};
    std::int64_t graceMs{400};  // how long an announced actor waits for the game's own rebuild
    std::size_t  crowd{1000};   // from this many actors waiting for their first mesh, new ones are not drawn at all
    std::int64_t crowdMs{3000}; // but only for this long
};

struct Counts {
    std::size_t tracked{}, baked{}, givenUp{}, unsupported{}, pendingRebuilds{};
};

class BakeRegistry {
public:
    Settings settings;

    // ---- main thread ----

    // Builds the parts for an actor seen for the first time or changed; an empty result means it cannot be baked.
    // Returns true if the vanilla draw must be skipped.
    template <class MakeParts>
    bool visit(ActorState const& state, std::int64_t now, MakeParts&& makeParts) {
        std::lock_guard const guard(mRecordMutex);
        auto                  it = mRecords.find(state.actor);
        if (it == mRecords.end() || !it->second.matches(state)
            || (it->second.parts.empty() && (state.retry || now - it->second.createdAt >= settings.reconsiderMs))) {
            if (it != mRecords.end()) retire(it->second);
            Record record;
            record.pos       = state.pos;
            record.block     = state.block;
            record.paired    = state.paired;
            record.variant   = state.variant;
            record.parts     = makeParts();
            record.createdAt = now;
            it               = mRecords.insert_or_assign(state.actor, std::move(record)).first;
            for (auto const& part : it->second.parts) publish(part);
        }
        it->second.holdMs = state.holdMs;
        return update(it->second, state.animating, now);
    }

    // The same for an actor that just appeared in the world. The game is about to build the mesh around it anyway, so
    // this asks for a rebuild only if that one turns out not to contain it.
    template <class MakeParts>
    void announce(ActorState const& state, std::int64_t now, MakeParts&& makeParts) {
        std::lock_guard const guard(mRecordMutex);
        auto const            it = mRecords.find(state.actor);
        if (it != mRecords.end()) {
            if (it->second.matches(state) && !it->second.parts.empty()) return;
            retire(it->second);
        }
        Record record;
        record.pos         = state.pos;
        record.block       = state.block;
        record.paired      = state.paired;
        record.variant     = state.variant;
        record.parts       = makeParts();
        record.createdAt   = now;
        record.lastSeen    = now;
        record.attempts    = 1;
        record.lastRequest = now - settings.retryMs + settings.graceMs;
        for (auto const& part : record.parts) publish(part);
        mRecords.insert_or_assign(state.actor, std::move(record));
    }

    // Moves everything that is on screen as terrain and at rest to the end of a list and returns how many entries are
    // left at the front. `describe` works as for removeBaked().
    template <class List, class Describe>
    std::size_t partitionResting(List& list, Describe&& describe) {
        std::lock_guard const guard(mRecordMutex);
        auto const            middle = std::partition(list.begin(), list.end(), [&](auto const& entry) {
            std::optional<ActorState> const state = describe(entry);
            return !state || state->animating || !isResting(*state);
        });
        return static_cast<std::size_t>(middle - list.begin());
    }

    // True if everything in a list is on screen as terrain and at rest, apart from entries `isIdle` vouches for.
    template <class List, class Describe, class IsIdle>
    [[nodiscard]] bool allResting(List const& list, Describe&& describe, IsIdle&& isIdle) {
        std::lock_guard const guard(mRecordMutex);
        return std::all_of(list.begin(), list.end(), [&](auto const& entry) {
            if (isIdle(entry)) return true;
            std::optional<ActorState> const state = describe(entry);
            return state && !state->animating && isResting(*state);
        });
    }

    [[nodiscard]] bool rests(ActorState const& state) {
        std::lock_guard const guard(mRecordMutex);
        return isResting(state);
    }

    // Call once per frame.
    void nextFrame() { mWaitingBefore = mWaiting.exchange(0); }

    // Removes everything from a render queue that is on screen as terrain and at rest. This runs for every container in
    // view on every frame. `describe` returns the state (its block is not looked at) or nullopt to keep the entry.
    template <class Queue, class Describe>
    std::size_t removeBaked(Queue& queue, std::int64_t now, Describe&& describe) {
        std::lock_guard const guard(mRecordMutex);
        if (auto const losses = mScreenLosses.load(); losses != mSeenLosses) {
            mSeenLosses = losses;
            mResting.clear();
        }
        return std::erase_if(queue, [&](auto const& entry) {
            std::optional<ActorState> const state = describe(entry);
            if (!state || state->animating) return false;
            if (mResting.contains(*state, now)) return true;
            if (!isResting(*state)) return false;
            mResting.insert(*state, now);
            return true;
        });
    }

    // The game started drawing this geometry for a sub-chunk. Returns true if that changed anything for our parts.
    bool shown(Pos const& subChunk, void const* geometry);

    // Every urgent rebuild and up to `limit` others.
    [[nodiscard]] std::vector<RebuildRequest> takeRebuilds(std::size_t limit);

    // Drops actors that were not drawn for a while.
    void sweep(std::int64_t now);

    // Takes the chosen parts out of the mesh bit by bit. Each one keeps its look until then, see visit().
    template <class Choose>
    void releaseGradually(Choose&& choose) {
        std::lock_guard const guard(mRecordMutex);
        mResting.clear();
        for (auto& [actor, record] : mRecords)
            for (auto const& part : record.parts)
                if (choose(*part) && part->wanted.exchange(false)) request(part->pos, false);
    }

    // True while any of the chosen parts is on screen as terrain.
    template <class Choose>
    [[nodiscard]] bool isShown(Choose&& choose) const {
        std::lock_guard const guard(mScreenMutex);
        return std::any_of(mShownParts.begin(), mShownParts.end(), [&](auto const& entry) {
            return choose(*entry.second);
        });
    }

    // Forgets what is neither on screen nor meant to be, so that it starts anew when it is looked at again.
    void forgetReleased();

    // Takes everything out of the mesh again.
    void releaseAll();

    // Forgets everything without asking for rebuilds, for when the world itself is gone.
    void clear();

    [[nodiscard]] Counts counts();

    // ---- mesher threads ----

    // Cheap rejection for the blocks that are not ours, which is nearly all of them.
    [[nodiscard]] bool mayContain(void const* block) const noexcept {
        auto const bitIndex = filterBit(block);
        return (mFilter[bitIndex / 64].load(std::memory_order_relaxed) >> (bitIndex % 64)) & 1u;
    }

    [[nodiscard]] PartPtr find(Pos const& pos, void const* block) const;

    // A mesh for this sub-chunk was built and contains exactly these parts.
    void built(Pos const& subChunk, void const* geometry, std::vector<PartPtr> parts);

private:
    struct Record {
        Pos                  pos;
        void const*          block{};
        void const*          paired{};
        std::uint64_t        variant{};
        std::vector<PartPtr> parts;
        std::int64_t         createdAt{};
        std::int64_t         lastSeen{};
        std::int64_t         lastRequest{};
        std::int64_t         coveredSince{-1}; // since when an outdated mesh stands in for it, -1 for not
        std::int64_t         holdMs{};
        int                  attempts{};

        // What a moving actor looks like does not matter until it rests. A running piston would otherwise ask for a new
        // mesh with every step.
        [[nodiscard]] bool matches(ActorState const& s) const {
            return pos == s.pos && block == s.block && paired == s.paired
                && (variant == s.variant || (s.animating && !parts.empty()));
        }
    };

    struct Build {
        std::uint64_t        serial{};
        std::vector<PartPtr> parts;
    };

    struct ShownChunk {
        void const*          geometry{};
        std::uint64_t        serial{};
        std::vector<PartPtr> parts;
    };

    // The actors removeBaked() found on screen and at rest. Looking up the records costs several cache misses for each
    // of what can be tens of thousands of containers per frame. The queue has nearly the same order every frame, so
    // the entry after the last hit is tried first and memory is read front to back. There is no single removal: any
    // change for the worse clears the set, and the next frame fills it again.
    class RestingSet {
    public:
        [[nodiscard]] bool contains(ActorState const& state, std::int64_t now) {
            if (mNext >= mEntries.size() || mEntries[mNext].actor != state.actor) {
                auto const it = mIndex.find(state.actor);
                if (it == mIndex.end()) return false;
                mNext = it->second;
            }
            auto& entry = mEntries[mNext++];
            if (entry.paired != state.paired || entry.variant != state.variant || !(entry.pos == state.pos))
                return false;
            entry.seenSeconds = static_cast<std::uint32_t>(now / 1000);
            return true;
        }

        void insert(ActorState const& state, std::int64_t now) {
            Entry const
                entry{state.actor, state.paired, state.variant, state.pos, static_cast<std::uint32_t>(now / 1000)};
            auto const [it, added] = mIndex.try_emplace(state.actor, static_cast<std::uint32_t>(mEntries.size()));
            if (added) mEntries.push_back(entry);
            else mEntries[it->second] = entry;
            mNext = it->second + 1;
        }

        void clear() {
            mEntries.clear();
            mIndex.clear();
            mNext = 0;
        }

        template <class Fn>
        void forEach(Fn&& fn) const {
            for (auto const& entry : mEntries) fn(entry.actor, std::int64_t{entry.seenSeconds} * 1000);
        }

    private:
        struct Entry {
            void const*   actor{};
            void const*   paired{};
            std::uint64_t variant{};
            Pos           pos;
            std::uint32_t seenSeconds{};
        };

        std::vector<Entry>                             mEntries;
        std::unordered_map<void const*, std::uint32_t> mIndex;
        std::size_t                                    mNext{};
    };

    static constexpr std::size_t FilterWords = 16;

    static std::size_t filterBit(void const* block) noexcept {
        return static_cast<std::size_t>(
            (reinterpret_cast<std::uintptr_t>(block) >> 3) * 0x9E3779B97F4A7C15ull >> (64 - 10)
        );
    }

    [[nodiscard]] bool isResting(ActorState const& state) const;
    bool               update(Record& record, bool animating, std::int64_t now);
    void               publish(PartPtr const& part);
    void               unpublish(PartPtr const& part);
    [[nodiscard]] bool isPublished(PartPtr const& part) const;
    void               retire(Record& record);
    void               request(Pos const& block, bool urgent);
    [[nodiscard]] bool isCovered(Pos const& pos) const;

    // Lock order: records, then parts or screen.
    std::mutex                              mRecordMutex;
    std::unordered_map<void const*, Record> mRecords;
    std::unordered_map<Pos, bool, PosHash>  mRebuilds; // sub-chunk -> urgent
    RestingSet                              mResting;
    std::uint64_t                           mSeenLosses{};
    std::atomic<std::size_t>                mWaiting{}, mWaitingBefore{};

    mutable std::shared_mutex                 mPartMutex;
    std::unordered_map<Pos, PartPtr, PosHash> mParts;
    std::atomic<std::uint64_t>                mFilter[FilterWords]{};

    mutable std::mutex                           mScreenMutex;
    std::unordered_set<Pos, PosHash>             mContainerChunks; // sub-chunks that ever had a part
    std::unordered_map<void const*, Build>       mBuilds;          // by geometry
    std::unordered_map<Pos, ShownChunk, PosHash> mShownChunks;
    std::unordered_map<Pos, PartPtr, PosHash>    mShownParts;
    std::uint64_t                                mSerial{};
    std::atomic<bool>                            mReportsScreen{false};
    std::atomic<std::uint64_t>                   mScreenLosses{}; // times that parts went off screen
};

} // namespace bbbe::core
