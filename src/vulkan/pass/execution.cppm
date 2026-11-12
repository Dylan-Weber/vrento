export module vrento:vulkan.pass.execution;
export import :frame_graph;
export import :resource.fast_hash;
import rstd;

using namespace rstd::prelude;
using rstd::collections::HashMap;

export namespace vrento::vulkan
{
using GraphIndex  = rstd::uint32_t;
using GraphSerial = rstd::uint64_t;


struct BindingCheckStats {
    rstd::uint64_t hits {}, misses {};
    rstd::int64_t  last_difference { -1 };
};
// The bindings of a frame as plain words (id, generation, version, kind, device, epoch, aliasing
// ordinal, bytes, mips|layers, aspects, revision per binding), kept for the last frames that passed
// validation: a frame whose words are equal to one of them needs no validation again.
// A physical resource by the three words of its identity (the cache below groups bindings by it)
struct BindingIdentityKey {
    rstd::uint64_t device {}, epoch {}, resource {};
    friend bool operator==(const BindingIdentityKey&, const BindingIdentityKey&) = default;
};
struct BindingCheckCache {
    // The signatures of the last few frames that passed (a scene cycling between a few binding
    // patterns, such as animated textures, reuses all of them), the one being built, and where the
    // next accepted one goes.
    static constexpr rstd::size_t accepted_max = 6;
    Vec<Vec<rstd::uint64_t>> accepted;
    Vec<rstd::uint64_t>      scratch;
    // working storage of building one, kept between frames so a frame allocates nothing for it
    Vec<bool>                                          shared;
    FastMap<BindingIdentityKey, usize>                 populations[2];
    FastMap<BindingIdentityKey, Vec<usize>>            groups[2];
    Vec<rstd::uint64_t>                                shapes;
    FastMap<rstd::uint64_t, rstd::uint64_t>            local_resources, local_slots;
    usize                    next {};
    rstd::uint64_t           hits {}, misses {};
    rstd::int64_t            last_difference { -1 };
};

using ResourceId        = fg::ResourceId;
using PassId            = fg::PassId;
using GraphResourceKind = fg::ResourceKind;
using GraphAccess       = fg::Access;
using GraphRange        = fg::ResourceRange;
enum class QueueClass : GraphIndex
{
    Graphics,
    Compute,
    Transfer
};
struct LogicalQueue {
    GraphIndex  id {};
    QueueClass  capability { QueueClass::Graphics };
    friend bool operator==(const LogicalQueue&, const LogicalQueue&) = default;
};
enum class PassUsage : GraphIndex
{
    Sampled,
    Storage,
    ColorAttachment,
    DepthAttachment,
    Transfer,
    Vertex,
    Index,
    Indirect,
    Uniform,
    Release
};
enum class PassStages : GraphIndex
{
    Vertex   = 1,
    Fragment = 2,
    Compute  = 4,
    Transfer = 8,
    Color    = 16,
    Depth    = 32,
    Indirect = 64,
    Geometry = 128
};
constexpr auto operator|(PassStages a, PassStages b) -> PassStages {
    return PassStages(GraphIndex(a) | GraphIndex(b));
}
struct GraphBindingRequirement {
    ResourceId        id;
    GraphResourceKind kind { GraphResourceKind::Texture };
    GraphSerial       bytes {};
    GraphIndex        mip_levels { 1 }, layers { 1 }, aspects { 1 };
    bool              imported {};
    GraphSerial       content_revision {};
    bool              check_revision {};
    bool              fixed_storage { true };
    bool              read_only_import {};
};
struct PassResourceUse {
    ResourceId  resource;
    GraphIndex  version {};
    GraphAccess access { GraphAccess::Read };
    PassUsage   usage { PassUsage::Sampled };
    PassStages  stages { PassStages::Fragment };
    GraphRange  range;
    GraphSerial logical_use {};
    friend bool operator==(const PassResourceUse&, const PassResourceUse&) = default;
};
enum class AttachmentLoad : GraphIndex
{
    Load,
    Clear,
    Discard
};
enum class AttachmentStore : GraphIndex
{
    Store,
    Discard
};
struct GraphAttachment {
    ResourceId            resource;
    GraphIndex            version { 1 };
    AttachmentLoad        load { AttachmentLoad::Clear };
    AttachmentStore       store { AttachmentStore::Store };
    rstd::array<float, 4> clear {};
    GraphIndex            stencil {};
    friend bool           operator==(const GraphAttachment&, const GraphAttachment&) = default;
};
struct GraphicsDescription {
    Option<GraphAttachment> color, depth, resolve;
    GraphIndex              x {}, y {}, width {}, height {};
    bool                    full_target { true };
    friend bool operator==(const GraphicsDescription&, const GraphicsDescription&) = default;
};
struct PassExecutionInfo {
    PassId                      id;
    GraphSerial                 kind {};
    GraphIndex                  schema_version { 1 };
    LogicalQueue                queue;
    Vec<rstd::uint8_t>          parameters;
    Vec<PassResourceUse>        uses;
    Option<GraphicsDescription> graphics;
    friend bool operator==(const PassExecutionInfo&, const PassExecutionInfo&) = default;
    auto        clone() const -> PassExecutionInfo {
        return {
            id, kind, schema_version, queue, parameters.clone(), uses.clone(), graphics.clone()
        };
    }
};
using GraphDependency                             = fg::Dependency;
inline constexpr GraphSerial texture_copy_kind    = 0x7672742e74636f70ULL;
inline constexpr GraphSerial texture_mips_kind    = 0x7672742e6d697073ULL;
inline constexpr GraphSerial texture_sampled_kind = 0x7672742e74726561ULL;
struct VulkanPassData {
    GraphSerial                  scope {};
    Vec<GraphBindingRequirement> resources;
    Vec<PassExecutionInfo>       passes;
    Vec<GraphDependency>         dependencies;
};
struct GraphLimits {
    GraphIndex  resources { 16384 }, passes { 4096 }, uses { 65536 }, dependencies { 262144 };
    GraphSerial parameter_bytes { 16 * 1024 * 1024 }, encoded_bytes { 32 * 1024 * 1024 };
};
using GraphError         = fg::Error;
using GraphErrorKind     = fg::ErrorKind;
using GraphExecutionPlan = fg::FrameGraphPlan;
} // namespace vrento::vulkan
export namespace vrento::vulkan
{
inline auto validate_use(const GraphBindingRequirement& resource, const PassResourceUse& use,
                         LogicalQueue queue) -> Result<empty, GraphError> {
    auto error = [&](GraphErrorKind kind) {
        return Err(GraphError { kind, {}, use.resource });
    };
    if (GraphIndex(use.access) > GraphIndex(GraphAccess::Write) ||
        GraphIndex(use.usage) > GraphIndex(PassUsage::Release) || ! GraphIndex(use.stages) ||
        (GraphIndex(use.stages) & ~GraphIndex(255)))
        return error(GraphErrorKind::Conflict);
    if (queue.capability == QueueClass::Transfer &&
        ((use.usage != PassUsage::Transfer && use.usage != PassUsage::Release) ||
         use.stages != PassStages::Transfer))
        return error(GraphErrorKind::Conflict);
    if (queue.capability == QueueClass::Compute &&
        (GraphIndex(use.stages) &
         ~GraphIndex(PassStages::Compute | PassStages::Transfer | PassStages::Indirect)))
        return error(GraphErrorKind::Conflict);
    if (resource.kind == GraphResourceKind::Buffer) {
        if (! use.range.size || use.range.offset > resource.bytes ||
            use.range.size > resource.bytes - use.range.offset)
            return error(GraphErrorKind::Range);
        if (use.usage == PassUsage::Sampled || use.usage == PassUsage::ColorAttachment ||
            use.usage == PassUsage::DepthAttachment)
            return error(GraphErrorKind::Conflict);
    } else {
        const auto& range = use.range;
        if (range.offset || range.size || ! range.aspect || (range.aspect & ~resource.aspects) ||
            ! range.mip_count || ! range.layer_count || range.first_mip >= resource.mip_levels ||
            range.mip_count > resource.mip_levels - range.first_mip ||
            range.first_layer >= resource.layers ||
            range.layer_count > resource.layers - range.first_layer)
            return error(GraphErrorKind::Range);
        if (use.usage == PassUsage::Vertex || use.usage == PassUsage::Index ||
            use.usage == PassUsage::Indirect || use.usage == PassUsage::Uniform)
            return error(GraphErrorKind::Conflict);
    }
    if (use.access == GraphAccess::Write &&
        (use.version == 0 || use.usage == PassUsage::Sampled || use.usage == PassUsage::Vertex ||
         use.usage == PassUsage::Index || use.usage == PassUsage::Indirect ||
         use.usage == PassUsage::Uniform || use.usage == PassUsage::Release))
        return error(GraphErrorKind::Conflict);
    GraphIndex allowed {};
    switch (use.usage) {
    case PassUsage::Release: allowed = 255; break;
    case PassUsage::Transfer: allowed = GraphIndex(PassStages::Transfer); break;
    case PassUsage::ColorAttachment: allowed = GraphIndex(PassStages::Color); break;
    case PassUsage::DepthAttachment: allowed = GraphIndex(PassStages::Depth); break;
    case PassUsage::Vertex:
    case PassUsage::Index: allowed = GraphIndex(PassStages::Vertex); break;
    case PassUsage::Indirect: allowed = GraphIndex(PassStages::Indirect); break;
    default:
        allowed = GraphIndex(PassStages::Vertex | PassStages::Fragment | PassStages::Compute |
                             PassStages::Geometry);
        break;
    }
    if (GraphIndex(use.stages) & ~allowed) return error(GraphErrorKind::Conflict);
    return Ok(empty {});
}

inline auto
validate_pass_execution(const PassExecutionInfo& pass, slice<GraphBindingRequirement> resources,
                        GraphLimits limits = {}, slice<fg::AllocationSlot> allocations = {})
    -> Result<empty, GraphError> {
    if (! pass.id.valid() || ! pass.kind || ! pass.schema_version ||
        GraphIndex(pass.queue.capability) > GraphIndex(QueueClass::Transfer))
        return Err(GraphError { GraphErrorKind::Invalid, pass.id });
    if (pass.uses.len().to_primitive() > limits.uses ||
        pass.parameters.len().to_primitive() > limits.parameter_bytes)
        return Err(GraphError { GraphErrorKind::Limit, pass.id });
    for (usize u {}; u < pass.uses.len(); ++u) {
        const auto&                    use   = pass.uses[u];
        const GraphBindingRequirement* found = nullptr;
        for (const auto& resource : resources)
            if (resource.id == use.resource) found = rstd::addressof(resource);
        if (! found)
            return Err(GraphError { GraphErrorKind::MissingResource, pass.id, use.resource });
        auto checked = validate_use(*found, use, pass.queue);
        if (checked.is_err()) {
            auto error = checked.unwrap_err();
            error.pass = pass.id;
            return Err(error);
        }
        for (usize v {}; v < u; ++v) {
            const auto& previous = pass.uses[v];
            if (previous.resource != use.resource ||
                ! fg::overlaps(found->kind, previous.range, use.range) ||
                (previous.access == GraphAccess::Read && use.access == GraphAccess::Read))
                continue;
            if (previous.version != use.version) {
                Option<fg::Index> previous_slot, current_slot;
                for (const auto& allocation : allocations) {
                    if (allocation.version ==
                        fg::ResourceVersion { previous.resource, previous.version })
                        previous_slot = Some(fg::Index(allocation.slot));
                    if (allocation.version == fg::ResourceVersion { use.resource, use.version })
                        current_slot = Some(fg::Index(allocation.slot));
                }
                if (previous_slot && current_slot && *previous_slot != *current_slot) continue;
            }
            if (previous.access != use.access && previous.usage == use.usage &&
                (use.usage == PassUsage::Storage || use.usage == PassUsage::ColorAttachment ||
                 use.usage == PassUsage::DepthAttachment ||
                 (use.usage == PassUsage::Transfer && ! found->fixed_storage))) {
                auto read  = previous.access == GraphAccess::Read ? previous.version : use.version;
                auto write = previous.access == GraphAccess::Write ? previous.version : use.version;
                if (write && read == write - 1) continue;
            }
            return Err(GraphError { GraphErrorKind::Conflict, pass.id, use.resource });
        }
    }
    if (pass.graphics.is_some()) {
        const auto& graphics = *pass.graphics;
        if (pass.queue.capability != QueueClass::Graphics ||
            (! graphics.color && ! graphics.depth) || (graphics.resolve && ! graphics.color) ||
            (graphics.full_target &&
             (graphics.x || graphics.y || graphics.width || graphics.height)) ||
            (! graphics.full_target && (! graphics.width || ! graphics.height)))
            return Err(GraphError { GraphErrorKind::Invalid, pass.id });
        auto attachment = [&](const Option<GraphAttachment>& value,
                              PassUsage                      usage) -> Result<empty, GraphError> {
            if (value.is_none()) return Ok(empty {});
            const auto& target = *value;
            if (GraphIndex(target.load) > GraphIndex(AttachmentLoad::Discard) ||
                GraphIndex(target.store) > GraphIndex(AttachmentStore::Discard))
                return Err(GraphError { GraphErrorKind::Invalid, pass.id, target.resource });
            for (auto channel : target.clear)
                if ((__builtin_bit_cast(GraphIndex, channel) & 0x7f800000u) == 0x7f800000u)
                    return Err(GraphError { GraphErrorKind::Invalid, pass.id, target.resource });
            if (usage == PassUsage::DepthAttachment && target.load == AttachmentLoad::Clear &&
                (target.clear[usize()] < 0 || target.clear[usize()] > 1))
                return Err(GraphError { GraphErrorKind::Invalid, pass.id, target.resource });
            bool write {}, load = target.load != AttachmentLoad::Load;
            for (const auto& use : pass.uses) {
                if (use.resource != target.resource || use.usage != usage) continue;
                write |= use.access == GraphAccess::Write && use.version == target.version;
                load |= use.access == GraphAccess::Read && target.version &&
                        use.version == target.version - 1;
            }
            if (! write || ! load)
                return Err(GraphError { GraphErrorKind::Conflict, pass.id, target.resource });
            return Ok(empty {});
        };
        for (unsigned role {}; role < 3; ++role) {
            auto valid = role == 0   ? attachment(graphics.color, PassUsage::ColorAttachment)
                         : role == 1 ? attachment(graphics.depth, PassUsage::DepthAttachment)
                                     : attachment(graphics.resolve, PassUsage::ColorAttachment);
            if (valid.is_err()) return Err(valid.unwrap_err());
        }
        if (graphics.resolve && graphics.resolve->load != AttachmentLoad::Discard)
            return Err(
                GraphError { GraphErrorKind::Conflict, pass.id, graphics.resolve->resource });
    }

    return Ok(empty {});
}
class GraphBindingLayout {
    FastMap<ResourceId, usize>              resources_;
    FastMap<fg::ResourceVersion, fg::Index> versions_;
    FastMap<ResourceId, fg::Index>          slots_;
    bool                                    allocations_ {};

public:
    GraphBindingLayout(slice<GraphBindingRequirement> resources,
                       slice<fg::AllocationSlot>      allocations = {})
        : allocations_(! allocations.is_empty()) {
        for (usize i {}; i < resources.len(); ++i) resources_.insert(resources[i].id, i);
        for (const auto& allocation : allocations) {
            versions_.insert(allocation.version, allocation.slot);
            auto previous = slots_.get_mut(allocation.version.resource);
            if (! previous)
                slots_.insert(allocation.version.resource, allocation.slot);
            else if (**previous != allocation.slot)
                **previous = fg::invalid_index;
        }
    }
    auto resource(ResourceId id) const -> Option<usize> {
        auto found = resources_.get(id);
        return found ? Some(usize(**found)) : None<usize>();
    }
    auto slot(ResourceId id, Option<GraphIndex> version = None()) const -> Option<fg::Index> {
        auto found = version ? versions_.get({ id, *version }) : slots_.get(id);
        return found && **found != fg::invalid_index ? Some(fg::Index(**found)) : None<fg::Index>();
    }
    auto has_allocations() const -> bool { return allocations_; }
};
class VulkanPassSet {
    struct Data {
        VulkanPassData     declarations;
        fg::FrameGraph     graph;
        GraphBindingLayout bindings;
        rstd::sync::Mutex<BindingCheckCache> check;
        Data(VulkanPassData values, fg::FrameGraph compiled)
            : declarations(rstd::move(values)),
              graph(rstd::move(compiled)),
              bindings(declarations.resources.as_slice(), graph.inspect().allocations.as_slice()),
              check(BindingCheckCache {}) {}
    };
    rstd::sync::Arc<Data> data_;
    VulkanPassSet(VulkanPassData declarations, fg::FrameGraph graph)
        : data_(rstd::sync::Arc<Data>::make(rstd::move(declarations), rstd::move(graph))) {}

public:
    VulkanPassSet(const VulkanPassSet& other): data_(other.data_.clone()) {}
    VulkanPassSet(VulkanPassSet&&)                    = default;
    auto operator=(VulkanPassSet&&) -> VulkanPassSet& = default;
    auto operator=(const VulkanPassSet& other) -> VulkanPassSet& {
        if (this != &other) data_ = other.data_.clone();
        return *this;
    }
    static auto associate(fg::FrameGraph graph, Vec<PassExecutionInfo> passes,
                          GraphLimits limits = {}, slice<GraphBindingRequirement> requirements = {})
        -> Result<VulkanPassSet, GraphError> {
        auto plan = graph.compile({ .resources    = limits.resources,
                                    .passes       = limits.passes,
                                    .uses         = limits.uses,
                                    .dependencies = limits.dependencies });
        if (plan.is_err()) return Err(plan.unwrap_err());
        VulkanPassData data { .scope = graph.scope() };
        for (const auto& resource : graph.resources())
            data.resources.push({ .id            = resource.id,
                                  .kind          = resource.kind,
                                  .bytes         = resource.bytes,
                                  .mip_levels    = resource.mip_levels,
                                  .layers        = resource.layers,
                                  .aspects       = resource.aspects,
                                  .imported      = resource.imported,
                                  .fixed_storage = resource.storage != 0 });
        for (auto& resource : data.resources) {
            resource.read_only_import = resource.imported;
            for (const auto& version : graph.versions())
                if (version.id.resource == resource.id && version.writer)
                    resource.read_only_import = false;
        }
        if (! requirements.is_empty()) {
            if (requirements.len() != data.resources.len())
                return Err(GraphError { GraphErrorKind::Conflict });
            for (auto& resource : data.resources) {
                bool found {};
                for (const auto& expected : requirements)
                    if (expected.id == resource.id) {
                        if (found || expected.kind != resource.kind ||
                            expected.bytes != resource.bytes ||
                            expected.mip_levels != resource.mip_levels ||
                            expected.layers != resource.layers ||
                            expected.aspects != resource.aspects ||
                            expected.imported != resource.imported ||
                            expected.fixed_storage != resource.fixed_storage)
                            return Err(GraphError { GraphErrorKind::Conflict, {}, resource.id });
                        found                     = true;
                        resource.content_revision = expected.content_revision;
                        resource.check_revision   = expected.check_revision;
                    }
                if (! found)
                    return Err(GraphError { GraphErrorKind::MissingResource, {}, resource.id });
            }
        }
        if (passes.len() != graph.passes().len())
            return Err(GraphError { GraphErrorKind::MissingPass });
        for (const auto& node : graph.passes()) {
            Option<usize> found;
            for (usize i {}; i < passes.len(); ++i)
                if (passes[i].id == node.id) {
                    if (found) return Err(GraphError { GraphErrorKind::Duplicate, node.id });
                    found = Some(i);
                }
            if (! found) return Err(GraphError { GraphErrorKind::MissingPass, node.id });
            auto pass = rstd::move(passes[*found]);
            if (pass.queue.id != node.queue.value || pass.uses.len() != node.uses.len())
                return Err(GraphError { GraphErrorKind::Conflict, node.id });
            Vec<bool> matched;
            matched.resize(node.uses.len(), false);
            for (auto& use : pass.uses) {
                Option<usize> declared;
                for (usize i {}; i < node.uses.len(); ++i) {
                    const auto& expected = node.uses[i];
                    if (! matched[i] && (! use.logical_use || expected.id == use.logical_use) &&
                        expected.version == fg::ResourceVersion { use.resource, use.version } &&
                        expected.access == use.access && expected.range == use.range) {
                        declared = Some(i);
                        break;
                    }
                }
                if (! declared)
                    return Err(GraphError { GraphErrorKind::Conflict, node.id, use.resource });
                matched[*declared] = true;
                use.logical_use    = node.uses[*declared].id;
                if (use.access == GraphAccess::Write && pass.graphics) {
                    const Option<GraphAttachment>* attachments[] { &pass.graphics->color,
                                                                   &pass.graphics->depth,
                                                                   &pass.graphics->resolve };
                    for (auto value : attachments)
                        if (*value && (**value).resource == use.resource &&
                            (**value).version == use.version) {
                            auto version = graph.find_version({ use.resource, use.version });
                            if (! version ||
                                version->available != ((**value).store == AttachmentStore::Store))
                                return Err(
                                    GraphError { GraphErrorKind::Conflict, node.id, use.resource });
                        }
                }
            }
            auto valid = validate_pass_execution(
                pass, data.resources.as_slice(), limits, plan->allocations.as_slice());
            if (valid.is_err()) return Err(valid.unwrap_err());
            for (const auto& previous : data.passes)
                if (previous.queue.id == pass.queue.id && previous.queue != pass.queue)
                    return Err(GraphError { GraphErrorKind::Conflict, node.id });
            data.passes.push(rstd::move(pass));
        }
        data.dependencies = Vec<GraphDependency>::from(graph.dependencies());
        return Ok(VulkanPassSet(rstd::move(data), rstd::move(graph)));
    }
    auto same_set(const VulkanPassSet& other) const -> bool {
        return rstd::sync::Arc<Data>::ptr_eq(data_, other.data_);
    }
    auto frame_graph() const -> const fg::FrameGraph& { return data_->graph; }
    auto scope() const -> GraphSerial { return data_->graph.scope(); }
    auto binding_layout() const -> const GraphBindingLayout& { return data_->bindings; }
    // How many frames skipped the binding validation (hits) and how many ran it (misses).
    auto binding_check_stats() const -> BindingCheckStats {
        auto cache = data_->check.lock().unwrap();
        return { cache->hits, cache->misses, cache->last_difference };
    }
    auto binding_check() const -> rstd::sync::Mutex<BindingCheckCache>& {
        return const_cast<rstd::sync::Mutex<BindingCheckCache>&>(data_->check);
    }
    auto resources() const -> slice<GraphBindingRequirement> {
        return data_->declarations.resources.as_slice();
    }
    auto passes() const -> slice<PassExecutionInfo> {
        return data_->declarations.passes.as_slice();
    }
    auto dependencies() const -> slice<GraphDependency> {
        return data_->declarations.dependencies.as_slice();
    }
    // The plan itself, and the limit checks of compile() without a copy of it (it is read, never changed)
    auto plan() const -> const GraphExecutionPlan& { return data_->graph.inspect(); }
    auto check_limits(GraphLimits limits = {}) const -> Result<empty, GraphError> {
        return data_->graph.check_limits({ .resources    = limits.resources,
                                           .passes       = limits.passes,
                                           .uses         = limits.uses,
                                           .dependencies = limits.dependencies });
    }
    auto compile(GraphLimits limits = {}) const -> Result<GraphExecutionPlan, GraphError> {
        return data_->graph.compile({ .resources    = limits.resources,
                                      .passes       = limits.passes,
                                      .uses         = limits.uses,
                                      .dependencies = limits.dependencies });
    }
};
} // namespace vrento::vulkan
export namespace rstd
{
template<>
struct Impl<hash::Hash, vrento::vulkan::BindingIdentityKey>
    : ImplBase<vrento::vulkan::BindingIdentityKey> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(u64(this->self().device), state);
        hash::hash_into(u64(this->self().epoch), state);
        hash::hash_into(u64(this->self().resource), state);
    }
};
} // namespace rstd
