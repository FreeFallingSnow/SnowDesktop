#pragma once

// Private C ABI of rive_native 0.1.11+3, Windows x64. Keep these declarations,
// the vector allowlist and the library hashes pinned to the same release.
#include <cstddef>
#include <cstdint>

namespace snowdesktop::widget_runtime::rive::native
{
using Handle = void*;
using Id = std::uint64_t;
using Byte = std::uint8_t;
struct Point { float x, y; };
using Dispose = void (*)(Id);
extern "C"
{
__declspec(dllimport) Handle makeFlutterFactory();
__declspec(dllimport) void renderImageSetSize(Handle, unsigned, unsigned);
__declspec(dllimport) void deleteFlutterFactory(Handle);
__declspec(dllimport) Handle makeFlutterRenderer(Handle);
__declspec(dllimport) void deleteFlutterRenderer(Handle);
__declspec(dllimport) void processScheduledDeletions(Handle);
__declspec(dllimport) void initFactoryCallbacks(Handle,
    void (*)(Handle, Id, const Byte*, size_t), Dispose,
    void (*)(Handle, Id, Id, float), void (*)(Handle, Id, Byte, float),
    void (*)(Handle, Id, Id, Id, Id, unsigned, unsigned, Byte, float),
    void (*)(Id, Point*, Byte*, size_t, Byte), void (*)(Handle, Id),
    void (*)(Handle), void (*)(Handle),
    void (*)(Handle, float, float, float, float, float, float),
    void (*)(Id, Byte*, size_t), void (*)(Id, std::uint16_t*, size_t),
    void (*)(Id, Point*, size_t), Dispose, Dispose, Dispose, Dispose, void (*)(Handle));
__declspec(dllimport) Handle loadRiveFile(const Byte*, size_t, Handle,
    bool (*)(Handle, const Byte*, size_t), Handle);
__declspec(dllimport) void deleteFileAsset(Handle);
__declspec(dllimport) void deleteRiveFile(Handle);
__declspec(dllimport) Handle riveFileArtboardDefault(Handle, bool);
__declspec(dllimport) Handle riveFileArtboardNamed(Handle, const char*, bool);
__declspec(dllimport) void deleteArtboardInstance(Handle);
__declspec(dllimport) float riveArtboardGetWidth(Handle);
__declspec(dllimport) float riveArtboardGetHeight(Handle);
__declspec(dllimport) bool riveArtboardAdvance(Handle, float, int);
__declspec(dllimport) bool riveArtboardUpdatePass(Handle);
__declspec(dllimport) void artboardDraw(Handle, Handle);
__declspec(dllimport) Handle artboardAnimationNamed(Handle, const char*);
__declspec(dllimport) Handle artboardAnimationAt(Handle, size_t);
__declspec(dllimport) void animationInstanceDelete(Handle);
__declspec(dllimport) bool animationInstanceAdvanceAndApply(Handle, float);
__declspec(dllimport) void animationInstanceSetTime(Handle, float);
__declspec(dllimport) void animationInstanceApply(Handle, float);
__declspec(dllimport) Handle riveArtboardStateMachineDefault(Handle);
__declspec(dllimport) Handle riveArtboardStateMachineNamed(Handle, const char*);
__declspec(dllimport) void deleteStateMachineInstance(Handle);
__declspec(dllimport) bool stateMachineInstanceAdvanceAndApply(Handle, float);
__declspec(dllimport) Handle stateMachineInstanceNumber(Handle, const char*, const char*);
__declspec(dllimport) Handle stateMachineInstanceBoolean(Handle, const char*, const char*);
__declspec(dllimport) Handle stateMachineInstanceTrigger(Handle, const char*, const char*);
__declspec(dllimport) void setNumberValue(Handle, float);
__declspec(dllimport) void setBooleanValue(Handle, bool);
__declspec(dllimport) void fireTrigger(Handle);
__declspec(dllimport) void deleteInput(Handle);
__declspec(dllimport) Handle riveFileDefaultArtboardViewModelRuntime(Handle, Handle);
__declspec(dllimport) Handle createDefaultVMIRuntime(Handle);
__declspec(dllimport) Handle createVMIRuntime(Handle);
__declspec(dllimport) void stateMachineSetVMIRuntime(Handle, Handle);
__declspec(dllimport) void artboardSetVMIRuntime(Handle, Handle);
__declspec(dllimport) void deleteVMIRuntime(Handle);
__declspec(dllimport) void deleteViewModelRuntime(Handle);
__declspec(dllimport) Handle vmiRuntimeGetNumberProperty(Handle, const char*);
__declspec(dllimport) Handle vmiRuntimeGetBooleanProperty(Handle, const char*);
__declspec(dllimport) Handle vmiRuntimeGetTriggerProperty(Handle, const char*);
__declspec(dllimport) void setVMINumberRuntimeValue(Handle, float);
__declspec(dllimport) void setVMIBooleanRuntimeValue(Handle, bool);
__declspec(dllimport) void triggerVMITriggerRuntime(Handle);
__declspec(dllimport) void deleteVMIValueRuntime(Handle);
}
}
