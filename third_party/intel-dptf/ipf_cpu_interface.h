// Copyright (c) 2013-2023 Intel Corporation All Rights Reserved.
// SPDX-License-Identifier: Apache-2.0
// Adapted from Intel DPTF's public IPC, app and ESIF headers at
// 468699545442788999071d0a8ccb71b35332cdf1. Unused operations and payload
// tails are omitted here. Padding slots preserve their positions in the ABI.
#pragma once

#include <cstdint>

namespace intel_dptf
{
using Handle = std::uint64_t;
using Result = std::int32_t;
inline constexpr Handle InvalidHandle = ~Handle{0};
inline constexpr Result Ok = 0;
inline constexpr Result InvalidArgument = 2300;
inline constexpr Result NeedBuffer = 1300;
inline constexpr char SdkVersion[] = "1.0.11402";
inline constexpr std::uint32_t ProcessorDomainType = 0;
inline constexpr std::uint32_t ReadTemperature = 14;
inline constexpr std::uint32_t TemperatureData = 6;
inline constexpr std::uint32_t VoidData = 24;

struct Header
{
    std::uint32_t type;
    std::uint16_t version;
    std::uint16_t size;
};

#pragma pack(push, 1)
struct Data
{
    std::uint32_t type;
    void* buffer;
    std::uint32_t bufferLength;
    std::uint32_t dataLength;
};

struct DomainMetadata
{
    std::uint8_t version;
    std::uint8_t reserved[3];
    Data name;
    Data description;
    Data guid;
    std::uint32_t type;
};

struct Application;
using Primitive = Result (*)(Handle, Handle, Handle, const Data*, Data*, std::uint32_t, std::uint8_t);

struct ApplicationCallbacks
{
    Result (*create)(const Application*, Handle, Handle*, const void*, std::int32_t);
    Result (*destroy)(Handle);
    Result (*suspend)(Handle);
    Result (*resume)(Handle);
    Result (*getVersion)(Data*);
    void* command;
    Result (*getIntro)(Handle, Data*);
    Result (*getDescription)(Data*);
    Result (*getName)(Data*);
    void* getStatus;
    Result (*participantCreate)(Handle, Handle, const void*, std::int32_t);
    Result (*participantDestroy)(Handle, Handle);
    Result (*domainCreate)(Handle, Handle, Handle, const DomainMetadata*, std::int32_t);
    Result (*domainDestroy)(Handle, Handle, Handle);
    Result (*event)(Handle, Handle, Handle, const Data*, const Data*);
};

struct Application
{
    Header header;
    ApplicationCallbacks callbacks;
    void* getConfig;
    void* setConfig;
    Primitive primitive;
    void* unusedServices[5];
};

struct SessionInfo
{
    std::uint32_t revision;
    char applicationName[64];
    char applicationVersion[20];
    char description[64];
    char intro[1024];
    char address[260];
    char serverSdkVersion[20];
};

struct IpcInterface
{
    Header header;
    char driverVersion[20];
    char driverSdkVersion[20];
    char clientSdkVersion[20];
    Result (*init)();
    void (*exit)();
    Result (*setApplication)(const Application*);
    Handle (*create)(const SessionInfo*);
    void (*destroy)(Handle);
    Result (*connect)(Handle);
    void (*disconnect)(Handle);
    void (*waitForStop)(Handle);
};
#pragma pack(pop)

using GetIpcInterface = Result (*)(IpcInterface*);
static_assert(sizeof(Data) == 12 + sizeof(void*));
static_assert(sizeof(Application) == 8 + 23 * sizeof(void*));
static_assert(sizeof(IpcInterface) == 68 + 8 * sizeof(void*));
}
