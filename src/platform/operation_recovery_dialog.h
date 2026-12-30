#pragma once
#include "operation_feedback.h"
struct PersonalizationSettings;
namespace snowdesktop::operation_feedback
{
enum class RecoveryChoice { Cancel, Retry, Continue };
// Continue lets the caller proceed without the failed result.
RecoveryChoice ChooseRecovery(HWND owner, const PersonalizationSettings& appearance,
    const Failure& failure, const wchar_t* continueLabel);
}
