#include "render/Renderer.h"

#include "core/BakeRegistry.h"
#include "mod/BetterBlockEntities.h"
#include "render/Emitter.h"
#include "render/ModelWatch.h"
#include "render/MovingParts.h"
#include "render/Subject.h"

#include "ll/api/io/Logger.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/model/models/HangingSignModel.h"
#include "mc/client/model/models/SignModel.h"
#include "mc/client/network/LegacyClientNetworkHandler.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/client/renderer/blockactor/BlockActorRenderData.h"
#include "mc/client/renderer/blockactor/BlockActorRenderDispatcher.h"
#include "mc/client/renderer/blockactor/HangingSignRenderer.h"
#include "mc/client/renderer/blockactor/SignRenderer.h"
#include "mc/client/renderer/chunks/RenderChunkBuilder.h"
#include "mc/client/renderer/chunks/RenderChunkCoordinator.h"
#include "mc/client/renderer/chunks/RenderChunkGeometry.h"
#include "mc/client/renderer/chunks/RenderChunkInstanced.h"
#include "mc/client/renderer/game/LevelRenderer.h"
#include "mc/client/renderer/game/LevelRendererCamera.h"
#include "mc/client/renderer/game/LevelRendererPlayer.h"
#include "mc/deps/minecraft_renderer/framebuilder/dragon/RenderMetadata.h"
#include "mc/deps/minecraft_renderer/renderer/MaterialPtr.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/network/packet/BlockActorDataPacket.h"
#include "mc/network/packet/BlockEventPacket.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/actor/ChestBlockActor.h"
#include "mc/world/level/block/actor/PistonBlockActor.h"
#include "mc/world/level/block/actor/component/IVanillaRenderBlockActorComponent.h"
#include "mc/world/level/block/actor/component/IVanillaTickBlockActorComponent.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/chunk/LevelChunkBlockActorStorage.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bbbe::render {

