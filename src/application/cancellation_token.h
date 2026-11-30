#pragma once

#include <atomic>
#include <algorithm>
#include <memory>
#include <vector>

namespace something::application {

class CancellationToken final {
public:
    CancellationToken() = default;

    bool isCancellationRequested() const noexcept
    {
        for (const auto &state : m_states) {
            if (state && state->load(std::memory_order_acquire)) return true;
        }
        return false;
    }

    CancellationToken combinedWith(const CancellationToken &other) const
    {
        CancellationToken combined = *this;
        combined.m_states.reserve(combined.m_states.size() + other.m_states.size());
        for (const auto &state : other.m_states) {
            if (state && std::find(combined.m_states.cbegin(), combined.m_states.cend(), state)
                             == combined.m_states.cend())
                combined.m_states.push_back(state);
        }
        return combined;
    }

private:
    friend class CancellationSource;
    explicit CancellationToken(std::shared_ptr<std::atomic_bool> state)
        : m_states{std::move(state)}
    {
    }

    std::vector<std::shared_ptr<std::atomic_bool>> m_states;
};

class CancellationSource final {
public:
    CancellationSource()
        : m_state(std::make_shared<std::atomic_bool>(false))
    {
    }

    CancellationToken token() const { return CancellationToken(m_state); }

    bool requestCancellation() const noexcept
    {
        return !m_state->exchange(true, std::memory_order_acq_rel);
    }

private:
    std::shared_ptr<std::atomic_bool> m_state;
};

} // namespace something::application
