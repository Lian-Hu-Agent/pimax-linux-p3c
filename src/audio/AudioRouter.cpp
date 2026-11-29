// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "AudioRouter.h"

#include "../common/Log.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

#if defined(PMX_HAVE_PIPEWIRE)
#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>

#include <spa/param/param.h>
#include <spa/param/profile.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#endif

namespace pimax::audio {

namespace {

bool containsNoCase(const std::string &haystack, const std::string &needle) {
    if (needle.empty() || haystack.empty()) {
        return false;
    }
    auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                          [](char a, char b) {
                              return std::tolower(static_cast<unsigned char>(a)) ==
                                     std::tolower(static_cast<unsigned char>(b));
                          });
    return it != haystack.end();
}

} // namespace

bool libraryAvailable() {
#if defined(PMX_HAVE_PIPEWIRE)
    return true;
#else
    return false;
#endif
}

#if !defined(PMX_HAVE_PIPEWIRE)

void libraryInit() {}
void libraryShutdown() {}

Report discover(const Settings &settings, int, bool *switched) {
    if (switched) {
        *switched = false;
    }
    Report report;
    report.note = "this build has no libpipewire: HMD audio routing is compiled out";
    (void)settings;
    return report;
}

bool setProfile(const std::string &, int, int) { return false; }

bool restoreDefaultAudio(const std::string &, const std::string &, int) { return false; }

#else

namespace {

constexpr uint32_t kAnyId = SPA_ID_INVALID;

std::string dictString(const spa_dict *props, const char *key) {
    if (!props) {
        return {};
    }
    const char *value = spa_dict_lookup(props, key);
    return value ? std::string(value) : std::string();
}

int dictInt(const spa_dict *props, const char *key, int fallback) {
    if (!props) {
        return fallback;
    }
    const char *value = spa_dict_lookup(props, key);
    if (!value) {
        return fallback;
    }
    return static_cast<int>(std::strtol(value, nullptr, 10));
}

const spa_pod *objectProp(const spa_pod *pod, uint32_t key) {
    if (!pod || !spa_pod_is_object(pod)) {
        return nullptr;
    }
    const auto *object = reinterpret_cast<const spa_pod_object *>(pod);
    const spa_pod_prop *prop;
    SPA_POD_OBJECT_FOREACH(object, prop) {
        if (prop->key == key) {
            return &prop->value;
        }
    }
    return nullptr;
}

std::vector<const spa_pod *> structChildren(const spa_pod *pod) {
    std::vector<const spa_pod *> out;
    if (!pod || !spa_pod_is_struct(pod)) {
        return out;
    }
    const spa_pod *child;
    SPA_POD_STRUCT_FOREACH(pod, child) {
        out.push_back(child);
    }
    return out;
}

std::vector<int> intArray(const spa_pod *pod) {
    std::vector<int> out;
    if (!pod || !spa_pod_is_array(pod)) {
        return out;
    }
    uint32_t count = 0;
    const void *values = spa_pod_get_array(pod, &count);
    const auto *ints = static_cast<const int32_t *>(values);
    for (uint32_t i = 0; values && i < count; ++i) {
        out.push_back(ints[i]);
    }
    return out;
}

// The Route and EnumProfile params are spa_pod_objects whose props are keyed by
// spa_param_route / spa_param_profile, so each field is read by key rather than by position.
struct RouteState {
    int index = -1;
    bool output = false;
    bool available = false;
    std::string name;
    std::string description;
    std::string monitor; // ELD "device.product.name", e.g. "Pimax"
    std::vector<int> profiles;
    std::vector<int> devices;
};

struct ProfileState {
    int index = -1;
    std::string name;
    std::string description;
    bool available = false;
};

struct DeviceState {
    uint32_t id = 0;
    std::string name;
    std::string description;
    std::string product;
    std::string vendor;
    int alsaCard = -1;
    int activeProfile = -1;
    std::string activeProfileName;
    std::vector<RouteState> routes;
    std::map<int, ProfileState> profiles;
    pw_device *proxy = nullptr;
    spa_hook listener{};
    spa_hook infoListener{};
};

struct MetadataState {
    pw_metadata *proxy = nullptr;
    spa_hook listener{};
    std::map<std::string, std::string> values;
};

struct NodeState {
    uint32_t id = 0;
    uint32_t deviceId = 0;
    std::string mediaClass;
    std::string name;
    std::string description;
    std::string cardName;
    std::string apiPath;
    int profileDevice = -1;
    int alsaCard = -1;
    pw_node *proxy = nullptr;
    spa_hook listener{};
};

RouteState parseRoute(const spa_pod *pod) {
    RouteState route;
    int32_t number = 0;
    uint32_t id = 0;
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_ROUTE_index)) {
        if (spa_pod_get_int(p, &number) == 0) route.index = number;
    }
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_ROUTE_direction)) {
        if (spa_pod_get_id(p, &id) == 0) route.output = id == SPA_DIRECTION_OUTPUT;
    }
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_ROUTE_name)) {
        const char *value = nullptr;
        if (spa_pod_get_string(p, &value) == 0 && value) route.name = value;
    }
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_ROUTE_description)) {
        const char *value = nullptr;
        if (spa_pod_get_string(p, &value) == 0 && value) route.description = value;
    }
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_ROUTE_available)) {
        if (spa_pod_get_id(p, &id) == 0) {
            route.available = id == SPA_PARAM_AVAILABILITY_yes;
        }
    }
    route.profiles =
        intArray(objectProp(pod, SPA_PARAM_ROUTE_profiles));
    route.devices = intArray(objectProp(pod, SPA_PARAM_ROUTE_devices));
    // info is Struct(Int n, (String key, String value)*). The monitor name of a DisplayPort
    // output lives here as "device.product.name", which is what the ELD reported.
    const auto children = structChildren(objectProp(pod, SPA_PARAM_ROUTE_info));
    if (!children.empty()) {
        for (size_t i = 1; i + 1 < children.size(); i += 2) {
            const char *key = nullptr;
            const char *value = nullptr;
            if (spa_pod_get_string(children[i], &key) == 0 &&
                spa_pod_get_string(children[i + 1], &value) == 0 && key && value) {
                if (std::strcmp(key, "device.product.name") == 0) {
                    route.monitor = value;
                }
            }
        }
    }
    return route;
}