namespace {

core::BakeRegistry gRegistry;
Config             gConfig;

std::atomic<unsigned> gBrokenKinds{0}; // bit n: the mesh data for ModelKind n did not look as expected

// Main thread only, summed up over a second for /bbbe status.
struct Stats {
    unsigned     frames{}, ticks{};
    std::size_t  resting{}, removed{}, drawn{}, shaded{}, pistons{};
    std::int64_t queueNs{}, filterNs{}, drawNs{}, tickNs{};
};
Stats           gStats, gLastSecond;
std::thread::id gMainThread;

int                gTicks{};
bool               gReportedGiveUp{};
std::optional<int> gDimension;

thread_local bool                       tMeshing = false; // this thread builds a chunk mesh
thread_local std::vector<core::PartPtr> tEmitted;         // what it put into that mesh
thread_local bool tAsked = false; // the first dispatcher overload already decided for the second one it calls

ll::io::Logger& logger() { return BetterBlockEntities::getInstance().getSelf().getLogger(); }

std::int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

core::Pos toCore(BlockPos const& p) { return {p.x, p.y, p.z}; }

bool onMainThread() { return std::this_thread::get_id() == gMainThread; }

// Adds the lifetime of the object to one of the times, counting nested calls of the same kind once.
class Timer {
public:
    Timer(std::int64_t& total, int& depth) : mTotal(total), mDepth(depth), mStart(std::chrono::steady_clock::now()) {
        ++mDepth;
    }
    ~Timer() {
        if (--mDepth == 0) mTotal += std::chrono::nanoseconds(std::chrono::steady_clock::now() - mStart).count();
    }
    Timer(Timer const&)            = delete;
    Timer& operator=(Timer const&) = delete;

private:
    std::int64_t&                         mTotal;
    int&                                  mDepth;
    std::chrono::steady_clock::time_point mStart;
};

// Switched off, but the terrain still contains block entities. They leave it a few chunks at a time: thousands that
// return to vanilla in one frame, together with the rebuild of every chunk, are more than some graphics drivers take.
bool gReleasing = false; // main thread: the whole mod is being switched off
bool gLeaving   = false; // main thread: some kinds of blocks are
int  gDrawDepth = 0;     // main thread: above 0 while the game draws block entities

bool active() { return gConfig.enabled || gReleasing; }

bool isBroken(core::ModelKind kind) {
    return (gBrokenKinds.load(std::memory_order_relaxed) >> static_cast<unsigned>(kind)) & 1u;
}

std::vector<core::PartPtr> workingParts(BlockSource& region, BlockActor& actor, Block const& block) {
    auto parts = makeParts(region, actor, block);
    if (!parts.empty() && isBroken(parts.front()->shape.kind)) parts.clear();
    return parts;
}

bool visit(BlockSource& region, Subject const& subject, Block const& block) {
    auto state  = subject.state;
    state.block = &block;
    state.retry = isReadyToBake(*subject.actor, block);
    return gRegistry.visit(state, nowMs(), [&] { return workingParts(region, *subject.actor, block); });
}

enum class Draw { Vanilla, Nothing, SignText, HangingSignText };

// What is left to draw of a block entity, considering what the terrain mesh shows.
Draw drawOf(BlockSource& region, IVanillaRenderBlockActorComponent& component, Block const& block) {
    if (!active()) return Draw::Vanilla;
    auto&      actor   = component.getBlockActor();
    auto const subject = subjectOf(actor);
    if (!subject || subject->trailing) return Draw::Vanilla;
    if (visit(region, *subject, block)) {
        if (!subject->textOnTop) return Draw::Nothing;
        return actor.mType == BlockActorType::HangingSign ? Draw::HangingSignText : Draw::SignText;
    }
    if (onMainThread()) ++gStats.drawn;
    return Draw::Vanilla;
}

// Draws something that moves, or is not part of the terrain yet, without a change of its shade. Returns false if the
// game has to draw it.
bool drawShaded(
    BaseActorRenderContext& context,
    BlockSource&            region,
    BlockActor&             actor,
    Block const&            block,
    Vec3 const&             position
) {
    if (!gConfig.enabled || gDrawDepth == 0 || !onMainThread() || !canBeSubject(actor)) return false;
    auto const subject = subjectOf(actor);
    if (!subject || subject->trailing) return false;
    auto parts = makeMovingParts(region, actor, block, context.mFrameAlpha);
    if (parts.empty() || isBroken(parts.front()->shape.kind)) return false;
    if (!queueMoving(context, region, std::move(parts), position)) return false;
    ++gStats.shaded;
    return true;
}

template <class Origin>
void drawWhatIsLeft(Draw draw, Origin&& origin) {
    if (draw == Draw::Nothing) return;
    std::optional<HiddenBoard> hidden;
    if (draw != Draw::Vanilla) hidden.emplace(draw == Draw::HangingSignText);
    origin();
}

using RenderComponents = std::vector<gsl::not_null<IVanillaRenderBlockActorComponent*>>;

// Takes block entities that are at rest in the terrain mesh out of the camera's queues, which spares the game all the
// work it does for each of them before the dispatcher is even called.
void filterQueues(LevelRendererCamera& camera) {
    if (!active()) return;
    static int  depth = 0;
    Timer const timer(gStats.filterNs, depth);
    auto const  describe = [](auto const& component) -> std::optional<core::ActorState> {
        auto const subject = subjectOf(component->getBlockActor());
        if (!subject || subject->textOnTop) return std::nullopt;
        return subject->state;
    };
    auto const now = nowMs();
    for (auto* queue :
         {&camera.mRenderComponentRenderQueue.get(),
          &camera.mRenderComponentRenderAlphaQueue.get(),
          &camera.mRenderComponentShadowQueue.get()})
        gStats.removed += gRegistry.removeBaked(*queue, now, describe);
}

// ---- resting chunks ----
//
// To fill those queues the game walks the block entity list of every chunk in view. The lists are kept sorted here with
// everything at rest at the end, and that end is cut off while the game looks at them. Sorting is only needed again
// when something changed: a mesh on screen, the list itself, or a lid that started to move.

struct Column {
    LevelChunk const* chunk{};
    void const*       data{};
    std::size_t       size{};
    std::size_t       awake{};
    bool              dirty{true};
    // The same for the list of block entities that get ticks.
    void const* tickData{};
    std::size_t tickSize{};
    bool        ticksIdle{}; // all of them are at rest
};

struct ColumnPos {
    int x{}, z{};

    bool operator==(ColumnPos const&) const = default;
};

struct ColumnHash {
    std::size_t operator()(ColumnPos const& p) const noexcept { return core::PosHash{}({p.x, 0, p.z}); }
};

std::unordered_map<ColumnPos, Column, ColumnHash> gColumns; // main thread

void touchColumn(core::Pos const& block) {
    auto const it = gColumns.find({block.x >> 4, block.z >> 4});
    if (it != gColumns.end()) it->second.dirty = true;
}

// While this exists, the block entity lists end before the entries at rest.
class RestingCut {
public:
    explicit RestingCut(BlockSource& region) {
        if (!active()) return;
        static int  depth = 0;
        Timer const timer(gStats.filterNs, depth);
        for (auto it = gColumns.begin(); it != gColumns.end();) {
            auto& [pos, column] = *it;
            auto* const chunk   = region.getChunk(pos.x, pos.z);
            if (!chunk) {
                it = gColumns.erase(it);
                continue;
            }
            auto& list = chunk->mBlockEntities->mVanillaRenderBlockActorComponents.get();
            if (column.chunk != chunk || column.data != list.data() || column.size != list.size()) {
                column.dirty = true;
                // The other half of a double chest that was broken may be next door.
                for (auto const& [dx, dz] : {
                         std::pair{1,  0 },
                         {-1, 0 },
                         {0,  1 },
                         {0,  -1}
                })
                    touchColumn({(pos.x + dx) * 16, 0, (pos.z + dz) * 16});
            }
            ++it;
            if (column.dirty) {
                auto& ticking    = chunk->mBlockEntities->mVanillaTickBlockActorComponents.get();
                column           = {chunk, list.data(), list.size(), sortByRest(list), false};
                column.tickData  = ticking.data();
                column.tickSize  = ticking.size();
                column.ticksIdle = gRegistry.allResting(
                    ticking,
                    [](auto const& entry) { return restOf(entry.mComponent->getBlockActor()); },
                    // Most pistons of a large wall are never seen, and so never become terrain.
                    [](auto const& entry) { return isPistonIdle(entry.mComponent->getBlockActor()); }
                );
            }
            if (column.awake < column.size) cut(list, column.awake);
        }
    }

