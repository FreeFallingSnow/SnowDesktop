#include "widget_rive_protocol.h"
#include "widget_rive_native.h"
#include "widget/packages/widget_rive_format.h"
#include "widget/view/widget_rive_renderer.h"
#include "widget/view/widget_rive_images.h"

#include <windows.h>
#include <objbase.h>
#include <sddl.h>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <string>

namespace snowdesktop::widget_runtime::rive
{
namespace
{
using namespace native;

bool missingAsset = false;

bool EmbeddedAsset(Handle asset, const Byte* bytes, size_t length)
{
    deleteFileAsset(asset);
    if (bytes && length) return false; // Let Rive pass in-band data to our factory.
    missingAsset = true;
    return true;
}

struct Binding
{
    Handle handle = nullptr;
    bool property = false;

    ~Binding()
    {
        if (!handle) return;
        if (property) deleteVMIValueRuntime(handle);
        else deleteInput(handle);
    }

    bool resolve(Handle model, Handle machine, const Input& input)
    {
        if (!input.name[0] || input.name[Slot - 1]) return false;
        if (model)
        {
            switch (input.kind)
            {
            case Kind::Number: handle = vmiRuntimeGetNumberProperty(model, input.name); break;
            case Kind::Boolean: handle = vmiRuntimeGetBooleanProperty(model, input.name); break;
            case Kind::Trigger: handle = vmiRuntimeGetTriggerProperty(model, input.name); break;
            }
            if (handle) { property = true; return true; }
        }
        if (!machine) return false;
        switch (input.kind)
        {
        case Kind::Number: handle = stateMachineInstanceNumber(machine, input.name, nullptr); break;
        case Kind::Boolean: handle = stateMachineInstanceBoolean(machine, input.name, nullptr); break;
        case Kind::Trigger: handle = stateMachineInstanceTrigger(machine, input.name, nullptr); break;
        }
        return handle != nullptr;
    }

    void apply(const Input& input) const
    {
        switch (input.kind)
        {
        case Kind::Number:
            (property ? setVMINumberRuntimeValue : setNumberValue)(handle, input.number);
            break;
        case Kind::Boolean:
            (property ? setVMIBooleanRuntimeValue : setBooleanValue)(handle, input.number != 0);
            break;
        case Kind::Trigger:
            (property ? triggerVMITriggerRuntime : fireTrigger)(handle);
            break;
        }
    }
};

class Player
{
    Handle factory = nullptr, renderer = nullptr, file = nullptr, board = nullptr;
    Handle machine = nullptr, animation = nullptr, model = nullptr;
    float width = 0, height = 0;
    std::string source;

public:
    ~Player()
    {
        if (machine) deleteStateMachineInstance(machine);
        if (animation) animationInstanceDelete(animation);
        if (model) deleteVMIRuntime(model);
        if (board) deleteArtboardInstance(board);
        if (file) deleteRiveFile(file);
        if (renderer) deleteFlutterRenderer(renderer);
        if (factory)
        {
            processScheduledDeletions(factory);
            deleteFlutterFactory(factory);
        }
    }

    Error open(Channel& channel)
    {
        const auto options = channel.options;
        const unsigned length = channel.length;
        if (channel.protocol != Protocol || !length || length > MaxBytes ||
            !options.width || options.width > MaxSide || !options.height || options.height > MaxSide ||
            options.artboard[Slot - 1] || options.machine[Slot - 1] || options.animation[Slot - 1])
            return Error::Invalid;
        source.assign(reinterpret_cast<const char*>(channel.buffer), length);
        if (!widget::rive_format::Validate(source)) return Error::Invalid;
        factory = makeFlutterFactory();
        if (!factory || !InitializeRenderer(factory, options.width, options.height))
            return Error::Renderer;
        renderer = makeFlutterRenderer(factory);
        if (!renderer) return Error::Renderer;
        file = loadRiveFile(reinterpret_cast<const Byte*>(source.data()), source.size(),
            factory, EmbeddedAsset, nullptr);
        if (!file) return Error::Invalid;
        if (missingAsset || images::Failed()) return Error::Unsupported;
        board = options.artboard[0] ? riveFileArtboardNamed(file, options.artboard, true)
            : riveFileArtboardDefault(file, true);
        if (!board) return Error::Artboard;
        width = riveArtboardGetWidth(board);
        height = riveArtboardGetHeight(board);
        if (!(width > 0 && height > 0 && width <= 32768 && height <= 32768)) return Error::Artboard;
        channel.artboardWidth = width;
        channel.artboardHeight = height;
        if (options.animation[0]) animation = artboardAnimationNamed(board, options.animation);
        else if (options.machine[0]) machine = riveArtboardStateMachineNamed(board, options.machine);
        else
        {
            machine = riveArtboardStateMachineDefault(board);
            if (!machine) animation = artboardAnimationAt(board, 0);
        }
        if (!machine && !animation) return Error::Playback;
        channel.machine = machine != nullptr;
        if (Handle definition = riveFileDefaultArtboardViewModelRuntime(file, board))
        {
            model = createDefaultVMIRuntime(definition);
            if (!model) model = createVMIRuntime(definition);
            deleteViewModelRuntime(definition);
            if (model)
            {
                if (machine) stateMachineSetVMIRuntime(machine, model);
                else artboardSetVMIRuntime(board, model);
            }
        }
        return step(channel, 0, false);
    }

