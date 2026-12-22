// GhostMedia virtual speakers and microphone, with no hardware behind them. The driver
// contains no networking; see docs/06-windows-driver-boundary.md.
#include <initguid.h>

#include "driver.h"

void *operator new(size_t size, ULONG tag) noexcept {
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, tag);
}

void __cdecl operator delete(void *memory) {
    if (memory != nullptr) {
        ExFreePoolWithTag(memory, kPoolTag);
    }
}

void __cdecl operator delete(void *memory, size_t) {
    operator delete(memory);
}

void __cdecl operator delete(void *memory, ULONG) {
    operator delete(memory);
}

namespace {

constexpr ULONG kMaxSubdevices = 4u;

using CreateMiniport = NTSTATUS (*)(PUNKNOWN *);

// Creates a port and miniport pair and registers it under a name from the INF.
NTSTATUS install_subdevice(PDEVICE_OBJECT device, PIRP irp, PRESOURCELIST resources, PCWSTR name,
                           REFCLSID port_class, CreateMiniport create, PUNKNOWN *registered) {
    *registered = nullptr;
    PPORT port = nullptr;
    NTSTATUS status = PcNewPort(&port, port_class);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    PUNKNOWN miniport = nullptr;
    status = create(&miniport);
    if (NT_SUCCESS(status)) {
        status = port->Init(device, irp, miniport, nullptr, resources);
        if (NT_SUCCESS(status)) {
            status = PcRegisterSubdevice(device, const_cast<PWSTR>(name), port);
        }
        miniport->Release(); // The port holds its own reference.
    }
    if (NT_SUCCESS(status)) {
        *registered = port;
    } else {
        port->Release();
    }
    return status;
}

struct Endpoint {
    PCWSTR topology_name;
    CreateMiniport create_topology;
    PCWSTR wave_name;
    CreateMiniport create_wave;
    bool capture;
};

NTSTATUS install_endpoint(PDEVICE_OBJECT device, PIRP irp, PRESOURCELIST resources, const Endpoint &endpoint) {
    PUNKNOWN topology = nullptr;
    PUNKNOWN wave = nullptr;
    NTSTATUS status = install_subdevice(device, irp, resources, endpoint.topology_name, CLSID_PortTopology,
                                        endpoint.create_topology, &topology);
    if (NT_SUCCESS(status)) {
        status = install_subdevice(device, irp, resources, endpoint.wave_name, CLSID_PortWaveRT,
                                   endpoint.create_wave, &wave);
    }
    if (NT_SUCCESS(status)) {
        // Connections run in the direction of the audio.
        status = endpoint.capture
                     ? PcRegisterPhysicalConnection(device, topology, kTopologyPinWave, wave, kWavePinBridge)
                     : PcRegisterPhysicalConnection(device, wave, kWavePinBridge, topology, kTopologyPinWave);
    }
    if (wave != nullptr) {
        wave->Release();
    }
    if (topology != nullptr) {
        topology->Release();
    }
    return status;
}

NTSTATUS start_device(PDEVICE_OBJECT device, PIRP irp, PRESOURCELIST resources) {
    const NTSTATUS status = install_endpoint(
        device, irp, resources,
        {L"TopologySpeaker", create_speaker_topology, L"WaveSpeaker", create_speaker_wave, false});
    if (!NT_SUCCESS(status)) {
        return status;
    }
    return install_endpoint(
        device, irp, resources,
        {L"TopologyMicrophone", create_microphone_topology, L"WaveMicrophone", create_microphone_wave, true});
}

DRIVER_ADD_DEVICE add_device;

NTSTATUS add_device(PDRIVER_OBJECT driver, PDEVICE_OBJECT physical_device) {
    return PcAddAdapterDevice(driver, physical_device, start_device, kMaxSubdevices, 0u);
}

}

extern "C" DRIVER_INITIALIZE DriverEntry;

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry_path) {
    // PortCls supplies the unload routine and handles plug and play and power.
    return PcInitializeAdapterDriver(driver, registry_path, add_device);
}