ProfileState parseProfile(const spa_pod *pod) {
    ProfileState profile;
    int32_t number = 0;
    uint32_t id = 0;
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_PROFILE_index)) {
        if (spa_pod_get_int(p, &number) == 0) profile.index = number;
    }
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_PROFILE_name)) {
        const char *value = nullptr;
        if (spa_pod_get_string(p, &value) == 0 && value) profile.name = value;
    }
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_PROFILE_description)) {
        const char *value = nullptr;
        if (spa_pod_get_string(p, &value) == 0 && value) profile.description = value;
    }
    if (const spa_pod *p = objectProp(pod, SPA_PARAM_PROFILE_available)) {
        if (spa_pod_get_id(p, &id) == 0) {
            profile.available = id == SPA_PARAM_AVAILABILITY_yes;
        }
    }
    return profile;
}

// One connection, used for exactly one look at the graph (and optionally one profile change).
// Creating and dropping it costs a few milliseconds and removes every kind of cached-state bug:
// node ids, route availability and profiles are all read fresh.
class Session {
public:
    ~Session() { close(); }

    bool open(int timeoutMs) {
        loop_ = pw_main_loop_new(nullptr);
        if (!loop_) {
            return false;
        }
        context_ = pw_context_new(pw_main_loop_get_loop(loop_), nullptr, 0);
        if (!context_) {
            return false;
        }
        core_ = pw_context_connect(context_, nullptr, 0);
        if (!core_) {
            return false;
        }
        static const pw_core_events coreEvents = [] {
            pw_core_events events{};
            events.version = PW_VERSION_CORE_EVENTS;
            events.done = &Session::onDone;
            events.error = &Session::onError;
            return events;
        }();
        pw_core_add_listener(core_, &coreListener_, &coreEvents, this);
        registry_ = pw_core_get_registry(core_, PW_VERSION_REGISTRY, 0);
        static const pw_registry_events registryEvents = [] {
            pw_registry_events events{};
            events.version = PW_VERSION_REGISTRY_EVENTS;
            events.global = &Session::onGlobal;
            events.global_remove = &Session::onGlobalRemove;
            return events;
        }();
        pw_registry_add_listener(registry_, &registryListener_, &registryEvents, this);
        // A round trip makes sure every global has been delivered before the caller asks for params.
        return sync(timeoutMs);
    }

