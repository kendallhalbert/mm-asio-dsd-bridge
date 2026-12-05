#pragma once

// ASIO 2.3 types, constants and the IASIO COM interface.
//
// With MMB_USE_STEINBERG_ASIO_SDK defined this header forwards to the vendor
// SDK. Without it, the declarations below stand in for asiosys.h, asio.h and
// iasiodrv.h: same names, same values, same layout (docs/asio_dop_spec.md
// section 3), so the rest of the code compiles identically either way.
//
// The SDK is licensed by Steinberg and is not part of this repository.

#include <windows.h>

#include <unknwn.h>

#if defined(MMB_USE_STEINBERG_ASIO_SDK)

#include <asiosys.h>

#include <asio.h>

#include <iasiodrv.h>

#else  // !MMB_USE_STEINBERG_ASIO_SDK

#include <cstddef>

// asio.h packs its structures to 4 bytes on Windows.
#pragma pack(push, 4)

// Windows: NATIVE_INT64 is 0, so 64-bit quantities are {hi, lo} pairs.
typedef struct ASIOSamples {
    unsigned long hi;
    unsigned long lo;
} ASIOSamples;

typedef struct ASIOTimeStamp {
    unsigned long hi;
    unsigned long lo;
} ASIOTimeStamp;

// Windows: IEEE754_64FLOAT is 1, so the sample rate is a native double.
typedef double ASIOSampleRate;

typedef long ASIOBool;
enum {
    ASIOFalse = 0,
    ASIOTrue = 1,
};

typedef long ASIOSampleType;
enum {
    ASIOSTInt16MSB = 0,
    ASIOSTInt24MSB = 1,  // used for 20 bits as well
    ASIOSTInt32MSB = 2,
    ASIOSTFloat32MSB = 3,  // IEEE 754 32 bit float
    ASIOSTFloat64MSB = 4,  // IEEE 754 64 bit double float

    // 32-bit containers with the audio right-aligned
    ASIOSTInt32MSB16 = 8,
    ASIOSTInt32MSB18 = 9,
    ASIOSTInt32MSB20 = 10,
    ASIOSTInt32MSB24 = 11,

    ASIOSTInt16LSB = 16,
    ASIOSTInt24LSB = 17,  // used for 20 bits as well
    ASIOSTInt32LSB = 18,
    ASIOSTFloat32LSB = 19,  // IEEE 754 32 bit float, as found on Intel x86 architecture
    ASIOSTFloat64LSB = 20,  // IEEE 754 64 bit double float, as found on Intel x86 architecture

    ASIOSTInt32LSB16 = 24,
    ASIOSTInt32LSB18 = 25,
    ASIOSTInt32LSB20 = 26,
    ASIOSTInt32LSB24 = 27,

    // ASIO DSD format
    ASIOSTDSDInt8LSB1 = 32,  // DSD 1 bit data, 8 samples per byte. First sample in Least significant bit.
    ASIOSTDSDInt8MSB1 = 33,  // DSD 1 bit data, 8 samples per byte. First sample in Most significant bit.
    ASIOSTDSDInt8NER8 = 40,  // DSD 8 bit data, 1 sample per byte. No Endianness required.

    ASIOSTLastEntry
};

typedef long ASIOError;
enum {
    ASE_OK = 0,                // This value will be returned whenever the call succeeded
    ASE_SUCCESS = 0x3f4847a0,  // unique success return value for ASIOFuture calls
    ASE_NotPresent = -1000,    // hardware input or output is not present or available
    ASE_HWMalfunction,         // hardware is malfunctioning (can be returned by any ASIO function)
    ASE_InvalidParameter,      // input parameter invalid
    ASE_InvalidMode,           // hardware is in a bad mode or used in a bad mode
    ASE_SPNotAdvancing,        // hardware is not running when sample position is inquired
    ASE_NoClock,               // sample clock or rate cannot be determined or is not present
    ASE_NoMemory               // not enough memory for completing the request
};

typedef struct ASIOTimeCode {
    double speed;                // speed relation (fraction of nominal speed)
    ASIOSamples timeCodeSamples; // time in samples
    unsigned long flags;         // some information flags
    char future[64];
} ASIOTimeCode;

