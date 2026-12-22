// The topology filters only tell Windows which wave filter leads to speakers and which
// comes from a microphone.
#include "driver.h"

namespace {

KSDATARANGE analog_range = {
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)};

PKSDATARANGE analog_ranges[] = {&analog_range};

PCPIN_DESCRIPTOR speaker_pins[] = {
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, nullptr, {0}}},
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, nullptr, {0}}},
};

PCCONNECTION_DESCRIPTOR speaker_connections[] = {
    {PCFILTER_NODE, kTopologyPinWave, PCFILTER_NODE, kTopologyPinDevice}};

PCFILTER_DESCRIPTOR speaker_description = {
    0, nullptr,
    sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(speaker_pins), speaker_pins,
    sizeof(PCNODE_DESCRIPTOR), 0, nullptr,
    ARRAYSIZE(speaker_connections), speaker_connections,
    0, nullptr};

PCPIN_DESCRIPTOR microphone_pins[] = {
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, nullptr, {0}}},
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MICROPHONE, nullptr, {0}}},
};

PCCONNECTION_DESCRIPTOR microphone_connections[] = {
    {PCFILTER_NODE, kTopologyPinDevice, PCFILTER_NODE, kTopologyPinWave}};

PCFILTER_DESCRIPTOR microphone_description = {
    0, nullptr,
    sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(microphone_pins), microphone_pins,
    sizeof(PCNODE_DESCRIPTOR), 0, nullptr,
    ARRAYSIZE(microphone_connections), microphone_connections,
    0, nullptr};

class TopologyMiniport final : public RefCounted<IMiniportTopology> {
public:
    explicit TopologyMiniport(PCFILTER_DESCRIPTOR &description) : description_(description) {}
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID interface_id, PVOID *object) override;
    IMP_IMiniportTopology;

private:
    PCFILTER_DESCRIPTOR &description_;
};

STDMETHODIMP_(NTSTATUS) TopologyMiniport::QueryInterface(REFIID interface_id, PVOID *object) {
    if (IsEqualGUIDAligned(interface_id, IID_IUnknown) || IsEqualGUIDAligned(interface_id, IID_IMiniport) ||
        IsEqualGUIDAligned(interface_id, IID_IMiniportTopology)) {
        *object = static_cast<PMINIPORTTOPOLOGY>(this);
        AddRef();
        return STATUS_SUCCESS;
    }
    *object = nullptr;
    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(NTSTATUS) TopologyMiniport::GetDescription(PPCFILTER_DESCRIPTOR *filter) {
    *filter = &description_;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) TopologyMiniport::DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG,
                                                                PVOID, PULONG) {
    return STATUS_NOT_IMPLEMENTED; // PortCls then uses its default.
}

STDMETHODIMP_(NTSTATUS) TopologyMiniport::Init(PUNKNOWN, PRESOURCELIST, PPORTTOPOLOGY) {
    return STATUS_SUCCESS;
}

NTSTATUS create(PCFILTER_DESCRIPTOR &description, PUNKNOWN *miniport) {
    auto *created = new (kPoolTag) TopologyMiniport(description);
    if (created == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *miniport = static_cast<PMINIPORTTOPOLOGY>(created);
    return STATUS_SUCCESS;
}

}

NTSTATUS create_speaker_topology(PUNKNOWN *miniport) {
    return create(speaker_description, miniport);
}

NTSTATUS create_microphone_topology(PUNKNOWN *miniport) {
    return create(microphone_description, miniport);
}