    Error step(Channel& channel, float seconds, bool seek)
    {
        if (!std::isfinite(seconds) || seconds < 0 || seconds > (seek ? 3600.f : 1.f))
            return Error::InvalidOperation;
        if (machine)
        {
            if (seek) return Error::InvalidOperation;
            channel.active = stateMachineInstanceAdvanceAndApply(machine, seconds);
        }
        else if (seek)
        {
            animationInstanceSetTime(animation, seconds);
            animationInstanceApply(animation, 1.f);
            // Apply alone does not update the board. Resolve the pose without
            // advancing independent nested clocks (AdvanceNested | Animate | IsRoot | NewFrame).
            riveArtboardAdvance(board, 0.f, 15);
            riveArtboardUpdatePass(board);
            channel.active = true;
        }
        else
        {
            // Rive advances the artboard and its nested instances inside this call.
            channel.active = animationInstanceAdvanceAndApply(animation, seconds);
        }
        const bool ok = Render(board, renderer, width, height, channel.buffer);
        processScheduledDeletions(factory);
        return ok ? Error::None : Error::Renderer;
    }

    Error execute(Channel& channel)
    {
        const auto request = channel.request;
        if (request.op == Op::Advance || request.op == Op::Seek)
            return step(channel, request.seconds, request.op == Op::Seek);
        if ((request.op != Op::Set && request.op != Op::Trigger) || request.count > MaxInputs)
            return Error::InvalidOperation;
        Binding bindings[MaxInputs];
        for (unsigned i = 0; i < request.count; ++i)
            if (!bindings[i].resolve(model, machine, request.inputs[i])) return Error::Input;
        for (unsigned i = 0; i < request.count; ++i) bindings[i].apply(request.inputs[i]);
        return Error::None;
    }
};

bool LowerIntegrity()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_DEFAULT, &token)) return false;
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    const bool ok = ConvertStringSidToSidW(L"S-1-16-4096", &label.Label.Sid) &&
        SetTokenInformation(token, TokenIntegrityLevel, &label,
            static_cast<DWORD>(sizeof(label)) + GetLengthSid(label.Label.Sid));
    if (label.Label.Sid) LocalFree(label.Label.Sid);
    CloseHandle(token);
    return ok;
}
}
}

int wmain(int argc, wchar_t** argv)
{
    using namespace snowdesktop::widget_runtime::rive;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc != 4 || !LowerIntegrity() || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    const auto handle = [](const wchar_t* text) {
        return reinterpret_cast<HANDLE>(std::wcstoull(text, nullptr, 10));
    };
    auto* channel = static_cast<Channel*>(MapViewOfFile(handle(argv[1]), FILE_MAP_ALL_ACCESS,
        0, 0, sizeof(Channel)));
    if (!channel) return 2;
    const HANDLE request = handle(argv[2]), done = handle(argv[3]);
    {
        Player player;
        const auto result = player.open(*channel);
        channel->error = result;
        if (!SetEvent(done) || result != Error::None) return 3;
        while (WaitForSingleObject(request, INFINITE) == WAIT_OBJECT_0)
        {
            channel->error = player.execute(*channel);
            if (!SetEvent(done)) break;
        }
    }
    UnmapViewOfFile(channel);
    CoUninitialize();
    return 0;
}
