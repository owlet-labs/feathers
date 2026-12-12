/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include "hosting/plugin_directory.h"

// **WHAT A VST3 FILE OFFERS, READ THE WAY A CLAP FILE'S IS** (`plugin_directory.h`): one `PluginInfo` per audio-module class its factory lists, and no plugin ever created to list it. The
// class id (32 hex digits) is the plugin's `id`; the factory's sub-categories become the feature strings the directory already reads ("Fx" is "audio-effect", "Instrument" is "instrument",
// both when a class says both), so what is supported, and what needs notes, is decided by the directory's one rule and not a second one. Any other kind of class (an analyser, a spatial
// tool, a note effect) is listed and unsupported, with the reason.

namespace feathers::hosting {

/// THE SCANNER FOR `.vst3` FILES (the module is opened, its entry point runs, its factory is read; it stays mapped, as every VST3 file does). MESSAGE THREAD.
[[nodiscard]] std::unique_ptr<FileScanner> makeVst3Scanner();

/// THE STANDARD VST3 SEARCH PATHS FOR THIS OS, then every entry of `VST3_PATH` (':' separated; ';' on Windows).
[[nodiscard]] std::vector<std::filesystem::path> vst3SearchPaths();

/// THE `.vst3` PLUGINS BELOW `root`, bytewise ordered, appended to `out`: a bundle is one plugin and is not walked into (and is listed only if its layout holds a binary for this platform);
/// on Windows a plain file is one too.
void collectVst3(const std::filesystem::path& root, std::vector<std::filesystem::path>* out);

/// THE FEATURE STRINGS A FACTORY'S SUB-CATEGORIES ("Fx|Reverb", "Instrument|Synth") STAND FOR, as the directory reads them. Pure; exposed for the cases.
[[nodiscard]] std::vector<std::string> vst3Features(const std::string& subCategories);

/// WHAT THE DEVICE IS TOLD A CLASS IS: the features above, less "instrument" while the guest has no note road (a VST3 instrument is then listed, unsupported, and never offered: a device
/// that could not sound is not drawn). It is the one place that changes when the guest takes notes.
[[nodiscard]] std::vector<std::string> vst3HostedFeatures(const std::string& subCategories);

} // namespace feathers::hosting
