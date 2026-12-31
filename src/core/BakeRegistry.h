#pragma once

#include "core/Model.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

// Decides which block entities are part of the terrain mesh and which are still drawn the vanilla way.
//
// The main thread owns the records; chunk mesher threads only look up parts by position. A block entity is hidden only
// after the mesher reported it as baked, so whatever goes wrong the vanilla renderer keeps drawing it.

namespace bbbe::core {

struct PosHash {
    std::size_t operator()(Pos const& p) const noexcept {
        auto h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) * 0x9E3779B97F4A7C15ull;
        h      = (h ^ static_cast<std::uint32_t>(p.z)) * 0xC2B2AE3D27D4EB4Full;
        h      = (h ^ static_cast<std::uint32_t>(p.y)) * 0x165667B19E3779F9ull;
        return static_cast<std::size_t>(h ^ (h >> 32));
    }
};

// Where a texture landed in the terrain atlas.
struct AtlasRect {
    float         u0{}, v0{}, u1{}, v1{};
    std::uint16_t pbrHandle{};
};

// One block's share of a baked model. Immutable once published, except for the two atomics.
struct Part {
    Pos         pos;
    void const* block{}; // the block permutation this was made for
    Shape       shape;
    AtlasRect   atlas;

    std::atomic<bool>         wanted{true};
    std::atomic<std::int64_t> bakedAt{0}; // ms, 0 while it is not in the mesh
};

using PartPtr = std::shared_ptr<Part>;

struct ActorState {
    void const* actor{};
    Pos         pos;
    void const* block{};
    void const* paired{};
    bool        animating{};
};

struct RebuildRequest {
    Pos  subChunk; // in sub-chunk coordinates
    bool urgent{};
};

struct Settings {
    std::int64_t handoffMs{250}; // both are drawn for this long, which covers the mesh upload
    std::int64_t retryMs{3000};
    int          maxAttempts{5};
    std::int64_t forgetMs{300000};
};

struct Counts {
    std::size_t tracked{}, baked{}, givenUp{}, unsupported{}, pendingRebuilds{};
};

class BakeRegistry {
public:
    Settings settings;

    // ---- main thread ----

    // Builds the parts for an actor seen for the first time or changed; an empty result means it cannot be baked.
    // Returns true if the vanilla draw can be skipped.
    template <class MakeParts>
    bool visit(ActorState const& state, std::int64_t now, MakeParts&& makeParts) {
        std::lock_guard const guard(mRecordMutex);
        auto                  it = mRecords.find(state.actor);
        if (it == mRecords.end() || !it->second.matches(state)) {
            if (it != mRecords.end()) retire(it->second);
            Record record{state.pos, state.block, state.paired, makeParts()};
            it = mRecords.insert_or_assign(state.actor, std::move(record)).first;
            for (auto const& part : it->second.parts) publish(part);
        }
        return update(it->second, state.animating, now);
    }

    // Up to `limit` sub-chunks to rebuild, urgent ones first.
    [[nodiscard]] std::vector<RebuildRequest> takeRebuilds(std::size_t limit);

    // Drops actors that were not drawn for a while.
    void sweep(std::int64_t now);

    // Takes everything out of the mesh again, for when baking is switched off.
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

private:
    struct Record {
        Pos                  pos;
        void const*          block{};
        void const*          paired{};
        std::vector<PartPtr> parts;
        std::int64_t         lastSeen{};
        std::int64_t         lastRequest{};
        int                  attempts{};

        [[nodiscard]] bool matches(ActorState const& s) const {
            return pos == s.pos && block == s.block && paired == s.paired;
        }
    };

    static constexpr std::size_t FilterWords = 16;

    static std::size_t filterBit(void const* block) noexcept {
        return static_cast<std::size_t>(
            (reinterpret_cast<std::uintptr_t>(block) >> 3) * 0x9E3779B97F4A7C15ull >> (64 - 10)
        );
    }

    bool update(Record& record, bool animating, std::int64_t now);
    void publish(PartPtr const& part);
    void retire(Record& record);
    void request(Pos const& block, bool urgent);

    std::mutex                              mRecordMutex;
    std::unordered_map<void const*, Record> mRecords;
    std::unordered_map<Pos, bool, PosHash>  mRebuilds; // sub-chunk -> urgent

    mutable std::shared_mutex                 mPartMutex;
    std::unordered_map<Pos, PartPtr, PosHash> mParts;
    std::atomic<std::uint64_t>                mFilter[FilterWords]{};
};

} // namespace bbbe::core