    void close() {
        for (auto &[id, device] : devices_) {
            if (device->proxy) {
                spa_hook_remove(&device->infoListener);
                spa_hook_remove(&device->listener);
                pw_proxy_destroy(reinterpret_cast<pw_proxy *>(device->proxy));
                device->proxy = nullptr;
            }
        }
        devices_.clear();
        for (auto &[id, node] : nodes_) {
            if (node.proxy) {
                spa_hook_remove(&node.listener);
                pw_proxy_destroy(reinterpret_cast<pw_proxy *>(node.proxy));
                node.proxy = nullptr;
            }
        }
        nodes_.clear();
        if (meta_.proxy) {
            spa_hook_remove(&meta_.listener);
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(meta_.proxy));
            meta_.proxy = nullptr;
        }
        if (registry_) {
            spa_hook_remove(&registryListener_);
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(registry_));
            registry_ = nullptr;
        }
        if (core_) {
            spa_hook_remove(&coreListener_);
            pw_core_disconnect(core_);
            core_ = nullptr;
        }
        if (context_) {
            pw_context_destroy(context_);
            context_ = nullptr;
        }
        if (loop_) {
            pw_main_loop_destroy(loop_);
            loop_ = nullptr;
        }
    }

    bool sync(int timeoutMs) {
        if (!core_) {
            return false;
        }
        pending_ = true;
        pendingSeq_ = pw_core_sync(core_, PW_ID_CORE, 0);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(std::max(1, timeoutMs));
        while (pending_ && std::chrono::steady_clock::now() < deadline) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  deadline - std::chrono::steady_clock::now())
                                  .count();
            pw_loop_iterate(pw_main_loop_get_loop(loop_), static_cast<int>(std::max<int64_t>(1, left)));
        }
        return !pending_;
    }

    // Asks every ALSA card for its routes, its profile list and its current profile.
    bool enumerate(int timeoutMs) {
        for (auto &[id, device] : devices_) {
            if (!device->proxy) {
                continue;
            }
            device->routes.clear();
            device->profiles.clear();
            // EnumRoute lists every routing destination; Route (without Enum) is the single
            // current configuration per direction, which is not enough to find a route that the
            // active profile does not expose.
            pw_device_enum_params(device->proxy, 0, SPA_PARAM_EnumRoute, 0, kAnyId, nullptr);
            pw_device_enum_params(device->proxy, 0, SPA_PARAM_EnumProfile, 0, kAnyId, nullptr);
            pw_device_enum_params(device->proxy, 0, SPA_PARAM_Profile, 0, kAnyId, nullptr);
        }
        return sync(timeoutMs);
    }

    bool selectProfile(DeviceState &device, int index) {
        if (!device.proxy) {
            return false;
        }
        uint8_t buffer[128];
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamProfile, SPA_PARAM_Profile,
                                   SPA_PARAM_PROFILE_index, SPA_POD_Int(index));
        const int result = pw_device_set_param(device.proxy, SPA_PARAM_Profile, 0,
                                               spa_pod_builder_deref(&builder, 0));
        if (result < 0) {
            return false;
        }
        sync(400);
        return true;
    }

    std::map<uint32_t, std::unique_ptr<DeviceState>> &devices() { return devices_; }
    std::map<uint32_t, NodeState> &nodes() { return nodes_; }
    const std::string &error() const { return error_; }

    std::string metadata(const char *key) const {
        const auto it = meta_.values.find(key);
        return it == meta_.values.end() ? std::string() : it->second;
    }

    // Writes one of the "default" metadata keys the session manager (and SteamVR) use for the
    // default output and input. The value is the JSON form both of them use: {"name":"<node>"}.
    bool setMetadata(const char *key, const std::string &nodeName) {
        if (!meta_.proxy || nodeName.empty()) {
            return false;
        }
        std::string json = "{\"name\":\"";
        for (char c : nodeName) {
            if (c == '"' || c == '\\') {
                json.push_back('\\');
            }
            json.push_back(c);
        }
        json += "\"}";
        return pw_metadata_set_property(meta_.proxy, 0, key, "Spa:String:JSON", json.c_str()) >= 0;
    }

