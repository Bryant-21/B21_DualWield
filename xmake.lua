
includes("lib/commonlibf4")
includes("extern/fusion-framework-fo4/xmake.lua")

set_project("B21_DualWield")
set_version("4.1.0")
set_languages("c++23")
set_encodings("utf-8")
set_warnings("allextra")

add_rules("mode.debug", "mode.releasedbg")
add_rules("plugin.vsxmake.autoupdate")
set_defaultmode("releasedbg")

add_requires("spdlog v1.16.0", { configs = { header_only = false, wchar = true, std_format = true } })
target("B21_DualWield")
    add_rules("commonlibf4.plugin", {
        name = "B21_DualWield",
        author = "B21",
        description = "A weapon in each hand, each with its own trigger and reload"
    })
    set_basename("B21_DualWield")
    set_installdir("$(projectdir)")
    add_files("src/**.cpp")
    add_headerfiles("src/**.h")
    add_rules("utils.bin2c", { extensions = { ".toml" } })
    add_files("B21_DualWield.toml")
    add_includedirs("src")
    add_packages("spdlog")
    add_defines("COMMONLIB_RUNTIMECOUNT=3", "NOMINMAX")
    fusionframework_use()
    fusionui_use()
    add_shflags("/PDBALTPATH:B21_DualWield.pdb", { force = true })
    add_shflags("/PDBSTRIPPED:$(builddir)/B21_DualWield.stripped.pdb", { force = true })
    set_pcxxheader("src/pch.h")

    after_build(function (target)
        local plugin_dir = path.join(os.projectdir(), "F4SE/Plugins")
        os.mkdir(plugin_dir)
        os.cp(target:targetfile(), plugin_dir)
        os.cp(path.join(os.projectdir(), "B21_DualWield.toml"), plugin_dir)
        if os.isdir(path.join(os.projectdir(), "assets/translations")) then os.cp(path.join(os.projectdir(), "assets/translations/B21_DualWield_*.txt"), plugin_dir) end
        if os.isfile(target:symbolfile()) then
            os.cp(target:symbolfile(), plugin_dir)
        end
    end)

