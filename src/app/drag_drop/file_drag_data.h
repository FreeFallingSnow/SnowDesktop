#pragma once

#include <windows.h>
#include <oleidl.h>
#include <wrl/client.h>
#include <functional>
#include <memory>
#include <stop_token>

namespace snowdesktop::file_drag
{
struct Transfer;

// Only wrap outbound file drags. Clipboard and direct IDropTarget calls have
// their own ownership rules. The receipt does not retain the OLE data object.
std::shared_ptr<Transfer> OfferAsync(Microsoft::WRL::ComPtr<IDataObject>& data);

// Called after an external drop. False means the target stayed synchronous.
// On the host queue, report whether the target confirmed a move.
bool PostWhenComplete(const std::shared_ptr<Transfer>& transfer,
    HWND receiver, std::stop_token stop, std::function<void(bool)> onMoveResult);
}
