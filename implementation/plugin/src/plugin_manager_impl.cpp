// Copyright (C) 2016-2023 Bayerische Motoren Werke Aktiengesellschaft (BMW AG)
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include <sstream>
#include <vector>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <mutex>

#ifndef VSOMEIP_STATIC_PLUGINS
#ifdef _WIN32
#ifndef _WINSOCKAPI_
#include <Windows.h>
#endif
#else
#include <dlfcn.h>
#endif
#endif // !VSOMEIP_STATIC_PLUGINS

#include <vsomeip/plugin_registry.hpp>
#include <vsomeip/internal/logger.hpp>

#include "../include/plugin_manager_impl.hpp"

#ifdef ANDROID
#include "../../configuration/include/internal_android.hpp"
#else
#include "../../configuration/include/internal.hpp"
#endif // ANDROID

#include "../../utility/include/utility.hpp"

namespace vsomeip_v3 {

std::shared_ptr<plugin_manager_impl> plugin_manager_impl::the_plugin_manager__ = std::make_shared<plugin_manager_impl>();

std::shared_ptr<plugin_manager_impl> plugin_manager_impl::get() {
    return the_plugin_manager__;
}

plugin_manager_impl::plugin_manager_impl() { }

plugin_manager_impl::~plugin_manager_impl() {
    handles_.clear();
    plugins_.clear();
}

#ifdef VSOMEIP_STATIC_PLUGINS

namespace {

// static_plugins is defined by the application. A binary that links this
// library and does not define it fails to link.
create_plugin_func find_static_plugin(plugin_type_e _type) {
    const static_plugin_list its_list = static_plugins();
    for (std::size_t i = 0; i < its_list.size_; ++i) {
        const static_plugin_entry& its_entry = its_list.entries_[i];
        if (its_entry.type_ == _type && its_entry.create_ != nullptr) {
            return its_entry.create_;
        }
    }
    return nullptr;
}

} // namespace

std::shared_ptr<plugin> plugin_manager_impl::get_plugin(plugin_type_e _type, const std::string& _name) {
    {
        std::scoped_lock its_lock(plugins_mutex_);
        auto its_type = plugins_.find(_type);
        if (its_type != plugins_.end() && !its_type->second.empty()) {
            return its_type->second.begin()->second;
        }
    }

    const create_plugin_func its_create = find_static_plugin(_type);
    if (its_create == nullptr) {
        VSOMEIP_ERROR << "No plugin of type " << static_cast<int>(_type) << " is linked into this binary (requested \"" << _name
                      << "\"). Add it to static_plugins().";
        return nullptr;
    }

    auto its_plugin = its_create();
    if (!its_plugin || its_plugin->get_plugin_type() != _type || its_plugin->get_plugin_version() != 1) {
        VSOMEIP_ERROR << "Plugin registered for type " << static_cast<int>(_type) << " does not match it. Ignoring.";
        return nullptr;
    }
    const std::string its_name = its_plugin->get_plugin_name();
    return add_plugin(std::move(its_plugin), its_name, nullptr);
}

std::shared_ptr<plugin> plugin_manager_impl::load_plugin(const std::string& _library, plugin_type_e _type, uint32_t _version) {
    (void)_version;
    return get_plugin(_type, _library);
}

bool plugin_manager_impl::unload_plugin(plugin_type_e _type) {
    std::map<std::string, std::shared_ptr<plugin>> its_plugins;
    {
        std::scoped_lock its_lock(plugins_mutex_);
        const auto found_plugins = plugins_.find(_type);
        if (found_plugins == plugins_.end()) {
            return false;
        }
        its_plugins = std::move(found_plugins->second);
        plugins_.erase(found_plugins);
    }
    return !its_plugins.empty();
}

void* plugin_manager_impl::load_library(const std::string& _path) {
    VSOMEIP_ERROR << "Cannot load \"" << _path << "\": this build resolves plugins at link time (VSOMEIP_STATIC_PLUGINS).";
    return nullptr;
}

void* plugin_manager_impl::load_symbol(void* _handle, const std::string& _symbol_name) {
    (void)_handle;
    (void)_symbol_name;
    return nullptr;
}

void plugin_manager_impl::unload_library(void* _handle) {
    (void)_handle;
}

#else // VSOMEIP_STATIC_PLUGINS

std::shared_ptr<plugin> plugin_manager_impl::get_plugin(plugin_type_e _type, const std::string& _name) {
    {
        std::scoped_lock its_lock(plugins_mutex_);
        auto its_type = plugins_.find(_type);
        if (its_type != plugins_.end()) {
            auto its_name = its_type->second.find(_name);
            if (its_name != its_type->second.end()) {
                return its_name->second;
            }
        }
    }
    return load_plugin(_name, _type, 1);
}

std::shared_ptr<plugin> plugin_manager_impl::load_plugin(const std::string& _library, plugin_type_e _type, uint32_t _version) {
    void* handle = load_library(_library);
    plugin_init_func its_init_func = reinterpret_cast<plugin_init_func>(load_symbol(handle, VSOMEIP_PLUGIN_INIT_SYMBOL));
    if (its_init_func) {
        create_plugin_func its_create_func = (*its_init_func)();
        if (its_create_func) {
            auto its_plugin = (*its_create_func)();
            if (its_plugin) {
                if (its_plugin->get_plugin_type() == _type && its_plugin->get_plugin_version() == _version) {
                    return add_plugin(std::move(its_plugin), _library, handle);
                } else {
                    VSOMEIP_ERROR << "Plugin version mismatch. Ignoring plugin " << its_plugin->get_plugin_name();
                }
            }
        }
    }
    unload_library(handle);
    return nullptr;
}

bool plugin_manager_impl::unload_plugin(plugin_type_e _type) {
    std::map<std::string, std::shared_ptr<plugin>> its_plugins;
    std::map<std::string, void*> its_handles;
    {
        std::scoped_lock its_lock(plugins_mutex_);
        const auto found_handle = handles_.find(_type);
        if (found_handle == handles_.end()) {
            VSOMEIP_ERROR << "plugin_manager_impl::unload_plugin didn't find plugin"
                          << " type:" << static_cast<int>(_type);
            return false;
        }
        its_handles = std::move(found_handle->second);
        handles_.erase(found_handle);

        const auto found_plugins = plugins_.find(_type);
        if (found_plugins != plugins_.end()) {
            its_plugins = std::move(found_plugins->second);
            plugins_.erase(found_plugins);
        }
    }

    // The plugin objects' code lives in the libraries, so they must be gone before dlclose.
    const bool its_result = !its_plugins.empty();
    its_plugins.clear();

    for (const auto& its_name : its_handles) {
#ifdef _WIN32
        FreeLibrary((HMODULE)its_name.second);
#else
        if (dlclose(its_name.second)) {
            VSOMEIP_ERROR << "Unloading failed: (" << dlerror() << ")";
        }
#endif
    }
    return its_result;
}

void* plugin_manager_impl::load_library(const std::string& _path) {
#ifdef _WIN32
    return LoadLibrary(_path.c_str());
#else
    void* handle = dlopen(_path.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (handle == nullptr) {
        VSOMEIP_ERROR << "Could not dlopen \"" << _path << "\" due to err: " << dlerror();
    }

    return handle;
#endif
}

void* plugin_manager_impl::load_symbol(void* _handle, const std::string& _symbol_name) {
    void* symbol = nullptr;
    if (_handle) {
#ifdef _WIN32
        symbol = GetProcAddress(reinterpret_cast<HMODULE>(_handle), _symbol_name.c_str());
#else
        symbol = dlsym(_handle, _symbol_name.c_str());
#endif

        if (!symbol) {
            char* error_message = nullptr;

#ifdef _WIN32
            DWORD error_code = GetLastError();
            FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error_code,
                           MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<LPSTR>(&error_message), 0, nullptr);
#else
            error_message = dlerror();
#endif

#ifdef __QNX__
            VSOMEIP_ERROR << "Cannot load symbol " << std::quoted(_symbol_name.c_str()) << " because: " << error_message;
#else
            VSOMEIP_ERROR << "Cannot load symbol " << std::quoted(_symbol_name) << " because: " << error_message;
#endif

#ifdef _WIN32
            // Required to release memory allocated by FormatMessageA()
            LocalFree(error_message);
#endif
        }
    }
    return symbol;
}

void plugin_manager_impl::unload_library(void* _handle) {
    if (_handle) {
#ifdef _WIN32
        FreeLibrary(reinterpret_cast<HMODULE>(_handle));
#else
        dlclose(_handle);
#endif
    }
}

#endif // VSOMEIP_STATIC_PLUGINS

std::shared_ptr<plugin> plugin_manager_impl::add_plugin(std::shared_ptr<plugin> _plugin, const std::string& _name, void* _handle) {
    const auto its_type = _plugin->get_plugin_type();
    std::shared_ptr<plugin> its_existing;
    {
        std::scoped_lock its_lock(plugins_mutex_);
        auto& its_slot = plugins_[its_type][_name];
        if (!its_slot) {
            its_slot = _plugin;
            if (_handle) {
                handles_[its_type][_name] = _handle;
            }
            return its_slot;
        }
        its_existing = its_slot;
    }

    // Another thread loaded the same plugin first: keep its instance and drop ours.
    _plugin.reset();
    unload_library(_handle);
    return its_existing;
}

} // namespace vsomeip_v3
