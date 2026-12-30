#pragma once

namespace t3k {
// Calling this makes the linker keep CatalogSocket.cpp, whose send() must win
// over the system one. A target without that file then fails to link.
void linkCatalogSocket() noexcept;
} // namespace t3k