    ~RestingCut() {
        for (auto const& [bounds, first, end] : mCuts)
            if (bounds->first == first) bounds->last = end;
    }

    RestingCut(RestingCut const&)            = delete;
    RestingCut& operator=(RestingCut const&) = delete;

private:
    using Entry = RenderComponents::value_type;

    // The three pointers a std::vector consists of in the game's standard library.
    struct Bounds {
        Entry* first;
        Entry* last;
        Entry* capacity;
    };
    static_assert(sizeof(RenderComponents) == sizeof(Bounds) && sizeof(Entry) == sizeof(void*));

    static std::size_t sortByRest(RenderComponents& list) {
        return gRegistry.partitionResting(list, [](Entry const& component) -> std::optional<core::ActorState> {
            auto const subject = subjectOf(component->getBlockActor());
            if (!subject || !subject->signalsChange || subject->textOnTop) return std::nullopt;
            return subject->state;
        });
    }

    // For ticks it does not matter if there is still something to draw.
    static std::optional<core::ActorState> restOf(BlockActor& actor) {
        auto const subject = subjectOf(actor);
        if (!subject || !subject->signalsChange) return std::nullopt;
        return subject->state;
    }

    void cut(RenderComponents& list, std::size_t awake) {
        auto* const bounds = reinterpret_cast<Bounds*>(&list);
        mCuts.push_back({bounds, bounds->first, bounds->last});
        gStats.resting += list.size() - awake;
        bounds->last    = bounds->first + awake;
    }

    struct Cut {
        Bounds* bounds;
        Entry*  first;
        Entry*  end;
    };

    std::vector<Cut> mCuts;
};

// ---- new block entities ----

std::mutex                                      gNewMutex;
std::vector<core::Pos>                          gNew;      // from any thread
std::vector<std::pair<core::Pos, std::int64_t>> gNewLater; // main thread: not in the world yet at first sight

// Prepares block entities the game has just created, so that its own first mesh of the place contains them.
void announceNew(BlockSource& region) {
    if (!gConfig.enabled) return;
    auto const announce = [&](core::Pos const& at) {
        BlockPos const pos{at.x, at.y, at.z};
        auto* const    actor = region.getBlockEntity(pos);
        if (!actor) return false;
        touchColumn(at);
        auto const subject = subjectOf(*actor);
        if (!subject || subject->trailing) return true;
        auto const& block = region.getBlock(pos);
        auto        state = subject->state;
        state.block       = &block;
        gRegistry.announce(state, nowMs(), [&] { return workingParts(region, *actor, block); });
        return true;
    };

    auto const now      = nowMs();
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(6);
    while (!gNewLater.empty() && gNewLater.front().second <= now && std::chrono::steady_clock::now() < deadline) {
        // In order of time; a handful at most, so there is no need for a queue.
        announce(gNewLater.front().first);
        gNewLater.erase(gNewLater.begin());
    }
    static std::vector<core::Pos> batch;
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard const guard(gNewMutex);
            if (gNew.empty()) return;
            auto const count = std::min<std::size_t>(gNew.size(), 256);
            batch.assign(gNew.end() - static_cast<std::ptrdiff_t>(count), gNew.end());
            gNew.resize(gNew.size() - count);
        }
        for (auto const& pos : batch)
            if (!announce(pos) && gNewLater.size() < 4096) gNewLater.emplace_back(pos, now + 1000);
    }
}

void requestRebuilds(std::size_t limit) {
    auto  client   = ll::service::getClientInstance();
    auto* player   = client ? client->getLocalPlayer() : nullptr;
    auto* renderer = client ? client->getLevelRenderer() : nullptr;
    if (!player || !renderer) return;
    auto const coordinator = renderer->getRenderChunkCoordinator(player->getDimensionId());
    if (!coordinator) return;
    for (auto const& [chunk, urgent] : gRegistry.takeRebuilds(limit)) {
        // The middle of the sub-chunk, so that its neighbours are left alone.
        BlockPos const inside{chunk.x * 16 + 8, chunk.y * 16 + 8, chunk.z * 16 + 8};
        coordinator->_setDirty(inside, inside, urgent, false, false);
    }
}

// ---- main thread: drawing block entities ----