private:
    static void onDone(void *data, uint32_t id, int seq) {
        auto *self = static_cast<Session *>(data);
        if (id == PW_ID_CORE && seq == self->pendingSeq_) {
            self->pending_ = false;
        }
    }

    static void onError(void *data, uint32_t id, int seq, int res, const char *message) {
        auto *self = static_cast<Session *>(data);
        (void)id;
        (void)seq;
        (void)res;
        self->pending_ = false;
        self->error_ = message ? message : "pipewire error";
    }

    static void onGlobal(void *data, uint32_t id, uint32_t permissions, const char *type,
                         uint32_t version, const spa_dict *props) {
        auto *self = static_cast<Session *>(data);
        (void)permissions;
        (void)version;
        if (!type || !props) {
            return;
        }
        if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
            NodeState node;
            node.id = id;
            node.deviceId = static_cast<uint32_t>(dictInt(props, "device.id", 0));
            node.mediaClass = dictString(props, "media.class");
            node.name = dictString(props, "node.name");
            node.description = dictString(props, "node.description");
            // The registry only carries a subset of a node's properties. The rest - which card
            // device it is, which ALSA card it belongs to - arrives in the node's info event, so
            // nodes are bound as well.
            // Insert before binding: the listener's data pointer is the map element, and the hook
            // is stored inside it, so neither may be moved afterwards.
            NodeState &stored = self->nodes_[id];
            stored = std::move(node);
            if (stored.mediaClass == "Audio/Sink" || stored.mediaClass == "Audio/Source") {
                stored.proxy = reinterpret_cast<pw_node *>(pw_registry_bind(
                    self->registry_, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
                if (stored.proxy) {
                    static const pw_node_events nodeEvents = [] {
                        pw_node_events events{};
                        events.version = PW_VERSION_NODE_EVENTS;
                        events.info = &Session::onNodeInfo;
                        return events;
                    }();
                    pw_node_add_listener(stored.proxy, &stored.listener, &nodeEvents, &stored);
                }
            }
            return;
        }
        if (std::strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
            // metadata.name is "default" for the object that carries default.audio.sink/source.
            if (self->meta_.proxy || dictString(props, "metadata.name") != "default") {
                return;
            }
            self->meta_.proxy = reinterpret_cast<pw_metadata *>(pw_registry_bind(
                self->registry_, id, PW_TYPE_INTERFACE_Metadata, PW_VERSION_METADATA, 0));
            if (!self->meta_.proxy) {
                return;
            }
            static const pw_metadata_events metadataEvents = [] {
                pw_metadata_events events{};
                events.version = PW_VERSION_METADATA_EVENTS;
                events.property = &Session::onMetadataProperty;
                return events;
            }();
            pw_metadata_add_listener(self->meta_.proxy, &self->meta_.listener, &metadataEvents,
                                     &self->meta_);
            return;
        }
        if (std::strcmp(type, PW_TYPE_INTERFACE_Device) != 0) {
            return;
        }
        if (dictString(props, "media.class") != "Audio/Device" ||
            dictString(props, "device.api") != "alsa") {
            return;
        }
        auto device = std::make_unique<DeviceState>();
        device->id = id;
        device->name = dictString(props, "device.name");
        device->description = dictString(props, "device.description");
        device->product = dictString(props, "device.product.name");
        device->vendor = dictString(props, "device.vendor.name");
        device->alsaCard = dictInt(props, "alsa.card", -1);
        if (device->name.empty()) {
            return;
        }
        device->proxy = reinterpret_cast<pw_device *>(pw_registry_bind(
            self->registry_, id, PW_TYPE_INTERFACE_Device, PW_VERSION_DEVICE, 0));
        if (!device->proxy) {
            return;
        }
        static const pw_device_events deviceEvents = [] {
            pw_device_events events{};
            events.version = PW_VERSION_DEVICE_EVENTS;
            events.param = &Session::onParam;
            return events;
        }();
        pw_device_add_listener(device->proxy, &device->listener, &deviceEvents, device.get());
        static const pw_device_events infoEvents = [] {
            pw_device_events events{};
            events.version = PW_VERSION_DEVICE_EVENTS;
            events.info = &Session::onDeviceInfo;
            return events;
        }();
        pw_device_add_listener(device->proxy, &device->infoListener, &infoEvents, device.get());
        self->devices_[id] = std::move(device);
    }

    static void onGlobalRemove(void *data, uint32_t id) {
        auto *self = static_cast<Session *>(data);
        auto node = self->nodes_.find(id);
        if (node != self->nodes_.end()) {
            if (node->second.proxy) {
                spa_hook_remove(&node->second.listener);
                pw_proxy_destroy(reinterpret_cast<pw_proxy *>(node->second.proxy));
            }
            self->nodes_.erase(node);
        }
        auto it = self->devices_.find(id);
        if (it != self->devices_.end()) {
            if (it->second->proxy) {
                spa_hook_remove(&it->second->listener);
                pw_proxy_destroy(reinterpret_cast<pw_proxy *>(it->second->proxy));
            }
            self->devices_.erase(it);
        }
    }

    static void onNodeInfo(void *data, const pw_node_info *info) {
        auto *node = static_cast<NodeState *>(data);
        if (!info || !info->props) {
            return;
        }
        node->profileDevice = dictInt(info->props, "card.profile.device", node->profileDevice);
        node->alsaCard = dictInt(info->props, "alsa.card", node->alsaCard);
        const std::string cardName = dictString(info->props, "alsa.card_name");
        if (!cardName.empty()) {
            node->cardName = cardName;
        }
        const std::string apiPath = dictString(info->props, "api.alsa.path");
        if (!apiPath.empty()) {
            node->apiPath = apiPath;
        }
        const std::string deviceId = dictString(info->props, "device.id");
        if (!deviceId.empty()) {
            node->deviceId = static_cast<uint32_t>(std::strtoul(deviceId.c_str(), nullptr, 10));
        }
    }

    static int onMetadataProperty(void *data, uint32_t subject, const char *key,
                                  const char *type, const char *value) {
        (void)subject;
        (void)type;
        auto *meta = static_cast<MetadataState *>(data);
        if (!key) {
            return 0;
        }
        if (value) {
            meta->values[key] = value;
        } else {
            meta->values.erase(key);
        }
        return 0;
    }

    static void onDeviceInfo(void *data, const pw_device_info *info) {
        auto *device = static_cast<DeviceState *>(data);
        if (!info || !info->props) {
            return;
        }
        const std::string name = dictString(info->props, "device.name");
        if (!name.empty()) {
            device->name = name;
        }
        const std::string product = dictString(info->props, "device.product.name");
        if (!product.empty()) {
            device->product = product;
        }
        const std::string vendor = dictString(info->props, "device.vendor.name");
        if (!vendor.empty()) {
            device->vendor = vendor;
        }
        device->alsaCard = dictInt(info->props, "alsa.card", device->alsaCard);
    }

    static void onParam(void *data, int seq, uint32_t id, uint32_t index, uint32_t next,
                        const spa_pod *param) {
        (void)seq;
        (void)index;
        (void)next;
        auto *device = static_cast<DeviceState *>(data);
        if (!param) {
            return;
        }
        switch (id) {
        case SPA_PARAM_EnumRoute: {
            RouteState route = parseRoute(param);
            PMX_DEBUG("audio: param route index=%d next=%u name='%s' monitor='%s' devs=%zu",
                      route.index, next, route.name.c_str(), route.monitor.c_str(),
                      route.devices.size());
            device->routes.push_back(std::move(route));
            break;
        }
        case SPA_PARAM_EnumProfile: {
            ProfileState profile = parseProfile(param);
            if (profile.index >= 0) {
                device->profiles[profile.index] = profile;
            }
            break;
        }
        case SPA_PARAM_Profile: {
            ProfileState profile = parseProfile(param);
            if (profile.index >= 0) {
                device->activeProfile = profile.index;
                device->activeProfileName = profile.name;
            }
            break;
        }
        default:
            break;
        }
    }

    pw_main_loop *loop_ = nullptr;
    pw_context *context_ = nullptr;
    pw_core *core_ = nullptr;
    pw_registry *registry_ = nullptr;
    spa_hook coreListener_{};
    spa_hook registryListener_{};
    std::map<uint32_t, std::unique_ptr<DeviceState>> devices_;
    std::map<uint32_t, NodeState> nodes_;
    MetadataState meta_;
    bool pending_ = false;
    int pendingSeq_ = -1;
    std::string error_;
};

