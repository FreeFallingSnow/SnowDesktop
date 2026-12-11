#pragma once
#include "operation_feedback.h"
namespace snowdesktop::operation_feedback
{
enum class RecoveryChoice { Cancel, Retry, Continue };
// Continue lets the caller proceed without the failed result.
RecoveryChoice ChooseRecovery(HWND owner, const Failure& failure, const wchar_t* continueLabel);
}
