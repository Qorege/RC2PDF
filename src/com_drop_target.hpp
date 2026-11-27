#pragma once

#include <string>
#include <vector>

namespace rc2pdf {

// Runs the out-of-proc COM LocalServer32 IDropTarget handler for Explorer shell verbs.
int runComDropServer();

// Processes a list of image paths directly (CLI / drag-and-drop onto RC2PDF.exe) and shows finish notification.
int runDirectCombineWithToast(std::vector<std::wstring> imagePaths);

} // namespace rc2pdf