LL_TYPE_INSTANCE_HOOK(
    RenderBlockActorHook,
    ll::memory::HookPriority::Normal,
    BlockActorRenderDispatcher,
    static_cast<void (BlockActorRenderDispatcher::*)(
        BaseActorRenderContext&,
        BlockSource&,
        IVanillaRenderBlockActorComponent&,
        Block const&,
        bool,
        mce::MaterialPtr const&,
        mce::ClientTexture const*,
        int,
        std::optional<dragon::RenderMetadata>
    )>(&BlockActorRenderDispatcher::render),
    void,
    BaseActorRenderContext&               context,
    BlockSource&                          region,
    IVanillaRenderBlockActorComponent&    component,
    Block const&                          block,
    bool                                  alphaLayer,
    mce::MaterialPtr const&               forcedMaterial,
    mce::ClientTexture const*             forcedTexture,
    int                                   breakingAmount,
    std::optional<dragon::RenderMetadata> metadata
) {
    // Breaking cracks are drawn over the block with a texture of their own.
    bool const ask   = !alphaLayer && !forcedTexture && breakingAmount <= 0;
    bool const outer = std::exchange(tAsked, true);
    drawWhatIsLeft(ask ? drawOf(region, component, block) : Draw::Vanilla, [&] {
        origin(
            context,
            region,
            component,
            block,
            alphaLayer,
            forcedMaterial,
            forcedTexture,
            breakingAmount,
            std::move(metadata)
        );
    });
    tAsked = outer;
}

LL_TYPE_INSTANCE_HOOK(
    RenderBlockActorAtHook,
    ll::memory::HookPriority::Normal,
    BlockActorRenderDispatcher,
    static_cast<void (BlockActorRenderDispatcher::*)(
        BaseActorRenderContext&,
        BlockSource&,
        IVanillaRenderBlockActorComponent&,
        Block const&,
        Vec3 const&,
        BlockPos const&,
        bool,
        mce::MaterialPtr const&,
        mce::ClientTexture const*,
        int,
        std::optional<dragon::RenderMetadata>
    )>(&BlockActorRenderDispatcher::render),
    void,
    BaseActorRenderContext&               context,
    BlockSource&                          region,
    IVanillaRenderBlockActorComponent&    component,
    Block const&                          block,
    Vec3 const&                           renderPos,
    BlockPos const&                       worldPos,
    bool                                  alphaLayer,
    mce::MaterialPtr const&               forcedMaterial,
    mce::ClientTexture const*             forcedTexture,
    int                                   breakingAmount,
    std::optional<dragon::RenderMetadata> metadata
) {
    std::optional<Measurement> measurement;
    if (auto* const model = modelToMeasure(component.getBlockActor(), block))
        measurement.emplace(*model, context, block, renderPos);
    bool const plain = !alphaLayer && !forcedTexture && breakingAmount <= 0;
    bool const ask   = !tAsked && plain;
    drawWhatIsLeft(ask ? drawOf(region, component, block) : Draw::Vanilla, [&] {
        // With a material of its own this is a pass for shadows or the like.
        if (plain && !forcedMaterial.mRenderMaterialInfoPtr
            && drawShaded(context, region, component.getBlockActor(), block, renderPos))
            return;
        origin(
            context,
            region,
            component,
            block,
            renderPos,
            worldPos,
            alphaLayer,
            forcedMaterial,
            forcedTexture,
            breakingAmount,
            std::move(metadata)
        );
    });
}

// ---- main thread: the game's own renderers ----

LL_TYPE_INSTANCE_HOOK(
    SignRenderHook,
    ll::memory::HookPriority::Normal,
    SignRenderer,
    &SignRenderer::$render,
    void,
    BaseActorRenderContext& context,
    BlockActorRenderData&   data
) {
    Measurement const measurement(mSignModel.get(), context, data.block, data.renderPosition);
    origin(context, data);
}

LL_TYPE_INSTANCE_HOOK(
    HangingSignRenderHook,
    ll::memory::HookPriority::Normal,
    HangingSignRenderer,
    &HangingSignRenderer::$render,
    void,
    BaseActorRenderContext& context,
    BlockActorRenderData&   data
) {
    Measurement const measurement(mHangingSignModel.get(), context, data.block, data.renderPosition);
    origin(context, data);
}

// ---- main thread: collecting block entities ----

int gQueueDepth = 0, gTickDepth = 0;

LocalPlayer* localPlayer() {
    auto client = ll::service::getClientInstance();
    return client ? client->getLocalPlayer() : nullptr;
}

template <class Origin>
void queueEntities(LevelRendererCamera& camera, Origin&& origin) {
    {
        auto* const               player = gQueueDepth == 0 && onMainThread() ? localPlayer() : nullptr;
        std::optional<RestingCut> cut;
        if (player) cut.emplace(player->getDimensionBlockSource());
        Timer const timer(gStats.queueNs, gQueueDepth);
        origin();
    }
    filterQueues(camera);
}

// The start of a frame, before the game decides which chunks to rebuild.
LL_TYPE_INSTANCE_HOOK(
    PreRenderHook,
    ll::memory::HookPriority::Normal,
    LevelRenderer,
    &LevelRenderer::preRenderUpdate,
    void,
    ScreenContext&                        screen,
    LevelRenderPreRenderUpdateParameters& parameters
) {
    if (auto* const player = onMainThread() ? localPlayer() : nullptr) announceNew(player->getDimensionBlockSource());
    origin(screen, parameters);
}