// The metadata values are JSON ({"name":"..."}), which is the form the session manager and SteamVR
// both write. Only the name is needed here, so this is a small scan rather than a JSON dependency.
std::string jsonName(const std::string &value) {
    const std::string key = "\"name\":";
    const size_t at = value.find(key);
    if (at == std::string::npos) {
        return {};
    }
    size_t i = at + key.size();
    while (i < value.size() && (value[i] == ' ' || value[i] == '\t')) {
        ++i;
    }
    if (i >= value.size() || value[i] != '"') {
        return {};
    }
    ++i;
    std::string out;
    for (; i < value.size() && value[i] != '"'; ++i) {
        if (value[i] == '\\' && i + 1 < value.size()) {
            ++i;
        }
        out.push_back(value[i]);
    }
    return out;
}

std::string joinProfile(const ProfileState *profile, int index) {
    if (profile) {
        return profile->name.empty() ? std::to_string(index) : profile->name;
    }
    return index >= 0 ? "#" + std::to_string(index) : std::string("<none>");
}

Report evaluate(const Settings &settings, Session &session, bool allowSwitch, bool *switched) {
    Report report;
    if (switched) {
        *switched = false;
    }

    // A route whose ELD monitor name contains the configured match. The monitor name is what the
    // GPU read from the headset's EDID over the DisplayPort link, so it is only present while the
    // link is powered - which is also exactly when the sink is worth publishing.
    DeviceState *found = nullptr;
    const RouteState *foundRoute = nullptr;
    for (const auto &[id, device] : session.devices()) {
        (void)id;
        for (const RouteState &route : device->routes) {
            if (!route.output || route.monitor.empty() ||
                !containsNoCase(route.monitor, settings.match)) {
                continue;
            }
            if (!foundRoute || (route.available && !foundRoute->available)) {
                found = device.get();
                foundRoute = &route;
            }
        }
    }

    if (!foundRoute) {
        report.note = "no DisplayPort audio route matching '" + settings.match +
                      "' (headset unplugged, or the display link is not powered yet)";
        return report;
    }

    report.matched = true;
    report.available = foundRoute->available;
    report.defaultSink = jsonName(session.metadata("default.audio.sink"));
    report.defaultSource = jsonName(session.metadata("default.audio.source"));
    report.monitor = foundRoute->monitor;
    report.card = found->name;
    report.cardProduct = found->product.empty() ? found->description : found->product;
    report.activeProfileIndex = found->activeProfile;
    report.activeProfile = joinProfile(
        found->profiles.count(found->activeProfile) ? &found->profiles.at(found->activeProfile)
                                                   : nullptr,
        found->activeProfile);

    // The sink for this route: a node on the same card whose card.profile.device is one of the
    // route's device indexes. With the route's profile inactive there is no such node.
    for (auto &[nodeId, node] : session.nodes()) {
        (void)nodeId;
        if (node.mediaClass != "Audio/Sink") {
            continue;
        }
        if (node.deviceId != found->id &&
            (node.alsaCard < 0 || found->alsaCard < 0 || node.alsaCard != found->alsaCard)) {
            continue;
        }
        if (std::find(foundRoute->devices.begin(), foundRoute->devices.end(), node.profileDevice) !=
            foundRoute->devices.end()) {
            report.playbackNode = static_cast<int>(node.id);
            report.playbackName = node.name.empty() ? node.description : node.name;
            break;
        }
    }

    // The microphone: the Crystal's USB audio function exposes capture only, and its card carries
    // the product name, so the same match string finds it.
    for (auto &[nodeId, node] : session.nodes()) {
        (void)nodeId;
        if (node.mediaClass != "Audio/Source") {
            continue;
        }
        if (containsNoCase(node.cardName, settings.match) ||
            containsNoCase(node.name, settings.match)) {
            report.recordingNode = static_cast<int>(node.id);
            report.recordingName = node.name.empty() ? node.description : node.name;
            break;
        }
    }

    // Which profile would expose the route, if the active one does not. The route lists its own
    // profiles in preference order (stereo first), so the first available one is chosen.
    const bool activeExposesRoute =
        std::find(foundRoute->profiles.begin(), foundRoute->profiles.end(), found->activeProfile) !=
        foundRoute->profiles.end();
    if (!activeExposesRoute) {
        for (int index : foundRoute->profiles) {
            const auto it = found->profiles.find(index);
            if (it == found->profiles.end() || !it->second.available) {
                continue;
            }
            report.targetProfileIndex = index;
            report.targetProfile = joinProfile(&it->second, index);
            break;
        }
    }

    if (report.playbackNode >= 0) {
        report.note = "playback node " + std::to_string(report.playbackNode) + " '" +
                      report.playbackName + "'";
    } else if (report.targetProfileIndex >= 0) {
        if (allowSwitch) {
            report.previousProfileIndex = report.activeProfileIndex;
            report.previousProfile = report.activeProfile;
            if (session.selectProfile(*found, report.targetProfileIndex)) {
                if (switched) {
                    *switched = true;
                }
                report.note = "selected profile '" + report.targetProfile + "' on " + report.card +
                              " to expose the headset sink";
                report.activeProfileIndex = report.targetProfileIndex;
                report.activeProfile = report.targetProfile;
            } else {
                report.note = "could not select profile '" + report.targetProfile + "' on " +
                              report.card;
            }
        } else {
            report.note = "headset route is available but its sink is not; profile '" +
                          report.targetProfile + "' on " + report.card + " would expose it";
        }
    } else {
        report.note = "headset route is available and its profile is active, but no sink node "
                      "exists yet";
    }
    if (report.recordingNode < 0) {
        report.note += "; no microphone node matched";
    }
    return report;
}

