#pragma once
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

//============================================================================
// Generic event bus (event-agnostic).
//
// EventManager knows nothing about concrete events. It indexes listeners by a
// composite key (type, subtype) of opaque integers and carries an optional
// payload as const void*. Concrete events (WindowEvent/SwapChainEvent) and
// the type-safe mapping live in the adapter layer below.
//============================================================================
class EventManager {
public:
    using Listener = std::function<void(const void *payload)>;
    using ListenerHandle = uint64_t;
    using TypeKey = uint32_t;
    using SubTypeKey = uint32_t;

    // Subscribe to one (type, subtype) pair.
    ListenerHandle add(TypeKey type, SubTypeKey subtype, Listener listener);

    // Unsubscribe by handle.
    void remove(ListenerHandle handle);

    // Dispatch to every listener registered for (type, subtype).
    void notify(TypeKey type, SubTypeKey subtype, const void *payload = nullptr);

private:
    struct Entry {
        ListenerHandle handle;
        TypeKey type;
        SubTypeKey subtype;
        Listener callback;
    };

    // Pack (type, subtype) into a single key so lookup is one hash probe.
    static constexpr uint64_t compositeKey(TypeKey type, SubTypeKey subtype)
    {
        return (static_cast<uint64_t>(type) << 32) | static_cast<uint64_t>(subtype);
    }

    std::unordered_map<uint64_t, std::vector<ListenerHandle>> m_index;
    // handle -> source of truth (type/subtype let remove() locate the bucket).
    std::unordered_map<ListenerHandle, Entry> m_entries;
    ListenerHandle m_next = 1;
};

inline EventManager::ListenerHandle EventManager::add(TypeKey type, SubTypeKey subtype, Listener listener)
{
    const ListenerHandle handle = m_next++;
    m_entries.emplace(handle, Entry{handle, type, subtype, std::move(listener)});
    m_index[compositeKey(type, subtype)].push_back(handle);
    return handle;
}

inline void EventManager::remove(ListenerHandle handle)
{
    const auto it = m_entries.find(handle);
    if (it == m_entries.end()) {
        return;
    }
    const uint64_t key = compositeKey(it->second.type, it->second.subtype);
    auto &bucket = m_index[key];
    std::erase(bucket, handle);
    if (bucket.empty()) {
        m_index.erase(key);
    }
    m_entries.erase(it);
}

inline void EventManager::notify(TypeKey type, SubTypeKey subtype, const void *payload)
{
    const auto it = m_index.find(compositeKey(type, subtype));
    if (it == m_index.end()) {
        return;
    }
    // Snapshot handles: add/remove during callbacks only touches m_entries/
    // m_index, so this iteration stays valid.
    const std::vector<ListenerHandle> snapshot = it->second;
    for (const ListenerHandle handle : snapshot) {
        const auto entryIt = m_entries.find(handle);
        if (entryIt == m_entries.end()) {
            continue; // already removed
        }
        entryIt->second.callback(payload);
    }
}

//============================================================================
// Typed adapter layer: concrete events + per-event subtype enums + wrappers.
//============================================================================
enum class EventTypeKey : uint32_t {
    eWindow = 1,
    eSwapChain = 2,
};

// Pure signal: the subscriber re-queries the window/swapchain state itself.
// Carrying a size snapshot here would create a second source of truth for the
// same extent (the swapchain clamps it via chooseSwapExtent anyway).
struct WindowEvent {
    enum class Type { eCreate, eResize, eDestroy };
    static constexpr EventTypeKey kType = EventTypeKey::eWindow;
    Type type;
};

struct SwapChainEvent {
    enum class Type { eReCreate };
    static constexpr EventTypeKey kType = EventTypeKey::eSwapChain;
    Type type;
};

// Subscribe to one (event type, subtype). Subtype is the event's own enum, so
// the compiler rejects a subtype that does not belong to Event.
template <typename Event, typename Func>
requires std::invocable<Func, const Event *>
EventManager::ListenerHandle addListener(EventManager &mgr, const Event &event, Func &&listener)
{
    return mgr.add(static_cast<EventManager::TypeKey>(Event::kType), static_cast<EventManager::SubTypeKey>(event.type),
                   [listener = std::forward<Func>(listener)](const void *payload) {
                       listener(static_cast<const Event *>(payload));
                   });
}

// Dispatch to (event type, event.type); payload points at the event.
template <typename Event>
void notify(EventManager &mgr, const Event &event)
{
    mgr.notify(static_cast<EventManager::TypeKey>(Event::kType), static_cast<EventManager::SubTypeKey>(event.type),
               &event);
}
