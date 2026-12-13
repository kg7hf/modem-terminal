/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "module_registry.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdlib>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace modem_test
{
namespace
{
using namespace modem_app::terminal;

constexpr SessionStamp session{1U, 1U};
constexpr SessionStamp other_session{2U, 1U};

std::filesystem::path fixture_path()
{
    const auto* path = std::getenv("TERMINAL_ST01_MODULE");
    REQUIRE(path != nullptr);
    std::filesystem::path result{path};
    REQUIRE(result.is_absolute());
    REQUIRE(std::filesystem::is_regular_file(result));
    return result;
}

void select_cleanup(const char* option)
{
#if defined(_WIN32)
    REQUIRE(_putenv_s("TERMINAL_ST01_CLEANUP", option) == 0);
#else
    REQUIRE((*option == '\0' ? unsetenv("TERMINAL_ST01_CLEANUP") : setenv("TERMINAL_ST01_CLEANUP", option, 1)) == 0);
#endif
}

bool image_loaded(const std::filesystem::path& path)
{
#if defined(_WIN32)
    return GetModuleHandleW(path.filename().c_str()) != nullptr;
#else
    const auto handle = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (handle == nullptr)
    {
        return false;
    }
    static_cast<void>(dlclose(handle));
    return true;
#endif
}

TEST_CASE("The registry rejects a provider exporting only the prior factory", "[standalone-terminal][standalone-st01]")
{
    const std::filesystem::path path{TERMINAL_PREVIOUS_FACTORY};
    REQUIRE(std::filesystem::is_regular_file(path));
    ModuleRegistry registry;
    const auto loaded = registry.load(path);
    REQUIRE_FALSE(loaded);
    CHECK(loaded.error() == ModuleStatus::incompatible);
    CHECK_FALSE(image_loaded(path));
}

TEST_CASE("Partial startup retains a loaded provider and its dependency through cleanup retries", "[standalone-terminal][standalone-st01]")
{
    const auto path = fixture_path();
    ModuleRegistry registry;
    const auto parent = registry.load(path);
    REQUIRE(parent);
    const std::array dependencies{*parent};
    const auto child = registry.load(path, dependencies);
    REQUIRE(child);

    REQUIRE(registry.create(*parent, session) == ModuleStatus::ok);
    REQUIRE(registry.start(*parent) == ModuleStatus::ok);
    select_cleanup("retry");
    const auto created = registry.create(*child, session, ModuleRole::lifecycle, Resources::audio);
    select_cleanup("");
    REQUIRE(created == ModuleStatus::ok);
    REQUIRE(registry.start(*child) == ModuleStatus::failed);

    // Stop, drain, and allocator Release each defer once. The library,
    // dependency and audio claim are held until checked cleanup succeeds.
    for (std::size_t attempt = 0U; attempt < 3U; ++attempt)
    {
        REQUIRE(registry.close(*child) == ModuleStatus::busy);
        CHECK(registry.close(*parent) == ModuleStatus::busy);
        CHECK(image_loaded(path));
        const auto claim = ResourceClaim::acquire(other_session, Resources::audio);
        REQUIRE_FALSE(claim);
        CHECK(claim.error() == ModuleStatus::busy);
    }
    REQUIRE(registry.close(*child) == ModuleStatus::ok);
    REQUIRE(registry.close(*parent) == ModuleStatus::ok);
    CHECK_FALSE(image_loaded(path));
    CHECK(ResourceClaim::acquire(other_session, Resources::audio).has_value());

    // A provider with no requested role still has a producer-owned root.
    const auto missing_role = registry.load(path);
    REQUIRE(missing_role);
    CHECK(registry.create(*missing_role, session, ModuleRole::file_audio) == ModuleStatus::unsupported);
    REQUIRE(registry.close(*missing_role) == ModuleStatus::ok);
    CHECK_FALSE(image_loaded(path));
}

TEST_CASE("Abandoned incomplete shutdown preserves the claim and refuses replacement", "[.quarantine]")
{
    const auto path = fixture_path();
    {
        ModuleRegistry registry;
        const auto module = registry.load(path);
        REQUIRE(module);
        select_cleanup("blocked");
        const auto created = registry.create(*module, session, ModuleRole::lifecycle, Resources::audio);
        select_cleanup("");
        REQUIRE(created == ModuleStatus::ok);
        REQUIRE(registry.start(*module) == ModuleStatus::ok);
        CHECK(registry.close(*module) == ModuleStatus::busy);
    }
    CHECK(ModuleRegistry::restart_required());
    CHECK(image_loaded(path));
    const auto claim = ResourceClaim::acquire(other_session, Resources::audio);
    REQUIRE_FALSE(claim);
    CHECK(claim.error() == ModuleStatus::busy);
    ModuleRegistry replacement;
    const auto loaded = replacement.load(path);
    REQUIRE_FALSE(loaded);
    CHECK(loaded.error() == ModuleStatus::failed);
}

} // namespace
} // namespace modem_test