bool selectProfileByName(const std::string &cardName, int profileIndex, int timeoutMs) {
    if (cardName.empty() || profileIndex < 0) {
        return false;
    }
    Session session;
    if (!session.open(std::max(100, timeoutMs)) || !session.enumerate(std::max(100, timeoutMs))) {
        return false;
    }
    for (const auto &[id, device] : session.devices()) {
        (void)id;
        if (device->name != cardName) {
            continue;
        }
        return session.selectProfile(*device, profileIndex);
    }
    return false;
}

} // namespace

void libraryInit() { pw_init(nullptr, nullptr); }

void libraryShutdown() { pw_deinit(); }

Report discover(const Settings &settings, int timeoutMs, bool *switched) {
    const int budget = timeoutMs > 0 ? timeoutMs : 600;
    Report report;
    Session session;
    if (!session.open(budget / 2)) {
        report.note = "could not reach PipeWire";
        if (!session.error().empty()) {
            report.note += ": " + session.error();
        }
        return report;
    }
    if (!session.enumerate(budget)) {
        report.note = "PipeWire did not answer the card query";
        return report;
    }
    for (const auto &[id, device] : session.devices()) {
        PMX_DEBUG("audio: device %u %s routes=%zu active=%d", id, device->name.c_str(),
                  device->routes.size(), device->activeProfile);
    }
    return evaluate(settings, session, settings.switchProfile, switched);
}

