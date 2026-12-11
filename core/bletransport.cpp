#include "bletransport.h"

#ifdef ZOYI_HAS_BLUETOOTH

#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QTimer>

#if defined(ZOYI_HAS_WINRT_BLE)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <utility>

// Named namespace (external linkage) is mandatory for COM ABI structs:
// inside an anonymous namespace, GCC -O2 sees zero subclasses in this TU and
// devirtualizes pure-virtual COM calls into __cxa_pure_virtual / null calls.
namespace winrt_abi {

using HString = void *;

struct EventToken {
    int64_t value = 0;
};

struct IInspectableAbi : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG *iidCount, GUID **iids) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HString *className) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(int32_t *trustLevel) = 0;
};

struct IClosableAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};

struct IBufferAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_Capacity(uint32_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Length(uint32_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_Length(uint32_t value) = 0;
};

struct IBufferFactoryAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE Create(uint32_t capacity, IBufferAbi **value) = 0;
};

struct IBufferByteAccessAbi : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Buffer(uint8_t **value) = 0;
};

template <typename T>
struct IVectorReadAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE GetAt(uint32_t index, T *item) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(uint32_t *size) = 0;
};

template <typename T>
struct IAsyncOperationAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(void *handler) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(void **handler) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(T *results) = 0;
};

struct IBluetoothLEAdvertisementAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_Flags(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_Flags(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_LocalName(HString *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_LocalName(HString) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ServiceUuids(IVectorReadAbi<GUID> **value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ManufacturerData(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_DataSections(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetManufacturerDataByCompanyId(uint16_t, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSectionsByType(uint8_t, void **) = 0;
};

struct IBluetoothLEAdvertisementReceivedEventArgsAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_RawSignalStrengthInDBm(int16_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_BluetoothAddress(uint64_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AdvertisementType(int32_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Timestamp(int64_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Advertisement(IBluetoothLEAdvertisementAbi **value) = 0;
};

struct IBluetoothLEAdvertisementWatcherAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_MinSamplingInterval(int64_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxSamplingInterval(int64_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MinOutOfRangeTimeout(int64_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxOutOfRangeTimeout(int64_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ScanningMode(int32_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ScanningMode(int32_t value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SignalStrengthFilter(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_SignalStrengthFilter(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AdvertisementFilter(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_AdvertisementFilter(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Start() = 0;
    virtual HRESULT STDMETHODCALLTYPE Stop() = 0;
    virtual HRESULT STDMETHODCALLTYPE add_Received(void *handler, EventToken *token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_Received(EventToken token) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_Stopped(void *handler, EventToken *token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_Stopped(EventToken token) = 0;
};

struct IBluetoothLEDeviceAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceId(HString *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Name(HString *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_GattServices(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ConnectionStatus(int32_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_BluetoothAddress(uint64_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattService(GUID, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_NameChanged(void *, EventToken *) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_NameChanged(EventToken) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_GattServicesChanged(void *, EventToken *) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_GattServicesChanged(EventToken) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_ConnectionStatusChanged(void *handler, EventToken *token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_ConnectionStatusChanged(EventToken token) = 0;
};

struct IBluetoothLEDeviceStaticsAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE FromIdAsync(HString, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE FromBluetoothAddressAsync(uint64_t address, IAsyncOperationAbi<IBluetoothLEDeviceAbi *> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceSelector(HString *) = 0;
};

struct IGattDeviceServicesResultAbi;

struct IBluetoothLEDevice2Abi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceInformation(IInspectableAbi **value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Appearance(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_BluetoothAddressType(int32_t *) = 0;
};

struct IDeviceInformation2Abi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_Kind(int32_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Pairing(IInspectableAbi **value) = 0;
};

struct IDevicePairingResultAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ProtectionLevelUsed(int32_t *) = 0;
};

struct IDeviceInformationPairingAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_IsPaired(bool *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_CanPair(bool *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE PairAsync(IAsyncOperationAbi<IDevicePairingResultAbi *> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE PairWithProtectionLevelAsync(int32_t level, IAsyncOperationAbi<IDevicePairingResultAbi *> **op) = 0;
};

struct IBluetoothLEDevice3Abi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceAccessInformation(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE RequestAccessAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesWithCacheModeAsync(int32_t, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesForUuidAsync(GUID uuid, IAsyncOperationAbi<IGattDeviceServicesResultAbi *> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGattServicesForUuidWithCacheModeAsync(GUID uuid, int32_t cacheMode, IAsyncOperationAbi<IGattDeviceServicesResultAbi *> **op) = 0;
};

struct IGattDeviceServicesResultAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ProtocolError(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Services(IVectorReadAbi<IInspectableAbi *> **value) = 0;
};

struct IGattSessionAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceId(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_CanMaintainConnection(bool *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_MaintainConnection(bool) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaintainConnection(bool *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_MaxPduSize(uint16_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SessionStatus(int32_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_MaxPduSizeChanged(void *, EventToken *) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_MaxPduSizeChanged(EventToken) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_SessionStatusChanged(void *, EventToken *) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_SessionStatusChanged(EventToken) = 0;
};

struct IGattCharacteristicsResultAbi;

struct IGattDeviceService3Abi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_DeviceAccessInformation(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Session(IGattSessionAbi **value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SharingMode(int32_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE RequestAccessAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE OpenAsync(int32_t, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsWithCacheModeAsync(int32_t, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsForUuidAsync(GUID uuid, IAsyncOperationAbi<IGattCharacteristicsResultAbi *> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCharacteristicsForUuidWithCacheModeAsync(GUID uuid, int32_t cacheMode, IAsyncOperationAbi<IGattCharacteristicsResultAbi *> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetIncludedServicesAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetIncludedServicesWithCacheModeAsync(int32_t, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetIncludedServicesForUuidAsync(GUID, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetIncludedServicesForUuidWithCacheModeAsync(GUID, int32_t, void **) = 0;
};

struct IGattCharacteristicsResultAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_Status(int32_t *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ProtocolError(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Characteristics(IVectorReadAbi<IInspectableAbi *> **value) = 0;
};

struct IGattValueChangedEventArgsAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE get_CharacteristicValue(IBufferAbi **value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Timestamp(int64_t *) = 0;
};

struct IGattCharacteristicAbi : IInspectableAbi {
    virtual HRESULT STDMETHODCALLTYPE GetDescriptors(GUID, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_CharacteristicProperties(uint32_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ProtectionLevel(int32_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_ProtectionLevel(int32_t) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_UserDescription(HString *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Uuid(GUID *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AttributeHandle(uint16_t *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_PresentationFormats(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReadValueAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReadValueWithCacheModeAsync(int32_t, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE WriteValueAsync(IBufferAbi *value, IAsyncOperationAbi<int32_t> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE WriteValueWithOptionAsync(IBufferAbi *value, int32_t writeOption, IAsyncOperationAbi<int32_t> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReadClientCharacteristicConfigurationDescriptorAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE WriteClientCharacteristicConfigurationDescriptorAsync(int32_t cccdValue, IAsyncOperationAbi<int32_t> **op) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_ValueChanged(void *handler, EventToken *token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_ValueChanged(EventToken token) = 0;
};

} // namespace winrt_abi

namespace {

using namespace winrt_abi;

constexpr int kBleDefaultChunk = 20;
constexpr int kBleMaxChunk = 244;

// Official Windows 10/11 SDK IIDs.
constexpr GUID kIidIAgileObject = {0x94EA2B94, 0xE9CC, 0x49E0, {0xC0, 0xFF, 0xEE, 0x64, 0xCA, 0x8F, 0x5B, 0x90}};
constexpr GUID kIidIClosable = {0x30D5A829, 0x7FA4, 0x4026, {0x83, 0xBB, 0xD7, 0x5B, 0xAE, 0x4E, 0xA9, 0x9E}};
constexpr GUID kIidIBufferByteAccess = {0x905A0FEF, 0xBC53, 0x11DF, {0x8C, 0x49, 0x00, 0x1E, 0x4F, 0xC6, 0x86, 0xDA}};
constexpr GUID kIidIBufferFactory = {0x71AF914D, 0xC10F, 0x484B, {0xBC, 0x50, 0x14, 0xBC, 0x62, 0x3B, 0x3A, 0x27}};
constexpr GUID kIidIAdvWatcher = {0xA6AC336F, 0xF3D3, 0x4297, {0x8D, 0x6C, 0xC8, 0x1E, 0xA6, 0x62, 0x3F, 0x40}};
constexpr GUID kIidIBleDeviceStatics = {0xC8CF1A19, 0xF0B6, 0x4BF0, {0x86, 0x89, 0x41, 0x30, 0x3D, 0xE2, 0xD9, 0xF4}};
constexpr GUID kIidIBleDevice2 = {0x26F062B3, 0x7AEE, 0x4D31, {0xBA, 0xBA, 0xB1, 0xB9, 0x77, 0x5F, 0x59, 0x16}};
constexpr GUID kIidIBleDevice3 = {0xAEE9E493, 0x44AC, 0x40DC, {0xAF, 0x33, 0xB2, 0xC1, 0x3C, 0x01, 0xCA, 0x46}};
constexpr GUID kIidIDevInfo2 = {0xF156A638, 0x7997, 0x48D9, {0xA1, 0x0C, 0x26, 0x9D, 0x46, 0x53, 0x3F, 0x48}};
constexpr GUID kIidIDevPairing = {0x2C4769F5, 0xF684, 0x40D5, {0x84, 0x69, 0xE8, 0xDB, 0xAA, 0xB7, 0x04, 0x85}};
constexpr GUID kIidIGattService3 = {0xB293A950, 0x0C53, 0x437C, {0xA9, 0xB3, 0x5C, 0x32, 0x10, 0xC6, 0xE5, 0x69}};
constexpr GUID kIidIGattCharacteristic = {0x59CB50C1, 0x5934, 0x4F68, {0xA1, 0x98, 0xEB, 0x86, 0x4F, 0xA4, 0x4E, 0x6B}};

// Parameterized delegate IIDs from Windows 10 SDK.
constexpr GUID kIidHandlerAdvReceived = {0x90EB4ECA, 0xD465, 0x5EA0, {0xA6, 0x1C, 0x03, 0x3C, 0x8C, 0x5E, 0xCE, 0xF2}};
constexpr GUID kIidHandlerConnChanged = {0xA90661E2, 0x372E, 0x5D1E, {0xBB, 0xBB, 0xB8, 0xA2, 0xCE, 0x0E, 0x7C, 0x4D}};
constexpr GUID kIidHandlerValChanged = {0xC1F420F6, 0x6292, 0x5760, {0xA2, 0xC9, 0x9D, 0xDF, 0x98, 0x68, 0x3C, 0xFC}};
constexpr GUID kIidOpDoneBleDevice = {0x9156B79F, 0xC54A, 0x5277, {0x8F, 0x8B, 0xD2, 0xCC, 0x43, 0xC7, 0xE0, 0x04}};
constexpr GUID kIidOpDoneServices = {0x74AB0892, 0xA631, 0x5D6C, {0xB1, 0xB4, 0xBD, 0x2E, 0x1A, 0x74, 0x1A, 0x9B}};
constexpr GUID kIidOpDoneChars = {0xD6A15475, 0x1E72, 0x5C56, {0x98, 0xE8, 0x88, 0xF4, 0xBC, 0x3E, 0x03, 0x13}};
constexpr GUID kIidOpDoneGattStatus = {0x2154117A, 0x978D, 0x59DB, {0x99, 0xCF, 0x6B, 0x69, 0x0C, 0xB3, 0x38, 0x9B}};

// Nordic UART Service UUIDs.
constexpr GUID kNusServiceGuid = {0x6E400001, 0xB5A3, 0xF393, {0xE0, 0xA9, 0xE5, 0x0E, 0x24, 0xDC, 0xCA, 0x9E}};
constexpr GUID kNusRxCharGuid  = {0x6E400002, 0xB5A3, 0xF393, {0xE0, 0xA9, 0xE5, 0x0E, 0x24, 0xDC, 0xCA, 0x9E}};
constexpr GUID kNusTxCharGuid  = {0x6E400003, 0xB5A3, 0xF393, {0xE0, 0xA9, 0xE5, 0x0E, 0x24, 0xDC, 0xCA, 0x9E}};

struct WinRtApi {
    using FnRoInit = HRESULT(WINAPI *)(int);
    using FnRoActivate = HRESULT(WINAPI *)(HString, IInspectableAbi **);
    using FnRoGetFactory = HRESULT(WINAPI *)(HString, REFIID, void **);
    using FnCreateStr = HRESULT(WINAPI *)(LPCWSTR, UINT32, HString *);
    using FnDeleteStr = HRESULT(WINAPI *)(HString);
    using FnGetRawBuf = PCWSTR(WINAPI *)(HString, UINT32 *);

    FnRoInit roInitialize = nullptr;
    FnRoActivate roActivateInstance = nullptr;
    FnRoGetFactory roGetActivationFactory = nullptr;
    FnCreateStr createString = nullptr;
    FnDeleteStr deleteString = nullptr;
    FnGetRawBuf getStringRawBuffer = nullptr;
    bool ok = false;

    // GetProcAddress returns one function type for every export.
    template <typename Fn> static Fn proc(HMODULE mod, const char *name)
    {
        return reinterpret_cast<Fn>(reinterpret_cast<void (*)()>(GetProcAddress(mod, name)));
    }

    static const WinRtApi &get()
    {
        static WinRtApi api = [] {
            WinRtApi a;
            HMODULE mod = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!mod)
                return a;
            a.roInitialize = proc<FnRoInit>(mod, "RoInitialize");
            a.roActivateInstance = proc<FnRoActivate>(mod, "RoActivateInstance");
            a.roGetActivationFactory = proc<FnRoGetFactory>(mod, "RoGetActivationFactory");
            a.createString = proc<FnCreateStr>(mod, "WindowsCreateString");
            a.deleteString = proc<FnDeleteStr>(mod, "WindowsDeleteString");
            a.getStringRawBuffer = proc<FnGetRawBuf>(mod, "WindowsGetStringRawBuffer");
            a.ok = a.roInitialize && a.roActivateInstance && a.roGetActivationFactory
                   && a.createString && a.deleteString && a.getStringRawBuffer;
            return a;
        }();
        return api;
    }
};

bool ensureWinRtThread()
{
    const auto &api = WinRtApi::get();
    if (!api.ok)
        return false;
    const HRESULT hr = api.roInitialize(1); // RO_INIT_MULTITHREADED
    return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
}

class HStr {
public:
    explicit HStr(const wchar_t *s)
    {
        if (s && WinRtApi::get().ok)
            WinRtApi::get().createString(s, UINT32(wcslen(s)), &m_h);
    }
    ~HStr()
    {
        if (m_h && WinRtApi::get().ok)
            WinRtApi::get().deleteString(m_h);
    }
    HString get() const { return m_h; }
private:
    HString m_h = nullptr;
};

QString hstringToQString(HString hs)
{
    if (!hs || !WinRtApi::get().ok)
        return QString();
    UINT32 len = 0;
    PCWSTR raw = WinRtApi::get().getStringRawBuffer(hs, &len);
    return raw ? QString::fromWCharArray(raw, int(len)) : QString();
}

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    explicit ComPtr(T *p) : m_p(p) {}
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr &o) : m_p(o.m_p) { if (m_p) m_p->AddRef(); }
    ComPtr(ComPtr &&o) noexcept : m_p(o.m_p) { o.m_p = nullptr; }
    ComPtr &operator=(const ComPtr &o)
    {
        if (this != &o) {
            reset();
            m_p = o.m_p;
            if (m_p)
                m_p->AddRef();
        }
        return *this;
    }
    ComPtr &operator=(ComPtr &&o) noexcept
    {
        if (this != &o) {
            reset();
            m_p = o.m_p;
            o.m_p = nullptr;
        }
        return *this;
    }
    void reset()
    {
        if (m_p) {
            m_p->Release();
            m_p = nullptr;
        }
    }
    T *get() const { return m_p; }
    T **put() { reset(); return &m_p; }
    T *operator->() const { return m_p; }
    explicit operator bool() const { return m_p != nullptr; }
private:
    T *m_p = nullptr;
};

void closeIfClosable(IUnknown *unk)
{
    if (!unk)
        return;
    ComPtr<IClosableAbi> c;
    if (SUCCEEDED(unk->QueryInterface(kIidIClosable, reinterpret_cast<void **>(c.put()))) && c)
        c->Close();
}

// Generic agile COM delegate for both TypedEventHandler<A, B> and AsyncOperationCompletedHandler<T>.
template <typename Arg1, typename Arg2>
class WinRtDelegate final : public IUnknown {
public:
    using Fn = std::function<void(Arg1, Arg2)>;

    WinRtDelegate(const GUID &iid, Fn fn)
        : m_iid(iid), m_fn(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == kIidIAgileObject || riid == m_iid) {
            *ppv = static_cast<IUnknown *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG n = --m_ref;
        if (n == 0)
            delete this;
        return n;
    }
    virtual HRESULT STDMETHODCALLTYPE Invoke(Arg1 a, Arg2 b)
    {
        if (m_fn)
            m_fn(a, b);
        return S_OK;
    }

private:
    std::atomic<ULONG> m_ref{1};
    GUID m_iid;
    Fn m_fn;
};

// WinRT raises its callbacks on thread-pool threads, where the QObject may already be going away.
// They post through this relay, which the object closes first thing in its destructor.
class UiRelay {
public:
    explicit UiRelay(QObject *target) : m_target(target) {}
    void close()
    {
        const QMutexLocker lock(&m_mutex);
        m_target = nullptr;
    }
    bool alive() const
    {
        const QMutexLocker lock(&m_mutex);
        return m_target != nullptr;
    }
    template <typename Fn> void run(Fn &&fn)
    {
        const QMutexLocker lock(&m_mutex);
        if (m_target)
            QMetaObject::invokeMethod(m_target, std::forward<Fn>(fn), Qt::QueuedConnection);
    }

private:
    mutable QMutex m_mutex;
    QObject *m_target;
};

QString formatBtAddr(uint64_t addr)
{
    return QStringLiteral("%1:%2:%3:%4:%5:%6")
        .arg((addr >> 40) & 0xFF, 2, 16, QLatin1Char('0'))
        .arg((addr >> 32) & 0xFF, 2, 16, QLatin1Char('0'))
        .arg((addr >> 24) & 0xFF, 2, 16, QLatin1Char('0'))
        .arg((addr >> 16) & 0xFF, 2, 16, QLatin1Char('0'))
        .arg((addr >> 8) & 0xFF, 2, 16, QLatin1Char('0'))
        .arg(addr & 0xFF, 2, 16, QLatin1Char('0'))
        .toUpper();
}

bool parseBtAddr(const QString &s, uint64_t &out)
{
    QString hex = s.trimmed();
    hex.remove(QLatin1Char(':'));
    hex.remove(QLatin1Char('-'));
    if (hex.size() != 12)
        return false;
    bool ok = false;
    const qulonglong v = hex.toULongLong(&ok, 16);
    if (!ok)
        return false;
    out = uint64_t(v);
    return true;
}

QByteArray bufferToBytes(IBufferAbi *buf)
{
    if (!buf)
        return QByteArray();
    uint32_t len = 0;
    if (FAILED(buf->get_Length(&len)) || len == 0)
        return QByteArray();
    ComPtr<IBufferByteAccessAbi> access;
    if (FAILED(buf->QueryInterface(kIidIBufferByteAccess, reinterpret_cast<void **>(access.put()))) || !access)
        return QByteArray();
    uint8_t *raw = nullptr;
    if (FAILED(access->Buffer(&raw)) || !raw)
        return QByteArray();
    return QByteArray(reinterpret_cast<const char *>(raw), int(len));
}

ComPtr<IBufferAbi> bytesToBuffer(const QByteArray &data)
{
    const auto &api = WinRtApi::get();
    if (!api.ok)
        return {};
    HStr cls(L"Windows.Storage.Streams.Buffer");
    ComPtr<IBufferFactoryAbi> fac;
    if (FAILED(api.roGetActivationFactory(cls.get(), kIidIBufferFactory, reinterpret_cast<void **>(fac.put()))) || !fac)
        return {};
    ComPtr<IBufferAbi> buf;
    if (FAILED(fac->Create(uint32_t(data.size()), buf.put())) || !buf)
        return {};
    if (FAILED(buf->put_Length(uint32_t(data.size()))))
        return {};
    if (!data.isEmpty()) {
        ComPtr<IBufferByteAccessAbi> access;
        if (FAILED(buf->QueryInterface(kIidIBufferByteAccess, reinterpret_cast<void **>(access.put()))) || !access)
            return {};
        uint8_t *raw = nullptr;
        if (FAILED(access->Buffer(&raw)) || !raw)
            return {};
        std::memcpy(raw, data.constData(), size_t(data.size()));
    }
    return buf;
}

QString gattStatusText(int32_t st)
{
    switch (st) {
    case 1: return QStringLiteral("BLE device unreachable");
    case 2: return QStringLiteral("BLE protocol error (check pairing/PIN in Windows Bluetooth settings)");
    case 3: return QStringLiteral("BLE access denied (pair the meter in Windows Bluetooth settings using the 6-digit BLE PIN)");
    default: return QStringLiteral("BLE GATT error (%1)").arg(st);
    }
}

} // namespace

// ---------- BleScanner (WinRT) ----------

struct BleScanner::Impl {
    ComPtr<IBluetoothLEAdvertisementWatcherAbi> watcher;
    EventToken rxToken{};
    QTimer timer;
    bool active = false;
    std::shared_ptr<UiRelay> relay;
};

BleScanner::BleScanner(QObject *parent)
    : QObject(parent)
    , d(new Impl)
{
    d->relay = std::make_shared<UiRelay>(this);
    d->timer.setSingleShot(true);
    connect(&d->timer, &QTimer::timeout, this, [this] {
        stop();
        emit finished();
    });
}

BleScanner::~BleScanner()
{
    d->relay->close();
    stop();
    delete d;
}

bool BleScanner::isActive() const
{
    return d->active;
}

void BleScanner::start(int timeoutMs)
{
    stop();
    if (!ensureWinRtThread()) {
        emit errorOccurred(tr("Windows Bluetooth LE runtime is unavailable"));
        return;
    }
    const auto &api = WinRtApi::get();
    HStr cls(L"Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementWatcher");
    ComPtr<IInspectableAbi> inst;
    HRESULT hr = api.roActivateInstance(cls.get(), inst.put());
    if (FAILED(hr) || !inst) {
        emit errorOccurred(tr("Cannot create BLE advertisement watcher (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
        return;
    }
    hr = inst->QueryInterface(kIidIAdvWatcher, reinterpret_cast<void **>(d->watcher.put()));
    if (FAILED(hr) || !d->watcher) {
        emit errorOccurred(tr("BLE advertisement watcher interface unavailable"));
        return;
    }
    // Active scanning requests scan responses so OpenOSC-xxxxxx local names are received.
    d->watcher->put_ScanningMode(1);

    BleScanner *self = this;
    const auto post = d->relay;
    auto *handler = new WinRtDelegate<IBluetoothLEAdvertisementWatcherAbi *, IBluetoothLEAdvertisementReceivedEventArgsAbi *>(
        kIidHandlerAdvReceived,
        [post, self](IBluetoothLEAdvertisementWatcherAbi *, IBluetoothLEAdvertisementReceivedEventArgsAbi *args) {
            if (!args || !post->alive())
                return;
            uint64_t addr = 0;
            int16_t rssi = 0;
            args->get_BluetoothAddress(&addr);
            args->get_RawSignalStrengthInDBm(&rssi);
            BleDevice dev;
            dev.id = formatBtAddr(addr);
            dev.rssi = int(rssi);
            ComPtr<IBluetoothLEAdvertisementAbi> adv;
            if (SUCCEEDED(args->get_Advertisement(adv.put())) && adv) {
                HString nameH = nullptr;
                if (SUCCEEDED(adv->get_LocalName(&nameH)) && nameH) {
                    dev.name = hstringToQString(nameH).trimmed();
                    WinRtApi::get().deleteString(nameH);
                }
                ComPtr<IVectorReadAbi<GUID>> uuids;
                if (SUCCEEDED(adv->get_ServiceUuids(uuids.put())) && uuids) {
                    uint32_t n = 0;
                    if (SUCCEEDED(uuids->get_Size(&n))) {
                        for (uint32_t i = 0; i < n; ++i) {
                            GUID g{};
                            if (SUCCEEDED(uuids->GetAt(i, &g)) && g == kNusServiceGuid) {
                                dev.hasNus = true;
                                break;
                            }
                        }
                    }
                }
            }
            post->run([self, dev] {
                if (self && self->d->active)
                    emit self->deviceFound(dev);
            });
        });
    hr = d->watcher->add_Received(handler, &d->rxToken);
    handler->Release();
    if (FAILED(hr)) {
        d->watcher.reset();
        emit errorOccurred(tr("Cannot subscribe to BLE advertisements (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
        return;
    }
    hr = d->watcher->Start();
    if (FAILED(hr)) {
        d->watcher->remove_Received(d->rxToken);
        d->rxToken = {};
        d->watcher.reset();
        emit errorOccurred(tr("BLE scan failed to start — is Bluetooth turned on? (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
        return;
    }
    d->active = true;
    if (timeoutMs > 0)
        d->timer.start(timeoutMs);
}

void BleScanner::stop()
{
    d->timer.stop();
    d->active = false;
    if (d->watcher) {
        if (d->rxToken.value != 0) {
            d->watcher->remove_Received(d->rxToken);
            d->rxToken = {};
        }
        d->watcher->Stop();
        d->watcher.reset();
    }
}

// ---------- BleUartLink (WinRT) ----------

struct BleUartLink::Impl {
    BleScanner *scanner = nullptr;
    ComPtr<IBluetoothLEDeviceAbi> dev;
    ComPtr<IGattDeviceService3Abi> svc;
    ComPtr<IGattSessionAbi> session;
    ComPtr<IGattCharacteristicAbi> rxChar;
    ComPtr<IGattCharacteristicAbi> txChar;
    EventToken connToken{};
    EventToken notifyToken{};
    QString displayName;
    QString resolvedId;
    QString resolvedName;
    unsigned gen = 0;
    int chunkSize = kBleDefaultChunk;
    bool open = false;
    std::shared_ptr<UiRelay> relay;

    void startFromAddress(BleUartLink *q, uint64_t addr, unsigned myGen);
    void checkPairingOrDiscover(BleUartLink *q, unsigned myGen);
    void queryNusService(BleUartLink *q, unsigned myGen);
    void queryCharacteristics(BleUartLink *q, unsigned myGen);
    void enableNotifications(BleUartLink *q, unsigned myGen);
};

BleUartLink::BleUartLink(QObject *parent)
    : QObject(parent)
    , d(new Impl)
{
    d->relay = std::make_shared<UiRelay>(this);
}

BleUartLink::~BleUartLink()
{
    d->relay->close();
    disconnectLink();
    delete d;
}

bool BleUartLink::isOpen() const
{
    return d->open;
}

int BleUartLink::chunkSize() const
{
    return d->chunkSize;
}

QString BleUartLink::resolvedId() const
{
    return d->resolvedId;
}

QString BleUartLink::resolvedName() const
{
    return d->resolvedName;
}

void BleUartLink::disconnectLink()
{
    ++d->gen;
    d->open = false;
    d->chunkSize = kBleDefaultChunk;
    if (d->scanner) {
        d->scanner->disconnect(this);
        d->scanner->stop();
        d->scanner->deleteLater();
        d->scanner = nullptr;
    }
    if (d->txChar && d->notifyToken.value != 0) {
        d->txChar->remove_ValueChanged(d->notifyToken);
        d->notifyToken = {};
    }
    d->rxChar.reset();
    d->txChar.reset();
    if (d->session) {
        closeIfClosable(d->session.get());
        d->session.reset();
    }
    if (d->svc) {
        closeIfClosable(d->svc.get());
        d->svc.reset();
    }
    if (d->dev) {
        if (d->connToken.value != 0) {
            d->dev->remove_ConnectionStatusChanged(d->connToken);
            d->connToken = {};
        }
        closeIfClosable(d->dev.get());
        d->dev.reset();
    }
}

void BleUartLink::connectTo(const QString &targetId, const QString &targetName)
{
    disconnectLink();
    if (!ensureWinRtThread()) {
        emit errorOccurred(tr("Windows Bluetooth LE runtime is unavailable"));
        return;
    }
    const unsigned myGen = d->gen;
    d->displayName = targetName.isEmpty() ? targetId : targetName;
    d->resolvedId.clear();
    d->resolvedName = targetName;
    uint64_t addr = 0;
    if (parseBtAddr(targetId, addr)) {
        d->resolvedId = formatBtAddr(addr);
        emit status(QStringLiteral("connecting BLE %1").arg(targetName.isEmpty() ? targetId : targetName));
        d->startFromAddress(this, addr, myGen);
        return;
    }
    // Target is a device name (e.g. OpenOSC-1A2B3C): scan briefly to resolve its Bluetooth address.
    emit status(QStringLiteral("scanning BLE for %1").arg(targetName.isEmpty() ? targetId : targetName));
    d->scanner = new BleScanner(this);
    connect(d->scanner, &BleScanner::deviceFound, this, [this, targetId, myGen](const BleDevice &dev) {
        if (myGen != d->gen)
            return;
        if (!dev.name.isEmpty() && dev.name.compare(targetId, Qt::CaseInsensitive) == 0) {
            uint64_t foundAddr = 0;
            if (parseBtAddr(dev.id, foundAddr)) {
                d->resolvedId = formatBtAddr(foundAddr);
                d->resolvedName = dev.name;
                d->scanner->stop();
                emit status(QStringLiteral("connecting BLE %1 (%2)").arg(dev.name, dev.id));
                d->startFromAddress(this, foundAddr, myGen);
            }
        }
    });
    connect(d->scanner, &BleScanner::finished, this, [this, targetId, targetName, myGen] {
        if (myGen != d->gen || d->dev)
            return;
        const QString label = targetName.isEmpty() ? targetId : targetName;
        emit errorOccurred(tr("BLE device %1 not found (is Bluetooth LE enabled on the meter?)").arg(label));
    });
    connect(d->scanner, &BleScanner::errorOccurred, this, [this, myGen](const QString &err) {
        if (myGen != d->gen)
            return;
        emit errorOccurred(err);
    });
    d->scanner->start(10000);
}

void BleUartLink::Impl::startFromAddress(BleUartLink *q, uint64_t addr, unsigned myGen)
{
    const auto &api = WinRtApi::get();
    HStr cls(L"Windows.Devices.Bluetooth.BluetoothLEDevice");
    ComPtr<IBluetoothLEDeviceStaticsAbi> statics;
    HRESULT hr = api.roGetActivationFactory(cls.get(), kIidIBleDeviceStatics, reinterpret_cast<void **>(statics.put()));
    if (FAILED(hr) || !statics) {
        emit q->errorOccurred(QObject::tr("Cannot access BluetoothLEDevice factory (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
        return;
    }
    ComPtr<IAsyncOperationAbi<IBluetoothLEDeviceAbi *>> op;
    hr = statics->FromBluetoothAddressAsync(addr, op.put());
    if (FAILED(hr) || !op) {
        emit q->errorOccurred(QObject::tr("BLE connect request failed (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
        return;
    }
    BleUartLink *self = q;
    const auto post = q->d->relay;
    auto *done = new WinRtDelegate<IAsyncOperationAbi<IBluetoothLEDeviceAbi *> *, int32_t>(
        kIidOpDoneBleDevice,
        [post, self, myGen](IAsyncOperationAbi<IBluetoothLEDeviceAbi *> *asyncOp, int32_t asyncStatus) {
            IBluetoothLEDeviceAbi *rawDev = nullptr;
            HRESULT r = (asyncStatus == 1 && asyncOp) ? asyncOp->GetResults(&rawDev) : E_FAIL;
            ComPtr<IBluetoothLEDeviceAbi> devPtr(rawDev);
            post->run([post, self, myGen, r, devPtr]() mutable {
                if (myGen != self->d->gen)
                    return;
                if (FAILED(r) || !devPtr) {
                    emit self->errorOccurred(QObject::tr("BLE device could not be opened (is Bluetooth LE enabled on the meter?)"));
                    return;
                }
                self->d->dev = std::move(devPtr);
                auto *connHandler = new WinRtDelegate<IBluetoothLEDeviceAbi *, IInspectableAbi *>(
                    kIidHandlerConnChanged,
                    [post, self, myGen](IBluetoothLEDeviceAbi *sender, IInspectableAbi *) {
                        if (!sender || !post->alive())
                            return;
                        int32_t st = 0;
                        if (SUCCEEDED(sender->get_ConnectionStatus(&st)) && st == 0) {
                            post->run([self, myGen] {
                                if (myGen == self->d->gen && self->d->open) {
                                    self->d->open = false;
                                    emit self->disconnected();
                                }
                            });
                        }
                    });
                self->d->dev->add_ConnectionStatusChanged(connHandler, &self->d->connToken);
                connHandler->Release();
                self->d->checkPairingOrDiscover(self, myGen);
            });
        });
    hr = op->put_Completed(done);
    done->Release();
    if (FAILED(hr))
        emit q->errorOccurred(QObject::tr("BLE connect async failed (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
}

void BleUartLink::Impl::checkPairingOrDiscover(BleUartLink *q, unsigned myGen)
{
    ComPtr<IBluetoothLEDevice2Abi> dev2;
    ComPtr<IInspectableAbi> devInfoUnk;
    ComPtr<IDeviceInformation2Abi> devInfo2;
    ComPtr<IInspectableAbi> pairingUnk;
    ComPtr<IDeviceInformationPairingAbi> pairing;
    if (dev
        && SUCCEEDED(dev->QueryInterface(kIidIBleDevice2, reinterpret_cast<void **>(dev2.put()))) && dev2
        && SUCCEEDED(dev2->get_DeviceInformation(devInfoUnk.put())) && devInfoUnk
        && SUCCEEDED(devInfoUnk->QueryInterface(kIidIDevInfo2, reinterpret_cast<void **>(devInfo2.put()))) && devInfo2
        && SUCCEEDED(devInfo2->get_Pairing(pairingUnk.put())) && pairingUnk
        && SUCCEEDED(pairingUnk->QueryInterface(kIidIDevPairing, reinterpret_cast<void **>(pairing.put()))) && pairing) {
        bool isPaired = false;
        pairing->get_IsPaired(&isPaired);
        if (!isPaired) {
            emit q->errorOccurred(
                QObject::tr("%1 is not paired with Windows. Pair it once in Windows Settings -> "
                            "Bluetooth & devices using the 6-digit BLE PIN shown on the meter, then reconnect.")
                    .arg(displayName));
            return;
        }
    }
    emit q->status(QStringLiteral("BLE device paired, discovering Nordic UART service"));
    queryNusService(q, myGen);
}

void BleUartLink::Impl::queryNusService(BleUartLink *q, unsigned myGen)
{
    ComPtr<IBluetoothLEDevice3Abi> dev3;
    if (!dev || FAILED(dev->QueryInterface(kIidIBleDevice3, reinterpret_cast<void **>(dev3.put()))) || !dev3) {
        emit q->errorOccurred(QObject::tr("IBluetoothLEDevice3 unavailable (requires Windows 10 1703+)"));
        return;
    }
    ComPtr<IAsyncOperationAbi<IGattDeviceServicesResultAbi *>> op;
    HRESULT hr = dev3->GetGattServicesForUuidAsync(kNusServiceGuid, op.put());
    if (FAILED(hr) || !op) {
        emit q->errorOccurred(QObject::tr("GATT service discovery failed (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
        return;
    }
    BleUartLink *self = q;
    const auto post = q->d->relay;
    auto *done = new WinRtDelegate<IAsyncOperationAbi<IGattDeviceServicesResultAbi *> *, int32_t>(
        kIidOpDoneServices,
        [post, self, myGen](IAsyncOperationAbi<IGattDeviceServicesResultAbi *> *asyncOp, int32_t asyncStatus) {
            IGattDeviceServicesResultAbi *rawRes = nullptr;
            HRESULT r = (asyncStatus == 1 && asyncOp) ? asyncOp->GetResults(&rawRes) : E_FAIL;
            ComPtr<IGattDeviceServicesResultAbi> res(rawRes);
            int32_t gattSt = -1;
            ComPtr<IGattDeviceService3Abi> svc3;
            if (SUCCEEDED(r) && res) {
                res->get_Status(&gattSt);
                if (gattSt == 0) {
                    ComPtr<IVectorReadAbi<IInspectableAbi *>> list;
                    uint32_t n = 0;
                    if (SUCCEEDED(res->get_Services(list.put())) && list && SUCCEEDED(list->get_Size(&n)) && n > 0) {
                        ComPtr<IInspectableAbi> item;
                        if (SUCCEEDED(list->GetAt(0, item.put())) && item)
                            item->QueryInterface(kIidIGattService3, reinterpret_cast<void **>(svc3.put()));
                    }
                }
            }
            post->run([self, myGen, gattSt, svc3]() mutable {
                if (!self || myGen != self->d->gen)
                    return;
                if (gattSt != 0) {
                    emit self->errorOccurred(gattStatusText(gattSt));
                    return;
                }
                if (!svc3) {
                    emit self->errorOccurred(QObject::tr("Nordic UART Service not found on BLE device"));
                    return;
                }
                self->d->svc = std::move(svc3);
                if (SUCCEEDED(self->d->svc->get_Session(self->d->session.put())) && self->d->session) {
                    uint16_t pdu = 23;
                    if (SUCCEEDED(self->d->session->get_MaxPduSize(&pdu)) && pdu > 23)
                        self->d->chunkSize = qBound(kBleDefaultChunk, int(pdu) - 3, kBleMaxChunk);
                }
                self->d->queryCharacteristics(self, myGen);
            });
        });
    hr = op->put_Completed(done);
    done->Release();
    if (FAILED(hr))
        emit q->errorOccurred(QObject::tr("GATT service discovery async failed"));
}

void BleUartLink::Impl::queryCharacteristics(BleUartLink *q, unsigned myGen)
{
    ComPtr<IAsyncOperationAbi<IGattCharacteristicsResultAbi *>> op;
    HRESULT hr = svc->GetCharacteristicsForUuidAsync(kNusRxCharGuid, op.put());
    if (FAILED(hr) || !op) {
        emit q->errorOccurred(QObject::tr("GATT RX characteristic query failed"));
        return;
    }
    BleUartLink *self = q;
    const auto post = q->d->relay;
    auto *doneRx = new WinRtDelegate<IAsyncOperationAbi<IGattCharacteristicsResultAbi *> *, int32_t>(
        kIidOpDoneChars,
        [post, self, myGen](IAsyncOperationAbi<IGattCharacteristicsResultAbi *> *asyncOp, int32_t asyncStatus) {
            IGattCharacteristicsResultAbi *rawRes = nullptr;
            HRESULT r = (asyncStatus == 1 && asyncOp) ? asyncOp->GetResults(&rawRes) : E_FAIL;
            ComPtr<IGattCharacteristicsResultAbi> res(rawRes);
            int32_t gattSt = -1;
            ComPtr<IGattCharacteristicAbi> ch;
            if (SUCCEEDED(r) && res) {
                res->get_Status(&gattSt);
                if (gattSt == 0) {
                    ComPtr<IVectorReadAbi<IInspectableAbi *>> list;
                    uint32_t n = 0;
                    if (SUCCEEDED(res->get_Characteristics(list.put())) && list && SUCCEEDED(list->get_Size(&n)) && n > 0) {
                        ComPtr<IInspectableAbi> item;
                        if (SUCCEEDED(list->GetAt(0, item.put())) && item)
                            item->QueryInterface(kIidIGattCharacteristic, reinterpret_cast<void **>(ch.put()));
                    }
                }
            }
            post->run([post, self, myGen, gattSt, ch]() mutable {
                if (!self || myGen != self->d->gen)
                    return;
                if (gattSt != 0 || !ch) {
                    emit self->errorOccurred(gattSt != 0 ? gattStatusText(gattSt)
                                                         : QObject::tr("Nordic UART RX characteristic not found"));
                    return;
                }
                self->d->rxChar = std::move(ch);
                ComPtr<IAsyncOperationAbi<IGattCharacteristicsResultAbi *>> txOp;
                HRESULT txHr = self->d->svc->GetCharacteristicsForUuidAsync(kNusTxCharGuid, txOp.put());
                if (FAILED(txHr) || !txOp) {
                    emit self->errorOccurred(QObject::tr("GATT TX characteristic query failed"));
                    return;
                }
                auto *doneTx = new WinRtDelegate<IAsyncOperationAbi<IGattCharacteristicsResultAbi *> *, int32_t>(
                    kIidOpDoneChars,
                    [post, self, myGen](IAsyncOperationAbi<IGattCharacteristicsResultAbi *> *op2, int32_t st2) {
                        IGattCharacteristicsResultAbi *rawRes2 = nullptr;
                        HRESULT r2 = (st2 == 1 && op2) ? op2->GetResults(&rawRes2) : E_FAIL;
                        ComPtr<IGattCharacteristicsResultAbi> res2(rawRes2);
                        int32_t gs2 = -1;
                        ComPtr<IGattCharacteristicAbi> txCh;
                        if (SUCCEEDED(r2) && res2) {
                            res2->get_Status(&gs2);
                            if (gs2 == 0) {
                                ComPtr<IVectorReadAbi<IInspectableAbi *>> list2;
                                uint32_t n2 = 0;
                                if (SUCCEEDED(res2->get_Characteristics(list2.put())) && list2 && SUCCEEDED(list2->get_Size(&n2)) && n2 > 0) {
                                    ComPtr<IInspectableAbi> item2;
                                    if (SUCCEEDED(list2->GetAt(0, item2.put())) && item2)
                                        item2->QueryInterface(kIidIGattCharacteristic, reinterpret_cast<void **>(txCh.put()));
                                }
                            }
                        }
                        post->run([self, myGen, gs2, txCh]() mutable {
                            if (!self || myGen != self->d->gen)
                                return;
                            if (gs2 != 0 || !txCh) {
                                emit self->errorOccurred(gs2 != 0 ? gattStatusText(gs2)
                                                                  : QObject::tr("Nordic UART TX characteristic not found"));
                                return;
                            }
                            self->d->txChar = std::move(txCh);
                            self->d->enableNotifications(self, myGen);
                        });
                    });
                txHr = txOp->put_Completed(doneTx);
                doneTx->Release();
                if (FAILED(txHr))
                    emit self->errorOccurred(QObject::tr("GATT TX characteristic async failed"));
            });
        });
    hr = op->put_Completed(doneRx);
    doneRx->Release();
    if (FAILED(hr))
        emit q->errorOccurred(QObject::tr("GATT RX characteristic async failed"));
}

void BleUartLink::Impl::enableNotifications(BleUartLink *q, unsigned myGen)
{
    BleUartLink *self = q;
    const auto post = q->d->relay;
    auto *valHandler = new WinRtDelegate<IGattCharacteristicAbi *, IGattValueChangedEventArgsAbi *>(
        kIidHandlerValChanged,
        [post, self, myGen](IGattCharacteristicAbi *, IGattValueChangedEventArgsAbi *args) {
            if (!args || !post->alive())
                return;
            ComPtr<IBufferAbi> buf;
            if (FAILED(args->get_CharacteristicValue(buf.put())) || !buf)
                return;
            const QByteArray data = bufferToBytes(buf.get());
            if (data.isEmpty())
                return;
            post->run([self, myGen, data] {
                if (self && myGen == self->d->gen && self->d->open)
                    emit self->dataReceived(data);
            });
        });
    HRESULT hr = txChar->add_ValueChanged(valHandler, &notifyToken);
    valHandler->Release();
    if (FAILED(hr)) {
        emit q->errorOccurred(QObject::tr("Cannot subscribe to BLE TX notifications"));
        return;
    }

    ComPtr<IAsyncOperationAbi<int32_t>> op;
    // GattClientCharacteristicConfigurationDescriptorValue::Notify = 1
    hr = txChar->WriteClientCharacteristicConfigurationDescriptorAsync(1, op.put());
    if (FAILED(hr) || !op) {
        emit q->errorOccurred(QObject::tr("BLE CCCD notify write failed"));
        return;
    }
    auto *done = new WinRtDelegate<IAsyncOperationAbi<int32_t> *, int32_t>(
        kIidOpDoneGattStatus,
        [post, self, myGen](IAsyncOperationAbi<int32_t> *asyncOp, int32_t asyncStatus) {
            int32_t gattSt = -1;
            HRESULT r = (asyncStatus == 1 && asyncOp) ? asyncOp->GetResults(&gattSt) : E_FAIL;
            post->run([self, myGen, r, gattSt] {
                if (!self || myGen != self->d->gen)
                    return;
                if (FAILED(r) || gattSt != 0) {
                    emit self->errorOccurred(gattStatusText(gattSt));
                    return;
                }
                if (self->d->session) {
                    uint16_t pdu = 23;
                    if (SUCCEEDED(self->d->session->get_MaxPduSize(&pdu)) && pdu > 23)
                        self->d->chunkSize = qBound(kBleDefaultChunk, int(pdu) - 3, kBleMaxChunk);
                }
                self->d->open = true;
                emit self->connected(self->d->chunkSize);
            });
        });
    hr = op->put_Completed(done);
    done->Release();
    if (FAILED(hr))
        emit q->errorOccurred(QObject::tr("BLE CCCD notify async failed"));
}

void BleUartLink::writeChunk(const QByteArray &chunk)
{
    if (!d->open || !d->rxChar) {
        emit errorOccurred(tr("BLE link not open"));
        return;
    }
    ComPtr<IBufferAbi> buf = bytesToBuffer(chunk);
    if (!buf) {
        emit errorOccurred(tr("Cannot allocate BLE write buffer"));
        return;
    }
    ComPtr<IAsyncOperationAbi<int32_t>> op;
    // GattWriteOption::WriteWithResponse = 0
    HRESULT hr = d->rxChar->WriteValueWithOptionAsync(buf.get(), 0, op.put());
    if (FAILED(hr) || !op) {
        emit errorOccurred(tr("BLE write failed (0x%1)").arg(uint32_t(hr), 8, 16, QLatin1Char('0')));
        return;
    }
    const unsigned myGen = d->gen;
    const int nBytes = chunk.size();
    BleUartLink *self = this;
    const auto post = d->relay;
    auto *done = new WinRtDelegate<IAsyncOperationAbi<int32_t> *, int32_t>(
        kIidOpDoneGattStatus,
        [post, self, myGen, nBytes](IAsyncOperationAbi<int32_t> *asyncOp, int32_t asyncStatus) {
            int32_t gattSt = -1;
            HRESULT r = (asyncStatus == 1 && asyncOp) ? asyncOp->GetResults(&gattSt) : E_FAIL;
            post->run([self, myGen, nBytes, r, gattSt] {
                if (!self || myGen != self->d->gen || !self->d->open)
                    return;
                if (FAILED(r) || gattSt != 0) {
                    emit self->errorOccurred(gattStatusText(gattSt));
                    return;
                }
                emit self->chunkWritten(nBytes);
            });
        });
    hr = op->put_Completed(done);
    done->Release();
    if (FAILED(hr))
        emit errorOccurred(tr("BLE write async failed"));
}

#elif defined(ZOYI_HAS_QT_BLUETOOTH)

#include <QBluetoothAddress>
#include <QBluetoothDeviceDiscoveryAgent>
#include <QBluetoothDeviceInfo>
#include <QBluetoothUuid>
#include <QLowEnergyCharacteristic>
#include <QLowEnergyController>
#include <QLowEnergyDescriptor>
#include <QLowEnergyService>
#include <QCoreApplication>
#include <QPointer>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0) && QT_CONFIG(permissions)
#define ZOYI_BT_PERMISSION 1
#include <QPermissions>
#endif
#ifdef ZOYI_BT_PERMISSION_PLUGIN
#include <QtPlugin>
Q_IMPORT_PLUGIN(QDarwinBluetoothPermissionPlugin)
#endif

namespace {

constexpr int kBleDefaultChunk = 20;
constexpr int kBleMaxChunk = 244;

// Runs go once Bluetooth is allowed (macOS asks the user the first time), else denied.
template <typename Go, typename Denied>
void withBluetoothPermission(QObject *context, Go go, Denied denied)
{
#ifdef ZOYI_BT_PERMISSION
    QBluetoothPermission permission;
    permission.setCommunicationModes(QBluetoothPermission::Access);
    switch (qApp->checkPermission(permission)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(permission, context, [go, denied](const QPermission &p) {
            if (p.status() == Qt::PermissionStatus::Granted)
                go();
            else
                denied();
        });
        return;
    case Qt::PermissionStatus::Denied:
        denied();
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#else
    Q_UNUSED(context);
    Q_UNUSED(denied);
#endif
    go();
}

QString bluetoothDeniedText()
{
    return QCoreApplication::translate("BleScanner",
        "Bluetooth is not allowed for ZOYI GUI: turn it on in System Settings > Privacy & Security > Bluetooth, then restart the app");
}

QBluetoothUuid nusServiceUuid()
{
    return QBluetoothUuid(QStringLiteral("{6e400001-b5a3-f393-e0a9-e50e24dcca9e}"));
}

QBluetoothUuid nusRxCharUuid()
{
    return QBluetoothUuid(QStringLiteral("{6e400002-b5a3-f393-e0a9-e50e24dcca9e}"));
}

QBluetoothUuid nusTxCharUuid()
{
    return QBluetoothUuid(QStringLiteral("{6e400003-b5a3-f393-e0a9-e50e24dcca9e}"));
}

QString bleServiceErrorText(QLowEnergyService::ServiceError err)
{
    switch (err) {
    case QLowEnergyService::OperationError:
        return QStringLiteral("GATT operation error");
    case QLowEnergyService::CharacteristicWriteError:
        return QStringLiteral("BLE characteristic write failed (check pairing/PIN)");
    case QLowEnergyService::DescriptorWriteError:
        return QStringLiteral("BLE notification subscribe failed (check pairing/PIN)");
    case QLowEnergyService::CharacteristicReadError:
        return QStringLiteral("BLE characteristic read failed");
    case QLowEnergyService::DescriptorReadError:
        return QStringLiteral("BLE descriptor read failed");
    default:
        return QStringLiteral("BLE service error (%1)").arg(int(err));
    }
}

BleDevice toBleDevice(const QBluetoothDeviceInfo &info)
{
    BleDevice dev;
    dev.id = !info.address().isNull()
                 ? info.address().toString()
                 : info.deviceUuid().toString(QUuid::WithoutBraces);
    dev.name = info.name().trimmed();
    dev.rssi = info.rssi();
    dev.hasNus = info.serviceUuids().contains(nusServiceUuid());
    return dev;
}

} // namespace

// ---------- BleScanner (QtBluetooth: macOS CoreBluetooth / Linux BlueZ) ----------

struct BleScanner::Impl {
    QBluetoothDeviceDiscoveryAgent *agent = nullptr;
};

BleScanner::BleScanner(QObject *parent)
    : QObject(parent)
    , d(new Impl)
{
    d->agent = new QBluetoothDeviceDiscoveryAgent(this);
    auto onInfo = [this](const QBluetoothDeviceInfo &info) {
        if (!(info.coreConfigurations() & QBluetoothDeviceInfo::LowEnergyCoreConfiguration))
            return;
        const BleDevice dev = toBleDevice(info);
        if (!dev.id.isEmpty())
            emit deviceFound(dev);
    };
    connect(d->agent, &QBluetoothDeviceDiscoveryAgent::deviceDiscovered, this, onInfo);
    connect(d->agent, &QBluetoothDeviceDiscoveryAgent::deviceUpdated, this,
            [onInfo](const QBluetoothDeviceInfo &info, QBluetoothDeviceInfo::Fields) { onInfo(info); });
    connect(d->agent, &QBluetoothDeviceDiscoveryAgent::finished, this, &BleScanner::finished);
    connect(d->agent, &QBluetoothDeviceDiscoveryAgent::errorOccurred, this,
            [this](QBluetoothDeviceDiscoveryAgent::Error err) {
                if (err != QBluetoothDeviceDiscoveryAgent::NoError)
                    emit errorOccurred(d->agent->errorString());
            });
}

BleScanner::~BleScanner()
{
    stop();
    delete d;
}

void BleScanner::start(int timeoutMs)
{
    if (d->agent->isActive())
        d->agent->stop();
    d->agent->setLowEnergyDiscoveryTimeout(timeoutMs);
    withBluetoothPermission(
        this, [this] { d->agent->start(QBluetoothDeviceDiscoveryAgent::LowEnergyMethod); },
        [this] { emit errorOccurred(bluetoothDeniedText()); });
}

void BleScanner::stop()
{
    if (d->agent && d->agent->isActive())
        d->agent->stop();
}

bool BleScanner::isActive() const
{
    return d->agent && d->agent->isActive();
}

// ---------- BleUartLink (QtBluetooth: macOS CoreBluetooth / Linux BlueZ) ----------

struct BleUartLink::Impl {
    QBluetoothDeviceDiscoveryAgent *scan = nullptr;
    QLowEnergyController *ctrl = nullptr;
    QLowEnergyService *svc = nullptr;
    QLowEnergyCharacteristic rxChar;
    QLowEnergyCharacteristic txChar;
    QString targetId;
    QString targetName;
    QString resolvedId;
    QString resolvedName;
    int chunkSize = kBleDefaultChunk;
    bool open = false;

    void connectInfo(BleUartLink *q, const QBluetoothDeviceInfo &info);
};

BleUartLink::BleUartLink(QObject *parent)
    : QObject(parent)
    , d(new Impl)
{
}

BleUartLink::~BleUartLink()
{
    disconnectLink();
    delete d;
}

bool BleUartLink::isOpen() const
{
    return d->open && d->ctrl && d->ctrl->state() != QLowEnergyController::UnconnectedState;
}

int BleUartLink::chunkSize() const
{
    return d->chunkSize;
}

QString BleUartLink::resolvedId() const
{
    return d->resolvedId;
}

QString BleUartLink::resolvedName() const
{
    return d->resolvedName;
}

void BleUartLink::disconnectLink()
{
    d->open = false;
    d->chunkSize = kBleDefaultChunk;
    d->rxChar = QLowEnergyCharacteristic();
    d->txChar = QLowEnergyCharacteristic();
    if (d->scan) {
        d->scan->disconnect(this);
        d->scan->stop();
        d->scan->deleteLater();
        d->scan = nullptr;
    }
    if (d->svc) {
        d->svc->disconnect(this);
        d->svc->deleteLater();
        d->svc = nullptr;
    }
    if (d->ctrl) {
        d->ctrl->disconnect(this);
        if (d->ctrl->state() != QLowEnergyController::UnconnectedState)
            d->ctrl->disconnectFromDevice();
        d->ctrl->deleteLater();
        d->ctrl = nullptr;
    }
}

void BleUartLink::connectTo(const QString &targetId, const QString &targetName)
{
    disconnectLink();
    d->targetId = targetId;
    d->targetName = targetName;
    d->resolvedId.clear();
    d->resolvedName = targetName;
    emit status(QStringLiteral("scanning BLE for %1").arg(targetName.isEmpty() ? targetId : targetName));
    d->scan = new QBluetoothDeviceDiscoveryAgent(this);
    d->scan->setLowEnergyDiscoveryTimeout(10000);
    auto onInfo = [this](const QBluetoothDeviceInfo &info) {
        if (d->ctrl || !(info.coreConfigurations() & QBluetoothDeviceInfo::LowEnergyCoreConfiguration))
            return;
        const QString addr = info.address().isNull() ? QString() : info.address().toString();
        const QString uuid = info.deviceUuid().isNull()
                                 ? QString()
                                 : info.deviceUuid().toString(QUuid::WithoutBraces);
        const QString name = info.name().trimmed();
        const bool match = (!addr.isEmpty() && addr.compare(d->targetId, Qt::CaseInsensitive) == 0)
                           || (!uuid.isEmpty() && uuid.compare(d->targetId, Qt::CaseInsensitive) == 0)
                           || (!name.isEmpty() && name.compare(d->targetId, Qt::CaseInsensitive) == 0);
        if (!match)
            return;
        if (d->scan) {
            d->scan->disconnect(this);
            d->scan->stop();
            d->scan->deleteLater();
            d->scan = nullptr;
        }
        d->connectInfo(this, info);
    };
    connect(d->scan, &QBluetoothDeviceDiscoveryAgent::deviceDiscovered, this, onInfo);
    connect(d->scan, &QBluetoothDeviceDiscoveryAgent::deviceUpdated, this,
            [onInfo](const QBluetoothDeviceInfo &info, QBluetoothDeviceInfo::Fields) { onInfo(info); });
    connect(d->scan, &QBluetoothDeviceDiscoveryAgent::finished, this, [this] {
        if (!d->ctrl) {
            const QString label = d->targetName.isEmpty() ? d->targetId : d->targetName;
            emit errorOccurred(tr("BLE device %1 not found (is Bluetooth LE enabled on the meter?)").arg(label));
        }
    });
    connect(d->scan, &QBluetoothDeviceDiscoveryAgent::errorOccurred, this,
            [this](QBluetoothDeviceDiscoveryAgent::Error err) {
                if (err != QBluetoothDeviceDiscoveryAgent::NoError && !d->ctrl)
                    emit errorOccurred(tr("BLE scan failed: %1").arg(d->scan->errorString()));
            });
    QPointer<QBluetoothDeviceDiscoveryAgent> scan = d->scan;
    withBluetoothPermission(
        this,
        [scan] {
            if (scan)
                scan->start(QBluetoothDeviceDiscoveryAgent::LowEnergyMethod);
        },
        [this, scan] {
            if (scan && scan == d->scan)
                emit errorOccurred(bluetoothDeniedText());
        });
}

void BleUartLink::Impl::connectInfo(BleUartLink *q, const QBluetoothDeviceInfo &info)
{
    resolvedId = !info.address().isNull()
                     ? info.address().toString()
                     : info.deviceUuid().toString(QUuid::WithoutBraces);
    if (!info.name().trimmed().isEmpty())
        resolvedName = info.name().trimmed();
    emit q->status(QStringLiteral("connecting BLE %1").arg(info.name().isEmpty() ? targetId : info.name()));
    ctrl = QLowEnergyController::createCentral(info, q);
    if (!ctrl) {
        emit q->errorOccurred(QObject::tr("Cannot create BLE controller"));
        return;
    }
    QObject::connect(ctrl, &QLowEnergyController::connected, q, [this, q] {
        emit q->status(QStringLiteral("BLE connected, discovering Nordic UART service"));
        ctrl->discoverServices();
    });
    QObject::connect(ctrl, &QLowEnergyController::disconnected, q, [this, q] {
        const bool wasOpen = open;
        open = false;
        if (wasOpen)
            emit q->disconnected();
        else
            emit q->errorOccurred(QObject::tr("BLE disconnected during setup (check pairing/PIN or another wireless client)"));
    });
    QObject::connect(ctrl, &QLowEnergyController::errorOccurred, q,
                     [this, q](QLowEnergyController::Error err) {
                         if (err != QLowEnergyController::NoError)
                             emit q->errorOccurred(ctrl->errorString());
                     });
    QObject::connect(ctrl, &QLowEnergyController::discoveryFinished, q, [this, q] {
        const QBluetoothUuid nus = nusServiceUuid();
        if (!ctrl->services().contains(nus)) {
            emit q->errorOccurred(QObject::tr("Nordic UART Service not found on BLE device"));
            return;
        }
        svc = ctrl->createServiceObject(nus, q);
        if (!svc) {
            emit q->errorOccurred(QObject::tr("Cannot open Nordic UART Service"));
            return;
        }
        QObject::connect(svc, &QLowEnergyService::stateChanged, q,
                         [this, q](QLowEnergyService::ServiceState state) {
                             if (state != QLowEnergyService::RemoteServiceDiscovered)
                                 return;
                             rxChar = svc->characteristic(nusRxCharUuid());
                             txChar = svc->characteristic(nusTxCharUuid());
                             if (!rxChar.isValid() || !txChar.isValid()) {
                                 emit q->errorOccurred(QObject::tr("Nordic UART RX/TX characteristics not found"));
                                 return;
                             }
                             const QLowEnergyDescriptor cccd = txChar.descriptor(
                                 QBluetoothUuid::DescriptorType::ClientCharacteristicConfiguration);
                             if (!cccd.isValid()) {
                                 emit q->errorOccurred(QObject::tr("BLE notification descriptor (CCCD) not found"));
                                 return;
                             }
                             svc->writeDescriptor(cccd, QByteArray::fromHex("0100"));
                         });
        QObject::connect(svc, &QLowEnergyService::descriptorWritten, q,
                         [this, q](const QLowEnergyDescriptor &desc, const QByteArray &val) {
                             if (desc.type() != QBluetoothUuid::DescriptorType::ClientCharacteristicConfiguration)
                                 return;
                             if (val != QByteArray::fromHex("0100"))
                                 return;
                             chunkSize = kBleDefaultChunk;
#if QT_VERSION >= QT_VERSION_CHECK(6, 2, 0)
                             if (ctrl && ctrl->mtu() > 23)
                                 chunkSize = qBound(kBleDefaultChunk, ctrl->mtu() - 3, kBleMaxChunk);
#endif
                             open = true;
                             emit q->connected(chunkSize);
                         });
        QObject::connect(svc, &QLowEnergyService::characteristicChanged, q,
                         [this, q](const QLowEnergyCharacteristic &ch, const QByteArray &val) {
                             if (open && ch.uuid() == nusTxCharUuid() && !val.isEmpty())
                                 emit q->dataReceived(val);
                         });
        QObject::connect(svc, &QLowEnergyService::characteristicWritten, q,
                         [q](const QLowEnergyCharacteristic &ch, const QByteArray &val) {
                             if (ch.uuid() == nusRxCharUuid())
                                 emit q->chunkWritten(val.size());
                         });
        QObject::connect(svc, &QLowEnergyService::errorOccurred, q,
                         [q](QLowEnergyService::ServiceError err) {
                             if (err != QLowEnergyService::NoError)
                                 emit q->errorOccurred(bleServiceErrorText(err));
                         });
        svc->discoverDetails();
    });
    ctrl->connectToDevice();
}

void BleUartLink::writeChunk(const QByteArray &chunk)
{
    if (!isOpen() || !d->svc || !d->rxChar.isValid()) {
        emit errorOccurred(tr("BLE link not open"));
        return;
    }
    d->svc->writeCharacteristic(d->rxChar, chunk, QLowEnergyService::WriteWithResponse);
}

#endif // ZOYI_HAS_WINRT_BLE / ZOYI_HAS_QT_BLUETOOTH

#endif // ZOYI_HAS_BLUETOOTH
