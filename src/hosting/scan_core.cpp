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

#include "hosting/scan_core.h"

#include "hosting/module.h"

#include <clap/clap.h>

namespace feathers::hosting {

bool readDescriptors(const std::string& path, std::vector<PluginInfo>* out, std::string* error, bool* notAPlugin) {
	if (notAPlugin != nullptr) {
		*notAPlugin = false;
	}
	Module module;
	std::string why;
	if (!module.open(path, why)) {
		*error = "cannot open: " + why;
		if (notAPlugin != nullptr) {
			*notAPlugin = true;
		}
		return false;
	}
	const auto* entry = static_cast<const clap_plugin_entry*>(module.symbol("clap_entry"));
	if (entry == nullptr || entry->init == nullptr) {
		*error = "not a CLAP plugin file (no clap_entry)";
		if (notAPlugin != nullptr) {
			*notAPlugin = true;
		}
		return false;
	}
	if (!entry->init(path.c_str())) {
		*error = "clap_entry.init refused";
		return false;
	}
	const auto* factory = static_cast<const clap_plugin_factory*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
	if (factory != nullptr) {
		const uint32_t n = factory->get_plugin_count(factory);
		for (uint32_t i = 0; i < n; ++i) {
			const clap_plugin_descriptor* d = factory->get_plugin_descriptor(factory, i);
			if (d == nullptr || d->id == nullptr) {
				continue;
			}
			PluginInfo info;
			info.id = d->id;
			info.name = d->name != nullptr ? d->name : d->id;
			info.vendor = d->vendor != nullptr ? d->vendor : "";
			info.version = d->version != nullptr ? d->version : "";
			for (const char* const* f = d->features; f != nullptr && *f != nullptr; ++f) {
				info.features.emplace_back(*f);
			}
			info.path = path;
			out->push_back(std::move(info));
		}
	}
	entry->deinit();
	if (factory == nullptr) {
		*error = "the file offers no plugin factory";
		if (notAPlugin != nullptr) {
			*notAPlugin = true;
		}
		return false;
	}
	return true;
}

} // namespace feathers::hosting