bool setProfile(const std::string &cardName, int profileIndex, int timeoutMs) {
    return selectProfileByName(cardName, profileIndex, timeoutMs);
}

// Puts the desktop's output and input back, using the same "default" metadata keys the session
// manager reads and SteamVR writes. SteamVR restores its remembered default when it exits, but not
// when the driver simply stops publishing a node mid-session - which is exactly the case here.
bool restoreDefaultAudio(const std::string &sink, const std::string &source, int timeoutMs) {
    if (sink.empty() && source.empty()) {
        return false;
    }
    Session session;
    if (!session.open(std::max(100, timeoutMs))) {
        return false;
    }
    bool ok = false;
    if (!sink.empty()) {
        ok = session.setMetadata("default.configured.audio.sink", sink) || ok;
    }
    if (!source.empty()) {
        ok = session.setMetadata("default.configured.audio.source", source) || ok;
    }
    session.sync(std::max(100, timeoutMs));
    return ok;
}

#endif // PMX_HAVE_PIPEWIRE

Router::Router() = default;

Router::~Router() { stop(); }

void Router::start(const Settings &settings) {
    stop();
    if (!settings.enabled) {
        PMX_INFO("audio: disabled in config");
        return;
    }
    if (!libraryAvailable()) {
        PMX_WARN("audio: built without libpipewire - the headset's DisplayPort sink cannot be "
                 "published to SteamVR");
        return;
    }
    settings_ = settings;
    autoSwitch_.store(settings.autoSwitch);
    libraryInit();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = true;
        current_ = Endpoint{};
        ++version_;
    }
    thread_ = std::thread(&Router::threadMain, this);
    PMX_INFO("audio: watching PipeWire for the headset endpoint (match '%s', switchProfile=%d, "
             "autoSwitch=%d, poll %d ms)",
             settings_.match.c_str(), settings_.switchProfile ? 1 : 0,
             settings_.autoSwitch ? 1 : 0, settings_.pollMs);
}

void Router::stop() {
    bool wasRunning = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        wasRunning = running_;
        running_ = false;
    }
    if (wasRunning) {
        wake_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    // Put the card profile back if we moved it, so a session that ends (or crashes into Cleanup)
    // does not leave the desktop routed to a headset that is about to be switched off.
    std::string restoreCard;
    int restoreProfile = -1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        restoreCard = restoreCard_;
        restoreProfile = restoreProfile_;
        restoreCard_.clear();
        restoreProfile_ = -1;
    }
    if (!restoreCard.empty() && restoreProfile >= 0 && libraryAvailable()) {
        if (setProfile(restoreCard, restoreProfile, 600)) {
            PMX_INFO("audio: restored card profile %d on %s", restoreProfile,
                     restoreCard.c_str());
        } else {
            PMX_WARN("audio: could not restore card profile on %s", restoreCard.c_str());
        }
    }
    if (wasRunning && libraryAvailable()) {
        libraryShutdown();
    }
}

