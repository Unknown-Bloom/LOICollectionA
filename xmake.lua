add_rules("mode.debug", "mode.release")

add_repositories("liteldev-repo https://github.com/LiteLDev/xmake-repo.git")
add_repositories("loicollection-repo scripts/third_party/xmake-repo")

package("libsodium")
    set_homepage("https://libsodium.org")
    set_description("Sodium is a new, easy-to-use software library for encryption, decryption, signatures, password hashing and more.")
    set_license("ISC")
    set_urls(
        "https://github.com/jedisct1/libsodium/releases/download/$(version)-RELEASE/libsodium-$(version).tar.gz",
        "https://download.libsodium.org/libsodium/releases/libsodium-$(version).tar.gz"
    )
    add_versions("1.0.20", "ebb65ef6ca439333c2bb41a0c1990587288da07f6c7fd07cb3a18cc18d30ce19")
    on_install("windows", function (package)
        local source = "src/libsodium/crypto_pwhash/argon2/argon2-fill-block-avx512f.c"
        local content = io.readfile(source)
        io.writefile(source, (content:gsub("__clang_major__ >= 18", "__clang_major__ >= 18 && __clang_major__ < 22")))
        io.writefile("xmake.lua", [[
add_rules("mode.debug", "mode.release")
add_defines("inline=__inline", "NATIVE_LITTLE_ENDIAN", "_CRT_SECURE_NO_WARNINGS")
target("sodium")
    set_kind("$(kind)")
    add_files("src/**.c")
    add_includedirs("src/libsodium/include/sodium", "builds/msvc")
    add_headerfiles("src/libsodium/include/(**.h)")
    add_headerfiles("builds/msvc/version.h", {prefixdir = "sodium"})
    if is_kind("static") then
        add_defines("SODIUM_STATIC")
    elseif is_kind("shared") then
        add_files("builds/msvc/resource.rc")
        add_defines("SODIUM_DLL_EXPORT")
    end
]])
        import("package.tools.xmake").install(package)
    end)
package_end()

set_xmakever("3.0.0")

local is_server = is_config("target_type", "server")

option("target_type")
    set_default("server")
    set_showmenu(true)
    set_values("server", "client")
option_end()

add_requires("sqlitecpp 3.3.3", {configs = {shared = false}})
add_requires("libsodium 1.0.20", {configs = {shared = false}})
add_requires("levilamina 26.60.14", {configs = {target_type = get_config("target_type")}})
add_requires(
    "levibuildscript",
    "preloader 1.16.2",
    "nlohmann_json 3.12.0",
    "asio 1.36.0",
    "gtest v1.17.0"
)

if not is_server then
    add_requires("imgui v1.92.9+b", {configs = {shared = false, win32 = true, dx11 = true}})
else
    add_requires("oatpp 1.4.0", "oatpp-websocket 1.4.0")
end

set_toolchains("clang-cl")
 
if not has_config("vs_runtime") then
    set_runtimes("MD")
end

set_version("1.19.0")

includes("scripts/modpacker.lua")

target("LOICollectionA")
    add_rules("c++.unity_build", { batchsize = 8 })
    add_rules(
        "@levibuildscript/linkrule",
        "modpacker"
    )
    add_cxflags(
        "/EHa",
        "/utf-8",
        "/permissive-",
        "/Ob3",
        "/W4",
        "/w44265",
        "/w44289",
        "/w44296",
        "/w45263",
        "/w44738",
        "/w45204"
    )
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
    add_defines(
        "NOMINMAX",
        "UNICODE",
        "_HAS_CXX23=1",
        "LOICOLLECTION_A_EXPORTS",
        "SODIUM_STATIC"
    )
    set_configdir("$(builddir)/config")
    add_configfiles("assets/resources/Version.h.in")

    if is_plat("windows") then
        add_files("assets/resources/**.rc")
    end

    add_includedirs("src", "$(builddir)/config")

    if is_mode("debug") then
        add_defines("DEBUG")

        add_defines('LOICOLLECTION_A_STD_DIR="std"')

        add_packages("gtest")

        add_files("tests/**.cpp")
        add_includedirs("tests")
    elseif is_mode("release") then
        add_defines("NDEBUG")

        remove_files("tests/**.cpp")
    end

    if is_server then
        add_files("src/LOICollectionA/**.cpp|modules/client/**.cpp|frontend/builtin/mc/client/**.cpp")
        remove_headerfiles("src/LOICollectionA/include/(client/**.h)")
        remove_headerfiles("src/LOICollectionA/frontend/builtin/mc/(client/**.h)")
        add_defines("LL_PLAT_S")

        if is_mode("debug") then
            remove_files("tests/client/**.cpp")
        end
    else
        add_files("src/LOICollectionA/**.cpp|modules/server/**.cpp|utils/*-server/**.cpp|frontend/builtin/mc/server/**.cpp")
        remove_headerfiles("src/LOICollectionA/include/(server/**.h)")
        remove_headerfiles("src/LOICollectionA/frontend/builtin/mc/(server/**.h)")
        add_defines("LL_PLAT_C")

        if is_mode("debug") then
            remove_files("tests/server/**.cpp")
        end
    end

    set_pcxxheader("src/LOICollectionA/include/Global.h")

    add_headerfiles("src/(LOICollectionA/**.h)")
    remove_headerfiles(
        "src/LOICollectionA/frontend/(builtin/**.h)",
        "src/LOICollectionA/(utils/**.h)",
        "src/LOICollectionA/*.h"
    )

    add_packages(
        "levilamina",
        "preloader",
        "nlohmann_json",
        "asio",
        "sqlitecpp",
        "libsodium"
    )

    if not is_server then
        add_packages("imgui")

        add_syslinks("windowsapp", "user32", "d3d11", "d3d12", "dxgi", "ole32")
    else
        add_packages("oatpp", "oatpp-websocket")
    end

    set_exceptions("none")
    set_kind("shared")
    set_languages("cxx20")
    set_symbols("debug")

    on_load(function (target)
        import("core.base.json")

        local data = json.loadfile("tooth.json")
        local major, minor, patch = target:version():match("(%d+)%.(%d+)%.(%d+)")

        target:set("configvar", "VERSION_MAJOR", major)
        target:set("configvar", "VERSION_MINOR", minor)
        target:set("configvar", "VERSION_PATCH", patch)
        target:set("configvar", "VERSION_BUILD", os.time())
        target:set("configvar", "COMPANY_NAME", data["tooth"])
        target:set("configvar", "FILE_DESCRIPTION", data["info"]["description"])
    end)
