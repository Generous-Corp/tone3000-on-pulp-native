#include "Processor.hpp"
#include <pulp/format/vst3_entry.hpp>

// Preview identity, isolated from the upstream plugin in host projects.
static const Steinberg::FUID tone3000PreviewId(0x6C4ACDF0, 0xA9D544CE, 0x8108B25D, 0xFF82937A);

PULP_VST3_PLUGIN(tone3000PreviewId, PULP_PLUGIN_NAME, Steinberg::Vst::PlugType::kFx,
                PULP_PLUGIN_VENDOR, PULP_PLUGIN_VERSION, "", createTone3000Vst3)