using EmplaceResult = std::invoke_result_t<
    decltype(&LevelChunkBlockActorStorage::emplace),
    LevelChunkBlockActorStorage&,
    ChunkBlockPos,
    std::shared_ptr<BlockActor>>;

// Every block entity that comes into being, on the server as well as on the client.
LL_TYPE_INSTANCE_HOOK(
    NewBlockActorHook,
    ll::memory::HookPriority::Normal,
    LevelChunkBlockActorStorage,
    &LevelChunkBlockActorStorage::emplace,
    EmplaceResult,
    ChunkBlockPos               pos,
    std::shared_ptr<BlockActor> actor
) {
    if (actor && canBeSubject(*actor)) {
        std::lock_guard const guard(gNewMutex);
        if (gNew.size() < 200000) gNew.push_back(toCore(actor->mPosition.get()));
    }
    return origin(pos, std::move(actor));
}

LL_TYPE_INSTANCE_HOOK(
    QueueCameraHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::$queueRenderEntities,
    void,
    LevelRenderPreRenderUpdateParameters const& parameters
) {
    queueEntities(*this, [&] { origin(parameters); });
}

LL_TYPE_INSTANCE_HOOK(
    QueuePlayerHook,
    ll::memory::HookPriority::Normal,
    LevelRendererPlayer,
    &LevelRendererPlayer::$queueRenderEntities,
    void,
    LevelRenderPreRenderUpdateParameters const& parameters
) {
    queueEntities(*this, [&] { origin(parameters); });
}

LL_TYPE_INSTANCE_HOOK(
    DrawCameraHook,
    ll::memory::HookPriority::Normal,
    LevelRendererCamera,
    &LevelRendererCamera::$renderBlockEntities,
    void,
    BaseActorRenderContext& context,
    bool                    alphaLayer
) {
    Timer const timer(gStats.drawNs, gDrawDepth);
    origin(context, alphaLayer);
    if (onMainThread()) drawMoving(context);
}

LL_TYPE_INSTANCE_HOOK(
    DrawPlayerHook,
    ll::memory::HookPriority::Normal,
    LevelRendererPlayer,
    &LevelRendererPlayer::$renderBlockEntities,
    void,
    BaseActorRenderContext& context,
    bool                    alphaLayer
) {
    Timer const timer(gStats.drawNs, gDrawDepth);
    origin(context, alphaLayer);
    if (onMainThread()) drawMoving(context);
}

LL_TYPE_INSTANCE_HOOK(
    FrameHook,
    ll::memory::HookPriority::Normal,
    LevelRenderer,
    &LevelRenderer::renderLevel,
    void,
    ScreenContext&           screen,
    FrameRenderObject const& frame
) {
    origin(screen, frame);
    ++gStats.frames;
    gRegistry.nextFrame();
    // Containers that open or close should not have to wait for the next tick.
    requestRebuilds(0);
}

// On the client a tick moves lids and the like, for which something at rest has no use. A chunk in which everything is
// at rest is skipped, except for one tick in 16 in case there is more to it. That turn also looks for changes that went
// unnoticed, so those do not last.
LL_TYPE_INSTANCE_HOOK(
    TickBlockActorsHook,
    ll::memory::HookPriority::Normal,
    LevelChunk,
    &LevelChunk::tickBlockEntities,
    void,
    BlockSource& region
) {
    if (!onMainThread()) return origin(region);
    Timer const timer(gStats.tickNs, gTickDepth);
    auto const  it = gColumns.find({mPosition->x, mPosition->z});
    if (!active() || it == gColumns.end() || it->second.chunk != this) return origin(region);
    auto&      column = it->second;
    auto const turn   = ((gTicks + mPosition->x * 5 + mPosition->z * 3) & 15) == 0;
    if (gConfig.skipIdleTicks && !turn && !column.dirty && column.ticksIdle) {
        auto const& ticking = mBlockEntities->mVanillaTickBlockActorComponents.get();
        if (ticking.data() == column.tickData && ticking.size() == column.tickSize) return;
    }
    if (turn) column.dirty = true;
    origin(region);
}

// The server tells clients with these packets that a lid moves, a bell rings or a head is powered. It is the earliest
// moment to wake up the chunk; without it that would wait for the next turn, which is also what happens if it is
// missed.
LL_TYPE_INSTANCE_HOOK(
    BlockEventHook,
    ll::memory::HookPriority::Normal,
    LegacyClientNetworkHandler,
    static_cast<void (LegacyClientNetworkHandler::*)(NetworkIdentifier const&, BlockEventPacket const&)>(
        &LegacyClientNetworkHandler::$handle
    ),
    void,
    NetworkIdentifier const& source,
    BlockEventPacket const&  packet
) {
    auto const pos = toCore(packet.mPos.get());
    origin(source, packet);
    if (onMainThread()) touchColumn(pos);
}