typedef struct AsioTimeInfo {
    double speed;                // absolute speed (1. = nominal)
    ASIOTimeStamp systemTime;    // system time related to samplePosition, in nanoseconds
    ASIOSamples samplePosition;
    ASIOSampleRate sampleRate;   // current rate
    unsigned long flags;         // AsioTimeInfoFlags
    char reserved[12];
} AsioTimeInfo;

typedef enum AsioTimeInfoFlags {
    kSystemTimeValid = 1,
    kSamplePositionValid = 1 << 1,
    kSampleRateValid = 1 << 2,
    kSpeedValid = 1 << 3,
    kSampleRateChanged = 1 << 4,
    kClockSourceChanged = 1 << 5
} AsioTimeInfoFlags;

typedef struct ASIOTime {
    long reserved[4];              // must be 0
    struct AsioTimeInfo timeInfo;  // required
    struct ASIOTimeCode timeCode;  // optional, evaluated if (timeCode.flags & kTcValid)
} ASIOTime;

typedef struct ASIOCallbacks {
    // Real-time callback. No file I/O, no heap allocation, no locks.
    void (*bufferSwitch)(long doubleBufferIndex, ASIOBool directProcess);
    void (*sampleRateDidChange)(ASIOSampleRate sRate);
    long (*asioMessage)(long selector, long value, void* message, double* opt);
    // Real-time callback, used when the host answers kAsioSupportsTimeInfo with 1.
    ASIOTime* (*bufferSwitchTimeInfo)(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess);
} ASIOCallbacks;

// asioMessage selectors
enum {
    kAsioSelectorSupported = 1,
    kAsioEngineVersion,
    kAsioResetRequest,
    kAsioBufferSizeChange,
    kAsioResyncRequest,
    kAsioLatenciesChanged,
    kAsioSupportsTimeInfo,
    kAsioSupportsTimeCode,
    kAsioMMCCommand,
    kAsioSupportsInputMonitor,
    kAsioSupportsInputGain,
    kAsioSupportsInputMeter,
    kAsioSupportsOutputGain,
    kAsioSupportsOutputMeter,
    kAsioOverload,

    kAsioNumMessageSelectors
};

typedef struct ASIODriverInfo {
    long asioVersion;        // currently, 2
    long driverVersion;      // driver specific
    char name[32];
    char errorMessage[124];
    void* sysRef;            // on input: system reference (Windows: application's main window handle)
} ASIODriverInfo;

typedef struct ASIOClockSource {
    long index;
    long associatedChannel;
    long associatedGroup;
    ASIOBool isCurrentSource;
    char name[32];
} ASIOClockSource;

typedef struct ASIOChannelInfo {
    long channel;         // on input, channel index
    ASIOBool isInput;     // on input
    ASIOBool isActive;    // on exit
    long channelGroup;    // dto
    ASIOSampleType type;  // dto
    char name[32];        // dto
} ASIOChannelInfo;

typedef struct ASIOBufferInfo {
    ASIOBool isInput;   // on input: ASIOTrue: input, else output
    long channelNum;    // on input: channel index
    void* buffers[2];   // on output: double buffer addresses
} ASIOBufferInfo;

// ASIOFuture selectors
enum {
    kAsioEnableTimeCodeRead = 1,
    kAsioDisableTimeCodeRead,
    kAsioSetInputMonitor,
    kAsioTransport,
    kAsioSetInputGain,
    kAsioGetInputMeter,
    kAsioSetOutputGain,
    kAsioGetOutputMeter,
    kAsioCanInputMonitor,
    kAsioCanTimeInfo,
    kAsioCanTimeCode,
    kAsioCanTransport,
    kAsioCanInputGain,
    kAsioCanInputMeter,
    kAsioCanOutputGain,
    kAsioCanOutputMeter,
    kAsioOptionalOne,

    // DSD support. These return ASE_SUCCESS (not ASE_OK) when they succeed.
    kAsioSetIoFormat = 0x23111961,   // ASIOIoFormat* in params
    kAsioGetIoFormat = 0x23111983,   // ASIOIoFormat* in params
    kAsioCanDoIoFormat = 0x23112004, // ASIOIoFormat* in params

    // Drop-out detection
    kAsioCanReportOverload = 0x24042012,
    kAsioGetInternalBufferSamples = 0x25042012
};

typedef long int ASIOIoFormatType;
enum ASIOIoFormatType_e {
    kASIOFormatInvalid = -1,
    kASIOPCMFormat = 0,
    kASIODSDFormat = 1,
};

