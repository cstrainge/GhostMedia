// The topology filter only tells Windows that the wave filter leads to speakers.
#include "driver.h"

namespace {

KSDATARANGE analog_range = {
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)};

PKSDATARANGE analog_ranges[] = {&analog_range};

PCPIN_DESCRIPTOR pins[] = {
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, nullptr, {0}}},
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, nullptr, {0}}},
};

PCCONNECTION_DESCRIPTOR connections[] = {
    {PCFILTER_NODE, kTopologyPinWave, PCFILTER_NODE, kTopologyPinSpeaker}};

PCFILTER_DESCRIPTOR description = {
    0, nullptr,
    sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(pins), pins,
    sizeof(PCNODE_DESCRIPTOR), 0, nullptr,
    ARRAYSIZE(connections), connections,
    0, nullptr};

class TopologyMiniport final : public RefCounted<IMiniportTopology> {
public:
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID interface_id, PVOID *object) override;
    IMP_IMiniportTopology;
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
    *filter = &description;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) TopologyMiniport::DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG,
                                                                PVOID, PULONG) {
    return STATUS_NOT_IMPLEMENTED; // PortCls then uses its default.
}

STDMETHODIMP_(NTSTATUS) TopologyMiniport::Init(PUNKNOWN, PRESOURCELIST, PPORTTOPOLOGY) {
    return STATUS_SUCCESS;
}

}

NTSTATUS create_topology_miniport(PUNKNOWN *miniport) {
    auto *created = new (kPoolTag) TopologyMiniport();
    if (created == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *miniport = static_cast<PMINIPORTTOPOLOGY>(created);
    return STATUS_SUCCESS;
}