void Router::threadMain() {
    PMX_DEBUG("audio: thread started");
    const int pollMs = std::max(250, settings_.pollMs);
    for (;;) {
        bool switched = false;
        Report report = discover(settings_, 600, &switched);

        std::string cardToRestore;
        int profileToRestore = -1;
        std::string defaultSinkToRestore;
        std::string defaultSourceToRestore;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_) {
                break;
            }
            if (switched && restoreProfile_ < 0) {
                restoreCard_ = report.card;
                restoreProfile_ = report.previousProfileIndex;
                PMX_INFO("audio: %s (was '%s' on %s)", report.note.c_str(),
                         report.previousProfile.c_str(), report.card.c_str());
            } else if (restoreProfile_ >= 0 && (!report.matched || !report.available)) {
                // The headset's route is gone: put the desktop back on the profile it had, so a
                // headset that has been switched off does not keep the card's sink.
                cardToRestore = restoreCard_;
                profileToRestore = restoreProfile_;
                restoreCard_.clear();
                restoreProfile_ = -1;
            } else if (!switched && !report.note.empty() && report.note != lastNote_) {
                PMX_DEBUG("audio: %s", report.note.c_str());
            }
            lastNote_ = report.note;

            // Auto-switch off means the endpoint is still brought up (the profile stays selected),
            // but SteamVR is not told which node it is: -1 and an empty name are its "no HMD
            // device" values, so it leaves the user's own default alone.
            const bool publishNode = autoSwitch_.load();
            Endpoint next;
            next.valid = publishNode && report.playbackNode >= 0;
            next.playbackNode = next.valid ? report.playbackNode : -1;
            next.playbackName = next.valid ? report.playbackName : std::string();
            next.recordingNode = publishNode ? report.recordingNode : -1;
            next.recordingName = publishNode ? report.recordingName : std::string();

            if (publishNode && next.valid) {
                // Remember what the desktop was using *before* SteamVR redirects, so turning the
                // switch off mid-session can put it back. Captured on every tick until it sticks,
                // because the metadata may not have been populated on the first one.
                if (savedSink_.empty() && !report.defaultSink.empty() &&
                    report.defaultSink != next.playbackName) {
                    savedSink_ = report.defaultSink;
                    savedSource_ = report.defaultSource;
                    PMX_DEBUG("audio: remembered default sink '%s', source '%s'",
                              savedSink_.c_str(), savedSource_.c_str());
                }
            } else if (!publishNode && !savedSink_.empty()) {
                // SteamVR only restores its remembered default when it exits, not when the driver
                // stops publishing a node. If its sink is still ours, move it back now.
                if (!report.playbackName.empty() && report.defaultSink == report.playbackName) {
                    defaultSinkToRestore = savedSink_;
                }
                if (!report.recordingName.empty() && report.defaultSource == report.recordingName) {
                    defaultSourceToRestore = savedSource_;
                }
                savedSink_.clear();
                savedSource_.clear();
            }
            if (next.valid != current_.valid || next.playbackNode != current_.playbackNode ||
                next.playbackName != current_.playbackName ||
                next.recordingNode != current_.recordingNode ||
                next.recordingName != current_.recordingName) {
                if (next.valid) {
                    PMX_INFO("audio: endpoint playback=%d '%s' recording=%d '%s'",
                             next.playbackNode, next.playbackName.c_str(), next.recordingNode,
                             next.recordingName.c_str());
                } else {
                    PMX_INFO("audio: endpoint none (recording=%d '%s')", next.recordingNode,
                             next.recordingName.c_str());
                }
                current_ = next;
                ++version_;
            }
        }
        if (!defaultSinkToRestore.empty() || !defaultSourceToRestore.empty()) {
            if (restoreDefaultAudio(defaultSinkToRestore, defaultSourceToRestore, 600)) {
                PMX_INFO("audio: auto switch off - restored default sink '%s', source '%s'",
                         defaultSinkToRestore.c_str(), defaultSourceToRestore.c_str());
            } else {
                PMX_WARN("audio: auto switch off, but the previous default could not be restored");
            }
        }
        if (profileToRestore >= 0) {
            if (setProfile(cardToRestore, profileToRestore, 600)) {
                PMX_INFO("audio: restored card profile %d on %s", profileToRestore,
                         cardToRestore.c_str());
            } else {
                PMX_WARN("audio: could not restore card profile on %s", cardToRestore.c_str());
            }
        }
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(pollMs),
                       [this] { return !running_ || wakeRequested_; });
        wakeRequested_ = false;
        if (!running_) {
            break;
        }
    }
    PMX_DEBUG("audio: thread stopped");
}

void Router::setAutoSwitch(bool on) {
    autoSwitch_.store(on);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_) {
        return;
    }
    // Waking the thread re-runs the inspection at once, so turning the switch off withdraws the node
    // ids (and SteamVR restores its own default) without waiting a poll interval.
    wakeRequested_ = true;
    wake_.notify_all();
}

bool Router::autoSwitch() const { return autoSwitch_.load(); }

bool Router::take(Endpoint &out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (seen_ == version_) {
        return false;
    }
    seen_ = version_;
    out = current_;
    return true;
}

} // namespace pimax::audio