LL_TYPE_INSTANCE_HOOK(
    BlockActorDataHook,
    ll::memory::HookPriority::Normal,
    LegacyClientNetworkHandler,
    static_cast<void (LegacyClientNetworkHandler::*)(NetworkIdentifier const&, std::shared_ptr<BlockActorDataPacket>)>(
        &LegacyClientNetworkHandler::$handle
    ),
    void,
    NetworkIdentifier const&              source,
    std::shared_ptr<BlockActorDataPacket> packet
) {
    std::optional<core::Pos> pos;
    if (packet) pos = toCore(packet->mPos.get());
    // The chunk of a piston may be skipping its ticks. It must not wait for its turn to move.
    auto* const player   = pos && onMainThread() ? localPlayer() : nullptr;
    auto const  pistonAt = [&]() -> BlockActor* {
        auto* const actor =
            player ? player->getDimensionBlockSource().getBlockEntity({pos->x, pos->y, pos->z}) : nullptr;
        return actor && pistonActivity(*actor) != 0 ? actor : nullptr;
    };
    auto const* before   = pistonAt();
    auto const  activity = before ? pistonActivity(*before) : 0;
    origin(source, std::move(packet));
    if (!pos || !onMainThread()) return;
    if (auto const* const piston = before ? pistonAt() : nullptr; piston && pistonActivity(*piston) != activity)
        wakePiston(*piston);
    touchColumn(*pos);
}

// tick() was declared by a base class that is not the first one, and then `this` points at that base. Whether it does
// is settled by asking the world which block entity is at the place either reading gives.
template <class T>
T* tickedActor(void* self, BlockSource& region) {
    enum class Meaning { Unknown, Base, Whole };
    static Meaning meaning = Meaning::Unknown; // main thread

    auto* const fromBase = static_cast<T*>(static_cast<IVanillaTickBlockActorComponent*>(self));
    auto* const whole    = static_cast<T*>(self);
    if (meaning == Meaning::Unknown) {
        auto const isThere = [&](T* actor) {
            return region.getBlockEntity(actor->mPosition.get()) == static_cast<BlockActor*>(actor);
        };
        if (isThere(fromBase)) meaning = Meaning::Base;
        else if (isThere(whole)) meaning = Meaning::Whole;
        else return nullptr;
    }
    return meaning == Meaning::Base ? fromBase : whole;
}

// A client chest only moves its lid in here, for which a shut one has no use. It still gets a turn every 16 ticks in
// case there is more to it, and all of its first ones, which is when it finds its other half.
LL_TYPE_INSTANCE_HOOK(
    ChestTickHook,
    ll::memory::HookPriority::Normal,
    ChestBlockActor,
    &ChestBlockActor::$tick,
    void,
    BlockSource& region
) {
    if (!onMainThread() || !active()) return origin(region);
    auto* const chest = tickedActor<ChestBlockActor>(this, region);
    if (!chest) return origin(region);
    if (isLidMoving(*chest)) {
        // The only news of a lid that starts to move while the chest is among those at rest.
        if (auto const subject = subjectOf(*chest)) {
            auto state      = subject->state;
            state.animating = false;
            if (gRegistry.rests(state)) touchColumn(state.pos);
        }
        return origin(region);
    }
    BlockPos const& pos = chest->mPosition.get();
    if (gConfig.skipIdleTicks && chest->mTickCount >= 20 && !chest->mDeferredPairLoad && !chest->mPairingChanged
        && ((gTicks + pos.x + pos.y * 5 + pos.z * 3) & 15) != 0)
        return;
    origin(region);
}

// A piston at rest has nothing to do either. While any piston moves, OptiPiston does some work in the tick of every
// other one, which for thousands of them takes most of a frame. This comes before its hook. Each still gets a turn now
// and then, at a pace that differs from that of its chunk, as otherwise most would never have one.
LL_TYPE_INSTANCE_HOOK(
    PistonTickHook,
    ll::memory::HookPriority::Highest,
    PistonBlockActor,
    &PistonBlockActor::$tick,
    void,
    BlockSource& region
) {
    if (!onMainThread() || !active()) return origin(region);
    auto const* const piston = gConfig.skipIdleTicks ? tickedActor<PistonBlockActor>(this, region) : nullptr;
    if (piston && isPistonIdle(*piston)) {
        BlockPos const& pos = piston->mPosition.get();
        if (((gTicks / 16 + pos.x + pos.y * 5 + pos.z * 3) & 15) != 0) return;
    }
    ++gStats.pistons;
    origin(region);
}

// The game rebuilds the terrain as soon as a second chest is placed. Knowing about the pair by then saves a rebuild.
LL_TYPE_INSTANCE_HOOK(
    PairChestsHook,
    ll::memory::HookPriority::Normal,
    ChestBlockActor,
    &ChestBlockActor::_pairWith,
    void,
    ChestBlockActor* other,
    BlockSource&     region,
    bool             isLead
) {
    origin(other, region, isLead);
    if (!onMainThread() || !active() || !region.getLevel().isClientSide()) return;
    BlockPos const& pos = mPosition.get();
    touchColumn(toCore(pos));
    auto const subject = subjectOf(*this);
    if (!mLargeChestPaired || !subject || subject->trailing) return;
    if (region.getBlockEntity(pos) != static_cast<BlockActor*>(this)) return;
    visit(region, *subject, region.getBlock(pos));
}

