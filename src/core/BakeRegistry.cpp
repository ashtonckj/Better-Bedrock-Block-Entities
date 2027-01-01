#include "core/BakeRegistry.h"

namespace bbbe::core {

bool BakeRegistry::isResting(ActorState const& state) const {
    auto const it = mRecords.find(state.actor);
    if (it == mRecords.end()) return false;
    auto const& record = it->second;
    if (record.parts.empty() || !(record.pos == state.pos) || record.paired != state.paired
        || record.variant != state.variant)
        return false;
    return std::all_of(record.parts.begin(), record.parts.end(), [](auto const& part) {
        return part->onScreen.load() != 0 && part->wanted.load();
    });
}

bool BakeRegistry::update(Record& record, bool animating, std::int64_t now) {
    record.lastSeen = now;
    if (record.parts.empty()) return false;

    bool const wanted  = !animating;
    bool       baked   = true;
    bool       all     = true;  // every part is on screen
    bool       covered = false; // something, maybe outdated, is on screen in its place
    for (auto const& part : record.parts) {
        if (part->wanted.exchange(wanted) != wanted) {
            mResting.clear();
            record.attempts    = 0;
            record.lastRequest = now;
            request(part->pos, true);
        }
        auto const bakedAt = part->bakedAt.load();
        baked              = baked && bakedAt != 0;
        bool const onScreen =
            mReportsScreen.load() ? part->onScreen.load() != 0 : bakedAt != 0 && now - bakedAt >= settings.fallbackMs;
        all     = all && onScreen;
        covered = covered || onScreen || isCovered(part->pos);
    }

    if (wanted) {
        if (baked) {
            record.attempts = 0;
        } else if (
            record.attempts == 0
            || (record.attempts < settings.maxAttempts && now - record.lastRequest >= settings.retryMs)
        ) {
            ++record.attempts;
            record.lastRequest = now;
            for (auto const& part : record.parts) {
                if (!isPublished(part)) publish(part); // the other half of a former pair took the place
                request(part->pos, false);
            }
        }
        if (all) {
            record.coveredSince = -1;
            return true;
        }
    }

    // Drawing now would show both the old and the new look, so wait for the mesh, but not forever.
    if (!covered) {
        record.coveredSince = -1;
        // Thousands of new containers, say from /fill, take seconds to mesh and would stall the game if they were all
        // drawn one by one until then. Ordinary blocks are not visible before their mesh either.
        if (wanted) {
            mWaiting.fetch_add(1, std::memory_order_relaxed);
            return mWaitingBefore.load() >= settings.crowd && now - record.createdAt < settings.crowdMs;
        }
        return false;
    }
    if (record.coveredSince < 0) record.coveredSince = now;
    bool const isShort = record.holdMs != 0 && !settings.gentle;
    return now - record.coveredSince < (isShort ? record.holdMs : settings.holdMs);
}

void BakeRegistry::built(Pos const& subChunk, void const* geometry, std::vector<PartPtr> parts) {
    std::lock_guard const guard(mScreenMutex);
    if (!parts.empty()) mContainerChunks.insert(subChunk);
    if (!mContainerChunks.contains(subChunk)) {
        mBuilds.erase(geometry); // the address may have belonged to another sub-chunk before
        return;
    }
    mBuilds.insert_or_assign(geometry, Build{++mSerial, std::move(parts)});
}

bool BakeRegistry::shown(Pos const& subChunk, void const* geometry) {
    std::lock_guard const guard(mScreenMutex);
    auto const            build = mBuilds.find(geometry);
    if (build == mBuilds.end()) return false;
    mReportsScreen.store(true);
    auto& chunk = mShownChunks[subChunk];
    // Every camera reports on its own, so this can be old news.
    auto const serial = build->second.serial;
    if (serial <= chunk.serial) return false;

    auto parts = build->second.parts;
    for (auto const& part : parts) part->onScreen.store(serial);
    for (auto const& part : chunk.parts) {
        if (part->onScreen.load() == serial) continue;
        part->onScreen.store(0);
        mScreenLosses.fetch_add(1);
        auto const it = mShownParts.find(part->pos);
        if (it != mShownParts.end() && it->second == part) mShownParts.erase(it);
    }
    for (auto const& part : parts) mShownParts.insert_or_assign(part->pos, part);

    if (chunk.geometry != geometry) {
        auto const old = mBuilds.find(chunk.geometry);
        if (old != mBuilds.end() && old->second.serial == chunk.serial) mBuilds.erase(old);
    }
    bool const any = !parts.empty() || !chunk.parts.empty();
    chunk          = {geometry, serial, std::move(parts)};
    return any;
}

bool BakeRegistry::isCovered(Pos const& pos) const {
    std::lock_guard const guard(mScreenMutex);
    return mShownParts.contains(pos);
}

void BakeRegistry::publish(PartPtr const& part) {
    std::unique_lock const guard(mPartMutex);
    mParts.insert_or_assign(part->pos, part);
    auto const bitIndex = filterBit(part->block);
    mFilter[bitIndex / 64].fetch_or(std::uint64_t{1} << (bitIndex % 64), std::memory_order_relaxed);
}

void BakeRegistry::unpublish(PartPtr const& part) {
    std::unique_lock const guard(mPartMutex);
    auto const             it = mParts.find(part->pos);
    if (it != mParts.end() && it->second == part) mParts.erase(it);
}

bool BakeRegistry::isPublished(PartPtr const& part) const {
    std::shared_lock const guard(mPartMutex);
    auto const             it = mParts.find(part->pos);
    return it != mParts.end() && it->second == part;
}

void BakeRegistry::retire(Record& record) {
    if (!record.parts.empty()) mResting.clear();
    for (auto const& part : record.parts) {
        part->wanted.store(false);
        request(part->pos, true);
        unpublish(part);
    }
    record.parts.clear();
}

void BakeRegistry::request(Pos const& block, bool urgent) {
    auto& entry = mRebuilds.try_emplace(subChunkOf(block), false).first->second;
    entry       = entry || (urgent && !settings.gentle);
}

std::vector<RebuildRequest> BakeRegistry::takeRebuilds(std::size_t limit) {
    std::lock_guard const       guard(mRecordMutex);
    std::vector<RebuildRequest> taken;
    for (auto it = mRebuilds.begin(); it != mRebuilds.end();) {
        bool const urgent = it->second;
        if (!urgent && limit == 0) {
            ++it;
            continue;
        }
        if (!urgent) --limit;
        taken.push_back({it->first, urgent});
        it = mRebuilds.erase(it);
    }
    return taken;
}

void BakeRegistry::sweep(std::int64_t now) {
    std::lock_guard const guard(mRecordMutex);
    mResting.forEach([&](void const* actor, std::int64_t seen) {
        auto const it = mRecords.find(actor);
        if (it != mRecords.end()) it->second.lastSeen = std::max(it->second.lastSeen, seen);
    });
    mResting.clear();
    std::erase_if(mRecords, [&](auto& entry) {
        auto& record = entry.second;
        if (now - record.lastSeen < settings.forgetMs) return false;
        // At rest on screen, so nobody has to look at it for it to be in use.
        for (auto const& part : record.parts)
            if (part->onScreen.load() != 0) return false;
        for (auto const& part : record.parts) unpublish(part);
        return true;
    });
}

void BakeRegistry::releaseAll() {
    std::lock_guard const guard(mRecordMutex);
    for (auto& [actor, record] : mRecords) retire(record);
    mRecords.clear();
}

void BakeRegistry::forgetReleased() {
    std::lock_guard const guard(mRecordMutex);
    mResting.clear();
    std::erase_if(mRecords, [&](auto& entry) {
        auto& parts = entry.second.parts;
        for (auto const& part : parts)
            if (part->wanted.load() || part->onScreen.load() != 0) return false;
        for (auto const& part : parts) unpublish(part);
        return true;
    });
}

void BakeRegistry::clear() {
    std::lock_guard const guard(mRecordMutex);
    mRecords.clear();
    mRebuilds.clear();
    mResting.clear();
    {
        std::unique_lock const partGuard(mPartMutex);
        mParts.clear();
        for (auto& word : mFilter) word.store(0, std::memory_order_relaxed);
    }
    std::lock_guard const screenGuard(mScreenMutex);
    mContainerChunks.clear();
    mBuilds.clear();
    mShownChunks.clear();
    mShownParts.clear();
}

Counts BakeRegistry::counts() {
    std::lock_guard const guard(mRecordMutex);
    Counts                result;
    result.tracked         = mRecords.size();
    result.pendingRebuilds = mRebuilds.size();
    for (auto const& [actor, record] : mRecords) {
        if (record.parts.empty()) {
            ++result.unsupported;
        } else if (std::all_of(record.parts.begin(), record.parts.end(), [](auto& p) {
                       return p->bakedAt.load() != 0;
                   })) {
            ++result.baked;
        } else if (record.attempts >= settings.maxAttempts) {
            ++result.givenUp;
        }
    }
    return result;
}

PartPtr BakeRegistry::find(Pos const& pos, void const* block) const {
    std::shared_lock const guard(mPartMutex);
    auto const             it = mParts.find(pos);
    return it != mParts.end() && it->second->block == block ? it->second : nullptr;
}

} // namespace bbbe::core
