#pragma once

#include <portcls.h>

inline constexpr ULONG kPoolTag = 'aMhG'; // Shown as "GhMa" by pool tools.

// Allocates resident, non-executable memory, or returns null.
void *operator new(size_t size, ULONG tag) noexcept;
void __cdecl operator delete(void *memory);
void __cdecl operator delete(void *memory, size_t size);
void __cdecl operator delete(void *memory, ULONG tag);

// Supplies reference counting for a PortCls interface. New objects start with one
// reference, owned by whoever created them.
template <typename Interface>
class RefCounted : public Interface {
public:
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&references_)); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG remaining = InterlockedDecrement(&references_);
        if (remaining == 0) {
            delete this;
        }
        return static_cast<ULONG>(remaining);
    }

protected:
    virtual ~RefCounted() = default;

private:
    volatile LONG references_ = 1;
};

// Pin numbers. Each endpoint has a wave filter, whose bridge pin is wired to the wave
// pin of its topology filter.
enum : ULONG { kWavePinStream = 0u, kWavePinBridge = 1u };
enum : ULONG { kTopologyPinWave = 0u, kTopologyPinDevice = 1u };

NTSTATUS create_speaker_wave(PUNKNOWN *miniport);
NTSTATUS create_speaker_topology(PUNKNOWN *miniport);
NTSTATUS create_microphone_wave(PUNKNOWN *miniport);
NTSTATUS create_microphone_topology(PUNKNOWN *miniport);
