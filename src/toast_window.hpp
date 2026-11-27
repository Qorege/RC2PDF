#pragma once

#include "pdf_writer.hpp"
#include <windows.h>

namespace rc2pdf {

// Shows a sleek bottom-right non-activating notification window and returns the HWND.
// The toast auto-closes after ~4.5 seconds and posts WM_QUIT if quitOnClose is true.
HWND showResultToast(const CombineResult& result, bool quitOnClose);

} // namespace rc2pdf
