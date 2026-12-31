#include "core/BakeRegistry.h"

#include <algorithm>

namespace bbbe::core {

bool BakeRegistry::update(Record& record, bool animating, std::int64_t now) {
    record.lastSeen = now;
    if (record.parts.empty()) return false;

    bool const wanted = !animating;
    bool       baked  = true;
    bool       ready  = true;
    for (auto const& part : record.parts) {
        if (part->wanted.exchange(wanted) != wanted) {
            record.attempts    = 0;
            record.lastRequest = now;
            request(part->pos, true);
        }
        auto const at = part->bakedAt.load();
        if (at == 0) baked = false;
        if (at == 0 || now - at < settings.handoffMs) ready = false;
    }
    if (!wanted) return false;
    if (baked) {
        record.attempts = 0;
    } else if (record.attempts == 0 || (record.attempts < settings.maxAttempts && now - record.lastRequest >= settings.retryMs)) {
        ++record.attempts;
        record.lastRequest = now;
        for (auto const& part : record.parts) request(part->pos, false);
    }
    return ready;
}

void BakeRegistry::publish(PartPtr const& part) {
    std::unique_lock const guard(mPartMutex);
    mParts.insert_or_assign(part->pos, part);
    auto const bitIndex = filterBit(part->block);
    mFilter[bitIndex / 64].fetch_or(std::uint64_t{1} << (bitIndex % 64), std::memory_order_relaxed);
}

void BakeRegistry::retire(Record& record) {
    for (auto const& part : record.parts) {
        part->wanted.store(false);
        request(part->pos, true);
        std::unique_lock const guard(mPartMutex);
        auto const             it = mParts.find(part->pos);
        if (it != mParts.end() && it->second == part) mParts.erase(it);
    }
    record.parts.clear();
}

void BakeRegistry::request(Pos const& block, bool urgent) {
    auto& entry = mRebuilds.try_emplace({block.x >> 4, block.y >> 4, block.z >> 4}, false).first->second;
    entry       = entry || urgent;
}

std::vector<RebuildRequest> BakeRegistry::takeRebuilds(std::size_t limit) {
    std::lock_guard const       guard(mRecordMutex);
    std::vector<RebuildRequest> taken;
    for (bool const urgent : {true, false}) {
        for (auto it = mRebuilds.begin(); it != mRebuilds.end() && taken.size() < limit;) {
            if (it->second != urgent) {
                ++it;
                continue;
            }
            taken.push_back({it->first, urgent});
            it = mRebuilds.erase(it);
        }
    }
    return taken;
}

void BakeRegistry::sweep(std::int64_t now) {
    std::lock_guard const guard(mRecordMutex);
    for (auto it = mRecords.begin(); it != mRecords.end();) {
        if (now - it->second.lastSeen < settings.forgetMs) {
            ++it;
            continue;
        }
        for (auto const& part : it->second.parts) {
            std::unique_lock const partGuard(mPartMutex);
            auto const             found = mParts.find(part->pos);
            if (found != mParts.end() && found->second == part) mParts.erase(found);
        }
        it = mRecords.erase(it);
    }
}

void BakeRegistry::releaseAll() {
    std::lock_guard const guard(mRecordMutex);
    for (auto& [actor, record] : mRecords) retire(record);
    mRecords.clear();
}

void BakeRegistry::clear() {
    std::lock_guard const guard(mRecordMutex);
    mRecords.clear();
    mRebuilds.clear();
    std::unique_lock const partGuard(mPartMutex);
    mParts.clear();
    for (auto& word : mFilter) word.store(0, std::memory_order_relaxed);
}

Counts BakeRegistry::counts() {
    std::lock_guard const guard(mRecordMutex);
    Counts                result;
    result.tracked         = mRecords.size();
    result.pendingRebuilds = mRebuilds.size();
    for (auto const& [actor, record] : mRecords) {
        if (record.parts.empty()) {
            ++result.unsupported;
        } else if (std::all_of(record.parts.begin(), record.parts.end(), [](auto& p) { return p->bakedAt.load() != 0; })) {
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
