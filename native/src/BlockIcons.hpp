#pragma once

#include <vellum/canvas/canvas.hpp>

#include <string>

namespace t3k {

// Lucide 1.33.0. See licenses/lucide.txt.
inline const std::string blockPowerIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#ffffff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 2v10"/><path d="M18.4 6.6a9 9 0 1 1-12.77.04"/></svg>)svg";
inline const std::string blockPowerIconBypassed = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#8d8d93" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 2v10"/><path d="M18.4 6.6a9 9 0 1 1-12.77.04"/></svg>)svg";
inline const std::string blockInfoIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#ffffff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="10"/><path d="M12 16v-4"/><path d="M12 8h.01"/></svg>)svg";
inline const std::string blockInfoIconActive = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#000000" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="10"/><path d="M12 16v-4"/><path d="M12 8h.01"/></svg>)svg";
inline const std::string blockBookmarkIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#a1a1a5" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M17 3a2 2 0 0 1 2 2v15a1 1 0 0 1-1.496.868l-4.512-2.578a2 2 0 0 0-1.984 0l-4.512 2.578A1 1 0 0 1 5 20V5a2 2 0 0 1 2-2z"/></svg>)svg";
inline const std::string blockDownloadIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#a1a1a5" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 15V3"/><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><path d="m7 10 5 5 5-5"/></svg>)svg";
inline const std::string blockShareIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#ffffff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 2v13"/><path d="m16 6-4-4-4 4"/><path d="M4 12v8a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-8"/></svg>)svg";
inline const std::string blockSwapIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#ffffff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M8 3 4 7l4 4"/><path d="M4 7h16"/><path d="m16 21 4-4-4-4"/><path d="M20 17H4"/></svg>)svg";
inline const std::string blockRemoveIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#ffffff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M10 11v6"/><path d="M14 11v6"/><path d="M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6"/><path d="M3 6h18"/><path d="M8 6V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2"/></svg>)svg";
inline const std::string blockPreviousIconDisabled = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#939398" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="m15 18-6-6 6-6"/></svg>)svg";
inline const std::string blockPreviousIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#ffffff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="m15 18-6-6 6-6"/></svg>)svg";
inline const std::string blockNextIconDisabled = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#939398" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="m9 18 6-6-6-6"/></svg>)svg";
inline const std::string blockNextIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#ffffff" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="m9 18 6-6-6-6"/></svg>)svg";
inline const std::string blockFolderIcon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="#a1a1a5" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z"/><path d="M2 10h20"/></svg>)svg";

inline const std::string blockA2Icon = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none">
<path d="M20 0C22.2091 2.57702e-07 24 1.79086 24 4V20C24 22.2091 22.2091 24 20 24H4C1.79086 24 6.44266e-08 22.2091 0 20V4C2.57706e-07 1.79086 1.79086 6.44256e-08 4 0H20ZM6.3125 6.16406L2.40039 18.1074H4.82812L5.5332 15.6143H9.11816L9.81543 18.1074H12.2441L8.4043 6.16406H6.3125ZM17.0674 6C16.433 6 15.8531 6.10373 15.3281 6.31152C14.8086 6.51387 14.3654 6.79297 13.999 7.14844C13.6272 7.50388 13.34 7.91977 13.1377 8.39551C12.9354 8.86575 12.834 9.3661 12.834 9.89648H15.123C15.123 9.57383 15.1641 9.28672 15.2461 9.03516C15.3281 8.78359 15.4488 8.57285 15.6074 8.40332C15.7605 8.23941 15.9521 8.11616 16.1816 8.03418C16.4167 7.9468 16.6872 7.90334 16.9932 7.90332C17.2281 7.90332 17.4415 7.94114 17.6328 8.01758C17.8296 8.09409 17.9995 8.20366 18.1416 8.3457C18.2783 8.49329 18.3854 8.67121 18.4619 8.87891C18.5385 9.08667 18.5762 9.32488 18.5762 9.59277C18.5762 9.77313 18.5464 9.95911 18.4863 10.1504C18.4317 10.3417 18.3415 10.547 18.2158 10.7656C18.0846 10.9898 17.9148 11.236 17.707 11.5039C17.4992 11.7718 17.2451 12.0704 16.9443 12.3984L13.0801 16.5488V18.1074H21.2266V16.2783H15.9844L18.2324 13.8994C18.6205 13.5004 18.973 13.1205 19.29 12.7598C19.6072 12.3934 19.8807 12.0346 20.1104 11.6846C20.3345 11.3347 20.5067 10.9822 20.627 10.627C20.7527 10.266 20.8164 9.88789 20.8164 9.49414C20.8164 8.97476 20.7343 8.50165 20.5703 8.0752C20.4062 7.64318 20.1682 7.27401 19.8564 6.96777C19.5393 6.66152 19.1451 6.42344 18.6748 6.25391C18.2101 6.08447 17.6742 6.00002 17.0674 6ZM8.57715 13.6533H6.09961L7.35449 9.25684L8.57715 13.6533Z" fill="url(#a2g)"/>
<defs><linearGradient id="a2g" x1="12" y1="0" x2="12" y2="24" gradientUnits="userSpaceOnUse"><stop stop-color="white"/><stop offset="1" stop-color="#434343"/></linearGradient></defs>
</svg>)svg";

inline void paintBlockBadge(vellum::canvas::Canvas& canvas, const std::string& text,
                            float x, float y, float width) {
  using vellum::canvas::Color;
  canvas.set_fill_color(Color::rgba(.62f, .62f, .65f, 1));
  canvas.fill_rounded_rect(x, y, width, 18, 2);
  canvas.set_fill_color(Color::rgba(.07f, .07f, .08f, 1));
  canvas.set_text_align(vellum::canvas::TextAlign::center);
  canvas.set_font("monospace", 11);
  canvas.fill_text(text, x + width / 2, y + 13);
}

} // namespace t3k