// A camera switches to the newest mesh of a sub-chunk.
LL_TYPE_INSTANCE_HOOK(
    PromoteMeshHook,
    ll::memory::HookPriority::Normal,
    RenderChunkInstanced,
    &RenderChunkInstanced::promoteSortedGeometry,
    void
) {
    auto const* const before = mCurrentRenderChunkGeometry.get();
    origin();
    auto const* const after = mCurrentRenderChunkGeometry.get();
    if (!after || after == before) return;
    auto const pos = toCore(after->mPosition.get());
    if (gRegistry.shown(core::subChunkOf(pos), after) && onMainThread())
        gColumns[{pos.x >> 4, pos.z >> 4}].dirty = true;
}

// ---- mesher threads: building chunk meshes ----

LL_TYPE_INSTANCE_HOOK(
    BuildChunkHook,
    ll::memory::HookPriority::Normal,
    RenderChunkBuilder,
    &RenderChunkBuilder::build,
    void,
    RenderChunkGeometry&                                     geometry,
    bool                                                     transparentLeaves,
    BakedBlockLightType                                      lightingType,
    bool                                                     forExport,
    mce::framebuilder::FrameLightingModelCapabilities const& lighting
) {
    if (forExport) return origin(geometry, transparentLeaves, lightingType, forExport, lighting);
    tEmitted.clear();
    tMeshing = true;
    origin(geometry, transparentLeaves, lightingType, forExport, lighting);
    tMeshing = false;
    gRegistry.built(core::subChunkOf(toCore(geometry.mPosition.get())), &geometry, std::exchange(tEmitted, {}));
}

LL_TYPE_INSTANCE_HOOK(
    TessellateHook,
    ll::memory::HookPriority::Normal,
    BlockTessellator,
    &BlockTessellator::tessellateInWorld,
    bool,
    Tessellator&    tessellator,
    Block const&    block,
    BlockPos const& pos,
    bool            useCalcWithCache
) {
    if (!tMeshing || !gRegistry.mayContain(&block)) return origin(tessellator, block, pos, useCalcWithCache);
    auto const part = gRegistry.find(toCore(pos), &block);
    if (!part) return origin(tessellator, block, pos, useCalcWithCache);
    if (!part->wanted.load() || isBroken(part->shape.kind)) {
        part->bakedAt.store(0);
        return origin(tessellator, block, pos, useCalcWithCache);
    }
    if (part->keepsTerrain && !origin(tessellator, block, pos, useCalcWithCache)
        && part->shape.kind == core::ModelKind::PistonHead) {
        // OptiPiston leaves out the body of a piston that it still draws on its way here.
        part->bakedAt.store(0);
        return false;
    }
    noteTerrainSettings(*this);
    if (!emitPart(*this, tessellator, block, pos, *part)) {
        gBrokenKinds.fetch_or(1u << static_cast<unsigned>(part->shape.kind));
        return true;
    }
    std::int64_t notBaked = 0;
    part->bakedAt.compare_exchange_strong(notBaked, nowMs());
    tEmitted.push_back(part);
    return true;
}

// ---- the terrain atlas was rebuilt: every texture may have moved ----

void onAtlasChanged() {
    forgetTextures();
    gRegistry.releaseAll();
}

LL_TYPE_STATIC_HOOK(
    ReloadBlockTexturesHook,
    ll::memory::HookPriority::Normal,
    BlockGraphics,
    &BlockGraphics::reloadBlockTextures,
    void,
    ResourcePackManager& packs,
    Experiments const&   experiments
) {
    origin(packs, experiments);
    onAtlasChanged();
}

LL_TYPE_STATIC_HOOK(
    InitBlocksHook,
    ll::memory::HookPriority::Normal,
    BlockGraphics,
    &BlockGraphics::initBlocks,
    void,
    ResourcePackManager& packs,
    Experiments const&   experiments
) {
    origin(packs, experiments);
    onAtlasChanged();
}

template <class... Hooks>
struct HookSet {
    static bool install() {
        bool const ok = ((Hooks::hook() == 0) && ...);
        if (!ok) uninstall();
        return ok;
    }
    static void uninstall() { (Hooks::unhook(), ...); }
};

// The hooks that hide block entities go last: nothing is hidden unless the rest is in place.
using AllHooks = HookSet<
    BuildChunkHook,
    TessellateHook,
    ReloadBlockTexturesHook,
    InitBlocksHook,
    PromoteMeshHook,
    PairChestsHook,
    NewBlockActorHook,
    PreRenderHook,
    ChestTickHook,
    PistonTickHook,
    FrameHook,
    TickBlockActorsHook,
    BlockEventHook,
    BlockActorDataHook,
    DrawCameraHook,
    DrawPlayerHook,
    SignRenderHook,
    HangingSignRenderHook,
    RenderBlockActorHook,
    RenderBlockActorAtHook,
    QueueCameraHook,
    QueuePlayerHook>;

} // namespace

