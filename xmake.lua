add_rules("mode.debug", "mode.release")

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

-- Keep in step with lip.toml.
local mod_version = "0.1.0"

-- This mod only changes rendering, so there is no server build. levibuildscript reads this option.
option("target_type")
    set_default("client")
    set_showmenu(true)
    set_values("client")
option_end()

-- The hooks are tied to one Minecraft release line. Another one can be tried with --levilamina_version=26.70.0, which is
-- what the compatibility workflow does. If that compiles, it still has to be tried in the game. Look at lightTextureOf and
-- Capabilities in MovingParts.cpp and the sizes of the models in Model.cpp first, as headers do not tell all about them.
option("levilamina_version")
    set_default("26.60.*")
    set_showmenu(true)
option_end()

add_requires("levilamina " .. (get_config("levilamina_version") or "26.60.*"), {configs = {target_type = "client"}})
add_requires("levibuildscript")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

local function windows_flags()
    add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
    set_exceptions("none") -- To avoid conflicts with /EHa.
    add_cxflags("/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
    add_cxflags(
        "/EHs",
        "-Wno-microsoft-cast",
        "-Wno-invalid-offsetof",
        "-Wno-c++2b-extensions",
        "-Wno-microsoft-include",
        "-Wno-overloaded-virtual",
        "-Wno-ignored-qualifiers",
        "-Wno-missing-field-initializers",
        "-Wno-potentially-evaluated-expression",
        "-Wno-pragma-system-header-outside-header",
        {tools = {"clang_cl"}}
    )
    set_toolchains("clang-cl")
    set_languages("c++20")
    set_symbols("debug")
end

target("BetterBedrockBlockEntities")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", {modVersion = mod_version})
    windows_flags()
    add_packages("levilamina")
    set_kind("shared")
    add_headerfiles("src/**.h")
    add_files("src/**.cpp")
    add_includedirs("src")
    after_build(function (target)
        -- LeviLamina loads every pack in the mod's resource_packs folder by itself.
        local output = path.join(os.projectdir(), "bin", target:name())
        os.tryrm(path.join(output, "resource_packs"))
        os.cp(path.join(os.projectdir(), "resource_packs"), output)
        os.cp(path.join(os.projectdir(), "LICENSE"), output)
    end)

-- Pure C++ without game headers: xmake build core-tests && xmake run core-tests
target("core-tests")
    set_kind("binary")
    set_default(false)
    windows_flags()
    add_files("src/core/*.cpp", "tests/*.cpp")
    add_includedirs("src")