typedef struct ASIOIoFormat_s {
    ASIOIoFormatType FormatType;
    char future[512 - sizeof(ASIOIoFormatType)];
} ASIOIoFormat;

#pragma pack(pop)

// The driver's own CLSID is passed as both rclsid and riid to CoCreateInstance.
//
// Calling convention: the IUnknown methods are STDMETHODCALLTYPE. The methods
// below carry no explicit convention, exactly as in Steinberg's iasiodrv.h, so
// MSVC gives them __thiscall on x86 and the single x64 convention on x64.
// Adding STDMETHODCALLTYPE here would corrupt the stack on x86.
struct IASIO : public IUnknown {
    virtual ASIOBool init(void* sysHandle) = 0;
    virtual void getDriverName(char* name) = 0;
    virtual long getDriverVersion() = 0;
    virtual void getErrorMessage(char* string) = 0;
    virtual ASIOError start() = 0;
    virtual ASIOError stop() = 0;
    virtual ASIOError getChannels(long* numInputChannels, long* numOutputChannels) = 0;
    virtual ASIOError getLatencies(long* inputLatency, long* outputLatency) = 0;
    virtual ASIOError getBufferSize(long* minSize, long* maxSize, long* preferredSize, long* granularity) = 0;
    virtual ASIOError canSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual ASIOError getSampleRate(ASIOSampleRate* sampleRate) = 0;
    virtual ASIOError setSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual ASIOError getClockSources(ASIOClockSource* clocks, long* numSources) = 0;
    virtual ASIOError setClockSource(long reference) = 0;
    virtual ASIOError getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) = 0;
    virtual ASIOError getChannelInfo(ASIOChannelInfo* info) = 0;
    virtual ASIOError createBuffers(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize,
                                    ASIOCallbacks* callbacks) = 0;
    virtual ASIOError disposeBuffers() = 0;
    virtual ASIOError controlPanel() = 0;
    virtual ASIOError future(long selector, void* opt) = 0;
    virtual ASIOError outputReady() = 0;
};

#endif  // MMB_USE_STEINBERG_ASIO_SDK

// Layout checks. They hold for the vendor headers too, so a mismatch between
// this file and the SDK fails the build instead of corrupting a driver call.
static_assert(sizeof(long) == 4, "ASIO assumes a 32-bit long");
static_assert(sizeof(ASIOSamples) == 8);
static_assert(sizeof(ASIOTimeStamp) == 8);
static_assert(sizeof(ASIOSampleRate) == 8);
static_assert(sizeof(ASIOIoFormat) == 512);
static_assert(sizeof(ASIOChannelInfo) == 52);
static_assert(sizeof(ASIOClockSource) == 48);
static_assert(sizeof(AsioTimeInfo) == 48);
static_assert(sizeof(ASIOTimeCode) == 84);
static_assert(sizeof(ASIOTime) == 148);
static_assert(sizeof(ASIOBufferInfo) == 8 + 2 * sizeof(void*));
static_assert(sizeof(ASIOCallbacks) == 4 * sizeof(void*));
static_assert(sizeof(ASIODriverInfo) == 164 + sizeof(void*));
static_assert(offsetof(ASIOChannelInfo, type) == 16);
static_assert(offsetof(ASIOBufferInfo, buffers) == 8);
static_assert(ASE_OK == 0);
static_assert(ASE_SUCCESS == 0x3f4847a0);
static_assert(ASE_NotPresent == -1000);
static_assert(ASE_NoMemory == -994);
static_assert(kASIOFormatInvalid == -1 && kASIOPCMFormat == 0 && kASIODSDFormat == 1);
static_assert(ASIOSTInt24LSB == 17 && ASIOSTInt32LSB == 18);
static_assert(ASIOSTInt24MSB == 1 && ASIOSTInt32MSB == 2);
static_assert(ASIOSTDSDInt8LSB1 == 32 && ASIOSTDSDInt8MSB1 == 33 && ASIOSTDSDInt8NER8 == 40);
static_assert(kAsioSetIoFormat == 0x23111961 && kAsioGetIoFormat == 0x23111983 && kAsioCanDoIoFormat == 0x23112004);
static_assert(kAsioSupportsTimeInfo == 7 && kAsioResetRequest == 3);