static void finishRelease();

bool install() { return AllHooks::install(); }

void uninstall() {
    gRegistry.releaseAll();
    requestRebuilds(std::numeric_limits<std::size_t>::max());
    AllHooks::uninstall();
    gRegistry.clear();
}

void configure(Config const& config) {
    bool const wasEnabled = gConfig.enabled;
    gConfig               = config;
    configureSubjects(config);
    for (auto& [pos, column] : gColumns) column.dirty = true;
    auto const isLeaving = [](core::Part const& part) { return !isSwitchedOn(part); };
    if (config.enabled && !wasEnabled) return finishRelease();
    if (!config.enabled && !wasEnabled && !gReleasing) return;
    gRegistry.forgetReleased();
    if (!gRegistry.isShown(isLeaving)) {
        if (!config.enabled) finishRelease();
        return;
    }
    gReleasing                = !config.enabled;
    gLeaving                  = config.enabled;
    gRegistry.settings.gentle = true;
    gRegistry.settings.holdMs = 120000; // each one waits for its chunk
    gRegistry.releaseGradually(isLeaving);
}

static void finishRelease() {
    gReleasing = gLeaving = false;
    gRegistry.settings    = {};
    gRegistry.releaseAll();
}

void tick() {
    gMainThread = std::this_thread::get_id();

    static unsigned reportedKinds = 0;
    if (auto const broken = gBrokenKinds.load(); broken != reportedKinds) {
        reportedKinds = broken;
        logger().error("Unexpected chunk mesh data for block model types {:#x}; those stay vanilla", broken);
        gRegistry.releaseAll();
    }

    auto  client = ll::service::getClientInstance();
    auto* player = client ? client->getLocalPlayer() : nullptr;
    if (!player) return;
    int const dimension = player->getDimensionId().mValue;
    if (gDimension != dimension) {
        gDimension = dimension;
        gRegistry.clear();
        gColumns.clear();
    }

    if (gReleasing || gLeaving) {
        requestRebuilds(1 + gRegistry.counts().pendingRebuilds / 200);
        if (gTicks % 5 == 0 && !gRegistry.isShown([](core::Part const& part) { return !isSwitchedOn(part); })) {
            if (gReleasing) finishRelease();
            else {
                gLeaving           = false;
                gRegistry.settings = {};
            }
        }
    } else {
        requestRebuilds(static_cast<std::size_t>(gConfig.rebuildsPerTick));
    }

    ++gStats.ticks;
    setSubjectTime(gTicks);
    if (++gTicks % 20 == 0) gLastSecond = std::exchange(gStats, {});
    if (gTicks % 200 == 0) {
        gRegistry.sweep(nowMs());
        if (!gReportedGiveUp && gRegistry.counts().givenUp > 0) {
            gReportedGiveUp = true;
            logger().warn("The game did not mesh some block entities when asked; they stay vanilla. See /bbbe status");
        }
    }
}

void reset() {
    gRegistry.clear();
    forgetPlacements();
    gColumns.clear();
    gNewLater.clear();
    {
        std::lock_guard const guard(gNewMutex);
        gNew.clear();
    }
    gDimension.reset();
}

std::string statusText() {
    auto const       counts = gRegistry.counts();
    std::string_view state  = "on";
    if (gReleasing) state = "going off, still leaving the terrain";
    else if (!gConfig.enabled) state = "off";
    else if (gBrokenKinds.load() != 0) state = "on, but some block types failed (see log)";
    else if (isPackMissing()) state = "stopped, resource pack not loaded (see log)";
    auto const frames   = std::max(gLastSecond.frames, 1u);
    auto const perFrame = [&](std::int64_t ns) { return static_cast<double>(ns) / 1e6 / frames; };
    return std::format(
        "Better Bedrock Block Entities: {}\n"
        "Seen: {}, part of the terrain: {}, not supported: {}, gave up: {}, rebuilds waiting: {}\n"
        "Per frame: {} at rest, {} left out, {} drawn by the game, {} moving\n"
        "Milliseconds per frame: collecting {:.2f}, filtering {:.2f}, drawing {:.2f}, ticking {:.2f}\n"
        "Pistons updated per tick: {}",
        state,
        counts.tracked,
        counts.baked,
        counts.unsupported,
        counts.givenUp,
        counts.pendingRebuilds,
        gLastSecond.resting / frames,
        gLastSecond.removed / frames,
        (gLastSecond.drawn - std::min(gLastSecond.drawn, gLastSecond.shaded)) / frames,
        gLastSecond.shaded / frames,
        perFrame(gLastSecond.queueNs),
        perFrame(gLastSecond.filterNs),
        perFrame(gLastSecond.drawNs),
        perFrame(gLastSecond.tickNs),
        gLastSecond.pistons / std::max(gLastSecond.ticks, 1u)
    );
}

} // namespace bbbe::render
