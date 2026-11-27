#pragma once

#include <string>
#include <vector>

namespace rc2pdf {

struct CombineResult {
    bool success = false;
    std::wstring outputPdfPath;
    std::wstring outputFileName;
    int inputFileCount = 0;
    int pageCount = 0;
    std::wstring errorMessage;
};

// Sorts input image paths naturally (alphabetical + natural numeric order).
void sortImagePathsAlphabetically(std::vector<std::wstring>& paths);

// Computes the non-overwriting output PDF path in the same directory as the first sorted image.
std::wstring buildUniqueOutputPdfPath(const std::vector<std::wstring>& sortedPaths);

// Losslessly combines the provided image files into a single PDF in the same directory.
CombineResult combineImagesToPdf(std::vector<std::wstring> imagePaths);

} // namespace rc2pdf
